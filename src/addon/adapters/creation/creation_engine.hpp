#pragma once
// Creation Engine for an adapter: finding the engine in a game's exe as pure functions over a mapped image, validating
// NiCamera data at run time, and turning the camera's world rotation using toolkit/view.hpp. No ReShade, no global
// state: tests run the same code on synthetic images and on the real exe (tests/adapters/creation_engine_tests.cpp).
//
// NiCamera's world rotation (+0x70 in Fallout 4 1.11.240) is three 16-byte rows holding the camera's forward, up and
// right unit vectors in right-handed world space (+z up, right = forward x up). The camera the presenter
// receives of this game has left-handed axes: there positive yaw (PoseModel::yaw_between) turns right (protocol.hpp), so the
// yaw read here is negated. Positive pitch tilts up.
#include "addon/adapters/toolkit/rtti.hpp"
#include "addon/adapters/toolkit/bytes.hpp"
#include "addon/adapters/toolkit/view.hpp"
#include "addon/camera/direct_camera.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

namespace fw::adapters::creation {

struct ByteCheck {
    std::uint32_t offset = 0;  // from the function's start
    const char* bytes = "";    // hex pairs, "??" for any byte
};

// The camera's constants a draw's shaders read (E099, measured in Fallout 4: slot 12, 47 rows of 4 floats). The scenery and the hands each have
// theirs written before they are drawn, positions relative to the camera. Rows from the top of the buffer; a matrix is 4 of them, row times
// column vector; an inverse has the world's axes in its first three rows.
struct CameraConstants {
    std::uint32_t bytes = 0;  // the buffer's size (0: not known, the hands are left as they are)
    int view = 0, projection = 0, view_projection = 0, inverse_view = 0, inverse_view_projection = 0, unjittered = 0, previous = 0;  // (previous: the last frame's, unjittered)
};

// All the game and build need to tell the Creation Engine layer. Any update that shifts a vtable slot, the thunk, or
// the camera offsets embedded in rebuild's instructions fails find_engine before anything is hooked.
struct Description {
    const char* name = "";
    const char* camera_rtti = "";           // e.g. ".?AVNiCamera@@"
    int vtable_count = 0;                   // expected NiCamera vtable length
    int slot_update_world_data = 0;         // virtual slot of NiCamera::UpdateWorldData
    const char* update_thunk = "";          // UpdateWorldData thunk bytes (with ?? for rel32 targets)
    std::uint32_t update_jump_at = 0;       // offset of the tail-jump rel32 to rebuild (target = offset + 4 + rel32)
    ByteCheck rebuild_checks[2]{};          // bytes inside rebuild that verify the function and NiCamera's offsets
    std::uint32_t rotate_offset = 0;        // NiCamera::m_worldTransform.m_Rotate (3 rows of 4 floats)
    std::uint32_t translate_offset = 0;     // NiCamera::m_worldTransform.m_Translate (3 floats)
    std::uint32_t frustum_offset = 0;       // NiCamera::m_kViewFrustum (left, right, top, bottom, near, far)
    float world_near_min = 5.0f;            // world camera near plane >= this (first-person camera is ~1)
    int world_min_calls = 3;                // world camera updates >= this many times per frame, to be found (then: at all)
    const char* raw_input_dll = "USER32.dll";
    const char* raw_input_fn = "GetRawInputData";
    CameraConstants constants{};
};

struct Layout {
    std::uint32_t vtable = 0;             // RVA of NiCamera's vtable slot 0
    std::uint32_t update_world_data = 0;  // RVA of NiCamera::UpdateWorldData
    std::uint32_t rebuild = 0;            // RVA of NiCamera's world-to-camera rebuild function
    std::uint32_t raw_input_iat = 0;      // RVA of the exe's IAT slot for GetRawInputData
};

inline bool eq_icase(const char* a, const char* b) {
    while (*a && *b) {
        const char ca = (*a >= 'A' && *a <= 'Z') ? char(*a + ('a' - 'A')) : *a;
        const char cb = (*b >= 'A' && *b <= 'Z') ? char(*b + ('a' - 'A')) : *b;
        if (ca != cb) return false;
        ++a;
        ++b;
    }
    return *a == 0 && *b == 0;
}

// Finds the RVA of a named import's IAT slot inside a mapped PE image (0: not found).
inline std::uint32_t import_slot_rva(const rtti::Image& m, const char* dll, const char* fn) {
    if (!m.base || !m.import_rva || !dll || !fn) return 0;
    const auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(m.base + m.import_rva);
    for (; desc->Name; ++desc) {
        if (!eq_icase(reinterpret_cast<const char*>(m.base + desc->Name), dll)) continue;
        const std::uint32_t oft = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
        if (!oft || !desc->FirstThunk) continue;
        const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA64*>(m.base + oft);
        for (std::uint32_t idx = 0; names[idx].u1.AddressOfData; ++idx) {
            if (IMAGE_SNAP_BY_ORDINAL64(names[idx].u1.Ordinal)) continue;
            const auto* by_name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(m.base + names[idx].u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(by_name->Name), fn) == 0)
                return desc->FirstThunk + idx * static_cast<std::uint32_t>(sizeof(IMAGE_THUNK_DATA64));
        }
    }
    return 0;
}

