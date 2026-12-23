#pragma once
// E030: the engine's own camera, handed with the frame it rendered (the direct camera). A game adapter that can read the engine's verified
// world view and projection (adapters/xray_view.cpp for X-Ray) captures them where the frame's rendering starts - after the view turn, so
// what is captured is the camera the picture was rendered from - together with the game's own (unturned) view and the previous rendered
// frame's view and projection, the ones the game's motion vectors refer to. The add-on (addon/direct_camera.hpp) puts that in front of the
// camera search's values (SlotMeta::matrix, the existing transport: it follows the frame through every pairing the search's values already
// go through), the presenter (presenter/direct_camera_gate.hpp) proves it against the frame's measured motion and then follows it instead of
// discovering a camera among the search's values or fitting one to the motion. Anything that does not hold - a value not finite, a view not
// orthonormal, a projection of another shape, a depth convention the frame does not share, no previous frame, a cut - is refused here and
// the frame goes the generic way.
//
// Conventions (X-Ray's Fmatrix and Direct3D's row vectors): a world point p is p * view in view space (x right, y up, z forward), p_view *
// projection in clip space; the view's columns are the camera's right, up and forward, its last row -position in that basis. Matrices are
// stored row by row (m[row * 4 + column]).
#include "shared/protocol.hpp"
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>

