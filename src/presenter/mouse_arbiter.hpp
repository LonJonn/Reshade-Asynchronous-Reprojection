#pragma once
// Which raw mouse source drives the presenter (E022): the background source (the presenter's own RIDEV_INPUTSINK registration -
// every game; merged into ~8 ms reports while the game is in the foreground) or the foreground source (the game's own WM_INPUT,
// observed by a game adapter - shared/foreground_mouse.hpp - every report as the game's input thread retrieves it). Plain logic,
// no Windows calls: the presenter feeds it both streams and the foreground channel's state and passes on only what it emits
// (take_mouse: the pose and PredictFeed::raw) - one writer, each movement passed on once.
//
// Rules:
// - Both sources see the same movement. Only the source in use is passed on; the other is followed (its totals since the last
//   rest), so a change of source mid-movement neither repeats nor loses what was already passed on.
// - The foreground source is taken only at a rest (no report from either source for kRest) and only once proven: available
//   (observer watching, the game in the foreground), not backing off after a fault, and its time-weighted interval while moving
//   (sum iv^2 / sum iv - bursts retrieved once a frame count as the frame's gap, not as their tiny spacing) at most kFgMaxWait or
//   clearly under the background's. Nothing here depends on the game's frame rate; a game that retrieves its input once a frame
//   is measured, and used only where that still beats the background.
// - It is given up at once, mid-movement if need be, when it stops being available or faults: silent while the background moves,
//   a reader overflow, reports arriving stale, or the observer re-hooking (a new epoch). Then the background's reports are held
//   back by what the foreground passed on beyond them (pending: the background lags it by up to one merged report), or - where the
//   background saw more than was passed on (the foreground missed it) - the background's own recent reports, dropped while the
//   foreground was in use, are passed on once at their own time, bounded by count and age: a catch-up, never a stale burst.
// - After a fault the foreground source waits kBackoffMin, doubling to kBackoffMax for faults in quick succession.
// - Output times never go backwards (PredictFeed's speed wants ordered reports).
#include "shared/foreground_mouse.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <functional>

namespace fw {

class MouseArbiter {
public:
    using Source = fgmouse::Source;
    using Fallback = fgmouse::Fallback;
    struct Out { std::int64_t qpc; long dx, dy; Source source; };
    using Emit = std::function<void(const Out&)>;

    static constexpr double kRest = 0.025;            // a rest: no report from either source this long (input_feed.hpp kFeedRest)
    static constexpr double kFgMaxWait = 0.004;       // the foreground's time-weighted interval at most this...
    static constexpr double kFgBetter = 0.6;          // ...or at most this share of the background's
    static constexpr int kFgMinIntervals = 32;        // ...measured over at least this many intervals while moving
    static constexpr int kBgMinIntervals = 8;
    static constexpr double kSilentWindow = 0.020;    // a background report with no foreground report this long before it...
    static constexpr int kSilentReports = 3;          // ...this many in a row...
    static constexpr double kSilentGrace = 0.012;    // allow a delayed matching report before recovering a short movement
    static constexpr double kStall = 0.040;           // a foreground report older than this when read: stale
    static constexpr double kPendingExpire = 0.050;   // held-back counts after a forced switch kept at most this long
    static constexpr double kHeldMaxAge = 0.040;      // background reports kept for a catch-up at most this old
    static constexpr double kBackoffMin = 1.0, kBackoffMax = 8.0;
    static constexpr int kIntervals = 64, kHeld = 8;

    explicit MouseArbiter(std::int64_t qpc_frequency, Emit emit = nullptr)
        : freq_(qpc_frequency > 0 ? qpc_frequency : 1), emit_(std::move(emit)) {}
    void set_emit(Emit emit) { emit_ = std::move(emit); }

    // The foreground channel's state, from the reader at each pass: whether the source can be used at all (channel present,
    // observer watching, game in the foreground) and why not; epoch: the observer's (a change breaks its stream).
    void set_foreground(std::int64_t now, bool available, Fallback why, std::int64_t epoch) {
        if (epoch != epoch_) {
            const bool first = epoch_ == kNoEpoch;
            epoch_ = epoch;
            fg_.reset();  // (a new hook may be on another thread: proven again)
            if (!first && active_ == fgmouse::kSourceForeground) fault(now, fgmouse::kFallbackBreak);
        }
        available_ = available;
        why_unavailable_ = available ? fgmouse::kFallbackNone : why;
        if (!available && active_ == fgmouse::kSourceForeground) {
            if (rested_ && now - any_last_ >= ticks(kRest)) { active_ = fgmouse::kSourceBackground; ++stats_.switches; }  // (at rest)
            else force_background(now);
        }
        tick(now);
    }

