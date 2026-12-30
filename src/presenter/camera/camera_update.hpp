#pragma once
#include "shared/protocol.hpp"
#include "presenter/camera/pose.hpp"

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

// E140: an image drawn with its view turned from the aim by yaw and pitch (radians), which the game was lent at its mouse read.
inline CameraUpdate turned_by_mouse(CameraUpdate u, const CameraBasis& drawn, Vec3 up, double yaw, double pitch) {
    const auto axes = [](const CameraBasis& b) {
        ViewAxes a;
        const Vec3* const from[3] = {&b.right, &b.up, &b.fwd};
        float* const to[3] = {a.right, a.up, a.fwd};
        for (int i = 0; i < 3; ++i) { to[i][0] = float(from[i]->x); to[i][1] = float(from[i]->y); to[i][2] = float(from[i]->z); }
        return a;
    };
    u.render = axes(drawn);
    u.game = axes(apply_rotation(drawn, up, -yaw, -pitch, drawn.pos));
    u.active = kCameraMouse;
    u.reason = kFeedOn;
    u.applied[0] = float(yaw); u.applied[1] = float(pitch);
    return u;
}

// The image's camera is not the one the model goes by: turned ahead, or its pitch a view behind the aim's (CameraUpdate::pending_pitch).
inline bool apart(const CameraUpdate& u) { return view_mode(u.active) || u.pending_pitch != 0; }
// The camera the model goes by: the game's own, with the pitch its aim had at the read the image is timed by.
inline CameraBasis aim_basis(const CameraBasis& observed, const CameraUpdate& u, Vec3 up) {
    const CameraBasis game = game_basis(observed, u);
    return u.pending_pitch != 0 ? apply_rotation(game, up, 0, u.pending_pitch, game.pos) : game;
}
// What is told and is not to be used (Settings::exact_frame_time off), or makes no sense, is as not told.
inline CameraUpdate told(CameraUpdate u, bool use) {
    const bool sane = std::isfinite(u.pending_pitch) && std::fabs(u.pending_pitch) < 0.5 &&
                      std::fabs(u.turn_per_count[0]) < 0.05 && std::fabs(u.turn_per_count[1]) < 0.05;  // (a NaN is neither)
    if (use && u.aim_qpc && sane) return u;
    u.aim_qpc = 0;
    u.turn_per_count[0] = u.turn_per_count[1] = u.pending_pitch = 0;
    return u;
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

// Balanced where the images are rendered with the view turned ahead: a steady time behind the mouse, this share
// of the way back to the camera of a mode with no look-ahead, and the views turned kSteadyLeadMs further than what is shown, which puts it
// between the last two of them most of the time. Looking for the latest covered time instead moved the time all through a turn: uneven, and
// 13 ms further behind (E075).
constexpr double kSteadyShare = 0.65;
constexpr float kSteadyLeadMs = 10;
inline double steady_ahead(double latency, double prediction, double usual_gap) {
    return std::max(0.0, latency * (1.0 - kSteadyShare) - prediction - std::min(usual_gap, 0.01));
}
// Whether the game's images come turned ahead: by the last one that says so (one of a resting view says nothing).
struct TurnedImages {
    bool on = false;
    void image(const CameraUpdate& u) {
        if (view_mode(u.active)) on = true;
        else if (u.reason != kViewStationary) on = false;
    }
};

struct RenderHistory {
    CameraBasis previous{};
    bool corrected = false, consecutive = false;
    void advance(const CameraBasis& prior, const CameraUpdate& old, std::uint64_t shown,
                 const CameraUpdate& next, std::uint64_t frame, bool cut) {
        previous = prior;
        consecutive = shown && frame == shown + 1 && !cut;
        corrected = apart(old) || apart(next);
    }
    void delta(const CameraBasis& current, Vec3 up, double out[2]) const {
        out[0] = consecutive ? yaw_between(current.fwd, previous.fwd, up) : 0;
        out[1] = consecutive ? elevation(previous.fwd, up) - elevation(current.fwd, up) : 0;
    }
};
}  // namespace fw
