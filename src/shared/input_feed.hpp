#pragma once
// Late and predictive views are captured with the rendered image. Only
// the legacy mode uses feed_target and a running balance of changed counts.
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

// The mouse's speed at `now` from the reports' own times (Settings::predict_report_times), counts a second per axis: the counts
// between the newest report and the first one at least a window older, over the time between those two. A fixed window counts
// whole reports over a time they do not span: with Windows' 8 ms merged reports it catches one, two or three of them, and the
// speed swings by half. Zero once the newest report is older than the window or 1.5x the last gap. A gap of kFeedRest or more
// is a rest: a move after one is counted over the window, as before (its start is not known).
// (The method of chasmlol/reflex2-framewarp-reshade, reimplemented.)
constexpr double kFeedRest = 0.025;
inline void report_speed(const PredictFeed& f, std::int64_t now, std::int64_t freq, double out[2]) {
    out[0] = out[1] = 0.0;
    const std::int64_t window = std::int64_t(kFeedWindow * double(freq)), slack = freq / 2000, rest = std::int64_t(kFeedRest * double(freq));
    const LONG64 n = f.raw_count, lowest = std::max<LONG64>(0, n - PredictFeed::kRing);
    LONG64 last = n - 1;
    while (last >= lowest && f.raw[last % PredictFeed::kRing].qpc > now) --last;
    if (last <= lowest) return;  // (two reports needed)
    const std::int64_t newest = f.raw[last % PredictFeed::kRing].qpc;
    const std::int64_t gap = newest - f.raw[(last - 1) % PredictFeed::kRing].qpc;
    if (now - newest > (gap < rest ? std::max(window, gap * 3 / 2) : window)) return;
    double c[2] = {0.0, 0.0};
    std::int64_t span = window, later = newest;
    for (LONG64 i = last; i >= lowest; --i) {
        const MouseEvent& e = f.raw[i % PredictFeed::kRing];
        if (newest - e.qpc >= window - slack) {  // (the span starts at this report: its own counts came before it)
            if (later - e.qpc < rest) span = newest - e.qpc;
            break;
        }
        c[0] += e.dx; c[1] += e.dy;
        later = e.qpc;
    }
    for (int a = 0; a < 2; ++a) out[a] = c[a] * double(freq) / double(span);
}

// The horizon fed: the override, else the presenter's (s).
inline double feed_horizon_seconds(const PredictFeed& f, const Settings& s) {
    const double ms = s.predict_horizon_ms > 0.0f ? double(s.predict_horizon_ms) : double(f.horizon_ms);
    return std::clamp(std::isfinite(ms) ? ms / 1000.0 : 0.0, 0.0, kFeedMaxHorizon);
}

// The mouse's speed at `now`, counts a second per axis, measured as Settings::predict_report_times says.
inline void mouse_speed(const PredictFeed& f, const Settings& s, std::int64_t now, std::int64_t freq, double out[2]) {
    if (s.predict_report_times) {
        report_speed(f, now, freq, out);
    } else {
        recent_counts(f, now, std::int64_t(kFeedWindow * double(freq)), out);
        out[0] /= kFeedWindow; out[1] /= kFeedWindow;
    }
}

// At a read at `now` (qpc): the counts the game should be fed ahead in all (target), or false to change nothing (the menu open:
// the game's mouse may be blocked - nothing is counted that did not arrive). reason: why the target is 0, if it is.
// allowed: the game adapter trusted with kCapInputFeed (host).
inline bool feed_target(const PredictFeed& f, const Settings& s, bool overlay_open, bool allowed, std::int64_t now, std::int64_t freq,
                        double target[2], LONG& reason) {
    target[0] = target[1] = 0;
    if (overlay_open) { reason = kFeedMenu; return false; }
    reason = s.predict_camera != kCameraLegacy || !s.enabled ? kFeedOff : !allowed ? kFeedNotTrusted
           : freq <= 0 || now - f.published_qpc > freq / 10 ? kFeedNoPresenter : f.ok ? kFeedOn : f.reason;
    if (reason != kFeedOn) return true;
    const double h = feed_horizon_seconds(f, s);
    if (h <= 0.0) { reason = kFeedNothing; return true; }  // (no horizon known yet: nothing fed)
    const double k = std::clamp(double(s.predict_strength), 0.0, 1.5);
    double v[2];  // (counts a second)
    mouse_speed(f, s, now, freq, v);
    for (int a = 0; a < 2; ++a) {
        if (a == 1 && !f.pitch_ok) continue;
        target[a] = std::clamp(k * v[a] * h, -3000.0, 3000.0);
    }
    return true;
}