namespace fw::direct_camera {

constexpr std::uint32_t kMagic = 0x43445746u;  // 'FWDC'
constexpr std::uint32_t kBlockLayout = 1;
// MatrixCandidate::flags bit of a direct block's entries (the camera search's own are 1, 2 and 4): never a search value. The block leads the
// frame's values; the presenter takes it off the front before the search sees them.
constexpr std::uint32_t kEntryFlag = 8u;
constexpr std::uint32_t kKey = 0xD1EC0000u;
enum Entry : std::uint32_t { kEntryHeader, kEntryView, kEntryProjection, kEntryPrevView, kEntryPrevProjection, kEntryGameView, kEntries };

enum Flags : std::uint32_t {
    kTurned = 1u,         // the rendered view is the game's turned (the predictive view): view != game_view
    kHasPrevious = 2u,    // prev_* hold the engine's previous rendered frame (the one its motion vectors refer to)
    kCut = 4u,            // the engine's camera jumped (a teleport, a level, a cutscene's camera): nothing follows from the frame before
    kSearchSkipped = 8u,  // the add-on skipped the camera search for this frame (the direct camera proven)
};

// Why a frame has no direct camera (the add-on's at a present, the presenter's for a frame). Counted on both sides (Shared::direct).
enum Reason : std::uint32_t {
    kOk = 0,
    kOff,               // opted out ([FrameWarp] AdapterDirectCamera=0, or the Feature test's switch), or the adapter gives it no more
    kUnavailable,       // no capture: the hooks are not in, the game has no adapter that captures, nothing rendered yet
    kLayout,            // the engine's camera layout not verified (yet)
    kNoWorld,           // the camera at the world's origin (a loading screen, a menu)
    kNotFinite,
    kView,              // the view is not a rotation and a move (not orthonormal)
    kProjection,        // not a perspective projection of the expected shape
    kDepth,             // the projection's depth convention is neither standard nor reversed
    kPosition,          // the engine's camera position does not match its view
    kFull,              // the engine's full transform is not view * projection
    kNoPrevious,        // no previous rendered frame to measure the motion against
    kCutFrame,          // a cut (Flags::kCut, or a turn no frame makes)
    kDuplicate,         // a present with no frame rendered since the last one
    kOutsideFrame,      // a present outside the engine's frame (its Begin .. End)
    kUnpresented,       // frames rendered since the last present that were never presented: which one this is, is not known
    kMismatch,          // presenter: the frame's depth convention, or its picture's aspect, differs from the camera's
    kDisagrees,         // presenter: the camera does not predict the frame's measured motion
    kUnproven,          // presenter: not proven yet on enough moving frames
    kRejected,          // the presenter rejected it lately (retried later)
    kMalformed,         // presenter: a block that is not one
    kReasonCount
};
static_assert(kReasonCount <= sizeof(DirectStatus::addon_by_reason) / sizeof(DirectStatus::addon_by_reason[0]));
inline const char* reason_text(std::uint32_t r) {
    static const char* const names[kReasonCount] = {
        "in use", "off", "no capture", "camera layout unverified", "no world camera", "not finite", "view not a rotation",
        "unexpected projection", "depth convention unknown", "position mismatch", "full transform mismatch", "no previous frame",
        "cut", "no new frame", "present outside the frame", "unpresented frames", "depth or aspect mismatch", "disagrees with the motion",
        "being proven", "rejected by the presenter", "malformed"};
    return r < kReasonCount ? names[r] : "?";
}

struct M4 { float m[16]; };

struct Frame {
    std::uint64_t seq = 0, prev_seq = 0;  // the engine's frames as the add-on counts them (one per Begin)
    std::uint32_t flags = 0;
    M4 view{}, projection{}, prev_view{}, prev_projection{}, game_view{};
    float pos[3]{}, prev_pos[3]{};
};

// --- the block (MatrixCandidate entries) ---------------------------------------------------------------------------------------------
inline void put_u32(float* f, std::uint32_t v) { std::memcpy(f, &v, sizeof v); }
inline std::uint32_t get_u32(const float* f) { std::uint32_t v; std::memcpy(&v, f, sizeof v); return v; }

inline void encode(const Frame& f, MatrixCandidate out[kEntries]) {
    for (std::uint32_t i = 0; i < kEntries; ++i) { out[i] = MatrixCandidate{}; out[i].key = kKey | i; out[i].flags = kEntryFlag; }
    float* h = out[kEntryHeader].m;
    put_u32(h + 0, kMagic); put_u32(h + 1, kBlockLayout);
    put_u32(h + 2, std::uint32_t(f.seq)); put_u32(h + 3, std::uint32_t(f.seq >> 32));
    put_u32(h + 4, std::uint32_t(f.prev_seq)); put_u32(h + 5, std::uint32_t(f.prev_seq >> 32));
    put_u32(h + 6, f.flags);
    for (int i = 0; i < 3; ++i) { h[7 + i] = f.pos[i]; h[10 + i] = f.prev_pos[i]; }
    std::memcpy(out[kEntryView].m, f.view.m, sizeof f.view.m);
    std::memcpy(out[kEntryProjection].m, f.projection.m, sizeof f.projection.m);
    std::memcpy(out[kEntryPrevView].m, f.prev_view.m, sizeof f.prev_view.m);
    std::memcpy(out[kEntryPrevProjection].m, f.prev_projection.m, sizeof f.prev_projection.m);
    std::memcpy(out[kEntryGameView].m, f.game_view.m, sizeof f.game_view.m);
}

// The direct block's entries at the front of a frame's values (0: none): what the camera search must not see.
inline std::uint32_t leading(const MatrixCandidate* c, std::uint32_t count) {
    std::uint32_t n = 0;
    while (n < count && (c[n].flags & kEntryFlag)) ++n;
    return n;
}

// False: no block, or one that is not a whole one of this layout (fail closed: the frame goes the generic way).
inline bool decode(const MatrixCandidate* c, std::uint32_t count, Frame& f) {
    if (leading(c, count) != kEntries) return false;
    for (std::uint32_t i = 0; i < kEntries; ++i) if (c[i].key != (kKey | i)) return false;
    const float* h = c[kEntryHeader].m;
    if (get_u32(h + 0) != kMagic || get_u32(h + 1) != kBlockLayout) return false;
    f.seq = get_u32(h + 2) | (std::uint64_t(get_u32(h + 3)) << 32);
    f.prev_seq = get_u32(h + 4) | (std::uint64_t(get_u32(h + 5)) << 32);
    f.flags = get_u32(h + 6);
    for (int i = 0; i < 3; ++i) { f.pos[i] = h[7 + i]; f.prev_pos[i] = h[10 + i]; }
    std::memcpy(f.view.m, c[kEntryView].m, sizeof f.view.m);
    std::memcpy(f.projection.m, c[kEntryProjection].m, sizeof f.projection.m);
    std::memcpy(f.prev_view.m, c[kEntryPrevView].m, sizeof f.prev_view.m);
    std::memcpy(f.prev_projection.m, c[kEntryPrevProjection].m, sizeof f.prev_projection.m);
    std::memcpy(f.game_view.m, c[kEntryGameView].m, sizeof f.game_view.m);
    return true;
}

// --- checks ----------------------------------------------------------------------------------------------------------------------------
inline bool finite(const M4& a) { for (float v : a.m) if (!std::isfinite(v)) return false; return true; }
inline double axis(const M4& v, int column, int k) { return v.m[k * 4 + column]; }
inline void position_of(const M4& v, double out[3]) {  // (the view's last row is -position in its basis)
    for (int k = 0; k < 3; ++k) out[k] = -(axis(v, 0, k) * v.m[12] + axis(v, 1, k) * v.m[13] + axis(v, 2, k) * v.m[14]);
}

constexpr double kOrthonormal = 1e-3;     // (the same as xray_view's valid_view)
constexpr double kPositionTolerance = 0.1; // world units (X-Ray: metres) between the engine's position and its view's
inline std::uint32_t check_view(const M4& v, const float pos[3]) {
    if (!finite(v)) return kNotFinite;
    for (int i = 0; i < 3; ++i)
        for (int j = i; j < 3; ++j) {
            double d = 0;
            for (int k = 0; k < 3; ++k) d += axis(v, i, k) * axis(v, j, k);
            if (std::fabs(d - (i == j ? 1.0 : 0.0)) > kOrthonormal) return kView;
        }
    if (std::fabs(v.m[3]) > 1e-6f || std::fabs(v.m[7]) > 1e-6f || std::fabs(v.m[11]) > 1e-6f || std::fabs(v.m[15] - 1.0f) > 1e-6f) return kView;
    // (right-handed axes would mirror the picture: right x up must be forward in a left-handed view like X-Ray's and Direct3D's)
    const double cx = axis(v, 0, 1) * axis(v, 1, 2) - axis(v, 0, 2) * axis(v, 1, 1), cy = axis(v, 0, 2) * axis(v, 1, 0) - axis(v, 0, 0) * axis(v, 1, 2),
                 cz = axis(v, 0, 0) * axis(v, 1, 1) - axis(v, 0, 1) * axis(v, 1, 0);
    if (cx * axis(v, 2, 0) + cy * axis(v, 2, 1) + cz * axis(v, 2, 2) < 0.99) return kView;
    if (pos) {
        if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2])) return kNotFinite;
        double p[3];
        position_of(v, p);
        const double dx = p[0] - pos[0], dy = p[1] - pos[1], dz = p[2] - pos[2];
        if (!(dx * dx + dy * dy + dz * dz <= kPositionTolerance * kPositionTolerance)) return kPosition;
    }
    return kOk;
}

