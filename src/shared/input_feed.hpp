#pragma once
// The predicted camera (Settings::predict_camera): at each of its mouse reads the game is fed counts, so that its camera is where
// the player's mouse will be when the frame it is making is shown - the raw mouse's speed over the last 16 ms times the horizon
// times the strength. The presenter puts what was fed into its camera model's mouse history and takes it out of the camera it
// shows (PoseModel::add_fed, fed_angle). So the game renders near the camera it is shown with, and the warp covers only the
// prediction's error.
//
// (Nothing smoothed or capped, on purpose. A smooth path through the mouse reports, with the lead capped and faded at stops, was
// tried 2026-12: the game camera turned more evenly by the numbers, and it looked choppier.)
//
// One source of truth (PredictFeed in protocol.hpp): the presenter publishes its inputs - the raw mouse events, the horizon,
// whether to feed - and the add-on decides at the read (feed_target below). Only what the add-on actually placed is counted, in
// the fed ring.
#include "shared/protocol.hpp"
#include <algorithm>
#include <cmath>
#include <vector>

namespace fw {

constexpr double kFeedWindow = 0.016;   // the speed: the raw counts over this much before the read (s)
constexpr double kFeedMaxHorizon = 0.1;
constexpr double kFeedPitchLimit = 75.0 * 3.14159265358979 / 180.0;  // (pitch not fed past it: games clamp near straight up/down)

// The raw counts in (now - window, now] (qpc), per axis.
inline void recent_counts(const PredictFeed& f, std::int64_t now, std::int64_t window, double out[2]) {
    out[0] = out[1] = 0.0;
    const LONG64 n = f.raw_count, lowest = std::max<LONG64>(0, n - PredictFeed::kRing);
    for (LONG64 i = n - 1; i >= lowest; --i) {
        const MouseEvent& e = f.raw[i % PredictFeed::kRing];
        if (e.qpc > now) continue;
        if (e.qpc <= now - window) break;
        out[0] += e.dx; out[1] += e.dy;
    }
}

// At a read at `now` (qpc): the counts the game should be fed ahead in all (target), or false to change nothing (the menu open:
// the game's mouse may be blocked - nothing is counted that did not arrive). reason: why the target is 0, if it is.
// allowed: the game adapter trusted with kCapInputFeed (host).
inline bool feed_target(const PredictFeed& f, const Settings& s, bool overlay_open, bool allowed, std::int64_t now, std::int64_t freq,
                        double target[2], LONG& reason) {
    target[0] = target[1] = 0;
    if (overlay_open) { reason = kFeedMenu; return false; }
    reason = !s.predict_camera || !s.enabled ? kFeedOff : !allowed ? kFeedNotTrusted
           : freq <= 0 || now - f.published_qpc > freq / 10 ? kFeedNoPresenter : f.ok ? kFeedOn : f.reason;
    if (reason != kFeedOn) return true;
    const double ms = s.predict_horizon_ms > 0.0f ? double(s.predict_horizon_ms) : double(f.horizon_ms);
    const double h = std::clamp(std::isfinite(ms) ? ms / 1000.0 : 0.0, 0.0, kFeedMaxHorizon);
    if (h <= 0.0) { reason = kFeedNothing; return true; }  // (no horizon known yet: nothing fed)
    const double k = std::clamp(double(s.predict_strength), 0.0, 1.5);
    double c[2];
    recent_counts(f, now, std::int64_t(kFeedWindow * double(freq)), c);
    for (int a = 0; a < 2; ++a) {
        if (a == 1 && !f.pitch_ok) continue;
        target[a] = std::clamp(k * (c[a] / kFeedWindow) * h, -3000.0, 3000.0);
    }
    return true;
}

// The presenter's auto horizon: how far past its frame's input cutoff the camera shown is - each refresh's displayed
// camera time less the newest frame's time and the learned delay, the median of the last 480 refreshes (~2 s at 240 Hz), taken anew
// every 60; 0 or less: nothing to feed (a latency mode that shows a camera between past frames).
class FeedHorizon {
public:
    static constexpr std::size_t kKeep = 480, kEvery = 60;
    void add(double seconds) {
        if (v_.size() < kKeep) v_.push_back(seconds);
        else v_[next_ % kKeep] = seconds;
        ++next_;
        if (next_ % kEvery == 0 && v_.size() >= kEvery) {
            std::vector<double> w = v_;
            std::nth_element(w.begin(), w.begin() + w.size() / 2, w.end());
            horizon_ = std::clamp(w[w.size() / 2], 0.0, kFeedMaxHorizon);
            known_ = true;
        }
    }
    bool known() const { return known_; }
    double horizon() const { return known_ ? horizon_ : 0.0; }
    void reset() { v_.clear(); next_ = 0; horizon_ = 0; known_ = false; }

private:
    std::vector<double> v_;
    std::size_t next_ = 0;
    double horizon_ = 0;
    bool known_ = false;
};

}  // namespace fw