// The share of the view's forecast kept per axis (0..1) from the reports present at `now`: one bounded pass back through the
// ring, no allocation. Two adjacent spans end at the newest report. Each takes reports back to the first at least kEaseSpan
// older, which is not counted in it but begins the older span: one 8 ms report each, or several faster ones.
// - Slowing: the newer span's rate in the older span's direction, with one count allowed for quantization, against the older
//   span's rate. Full at kEaseFull of it or more, none at kEaseNone, linear between. A stopped or reversed axis is the same rule
//   with no counts: it eases once the older rate would have put more than about one count in the newer span.
// - Overdue (both axes): the next report is late against the spans' mean interval. Full until max(3 ms, 1.25 intervals + 0.5 ms),
//   none at max(2 intervals, that + 1 ms), never later than the 12 ms cutoff.
// - A recent span opposing the longer speed estimate vetoes that axis, even if the last report was zero on it.
//   Only two successive drops justify bounding the full-strength lead by the stopping distance.
// Short or interrupted history disables just the rules that require it. Never increase lead or change its sign.
constexpr double kEaseSpan = 0.006, kEaseGap = 0.012, kEaseFull = 0.85, kEaseNone = 0.5, kEaseCounts = 3.0;
inline void forecast_ease(const PredictFeed& f, std::int64_t now, std::int64_t freq,
                          const double speed[2], double rest, double ease[2]) {
    ease[0] = ease[1] = 1.0;
    if (freq <= 0) return;
    const std::int64_t span_min = std::int64_t(kEaseSpan * double(freq)), gap_max = std::int64_t(kEaseGap * double(freq));
    const LONG64 n = f.raw_count, lowest = std::max<LONG64>(0, n - PredictFeed::kRing);
    LONG64 i = n - 1;
    while (i >= lowest && f.raw[i % PredictFeed::kRing].qpc > now) --i;
    if (i < lowest) return;
    const std::int64_t newest = f.raw[i % PredictFeed::kRing].qpc;
    double c[3][2] = {};  // counts [newer, older, optional preceding span][axis]
    std::int64_t d[3] = {}, end = newest;
    bool positive[2] = {}, negative[2] = {};  // (the older span's reports)
    int reports = 0;
    auto take_span = [&](int s) {
        for (;;) {
            if (i <= lowest) return false;
            const MouseEvent e = f.raw[i % PredictFeed::kRing], p = f.raw[(i - 1) % PredictFeed::kRing];
            if (p.qpc > e.qpc || e.qpc - p.qpc > gap_max) return false;
            const double m[2] = {double(e.dx), double(e.dy)};
            for (int a = 0; a < 2; ++a) {
                c[s][a] += m[a];
                if (s == 1) { positive[a] |= m[a] > 0; negative[a] |= m[a] < 0; }
            }
            ++reports; --i;
            if (end - p.qpc >= span_min) { d[s] = end - p.qpc; end = p.qpc; return true; }
        }
    };
    if (!take_span(0) || !take_span(1)) return;
    const double interval = double(newest - end) / reports / double(freq), age = double(now - newest) / double(freq);
    const double from = std::max(0.003, 1.25 * interval + 0.0005), to = std::min(0.012, std::max(2.0 * interval, from + 0.001));
    const double overdue = to <= from ? 1.0 : std::clamp((to - age) / (to - from), 0.0, 1.0);
    bool checked_prior = false;
    for (int a = 0; a < 2; ++a) {
        if (c[0][a] * speed[a] < 0 && std::fabs(c[0][a]) >= kEaseCounts) {
            ease[a] = 0.0;
            continue;
        }
        ease[a] = overdue;
        const double older = std::fabs(c[1][a]);
        if (older >= kEaseCounts && !(positive[a] && negative[a])) {
            const double along = std::max(0.0, c[0][a] * (c[1][a] > 0 ? 1.0 : -1.0));
            const double ratio = (along + 1.0) * double(d[1]) / (older * double(d[0]));
            ease[a] *= std::clamp((ratio - kEaseNone) / (kEaseFull - kEaseNone), 0.0, 1.0);
            const double lead = std::fabs(speed[a]) * rest;
            if (ratio < kEaseFull && ease[a] > 0 && lead > 0) {
                // Check the preceding rate only on a possible stop. A missing span
                // or a single noisy drop leaves the two-span easing in force.
                if (!checked_prior) { take_span(2); checked_prior = true; }
                const double prior = c[2][a] * (c[1][a] > 0 ? 1.0 : -1.0);
                if (!d[2] || prior * double(d[1]) <= (older + 1.0) * double(d[2])) continue;
                // Rates belong at the span midpoints (counts per QPC tick). Allow one count
                // of noise as above. Integrate only to zero speed, never through a reversal.
                const double recent = (along + 1.0) / double(d[0]);
                const double brake = (older / double(d[1]) - recent) / (0.5 * double(d[0] + d[1]));
                const double current = std::max(0.0, recent - brake * (0.5 * double(d[0]) + double(now - newest)));
                const double distance = current * current / (2.0 * brake);
                ease[a] = std::min(ease[a], distance / lead);
            }
        }
    }
}