// Empty string: found and verified, out is complete. Else why not (out is zeroed and nothing should be hooked).
inline std::string find_engine(const rtti::Image& m, const Description& d, Layout& out) {
    out = {};
    if (!m.base || m.text.size < 64 || m.rdata.size < 64 || m.data.size < 64)
        return "the exe's sections are not the ones known";
    const rtti::VtableRva vt = rtti::find_vtable(m, d.camera_rtti);
    if (!vt.rva) return std::string(d.camera_rtti) + " vtable was not found";
    if (vt.count != d.vtable_count || d.slot_update_world_data < 0 || d.slot_update_world_data >= vt.count)
        return std::string(d.camera_rtti) + " vtable has " + std::to_string(vt.count) + " functions (expected " +
               std::to_string(d.vtable_count) + ")";

    std::uint64_t fn_va = 0;
    std::memcpy(&fn_va, m.base + vt.rva + std::size_t(d.slot_update_world_data) * 8, sizeof(fn_va));
    if (fn_va < m.pointers || !m.text.holds(fn_va - m.pointers))
        return "NiCamera::UpdateWorldData points outside .text";
    const std::uint32_t update_rva = static_cast<std::uint32_t>(fn_va - m.pointers);

    const toolkit::Bytes thunk = toolkit::parse(d.update_thunk);
    if (thunk.value.empty() || d.update_jump_at + 4 > thunk.value.size())
        return "invalid UpdateWorldData signature description";
    if (!m.text.holds_range(update_rva, static_cast<std::uint32_t>(thunk.value.size())) ||
        !toolkit::matches(thunk, m.base + update_rva))
        return "NiCamera::UpdateWorldData bytes do not match this build";

    std::int32_t rel = 0;
    std::memcpy(&rel, m.base + update_rva + d.update_jump_at, sizeof(rel));
    const std::int64_t rebuild_signed = static_cast<std::int64_t>(update_rva) + d.update_jump_at + 4 + rel;
    if (rebuild_signed < 0 || !m.text.holds(static_cast<std::uint64_t>(rebuild_signed)))
        return "NiCamera rebuild target lies outside .text";
    const std::uint32_t rebuild_rva = static_cast<std::uint32_t>(rebuild_signed);

    for (const ByteCheck& check : d.rebuild_checks) {
        if (!check.bytes || !*check.bytes) continue;
        const toolkit::Bytes pat = toolkit::parse(check.bytes);
        if (pat.value.empty() ||
            !m.text.holds_range(std::uint64_t(rebuild_rva) + check.offset, static_cast<std::uint32_t>(pat.value.size())) ||
            !toolkit::matches(pat, m.base + rebuild_rva + check.offset))
            return "NiCamera rebuild code does not match this build (camera layout may have moved)";
    }

    const std::uint32_t iat = import_slot_rva(m, d.raw_input_dll, d.raw_input_fn);
    if (!iat) return std::string(d.raw_input_dll) + "!" + d.raw_input_fn + " import was not found";

    out.vtable = vt.rva;
    out.update_world_data = update_rva;
    out.rebuild = rebuild_rva;
    out.raw_input_iat = iat;
    return {};
}