    // A report from the foreground source, stamped by the observer; now: when the reader took it.
    void foreground(std::int64_t now, std::int64_t qpc, long dx, long dy) {
        if (!dx && !dy) return;
        if (now - qpc > ticks(kStall)) {
            ++stale_;
            if (active_ == fgmouse::kSourceForeground) fault(now, fgmouse::kFallbackStall);
            return;  // (not passed on: the background has it)
        }
        rest_check(qpc);
        fg_.add(qpc, ticks(kRest), freq_);
        seen_[fgmouse::kSourceForeground][0] += dx; seen_[fgmouse::kSourceForeground][1] += dy;
        silent_run_ = 0;
        if (active_ == fgmouse::kSourceForeground) pass(qpc, dx, dy, fgmouse::kSourceForeground);
    }

    // A report from the background source, stamped as the presenter took it.
    void background(std::int64_t qpc, long dx, long dy) {
        if (!dx && !dy) return;
        rest_check(qpc);
        bg_.add(qpc, ticks(kRest), freq_);
        seen_[fgmouse::kSourceBackground][0] += dx; seen_[fgmouse::kSourceBackground][1] += dy;
        silent_run_ = available_ && (!fg_.last || qpc - fg_.last > ticks(kSilentWindow)) ? silent_run_ + 1 : 0;
        const bool silent = silent_run_ >= kSilentReports;
        if (silent) silent_run_ = 0;
        if (active_ == fgmouse::kSourceForeground) {
            hold(qpc, dx, dy);
            if (silent) fault(qpc, fgmouse::kFallbackSilent);  // (the catch-up passes the held reports on)
            return;
        }
        if (silent) fault(qpc, fgmouse::kFallbackSilent);  // (in use already: only the foreground waits longer)
        long d[2] = {dx, dy};
        for (int a = 0; a < 2; ++a) {
            if (!pending_[a]) continue;
            if (qpc > pending_until_) { pending_[a] = 0; continue; }
            if (!d[a]) continue;
            if ((d[a] > 0) != (pending_[a] > 0)) { pending_[a] = 0; continue; }  // (a reversal: the background has caught up)
            const long take = std::min(std::labs(d[a]), std::labs(pending_[a])) * (d[a] > 0 ? 1 : -1);
            d[a] -= take; pending_[a] -= take;
            stats_.suppressed += std::labs(take);
        }
        if (d[0] || d[1]) pass(qpc, d[0], d[1], fgmouse::kSourceBackground);
    }

    // The reader lost reports (fell a whole ring behind): the foreground stream has a hole.
    void overflow(std::int64_t now) {
        fg_.last = 0;
        fault(now, fgmouse::kFallbackOverflow);
    }

    // Time passing without reports: a rest is noticed (and the source chosen for the next movement).
    void tick(std::int64_t now) {
        // A fine adjustment can end before the third background packet. Recover it while
        // still recent, before at_rest clears the held counts. Never replay an old burst.
        if (active_ == fgmouse::kSourceForeground && silent_run_ && held_n_ &&
            now - any_last_ >= ticks(kSilentGrace) && now - any_last_ < ticks(kRest))
            fault(now, fgmouse::kFallbackSilent);
        if (now - any_last_ < ticks(kRest)) return;
        if (!rested_) { at_rest(now); return; }
        const Source want = proven(now) ? fgmouse::kSourceForeground : fgmouse::kSourceBackground;  // (still at rest: free to change)
        if (want != active_) { active_ = want; ++stats_.switches; }
    }

    Source active() const { return active_; }
    Fallback fallback(std::int64_t now) const {
        if (active_ == fgmouse::kSourceForeground) return fgmouse::kFallbackNone;
        if (!available_) return why_unavailable_;
        if (now < backoff_until_) return last_fault_;
        if (fg_.n < kFgMinIntervals) return fgmouse::kFallbackUnproven;
        if (!fast_enough()) return fgmouse::kFallbackSlow;
        return fgmouse::kFallbackWaitingRest;
    }
    double fg_median() const { return fg_.median(); }
    double bg_median() const { return bg_.median(); }
    double fg_wait() const { return fg_.wait(); }
    double bg_wait() const { return bg_.wait(); }
    struct Stats {
        std::int64_t taken[2] = {}, switches = 0, forced = 0, suppressed = 0, caught_up = 0, discarded = 0;
        std::int64_t faults[fgmouse::kFallbackCount] = {};
    };
    const Stats& stats() const { return stats_; }
    std::int64_t stale() const { return stale_; }

private:
    static constexpr std::int64_t kNoEpoch = INT64_MIN;

    // A source's intervals while moving (gaps under kRest), the newest kIntervals.
    struct Intervals {
        double iv[kIntervals] = {};
        int n = 0;
        std::int64_t last = 0;
        void reset() { n = 0; last = 0; }
        void add(std::int64_t qpc, std::int64_t rest, std::int64_t freq) {
            if (last && qpc > last && qpc - last < rest) { iv[n % kIntervals] = double(qpc - last) / double(freq); ++n; }
            last = std::max(last, qpc);
        }
        double median() const {
            const int k = std::min(n, kIntervals);
            if (!k) return 0.0;
            double w[kIntervals];
            std::copy(iv, iv + k, w);
            std::nth_element(w, w + k / 2, w + k);
            return w[k / 2];
        }
        double wait() const {
            const int k = std::min(n, kIntervals);
            double s = 0, s2 = 0;
            for (int i = 0; i < k; ++i) { s += iv[i]; s2 += iv[i] * iv[i]; }
            return s > 0 ? s2 / s : 0.0;
        }
    };