// Strength and remaining time scale only the forecast. A stale report or
// reversal cannot add lead to the measured DirectInput movement, and
// forecast_ease takes it back as the reports slow or stop.
inline bool view_target(const PredictFeed& f, const Settings& s, bool overlay_open, bool allowed, std::int64_t now, std::int64_t read,
                        std::int64_t freq, const double unread[2], double target[2], LONG& reason, CameraUpdate* info = nullptr) {
    target[0] = target[1] = 0;
    if (overlay_open) { reason = kFeedMenu; return false; }
    reason = !s.enabled || !view_mode(s.predict_camera) ? kFeedOff : !allowed ? kFeedNotTrusted
           : freq <= 0 || !f.published_qpc || now - f.published_qpc > freq / 10 ? kFeedNoPresenter
           : !read || read > now || now - read > freq / 10 ? kViewStale
           : f.ok ? kFeedOn : f.reason == kFeedOn ? kFeedNoPresenter : f.reason;
    if (reason != kFeedOn) return true;
    const double rest = std::max(0.0, feed_horizon_seconds(f, s) - double(now - read) / double(freq));
    const double k = std::isfinite(s.predict_strength) ? std::clamp(double(s.predict_strength), 0.0, 1.5) : 0.0;
    const auto n = f.raw_count;
    const MouseEvent last = n > 0 ? f.raw[(n - 1) % PredictFeed::kRing] : MouseEvent{};
    const double latest[2] = {double(last.dx), double(last.dy)};
    double v[2]{}, ease[2] = {1.0, 1.0};
    if (s.predict_camera == kCameraPredict && rest > 0 && last.qpc && last.qpc <= now && now - last.qpc <= freq * 12 / 1000) {
        mouse_speed(f, s, now, freq, v);
        forecast_ease(f, now, freq, v, rest, ease);
    }
    if (info) info->report_qpc = last.qpc;
    for (int a = 0; a < 2; ++a) {
        if (a == 1 && !f.pitch_ok) continue;
        const double measured = std::clamp(unread[a], -3000.0, 3000.0);
        const double ahead = v[a] * latest[a] < 0 || v[a] * measured < 0 ? 0 : k * v[a] * rest * ease[a];
        target[a] = std::clamp(measured + ahead, -3000.0, 3000.0);
        if (info) info->forecast[a] = float(target[a] - measured);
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