// --- runtime camera validation and math ----------------------------------------------------------------------------

// NiMatrix3 in NiCamera: three rows of 4 floats (row 0 = forward, row 1 = up, row 2 = right = forward x up).
inline bool valid_rotate(const float* r) {
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            if (!std::isfinite(r[i * 4 + j])) return false;
    auto dot3 = [&](int a, int b) {
        return double(r[a * 4 + 0]) * r[b * 4 + 0] + double(r[a * 4 + 1]) * r[b * 4 + 1] +
               double(r[a * 4 + 2]) * r[b * 4 + 2];
    };
    for (int i = 0; i < 3; ++i)
        for (int j = i; j < 3; ++j)
            if (std::fabs(dot3(i, j) - (i == j ? 1.0 : 0.0)) > 1e-3) return false;
    // Right-handed basis: (forward x up) . right == +1.
    const double cx = double(r[1]) * r[6] - double(r[2]) * r[5];
    const double cy = double(r[2]) * r[4] - double(r[0]) * r[6];
    const double cz = double(r[0]) * r[5] - double(r[1]) * r[4];
    const double hand = cx * r[8] + cy * r[9] + cz * r[10];
    return hand > 0.99;
}

struct CameraData {
    float rotate[12]{};   // 3 rows of 4 floats (preserving the 4th float of each row)
    float translate[3]{};
    float frustum[6]{};   // left, right, top, bottom, near, far
    float fov_h = 0;      // horizontal FOV, radians
};

inline bool read_camera(const void* ni_camera, const Description& d, CameraData& out) {
    if (!ni_camera) return false;
    const auto* c = static_cast<const std::uint8_t*>(ni_camera);
    std::memcpy(out.rotate, c + d.rotate_offset, sizeof(out.rotate));
    std::memcpy(out.translate, c + d.translate_offset, sizeof(out.translate));
    std::memcpy(out.frustum, c + d.frustum_offset, sizeof(out.frustum));
    if (!valid_rotate(out.rotate)) return false;
    for (float v : out.translate) if (!std::isfinite(v)) return false;
    for (float v : out.frustum) if (!std::isfinite(v)) return false;
    const float w = out.frustum[1] - out.frustum[0], h = std::fabs(out.frustum[2] - out.frustum[3]);
    const float near_p = out.frustum[4], far_p = out.frustum[5];
    if (!(w > 0.0f && h > 0.0f && near_p > 0.0f && far_p > near_p)) return false;
    out.fov_h = 2.0f * std::atan(w * 0.5f);
    return out.fov_h > 0.1f && out.fov_h < 3.0f;
}

