#pragma once
#include "shared/protocol.hpp"
#include "presenter/pose.hpp"

namespace fw {

// The motion estimator can use a different world basis from the engine.
// Express the game axes in the rendered camera's LOCAL frame, then carry
// those coordinates into the observed render basis. No mouse gain is involved.
inline CameraBasis game_basis(const CameraBasis& observed, const CameraUpdate& u) {
    if (!view_mode(u.active)) return observed;
    auto axis = [&](const float* v) {
        auto project = [&](const float* onto) {
            return double(v[0]) * onto[0] + double(v[1]) * onto[1] + double(v[2]) * onto[2];
        };
        return normalize(observed.right * project(u.render.right) + observed.up * project(u.render.up) +
                         observed.fwd * project(u.render.fwd));
    };
    return {observed.pos, axis(u.game.right), axis(u.game.up), axis(u.game.fwd)};
}

// Measure the target turn relative to the image on screen.
inline Prediction from_render(Prediction p, const CameraBasis& render, Vec3 up) {
    const double yaw = yaw_between(render.fwd, p.camera.fwd, up);
    const double pitch = elevation(p.camera.fwd, up) - elevation(render.fwd, up);
    p.yaw = yaw;
    p.pitch = pitch;
    return p;
}

// Balanced (auto_prediction 6): the latest time in [oldest, newest] whose camera lies between the last two rendered ones. outside(t): how
// far, in radians, the camera of that time is out of them (0: within). A rendered view that was turned ahead leaves the covered stretch
// in the middle of the range, or beyond it - so it is looked for from the newest time back, not halved from the ends (E053: that went
// to the oldest time whenever the middle was not covered). None covered: the one least outside, the newest of equals.
template <typename Outside>
double latest_covered(double oldest, double newest, Outside&& outside) {
    constexpr int kSteps = 24;
    double best = newest, least = outside(newest);
    if (least <= 0 || !(newest > oldest)) return newest;
    double later = newest;
    for (int i = 1; i <= kSteps; ++i) {
        const double t = newest + (oldest - newest) * i / kSteps, out = outside(t);
        if (out <= 0) {
            double lo = t, hi = later;
            for (int k = 0; k < 5; ++k) {
                const double mid = 0.5 * (lo + hi);
                if (outside(mid) <= 0) lo = mid; else hi = mid;
            }
            return lo;
        }
        if (out < least - 1e-9) { least = out; best = t; }
        later = t;
    }
    return best;
}

struct RenderHistory {
    CameraBasis previous{};
    bool corrected = false, consecutive = false;
    void advance(const CameraBasis& prior, const CameraUpdate& old, std::uint64_t shown,
                 const CameraUpdate& next, std::uint64_t frame, bool cut) {
        previous = prior;
        consecutive = shown && frame == shown + 1 && !cut;
        corrected = view_mode(old.active) || view_mode(next.active);
    }
    void delta(const CameraBasis& current, Vec3 up, double out[2]) const {
        out[0] = consecutive ? yaw_between(current.fwd, previous.fwd, up) : 0;
        out[1] = consecutive ? elevation(previous.fwd, up) - elevation(current.fwd, up) : 0;
    }
};
}  // namespace fw
