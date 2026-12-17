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

// Keep the absolute target and the non-input share of its rotation. The
// uncovered edge and input-follow mask are relative to the image on screen.
inline Prediction from_render(Prediction p, const CameraBasis& render, Vec3 up) {
    const double yaw = yaw_between(render.fwd, p.camera.fwd, up);
    const double pitch = elevation(p.camera.fwd, up) - elevation(render.fwd, up);
    p.input_yaw += yaw - p.yaw;
    p.input_pitch += pitch - p.pitch;
    p.yaw = yaw;
    p.pitch = pitch;
    return p;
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
