#pragma once
// Read-only qualification of CRenderDeviceData, relative to mView. Keep the
// layout test independent of the render hooks so it also runs in adapter_tests.
#include "addon/adapters/xray/xray_view_math.hpp"

namespace fw::adapters::xray_view {

constexpr int kCameraPosition = -48, kCameraDirection = -36, kViewHud = 64, kProjection = 192, kProjectionHud = 256,
              kFull = 384, kFullHud = 448, kSavedFrom = 576, kSavedTo = 2048, kInverseTo = 3200;
static_assert(sizeof(Matrix) == 64);

struct Layout {
    int view_saved = 0, inverse_view = 0;
    int full_saved() const { return view_saved + 128; }
    int inverse_full() const { return inverse_view + 192; }
};

struct LayoutCheck {
    Layout layout;
    const char* failure = nullptr;
    int saved = 0, views = 0, projections = 0, matches = 0;
    bool affine = false;
};

// X-Ray's Fmatrix::invert is an affine (4x3) inverse even for mInvProject.
// mInvFullTransform is a true perspective inverse. Never use this helper
// to build the transformed image's inverse.
inline bool affine_inverse(Matrix projection, Matrix& result) {
    for (int i = 0; i < 4; ++i) projection.m[i][3] = i == 3 ? 1.0f : 0.0f;
    return inverse(projection, result);
}

inline Vec device_vector(const std::uint8_t* view, int offset) {
    float v[3];
    std::memcpy(v, view + offset, sizeof v);
    return {v[0], v[1], v[2]};
}

inline LayoutCheck check_layout(const std::uint8_t* device) {
    LayoutCheck check{};
    auto reject = [&](const char* why) { check.failure = why; return check; };
    auto read = [&](int offset) {
        Matrix m;
        std::memcpy(&m, device + offset, sizeof m);
        return m;
    };
    const Matrix view = read(0), projection = read(kProjection), full = read(kFull);
    if (!valid_view(view)) return reject("invalid view");
    const Vec off = camera_position(view) + device_vector(device, kCameraPosition) * -1.0;
    const Vec turn = column(view, 2) + device_vector(device, kCameraDirection) * -1.0;
    if (!(dot(off, off) <= 0.01)) return reject("camera position");
    if (!(dot(turn, turn) <= 1e-4)) return reject("camera direction");
    if (std::memcmp(device + kViewHud, &view, sizeof view)) return reject("HUD view");
    if (!close(multiply(view, projection), full, 1e-3)) return reject("world transform");
    if (!close(multiply(view, read(kProjectionHud)), read(kFullHud), 1e-3)) return reject("HUD transform");

    Matrix inv_view, inv_projection, inv_affine, inv_full;
    if (!inverse(view, inv_view) || !inverse(projection, inv_projection) || !inverse(full, inv_full))
        return reject("singular transform");
    const bool have_affine = affine_inverse(projection, inv_affine);
    // The three saved matrices are copied together. A previous or duplicate
    // frame must never be mistaken for the writable history.
    for (int o = kSavedFrom; o < kSavedTo; o += 4) {
        if (std::memcmp(device + o, &view, sizeof view) ||
            std::memcmp(device + o + 64, &projection, sizeof projection) ||
            std::memcmp(device + o + 128, &full, sizeof full)) continue;
        check.layout.view_saved = o;
        ++check.saved;
    }
    if (check.saved != 1) return reject("saved camera copies");
    // mInvView, mInvProject, mInvProjectHud, mInvFullTransform. Validate
    // both writable slots independently, including the full inverse.
    for (int o = check.layout.full_saved() + 64; o + 4 * 64 <= kInverseTo; o += 4) {
        if (!close(read(o), inv_view, 1e-3)) continue;
        ++check.views;
        const Matrix stored = read(o + 64);
        const bool affine = have_affine && close(stored, inv_affine, 1e-3);
        if (!affine && !close(stored, inv_projection, 1e-3)) continue;
        ++check.projections;
        if (!close(read(o + 192), inv_full, 2e-3)) continue;
        check.layout.inverse_view = o;
        check.affine = affine;
        ++check.matches;
    }
    if (!check.views) return reject("inverse view");
    if (!check.projections) return reject("inverse projection");
    if (!check.matches) return reject("inverse full transform");
    if (check.matches != 1) return reject("ambiguous inverse group");
    return check;
}

}  // namespace fw::adapters::xray_view