// A perspective projection in row vectors: clip x = sx * x (+ jitter or an off-centre centre times z), clip y = sy * y (+ the same), clip z =
// a * z + b, clip w = c * z. sx, sy, c > 0. Its depth at distance z is a / c + b / (c z): towards 1 far away (standard), or towards 0
// (reversed). plane: the near plane as the estimator reads depth (its depth x distance meets 0 there - CameraSearch::motion_of's).
struct Projection {
    double sx = 0, sy = 0, plane = 0, fov = 0;
    bool standard = false;  // depth grows with distance (1 far away); false: reversed
};
constexpr double kMaxShift = 0.1;  // (clip x, y per unit of z: a TAA/DLSS jitter is a pixel or two of the picture, 2 / width)
inline std::uint32_t projection_of(const M4& p, Projection& out) {
    if (!finite(p)) return kNotFinite;
    const auto at = [&](int r, int c) { return double(p.m[r * 4 + c]); };
    const double c = at(2, 3);
    if (!(at(0, 0) > 0 && at(1, 1) > 0 && c > 0)) return kProjection;
    // (nothing else: no skew, x and y never feed depth or w, w is the distance alone)
    const double zero = 1e-5 * (at(0, 0) + at(1, 1) + c);
    for (const int e : {1, 2, 3, 4, 6, 7, 12, 13, 15})
        if (std::fabs(double(p.m[e])) > zero) return kProjection;
    if (std::fabs(at(2, 0)) > kMaxShift * c || std::fabs(at(2, 1)) > kMaxShift * c) return kProjection;
    const double far_depth = at(2, 2) / c, plane = std::fabs(at(3, 2) / c);
    if (!(plane > 0) || !std::isfinite(plane)) return kDepth;
    if (std::fabs(far_depth - 1.0) < 0.01 && at(3, 2) < 0) out.standard = true;
    else if (std::fabs(far_depth) < 0.01 && at(3, 2) > 0) out.standard = false;
    else return kDepth;
    out.sx = at(0, 0) / c; out.sy = at(1, 1) / c; out.plane = plane;
    out.fov = 2.0 * std::atan(1.0 / out.sy);
    return std::isfinite(out.fov) && out.fov > 0.01 && out.fov < 3.0 ? kOk : kProjection;
}