// The camera as the direct camera has it (shared/direct_camera.hpp): left-handed axes, so the world is mirrored in y (as yaw_right_of's sign);
// depth as LARR.addonfx hands it on, near = 1 and far = 0, whatever the game's own.
inline direct_camera::M4 view_of(const float* r, const float* at) {
    direct_camera::M4 v{};
    const int rows[3] = {8, 4, 0};  // right, up, forward
    for (int i = 0; i < 3; ++i) {
        const float a[3] = {r[rows[i]], -r[rows[i] + 1], r[rows[i] + 2]};
        for (int k = 0; k < 3; ++k) v.m[k * 4 + i] = a[k];
        v.m[12 + i] = float(-(double(a[0]) * at[0] - double(a[1]) * at[1] + double(a[2]) * at[2]));
    }
    v.m[15] = 1.0f;
    return v;
}
inline direct_camera::M4 projection_of(const float* frustum) {
    const double l = frustum[0], r = frustum[1], t = frustum[2], b = frustum[3], n = frustum[4], f = frustum[5];
    direct_camera::M4 p{};
    p.m[0] = float(2.0 / (r - l));
    p.m[5] = float(2.0 / std::fabs(t - b));
    p.m[8] = float(-(r + l) / (r - l));
    p.m[9] = float(-(t + b) / std::fabs(t - b));
    p.m[10] = float(-n / (f - n));
    p.m[11] = 1.0f;
    p.m[14] = float(n * f / (f - n));
    return p;
}
// rotate: the camera as rendered (the game's own, or turned).
inline direct_camera::Capture capture_of(const CameraData& cam, const float* rotate) {
    direct_camera::Capture c;
    c.view = view_of(rotate, cam.translate);
    c.game_view = view_of(cam.rotate, cam.translate);
    c.projection = projection_of(cam.frustum);
    c.pos[0] = cam.translate[0]; c.pos[1] = -cam.translate[1]; c.pos[2] = cam.translate[2];
    c.turned = rotate != cam.rotate;
    direct_camera::Projection shape;
    c.reason = direct_camera::check_view(c.view, c.pos);
    if (c.reason == direct_camera::kOk) c.reason = direct_camera::check_view(c.game_view, c.pos);
    if (c.reason == direct_camera::kOk) c.reason = direct_camera::projection_of(c.projection, shape);
    return c;
}

inline ViewAxes axes_of(const float* r) {
    ViewAxes a{};
    for (int i = 0; i < 3; ++i) {
        a.fwd[i] = r[i];
        a.up[i] = r[4 + i];
        a.right[i] = r[8 + i];
    }
    return a;
}

// Heading positive to the right (clockwise from above in +z-up right-handed space), as the presenter sees this game's camera (left-handed axes).
inline double yaw_right_of(const float* r) { return -std::atan2(double(r[1]), double(r[0])); }
inline double pitch_of(const float* r) { return std::asin(std::clamp(double(r[2]), -1.0, 1.0)); }
inline double wrap_radians(double a) {
    constexpr double kPi = 3.14159265358979323846;
    return a - 2.0 * kPi * std::floor((a + kPi) / (2.0 * kPi));
}

// Turns NiCamera's world rotate by yaw_right (positive = turn right) and pitch_up (positive = look up) using
// toolkit::turn_of (Up::kZ: positive quaternion angle is CCW around +z, so yaw_right passes negated).
inline void turn_rotate(const float* in, float* out, double yaw_right, double pitch_up) {
    std::memcpy(out, in, sizeof(float) * 12);
    const double fwd[3] = {in[0], in[1], in[2]};
    const toolkit::Rotation q = toolkit::turn_of(fwd, -yaw_right, pitch_up, toolkit::Up::kZ);
    for (int i = 0; i < 3; ++i) {
        const double v[3] = {in[i * 4 + 0], in[i * 4 + 1], in[i * 4 + 2]};
        double r[3];
        toolkit::rotate(q, v, r);
        out[i * 4 + 0] = static_cast<float>(r[0]);
        out[i * 4 + 1] = static_cast<float>(r[1]);
        out[i * 4 + 2] = static_cast<float>(r[2]);
    }
}

// --- the hands' camera constants (E099) ----------------------------------------------------------------------------
// The engine poses the first-person hands and weapon for the game's own view and draws them through the world camera's, the turned one: on screen
// they moved against the view by every change of the turn, their motion vectors with them. Their own constants get the game's view back.

// A frame's world camera: its axes as the game had them and as rendered (rows forward, up, right, of 4 floats).
struct ViewPair { float game[12]{}, shown[12]{}; };