    std::int64_t ticks(double s) const { return std::int64_t(s * double(freq_)); }
    bool fast_enough() const {
        const double w = fg_.wait();
        return w <= kFgMaxWait || (bg_.n >= kBgMinIntervals && w <= kFgBetter * bg_.wait());
    }
    bool proven(std::int64_t now) const { return available_ && now >= backoff_until_ && fg_.n >= kFgMinIntervals && fast_enough(); }

    void rest_check(std::int64_t qpc) {
        if (!any_last_ || qpc - any_last_ >= ticks(kRest)) at_rest(qpc);
        rested_ = false;
        any_last_ = std::max(any_last_, qpc);
    }
    // Both sources quiet: what each saw since the last rest is settled - start the totals again and choose the source.
    void at_rest(std::int64_t now) {
        rested_ = true;
        for (auto& s : seen_) s[0] = s[1] = 0;
        out_[0] = out_[1] = 0;
        pending_[0] = pending_[1] = 0;
        held_n_ = 0;
        silent_run_ = 0;
        const Source want = proven(now) ? fgmouse::kSourceForeground : fgmouse::kSourceBackground;
        if (want != active_) { active_ = want; ++stats_.switches; }
    }

    void pass(std::int64_t qpc, long dx, long dy, Source source) {
        out_[0] += dx; out_[1] += dy;
        out_last_ = std::max(out_last_, qpc);
        ++stats_.taken[source];
        if (emit_) emit_(Out{out_last_, dx, dy, source});
    }

    void hold(std::int64_t qpc, long dx, long dy) {
        if (held_n_ == kHeld) { std::copy(held_ + 1, held_ + kHeld, held_); --held_n_; }
        held_[held_n_++] = {qpc, dx, dy, fgmouse::kSourceBackground};
    }

    void fault(std::int64_t now, Fallback why) {
        ++stats_.faults[why];
        last_fault_ = why;
        backoff_ = backoff_until_ && now - backoff_until_ < ticks(kBackoffMax) ? std::min(kBackoffMax, backoff_ * 2) : kBackoffMin;
        backoff_until_ = now + ticks(backoff_);
        if (active_ == fgmouse::kSourceForeground) force_background(now);
    }

    // Mid-movement to the background source: nothing passed on twice, nothing stale passed on.
    void force_background(std::int64_t now) {
        active_ = fgmouse::kSourceBackground;
        ++stats_.switches; ++stats_.forced;
        const long* bg = seen_[fgmouse::kSourceBackground];
        long held_sum[2] = {0, 0};
        std::int64_t held_qpc = 0;
        for (int i = 0; i < held_n_; ++i) {
            if (now - held_[i].qpc > ticks(kHeldMaxAge)) continue;
            held_sum[0] += held_[i].dx; held_sum[1] += held_[i].dy;
            held_qpc = std::max(held_qpc, held_[i].qpc);
        }
        long catch_up[2] = {0, 0};
        for (int a = 0; a < 2; ++a) {
            pending_[a] = 0;
            const long lag = out_[a] - bg[a];
            if (out_[a] && lag && (lag > 0) == (out_[a] > 0) && std::labs(lag) <= std::labs(out_[a])) {
                pending_[a] = lag;  // (the background lags what was passed on: hold that much of it back)
                continue;
            }
            const long excess = bg[a] - out_[a];  // (the background saw this much more than was passed on)
            if (excess && held_sum[a] && (excess > 0) == (held_sum[a] > 0))
                catch_up[a] = std::min(std::labs(excess), std::labs(held_sum[a])) * (excess > 0 ? 1 : -1);
            stats_.discarded += std::labs(excess) - std::labs(catch_up[a]);
        }
        pending_until_ = now + ticks(kPendingExpire);
        held_n_ = 0;
        if (catch_up[0] || catch_up[1]) {
            stats_.caught_up += std::labs(catch_up[0]) + std::labs(catch_up[1]);
            pass(held_qpc, catch_up[0], catch_up[1], fgmouse::kSourceBackground);
        }
    }

    std::int64_t freq_;
    Emit emit_;
    Source active_ = fgmouse::kSourceBackground;
    bool available_ = false, rested_ = false;
    Fallback why_unavailable_ = fgmouse::kFallbackNoChannel, last_fault_ = fgmouse::kFallbackNone;
    std::int64_t epoch_ = kNoEpoch;
    std::int64_t any_last_ = 0, out_last_ = 0;
    Intervals fg_, bg_;
    long seen_[2][2] = {}, out_[2] = {}, pending_[2] = {};
    std::int64_t pending_until_ = 0;
    Out held_[kHeld] = {};
    int held_n_ = 0, silent_run_ = 0;
    double backoff_ = kBackoffMin;
    std::int64_t backoff_until_ = 0, stale_ = 0;
    Stats stats_;
};

}  // namespace fw
