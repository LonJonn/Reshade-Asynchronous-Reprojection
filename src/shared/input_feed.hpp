#pragma once
// The predictive view, captured with the rendered image: the measured, unread mouse counts plus a forecast over the rest of the
// horizon. Nothing here changes what the game reads (the legacy mouse input that did was retired in E020).
#include "shared/protocol.hpp"
#include <algorithm>
#include <cmath>
#include <vector>

namespace fw {

constexpr double kFeedWindow = 0.016;   // the speed's span: the reports over this much before the read (s)
constexpr double kFeedMaxHorizon = 0.1;
constexpr float kBalancedAheadMs = 15;  // (an engine view's automatic look-ahead in Balanced, auto_prediction 6)
constexpr float kEngineAheadMs = 60;    // (...and at most this in any mode; the slider goes further. Newest shows a picture 68 ms after its mouse was
                                        // read: replayed turns leave 77 px beside the weapon at 60, 134 at 40, and no less beyond - E058)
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

// The mouse's speed at `now` from the reports' own times, counts a second per axis: the counts between the newest report and the
// first one at least a window older, over the time between those two. A fixed window counts whole reports over a time they do
// not span: with Windows' 8 ms merged reports it catches one, two or three of them, and the speed swings by half (E008 replay:
// mean forecast error 9.59 counts against 9.85 with the fixed window). Zero once the newest report is older than the window or
// 1.5x the last gap. A gap of kFeedRest or more is a rest: a move after one is counted over the window (its start is not known).
// false: the report times are out of order within the span (never seen - the presenter stamps them as it takes them), and the
// speed is to be taken over the fixed window instead (mouse_speed).
// (The method of chasmlol/reflex2-framewarp-reshade, reimplemented.)
constexpr double kFeedRest = 0.025;
inline bool report_speed(const PredictFeed& f, std::int64_t now, std::int64_t freq, double out[2]) {
    out[0] = out[1] = 0.0;
    const std::int64_t window = std::int64_t(kFeedWindow * double(freq)), slack = freq / 2000, rest = std::int64_t(kFeedRest * double(freq));
    const LONG64 n = f.raw_count, lowest = std::max<LONG64>(0, n - PredictFeed::kRing);
    LONG64 last = n - 1;
    while (last >= lowest && f.raw[last % PredictFeed::kRing].qpc > now) --last;
    if (last <= lowest) return true;  // (two reports needed)
    const std::int64_t newest = f.raw[last % PredictFeed::kRing].qpc;
    const std::int64_t gap = newest - f.raw[(last - 1) % PredictFeed::kRing].qpc;
    if (gap < 0) return false;
    if (now - newest > (gap < rest ? std::max(window, gap * 3 / 2) : window)) return true;
    double c[2] = {0.0, 0.0};
    std::int64_t span = window, later = newest;
    for (LONG64 i = last; i >= lowest; --i) {
        const MouseEvent& e = f.raw[i % PredictFeed::kRing];
        if (e.qpc > later) return false;
        if (newest - e.qpc >= window - slack) {  // (the span starts at this report: its own counts came before it)
            if (later - e.qpc < rest) span = newest - e.qpc;
            break;
        }
        c[0] += e.dx; c[1] += e.dy;
        later = e.qpc;
    }
    if (span <= 0) return false;
    for (int a = 0; a < 2; ++a) out[a] = c[a] * double(freq) / double(span);
    return true;
}

// The horizon fed: the override, else the presenter's (s). engine_view: the turn starts from the engine's own camera and its exact
// mouse read, so the horizon is only how far the camera shown runs ahead of that camera. The learned delay (mouse to the game's
// constants) lies in both and cancels; horizon_ms adds it. Where it is 0 (Anomaly) the two are the same. In S.T.A.L.K.E.R. 2 it is
// -40 to -50 ms: views were turned ~55 ms ahead and shown ~12 ms ahead (E048, session 3).
inline double feed_horizon_seconds(const PredictFeed& f, const Settings& s, bool engine_view = false) {
    const double ms = s.predict_horizon_ms > 0.0f ? double(s.predict_horizon_ms) : double(engine_view ? std::min(f.ahead_ms, kEngineAheadMs) : f.horizon_ms);
    return std::clamp(std::isfinite(ms) ? ms / 1000.0 : 0.0, 0.0, kFeedMaxHorizon);
}

// The mouse's speed at `now`, counts a second per axis: from the reports' own times (report_speed, the only choice since E020 -
// the PredictReportTimes switch is retired), else - report times out of order - the counts in the last 16 ms. fixed_window: the
// last 16 ms always - never the product's choice, kept for the historical replay's comparison column (tests/camera_replay.cpp).
inline void mouse_speed(const PredictFeed& f, std::int64_t now, std::int64_t freq, double out[2], bool fixed_window = false) {
    if (!fixed_window && report_speed(f, now, freq, out)) return;
    recent_counts(f, now, std::int64_t(kFeedWindow * double(freq)), out);
    out[0] /= kFeedWindow; out[1] /= kFeedWindow;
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
//   A reliable slowdown also bounds the full-strength lead by the distance left before stopping.
// History too short or a gap over kEaseGap keeps the forecast. Never increase it or change its sign.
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
    double c[2][2] = {};  // (counts: [newer, older span][axis])
    std::int64_t d[2] = {}, end = newest;
    bool positive[2] = {}, negative[2] = {};  // (the older span's reports)
    int reports = 0;
    for (int s = 0; s < 2; ++s) {
        for (;;) {
            if (i <= lowest) return;
            const MouseEvent e = f.raw[i % PredictFeed::kRing], p = f.raw[(i - 1) % PredictFeed::kRing];
            if (p.qpc > e.qpc || e.qpc - p.qpc > gap_max) return;
            const double m[2] = {double(e.dx), double(e.dy)};
            for (int a = 0; a < 2; ++a) {
                c[s][a] += m[a];
                if (s) { positive[a] |= m[a] > 0; negative[a] |= m[a] < 0; }
            }
            ++reports; --i;
            if (end - p.qpc >= span_min) { d[s] = end - p.qpc; end = p.qpc; break; }
        }
    }
    const double interval = double(newest - end) / reports / double(freq), age = double(now - newest) / double(freq);
    const double from = std::max(0.003, 1.25 * interval + 0.0005), to = std::min(0.012, std::max(2.0 * interval, from + 0.001));
    const double overdue = to <= from ? 1.0 : std::clamp((to - age) / (to - from), 0.0, 1.0);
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

// Newest-mode (auto_prediction == 5) flick refinement on the unscaled forecast v[a]*rest*ease[a] before strength:
// one bounded allocation-free backward scan of PredictFeed::raw shared between axes, forming four right-inclusive 8 ms bins
// ending at the newest report (A newest, then B, C, D). Leaves E033 unchanged unless newest age <= 3 ms, timestamps are
// monotone, there are no gaps > 4 ms in the latest 24 ms, history covers 32 ms, and A/B/C each have >= 2 reports.
// Never reads future reports. Braking caps lead at stopping distance across time; onset (mutually exclusive, ease == 1 only)
// boosts an accelerating start up to 1.3x without ever increasing an eased lead.
inline void flick_forecast(const PredictFeed& f, std::int64_t now, std::int64_t freq, double rest,
                           const double ease[2], double base[2]) {
    if (freq <= 0 || rest < 0.016) return;
    const LONG64 n = f.raw_count, lowest = std::max<LONG64>(0, n - PredictFeed::kRing);
    LONG64 last = n - 1;
    while (last >= lowest && f.raw[last % PredictFeed::kRing].qpc > now) --last;
    if (last < lowest) return;
    const std::int64_t newest = f.raw[last % PredictFeed::kRing].qpc;
    if (newest <= 0) return;
    const double age_ms = double(now - newest) * 1000.0 / double(freq);
    if (age_ms > 3.0) return;

    double bin[4][2] = {};
    int count[3] = {};
    bool pos[3][2] = {}, neg[3][2] = {};
    bool covers_32ms = false;
    std::int64_t later = newest;
    for (LONG64 i = last; i >= lowest; --i) {
        const MouseEvent& e = f.raw[i % PredictFeed::kRing];
        if (e.qpc > later) return;
        const double later_dt_ms = double(newest - later) * 1000.0 / double(freq);
        const double gap_ms = double(later - e.qpc) * 1000.0 / double(freq);
        if (later_dt_ms < 24.0 && gap_ms > 4.0) return;
        const double dt_ms = double(newest - e.qpc) * 1000.0 / double(freq);
        if (dt_ms >= 32.0) { covers_32ms = true; break; }
        const int b = dt_ms < 8.0 ? 0 : dt_ms < 16.0 ? 1 : dt_ms < 24.0 ? 2 : 3;
        bin[b][0] += double(e.dx);
        bin[b][1] += double(e.dy);
        if (b < 3) {
            ++count[b];
            pos[b][0] |= e.dx > 0;
            neg[b][0] |= e.dx < 0;
            pos[b][1] |= e.dy > 0;
            neg[b][1] |= e.dy < 0;
        }
        later = e.qpc;
    }
    if (!covers_32ms || count[0] < 2 || count[1] < 2 || count[2] < 2) return;

    const double rest_ms = rest * 1000.0;
    for (int a = 0; a < 2; ++a) {
        if (base[a] == 0.0) continue;
        const double sign = base[a] > 0.0 ? 1.0 : -1.0;
        const bool opposed = sign > 0.0
            ? (neg[0][a] || neg[1][a] || neg[2][a])
            : (pos[0][a] || pos[1][a] || pos[2][a]);
        if (opposed) continue;
        const double A = sign * bin[0][a];
        const double B = sign * bin[1][a];
        const double C = sign * bin[2][a];
        const double D = sign * bin[3][a];
        const double abs_base = std::fabs(base[a]);
        const double O = 0.5 * (B + C);
        if (O >= 8.0 && B > 0.0 && C > 0.0 && A >= 0.0 && A + 1.0 < O && B <= C + 2.0 && A + 2.0 <= B) {
            const double decel = (O - A - 1.0) / (8.0 * 12.0);
            const double speed = std::max(0.0, (A + 1.0) / 8.0 - decel * (4.0 + age_ms));
            const double cap = (speed * speed) / (2.0 * decel);
            if (cap < abs_base) base[a] = sign * cap;
        } else if (ease[a] == 1.0 && A >= 8.0 && B >= 3.0 && C >= 0.0 && C <= B - 2.0 &&
                   A >= 1.4 * B && std::fabs(D) <= 3.0 && abs_base >= 0.85 * (A + B) * rest_ms / 16.0) {
            const double mag = std::max(abs_base, std::min(1.3 * abs_base, A * rest_ms / 8.0));
            base[a] = sign * mag;
        }
    }
}

// Strength and remaining time scale only the forecast. A stale report or
// reversal cannot add lead to the measured DirectInput movement, and
// forecast_ease takes it back as the reports slow or stop; in Newest mode
// (auto_prediction == 5), flick_forecast refines the unscaled forecast before
// strength when rest >= 16 ms.
inline bool view_target(const PredictFeed& f, const Settings& s, bool overlay_open, bool allowed, std::int64_t now, std::int64_t read,
                        std::int64_t freq, const double unread[2], double target[2], LONG& reason, CameraUpdate* info = nullptr,
                        bool fixed_window = false, bool engine_view = false) {
    target[0] = target[1] = 0;
    if (overlay_open) { reason = kFeedMenu; return false; }
    reason = !s.enabled || s.predict_camera != kCameraPredict ? kFeedOff : !allowed ? kFeedNotTrusted
           : freq <= 0 || !f.published_qpc || now - f.published_qpc > freq / 10 ? kFeedNoPresenter
           : !read || read > now || now - read > freq / 10 ? kViewStale
           : f.ok ? kFeedOn : f.reason == kFeedOn ? kFeedNoPresenter : f.reason;
    if (reason != kFeedOn) return true;
    const double rest = std::max(0.0, feed_horizon_seconds(f, s, engine_view) - double(now - read) / double(freq));
    const double k = std::isfinite(s.predict_strength) ? std::clamp(double(s.predict_strength), 0.0, 1.5) : 0.0;
    const auto n = f.raw_count;
    const MouseEvent last = n > 0 ? f.raw[(n - 1) % PredictFeed::kRing] : MouseEvent{};
    const double latest[2] = {double(last.dx), double(last.dy)};
    double v[2]{}, ease[2] = {1.0, 1.0};
    // (no forecast - nothing left of the horizon, no recent report: the measured part alone, the internal late fallback)
    if (rest > 0 && last.qpc && last.qpc <= now && now - last.qpc <= freq * 12 / 1000) {
        mouse_speed(f, now, freq, v, fixed_window);
        forecast_ease(f, now, freq, v, rest, ease);
    }
    if (info) info->report_qpc = last.qpc;
    double base[2] = {};
    for (int a = 0; a < 2; ++a) {
        if (a == 1 && !f.pitch_ok) continue;
        const double measured = std::clamp(unread[a], -3000.0, 3000.0);
        if (!(v[a] * latest[a] < 0 || v[a] * measured < 0)) base[a] = v[a] * rest * ease[a];
    }
    if (s.auto_prediction == 5 && !fixed_window && rest >= 0.016 && k > 0.0 && (base[0] != 0.0 || base[1] != 0.0)) {
        flick_forecast(f, now, freq, rest, ease, base);
    }
    for (int a = 0; a < 2; ++a) {
        if (a == 1 && !f.pitch_ok) continue;
        const double measured = std::clamp(unread[a], -3000.0, 3000.0);
        const double ahead = k * base[a];
        target[a] = std::clamp(measured + ahead, -3000.0, 3000.0);
        if (info) info->forecast[a] = float(target[a] - measured);
    }
    return true;
}

// Whether the picture stands still: its newest frame older (s) than frames usually are when they come and two frames more.
inline bool picture_stands(double age, double latency, double frame) { return frame > 0 && age > latency + 2 * frame; }

// The presenter's auto horizon: how far past its frame's input cutoff the camera shown is - each refresh's displayed
// camera time less the newest frame's time and the learned delay, the median of the last 240 refreshes (~1 s at 240 Hz), taken anew
// every 30 (with fast snap on sustained shifts confirmed over 2 consecutive 30-refresh blocks); 0 or less: nothing to feed
// (a latency mode that shows a camera between past frames).
class FeedHorizon {
public:
    static constexpr std::size_t kKeep = 240, kEvery = 30, kMinKnown = 60;
    static constexpr double kFastShiftSec = 0.006;
    static constexpr int kFastConfirmBlocks = 2;
    void add(double seconds) {
        if (v_.size() < kKeep) v_.push_back(seconds);
        else v_[next_ % kKeep] = seconds;
        ++next_;
        if (next_ % kEvery == 0 && v_.size() >= kMinKnown) {
            std::vector<double> rec(kEvery);
            const std::size_t total = v_.size();
            for (std::size_t i = 0; i < kEvery; ++i) {
                const std::size_t idx = total < kKeep ? (total - kEvery + i) : ((next_ - kEvery + i) % kKeep);
                rec[i] = v_[idx];
            }
            std::vector<double> rec_sorted = rec;
            std::nth_element(rec_sorted.begin(), rec_sorted.begin() + rec_sorted.size() / 2, rec_sorted.end());
            const double rec_med = rec_sorted[rec_sorted.size() / 2];

            bool snapped = false;
            if (known_ && std::fabs(rec_med - horizon_) > kFastShiftSec) {
                const int dir = rec_med > horizon_ ? 1 : -1;
                if (dir == shift_dir_) ++shift_streak_;
                else { shift_dir_ = dir; shift_streak_ = 1; }
                if (shift_streak_ >= kFastConfirmBlocks) {
                    horizon_ = std::clamp(rec_med, 0.0, kFeedMaxHorizon);
                    v_ = std::move(rec);
                    next_ = v_.size();
                    shift_streak_ = 0;
                    shift_dir_ = 0;
                    snapped = true;
                }
            } else {
                shift_streak_ = 0;
                shift_dir_ = 0;
            }
            if (!snapped) {
                std::vector<double> w = v_;
                std::nth_element(w.begin(), w.begin() + w.size() / 2, w.end());
                horizon_ = std::clamp(w[w.size() / 2], 0.0, kFeedMaxHorizon);
            }
            known_ = true;
        }
    }
    bool known() const { return known_; }
    double horizon() const { return known_ ? horizon_ : 0.0; }
    void reset() { v_.clear(); next_ = 0; horizon_ = 0; known_ = false; shift_streak_ = 0; shift_dir_ = 0; }

private:
    std::vector<double> v_;
    std::size_t next_ = 0;
    double horizon_ = 0;
    bool known_ = false;
    int shift_streak_ = 0;
    int shift_dir_ = 0;
};

}  // namespace fw