// The full transform (world to clip), as the engine composes it (view * projection), in double then stored as the engine stores it.
inline M4 full(const M4& view, const M4& projection) {
    M4 r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            double s = 0;
            for (int k = 0; k < 4; ++k) s += double(view.m[i * 4 + k]) * projection.m[k * 4 + j];
            r.m[i * 4 + j] = float(s);
        }
    return r;
}

// The frame's camera motion in the presenter's terms (CameraEstimator::follow, CameraSearch::Motion): turn, the current camera to the
// previous one (x right, y up, z forward; rows), the move from the previous camera to this one in the previous camera's axes and in this
// frame's near planes, the fields of view (vertical) of both frames. A frame that cannot be followed says why.
constexpr double kMaxTurn = 1.75;  // radians in one frame (100 degrees): beyond, a cut, whatever the add-on said
struct Motion {
    double turn[3][3]{}, move[3]{};
    double fov = 0, prev_fov = 0, angle = 0, distance = 0;
    Projection now, before;
};
inline std::uint32_t motion(const Frame& f, Motion& out) {
    std::uint32_t r = check_view(f.view, f.pos);
    if (r != kOk) return r;
    if ((r = projection_of(f.projection, out.now)) != kOk) return r;
    if ((r = check_view(f.game_view, f.pos)) != kOk) return r;  // (the game's unturned pose stands where the rendered one does)
    if (!(f.flags & kTurned))  // (...and is the rendered one when the view was not turned)
        for (int e = 0; e < 16; ++e)
            if (std::fabs(f.view.m[e] - f.game_view.m[e]) > 1e-5f * std::fmax(1.0f, std::fabs(f.view.m[e]))) return kView;
    if (f.flags & kCut) return kCutFrame;  // (a cut has no previous frame to follow from: its own camera, as a reset)
    if (!(f.flags & kHasPrevious) || f.prev_seq + 1 != f.seq) return kNoPrevious;
    if ((r = check_view(f.prev_view, f.prev_pos)) != kOk) return r;
    if ((r = projection_of(f.prev_projection, out.before)) != kOk) return r;
    if (out.before.standard != out.now.standard) return kCutFrame;  // (the depth convention changed between the frames: nothing carries over)
    double pn[3], pp[3];
    position_of(f.view, pn);
    position_of(f.prev_view, pp);
    double angle_cos = 0;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            double s = 0;
            for (int k = 0; k < 3; ++k) s += axis(f.prev_view, i, k) * axis(f.view, j, k);  // (previous basis transposed, by this one)
            out.turn[i][j] = s;
        }
        angle_cos += out.turn[i][i];
        double m = 0;
        for (int k = 0; k < 3; ++k) m += axis(f.prev_view, i, k) * (pn[k] - pp[k]);
        out.move[i] = m / out.now.plane;
    }
    out.angle = std::acos(std::fmax(-1.0, std::fmin(1.0, (angle_cos - 1.0) * 0.5)));
    out.distance = std::sqrt((pn[0] - pp[0]) * (pn[0] - pp[0]) + (pn[1] - pp[1]) * (pn[1] - pp[1]) + (pn[2] - pp[2]) * (pn[2] - pp[2]));
    if (!(out.angle <= kMaxTurn) || !std::isfinite(out.distance)) return kCutFrame;
    out.fov = out.now.fov;
    out.prev_fov = out.before.fov;
    return kOk;
}

}  // namespace fw::direct_camera
