#pragma once
// Balanced (auto_prediction 6): how far past Auto's camera the shown one is, while the images are not rendered with the view turned ahead.
//
// Lowest latency without edge fill: the latest camera time whose view stays between the game's last two frames' cameras (per axis) -
// everything the warp reveals then was rendered by one of them (the older one's part is what Latewarp has to fill). From now back to one
// game frame before the newest. The time follows gradually: back faster (1.5 ms per refresh, a flick's edge), forward slowly (0.25 ms).
//
// Which cameras "the last two" are goes by who turned them. A view turned ahead: the rendered ones. Else the model's own, also where its
// pitch is the aim's, a view newer than the image's (CameraUpdate::pending_pitch): held against the rendered pitch hardly any time was
// covered, the time fell back 1.5 ms every refresh and was caught by its oldest at each new frame - 2.7 ms of the turn shown a refresh
// instead of 4.2, then the rest at once (S.T.A.L.K.E.R. 2, E144).
#include "presenter/camera/camera_update.hpp"
#include <algorithm>
#include <cmath>
#include <deque>
#include <utility>

namespace fw {

class BalancedTime {
public:
    static constexpr double kTolerance = 1e-3;  // radians (~0.06 degrees)
    struct Frame {
        double now = 0;           // the refresh's camera time (s)
        double source_time = 0;   // the newest frame's
        double interval = 0;      // the game's frame interval (0: not known)
        double ahead = 0;         // the most: from Auto's camera to the moment itself
        double previous[2] = {};  // the camera before the newest, from it (yaw, pitch)
        bool missing = false;     // the image before the newest never came: `previous` says nothing
        bool turned = false;      // the images are rendered with the view turned ahead
    };
    // predict(t): the camera for time t, its turn measured from the camera `previous` is. paced(): whether the last one asked for was made
    // with even pacing's turn. ahead_now: the time in use, moved on by one refresh.
    template <typename Predict, typename Paced>
    void step(const Frame& f, double& ahead_now, Predict&& predict, Paced&& paced_last) {
        auto outside = [&](const Prediction& q) {
            const double d[2] = {q.yaw, q.pitch};
            double out = 0;
            for (int k = 0; k < 2; ++k)
                out = std::max({out, d[k] - std::max(0.0, f.previous[k]) - kTolerance, std::min(0.0, f.previous[k]) - kTolerance - d[k]});
            return out;
        };
        // (predict(t) shows the camera as of t - ahead: the oldest allowed is one frame before the newest frame)
        const double oldest = std::min(0.0, f.source_time - std::max(f.interval, 0.0) + f.ahead - f.now);
        // (one image missing, and all that is covered is the newest itself: the time fell back for it and jumped on with the next - E145. As it was)
        if (f.missing) { ahead_now = std::clamp(ahead_now, oldest, f.ahead); return; }
        double allowed = f.ahead;
        const Prediction furthest = predict(f.now + f.ahead);
        // (forward only while the camera turns: standing still everything is covered, which says nothing - the time crept up to
        // all of `ahead` in about a second, 0.25 ms a refresh, and the next turn started a whole game frame further on, with
        // the room of none: a big smear across the screen every time, in every game, while a turn kept going never had it)
        const bool turning = std::fabs(f.previous[0]) > kTolerance || std::fabs(f.previous[1]) > kTolerance ||
                             std::fabs(furthest.yaw) > kTolerance || std::fabs(furthest.pitch) > kTolerance;
        if (f.turned) {
            allowed = latest_covered(oldest, f.ahead, [&](double t) { return outside(predict(f.now + t)); });
        } else if (outside(furthest) > 0) {
            double lo = oldest, hi = f.ahead;
            for (int it = 0; it < 8; ++it) {
                const double mid = 0.5 * (lo + hi);
                if (outside(predict(f.now + mid)) <= 0) lo = mid; else hi = mid;
            }
            allowed = lo;
        }
        // (even pacing driving the turn - PoseModel::input_paced_theta: the allowed time steps back whenever a game frame
        // carrying less game time comes - EDF6's one-tick frames - and following it took back up to 1.5 ms of the turn in
        // a refresh: a dip of a fifth of its step, now and then (2026-11-19, seq_4). So the lowest allowed time of the last
        // second, followed at most 0.1 ms a refresh either way: the pace of the turn stays the stick's; now and then a
        // sliver of edge, a fraction of a tick, may want the edge fill)
        const bool paced = paced_last();
        allowed_.emplace_back(f.now, allowed);
        while (!allowed_.empty() && allowed_.front().first < f.now - 1.0) allowed_.pop_front();
        if (paced) {
            double low = allowed;
            for (const auto& a : allowed_) low = std::min(low, a.second);
            ahead_now = std::clamp(ahead_now + std::clamp(low - ahead_now, -0.1e-3, 0.1e-3), oldest, f.ahead);
        } else
            ahead_now = std::clamp(ahead_now + std::clamp(allowed - ahead_now, -1.5e-3, turning ? 0.25e-3 : 0.0), oldest, f.ahead);
    }

private:
    std::deque<std::pair<double, double>> allowed_;  // (the allowed times of the last second)
};

}  // namespace fw