constexpr double kSameAxis = 2e-4;
// How far row `r` (any length) points from the unit axis `axis`.
inline double axis_error(const float* r, const float* axis) {
    const double n = std::sqrt(double(r[0]) * r[0] + double(r[1]) * r[1] + double(r[2]) * r[2]);
    if (!(n > 1e-6) || !std::isfinite(n)) return 1e9;
    double e = 0;
    for (int i = 0; i < 3; ++i) e = std::fmax(e, std::fabs(r[i] / n - axis[i]));
    return e;
}
// The turn taken back out of a constant buffer that holds the hands' camera. pairs: the last frames', oldest first. True: changed. Anything that is
// not such a buffer of a frame known - the scenery's among them - is left alone.
inline bool turn_back_hands(float* c, const CameraConstants& k, const ViewPair* pairs, int count, float world_near_min) {
    const auto row = [&](int i) { return c + i * 4; };
    const float* p = row(k.projection + 2);
    if (!(p[2] > 0.0f) || !(p[3] < 0.0f) || !(-p[3] / p[2] < world_near_min)) return false;  // (the near plane: the hands' is 1, the scenery's 15)
    const auto shows = [&](const ViewPair& v) {
        for (int a = 0; a < 3; ++a) {  // (the view's rows: right, up, forward)
            const float* axis = v.shown + (2 - a) * 4;
            for (int i = 0; i < 3; ++i)
                if (!(std::fabs(row(k.view + a)[i] - axis[i]) < kSameAxis) || !(std::fabs(row(k.inverse_view + i)[a] - axis[i]) < kSameAxis)) return false;
        }
        return axis_error(row(k.view_projection + 3), v.shown) < kSameAxis && axis_error(row(k.unjittered + 3), v.shown) < kSameAxis;
    };
    int now = count - 1;
    while (now >= 0 && !shows(pairs[now])) --now;
    if (now < 0) return false;
    int before = -1;  // (the frame before it, unless a frame between was never drawn)
    for (int i = now - 1; i >= 0 && before < 0; --i)
        if (axis_error(row(k.previous + 3), pairs[i].shown) < kSameAxis) before = i;
    if (before < 0 && axis_error(row(k.previous + 3), pairs[now].shown) < kSameAxis) before = now;  // (standing still)
    if (before < 0) return false;
    // q: from the rendered axes to the game's (a row r of the world's becomes r * q)
    const auto turn = [](const ViewPair& v, double q[3][3]) {
        bool any = false;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) {
                q[i][j] = 0;
                for (int a = 0; a < 3; ++a) q[i][j] += double(v.shown[a * 4 + i]) * v.game[a * 4 + j];
            }
        for (int a = 0; a < 12; ++a) any |= v.shown[a] != v.game[a];
        return any;
    };
    double q[3][3], q_before[3][3];
    const bool turned = turn(pairs[now], q), turned_before = turn(pairs[before], q_before);
    const auto rows = [&](int first, int n, const double m[3][3]) {
        for (int r = first; r < first + n; ++r) {
            const double v[3] = {row(r)[0], row(r)[1], row(r)[2]};
            for (int j = 0; j < 3; ++j) row(r)[j] = float(v[0] * m[0][j] + v[1] * m[1][j] + v[2] * m[2][j]);
        }
    };
    const auto inverse = [&](int first, const double m[3][3]) {
        for (int j = 0; j < 4; ++j) {
            const double v[3] = {row(first)[j], row(first + 1)[j], row(first + 2)[j]};
            for (int i = 0; i < 3; ++i) row(first + i)[j] = float(m[0][i] * v[0] + m[1][i] * v[1] + m[2][i] * v[2]);
        }
    };
    if (turned) {
        rows(k.view, 3, q);
        rows(k.view_projection, 4, q);
        rows(k.unjittered, 4, q);
        inverse(k.inverse_view, q);
        inverse(k.inverse_view_projection, q);
    }
    if (turned_before) rows(k.previous, 4, q_before);
    return turned || turned_before;
}

}  // namespace fw::adapters::creation
