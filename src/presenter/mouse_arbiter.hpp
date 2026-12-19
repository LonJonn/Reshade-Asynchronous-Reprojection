#pragma once
// Which raw mouse source drives the presenter (E022, E023): the background source (the presenter's own RIDEV_INPUTSINK
// registration - every game; merged into ~8 ms reports while the game is in the foreground) or the foreground source (the game's
// own WM_INPUT, observed by a game adapter - shared/foreground_mouse.hpp - every report as the game's input thread retrieves it).
// Plain logic, no Windows calls: the presenter feeds it both streams and the foreground channel's state and passes on only what it
// emits (take_mouse: the pose and PredictFeed::raw) - one writer, each movement passed on once.
//
// Rules:
// - Both sources see the same movement. Only the source in use is passed on; the other is followed (its totals since the last
//   rest), so a change of source mid-movement neither repeats nor loses what was already passed on.
// - The foreground source is taken only at a rest (no report from either source for kRest), and only once proven: available
//   (observer watching, the game in the foreground), not backing off after a fault, and its time-weighted interval while moving
//   (sum iv^2 / sum iv - bursts retrieved once a frame count as the frame's gap, not as their tiny spacing) at most kFgMaxWait or
//   clearly under the background's. Nothing here depends on the game's frame rate.
// - Once proven it stays proven (E023) across rests, sparse movement and short spells of poor cadence: those say nothing about
//   delivery. It is judged slow again only by its delivery wait - the gap before a batch of reports retrieved together (a game
//   reading its input once a frame), never a gap that simply had no movement in it - and only once that has stayed slow for
//   kSlowSustain of movement. Then the background source is taken at the next rest, and the foreground has to prove itself again.
// - It is given up at once, mid-movement if need be, when it stops being available or faults: silent while the background moves
//   (kSilentReports background reports in a row with no foreground report, rests included), a reader overflow, reports arriving
//   stale, or the observer re-hooking (a new epoch). Then the background's reports are held back by what the foreground passed on
//   beyond them (pending: the background lags it by up to one merged report), or - where the background saw more than was passed
//   on (the foreground missed it) - the background's own recent reports, dropped while the foreground was in use, are passed on
//   once at their own time, bounded by count and age: a catch-up, never a stale burst.
// - A short silence is not a fault (E023): background counts the foreground has not matched kSilentGrace after they arrived are
//   recovered - passed on once, at their own time, no more than the background saw beyond what was passed on (per axis, so
//   reversals and the other axis are kept) - and the foreground stays in use with no back-off. A foreground report that arrives
//   later with the same counts (delayed, not missed) is matched against the recovery for kCreditWindow and not passed on again.
// - Background counts still owed at a rest - the background lagging what the foreground passed on - are absorbed when they
//   arrive within kBgLate of the movement's end, whichever source is in use by then: never passed on twice, never recovered.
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
    static constexpr double kBatchGap = 0.00025;      // foreground reports closer than this were retrieved together (a batch)
    static constexpr double kLiveSpan = 0.001;        // a gap not followed by a batch counts as at most this: no movement, no wait
    static constexpr double kSlowSustain = 0.5;       // a proven foreground given up only after this much slow delivery (seconds)
    static constexpr double kSilentWindow = 0.020;    // a background report with no foreground report this long before it: silent
    static constexpr int kSilentReports = 3;          // this many silent background reports in a row: the observer has failed
    static constexpr double kSilentGrace = 0.012;     // silent background counts unmatched this long after they arrived: recovered
    static constexpr double kCreditWindow = 0.050;    // a recovery matched against later foreground reports this long
    static constexpr double kBgLate = 0.100;          // background counts owed at a rest absorbed this long after the movement
    static constexpr double kStall = 0.040;           // a foreground report older than this when read: stale
    static constexpr double kPendingExpire = 0.050;   // held-back counts after a forced switch kept at most this long
    static constexpr double kHeldMaxAge = 0.040;      // background reports kept for a catch-up or recovery at most this old
    static constexpr double kBackoffMin = 1.0, kBackoffMax = 8.0;
    static constexpr int kIntervals = 64, kHeld = 8;

    explicit MouseArbiter(std::int64_t qpc_frequency, Emit emit = nullptr)
        : freq_(qpc_frequency > 0 ? qpc_frequency : 1), emit_(std::move(emit)) {}
    void set_emit(Emit emit) { emit_ = std::move(emit); }

    // The foreground channel's state, from the reader at each pass: whether the source can be used at all (channel present,
    // observer watching, game in the foreground) and why not; epoch: the observer's (a change breaks its stream). The reader
    // passes its foreground reports after this and calls tick after them.
    void set_foreground(std::int64_t now, bool available, Fallback why, std::int64_t epoch) {
        if (epoch != epoch_) {
            const bool first = epoch_ == kNoEpoch;
            epoch_ = epoch;
            reset_foreground();  // (a new hook may be on another thread: proven again)
            if (!first && active_ == fgmouse::kSourceForeground) fault(now, fgmouse::kFallbackBreak);
        }
        available_ = available;
        why_unavailable_ = available ? fgmouse::kFallbackNone : why;
        if (!available) miss_run_ = 0;
        if (!available && active_ == fgmouse::kSourceForeground) {
            recover_due(now);
            if (rested_ && now - any_last_ >= ticks(kRest)) switch_to(now, fgmouse::kSourceBackground, why, false);  // (at rest)
            else force_background(now, why);
        }
    }

    // A report from the foreground source, stamped by the observer; now: when the reader took it.
    void foreground(std::int64_t now, std::int64_t qpc, long dx, long dy) {
        if (!dx && !dy) return;
        if (now - qpc > ticks(kStall)) {
            ++stale_;
            if (active_ == fgmouse::kSourceForeground) fault(now, fgmouse::kFallbackStall);
            return;  // (not passed on: the background has it)
        }
        recover_due(qpc);  // (what was unmatched for kSilentGrace before this report: recovered first, then matched by it below)
        rest_check(qpc);
        fg_.add(qpc, ticks(kRest), freq_);
        judge(delivery_.add(qpc, ticks(kRest), freq_));
        miss_run_ = 0;  // (the observer is alive)
        if (active_ != fgmouse::kSourceForeground) return;
        long d[2] = {dx, dy};
        for (int a = 0; a < 2; ++a) {  // (a recovery's counts arriving late from the foreground: passed on already)
            if (!credit_[a]) continue;
            if (qpc > credit_until_) { stats_.unmatched += std::labs(credit_[a]); credit_[a] = 0; continue; }
            if (!d[a]) continue;
            if ((d[a] > 0) != (credit_[a] > 0)) { stats_.unmatched += std::labs(credit_[a]); credit_[a] = 0; continue; }  // (reversed)
            const long take = std::min(std::labs(d[a]), std::labs(credit_[a])) * (d[a] > 0 ? 1 : -1);
            d[a] -= take; credit_[a] -= take;
            stats_.matched += std::labs(take);
        }
        if (d[0] || d[1]) pass(qpc, d[0], d[1], fgmouse::kSourceForeground);
    }

    // A report from the background source, stamped as the presenter took it.
    void background(std::int64_t qpc, long dx, long dy) {
        if (!dx && !dy) return;
        recover_due(qpc);
        rest_check(qpc);
        bg_.add(qpc, ticks(kRest), freq_);
        long d[2] = {dx, dy};
        for (int a = 0; a < 2; ++a) {  // (counts the background still owed at the last rest: the foreground passed them on)
            if (!late_[a]) continue;
            if (qpc > late_until_ || (d[a] && (d[a] > 0) != (late_[a] > 0))) { late_[a] = 0; continue; }
            const long take = std::min(std::labs(d[a]), std::labs(late_[a])) * (d[a] > 0 ? 1 : -1);
            d[a] -= take; late_[a] -= take;
            stats_.late_absorbed += std::labs(take);
        }
        if (!d[0] && !d[1]) return;
        seen_[fgmouse::kSourceBackground][0] += d[0]; seen_[fgmouse::kSourceBackground][1] += d[1];
        const bool silent = available_ && (!fg_.last || qpc - fg_.last > ticks(kSilentWindow));
        miss_run_ = silent ? miss_run_ + 1 : 0;
        const bool sustained = miss_run_ >= kSilentReports;
        if (sustained) miss_run_ = 0;
        if (active_ == fgmouse::kSourceForeground) {
            hold(qpc, d[0], d[1], silent);
            if (silent) { ++unrecovered_; silent_last_ = qpc; }
            if (sustained) fault(qpc, fgmouse::kFallbackSilent);  // (the catch-up passes the held reports on)
            return;
        }
        if (sustained) fault(qpc, fgmouse::kFallbackSilent);  // (in use already: only the foreground waits longer)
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
        delivery_.reset();
        fault(now, fgmouse::kFallbackOverflow);
    }

    // Time passing without reports: unmatched background counts recovered, a rest noticed (and the source chosen for the next
    // movement).
    void tick(std::int64_t now) {
        recover_due(now);
        if ((credit_[0] || credit_[1]) && now > credit_until_) {  // (never matched: the foreground missed them)
            stats_.unmatched += std::labs(credit_[0]) + std::labs(credit_[1]);
            credit_[0] = credit_[1] = 0;
        }
        if (now - any_last_ < ticks(kRest)) return;
        if (!rested_) { at_rest(now); return; }
        choose(now);  // (still at rest: free to change)
    }

    Source active() const { return active_; }
    Fallback fallback(std::int64_t now) const {
        if (active_ == fgmouse::kSourceForeground) return fgmouse::kFallbackNone;
        if (!available_) return why_unavailable_;
        if (now < backoff_until_) return last_fault_;
        if (!fg_ok_) return fg_.n < kFgMinIntervals ? fgmouse::kFallbackUnproven : fgmouse::kFallbackSlow;
        return fgmouse::kFallbackWaitingRest;
    }
    double fg_median() const { return fg_.median(); }
    double bg_median() const { return bg_.median(); }
    double fg_wait() const { return fg_.wait(); }           // (all intervals while moving: what proving uses)
    double fg_delivery() const { return delivery_.wait(); }  // (gaps before batches only: what keeping it uses)
    double bg_wait() const { return bg_.wait(); }
    bool fg_proven() const { return fg_ok_; }
    struct Stats {
        std::int64_t taken[2] = {}, switches = 0, forced = 0, suppressed = 0, caught_up = 0, discarded = 0;
        std::int64_t faults[fgmouse::kFallbackCount] = {};
        // E023: short silences recovered without a fault, and what became of them
        std::int64_t recoveries = 0, recovered = 0;  // background reports recovered (times, counts)
        std::int64_t matched = 0;                    // recovered counts the foreground reported later (delayed, not missed)
        std::int64_t unmatched = 0;                  // recovered counts the foreground never reported (missed) - or reversed
        std::int64_t late_absorbed = 0;              // background counts owed at a rest, arriving after it: not passed on again
        std::int64_t slow_demotions = 0;             // a proven foreground judged slow for kSlowSustain
    };
    const Stats& stats() const { return stats_; }
    std::int64_t stale() const { return stale_; }
    // The latest change of source and why (for the log: live verification).
    struct Switch { std::int64_t at = 0; Source to = fgmouse::kSourceBackground; Fallback why = fgmouse::kFallbackNone; bool forced = false; };
    const Switch& last_switch() const { return last_switch_; }
    // The latest recovery: the newest background report recovered, the foreground's last report before it, when it was passed on.
    struct Recovery { std::int64_t bg_qpc = 0, fg_last = 0, at = 0; long dx = 0, dy = 0; };
    const Recovery& last_recovery() const { return last_recovery_; }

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
    // The foreground's delivery (E023): each interval while moving counts as the wait it could have caused - in full when the
    // report ending it starts a batch (the next one comes within kBatchGap: they were held and retrieved together), else at most
    // kLiveSpan (the report came as it was made; a longer gap had no movement in it). An interval is judged when the next report
    // (or a rest) shows which it was.
    struct Delivery {
        double d[kIntervals] = {};
        int n = 0;
        std::int64_t last = 0;
        double open = -1;
        void reset() { n = 0; last = 0; open = -1; }
        double add(std::int64_t qpc, std::int64_t rest, std::int64_t freq) {  // (the span judged now, or -1)
            if (last && qpc < last) return -1;
            const double iv = last && qpc - last < rest ? double(qpc - last) / double(freq) : -1;
            last = qpc;
            double judged = -1;
            if (open >= 0) {
                judged = iv >= 0 && iv < kBatchGap ? open : std::min(open, kLiveSpan);
                d[n % kIntervals] = judged; ++n;
            }
            open = iv;
            return judged;
        }
        double wait() const {
            const int k = std::min(n, kIntervals);
            double s = 0, s2 = 0;
            for (int i = 0; i < k; ++i) { s += d[i]; s2 += d[i] * d[i]; }
            return s > 0 ? s2 / s : 0.0;
        }
    };

    std::int64_t ticks(double s) const { return std::int64_t(s * double(freq_)); }
    bool beats_background(double w) const { return w <= kFgMaxWait || (bg_.n >= kBgMinIntervals && w <= kFgBetter * bg_.wait()); }
    bool proven(std::int64_t now) const { return available_ && now >= backoff_until_ && fg_ok_; }

    // Proving (every interval, a sparse movement looks slow: proof waits for a brisk one) and keeping (delivery only: a sparse
    // movement or a short spell of poor cadence does not undo it; kSlowSustain of slow delivery does).
    void judge(double span) {
        if (!fg_ok_) {
            if (fg_.n >= kFgMinIntervals && beats_background(fg_.wait()) && beats_background(delivery_.wait())) { fg_ok_ = true; slow_ = 0; }
            return;
        }
        if (span < 0) return;
        if (beats_background(delivery_.wait())) { slow_ = 0; return; }
        slow_ += span;
        if (slow_ >= kSlowSustain) { fg_ok_ = false; slow_ = 0; ++stats_.slow_demotions; }  // (taken at the next rest)
    }
    void reset_foreground() { fg_.reset(); delivery_.reset(); fg_ok_ = false; slow_ = 0; }

    void rest_check(std::int64_t qpc) {
        if (!any_last_ || qpc - any_last_ >= ticks(kRest)) at_rest(qpc);
        rested_ = false;
        any_last_ = std::max(any_last_, qpc);
    }
    // Both sources quiet: what each saw since the last rest is settled - start the totals again and choose the source.
    void at_rest(std::int64_t now) {
        recover_due(now);
        if (!rested_ && active_ == fgmouse::kSourceForeground) {
            for (int a = 0; a < 2; ++a) {  // (the background lagging what was passed on: still to come, absorbed when it does)
                const long lag = out_[a] - seen_[fgmouse::kSourceBackground][a];
                late_[a] = out_[a] && lag && (lag > 0) == (out_[a] > 0) && std::labs(lag) <= std::labs(out_[a]) ? lag : 0;
            }
            late_until_ = any_last_ + ticks(kBgLate);
        }
        rested_ = true;
        for (auto& s : seen_) s[0] = s[1] = 0;
        out_[0] = out_[1] = 0;
        pending_[0] = pending_[1] = 0;
        held_n_ = 0;
        unrecovered_ = 0;
        choose(now);
    }
    void choose(std::int64_t now) {
        const Source want = proven(now) ? fgmouse::kSourceForeground : fgmouse::kSourceBackground;
        if (want == active_) return;
        Fallback why = fgmouse::kFallbackNone;
        if (want == fgmouse::kSourceBackground) {
            if (!available_) why = why_unavailable_;
            else if (now < backoff_until_) why = last_fault_;
            else why = fg_.n < kFgMinIntervals ? fgmouse::kFallbackUnproven : fgmouse::kFallbackSlow;
        }
        switch_to(now, want, why, false);
    }
    void switch_to(std::int64_t now, Source to, Fallback why, bool forced) {
        active_ = to;
        ++stats_.switches;
        if (forced) ++stats_.forced;
        last_switch_ = {now, to, why, forced};
        if (to == fgmouse::kSourceBackground) credit_[0] = credit_[1] = 0;
    }

    void pass(std::int64_t qpc, long dx, long dy, Source source) {
        out_[0] += dx; out_[1] += dy;
        out_last_ = std::max(out_last_, qpc);
        ++stats_.taken[source];
        if (emit_) emit_(Out{out_last_, dx, dy, source});
    }

    // Background reports kept while the foreground is in use (the newest kHeld): silent ones still to be recovered are marked.
    struct Held { std::int64_t qpc; long dx, dy; bool silent; };
    void hold(std::int64_t qpc, long dx, long dy, bool silent) {
        if (held_n_ == kHeld) {
            if (held_[0].silent) --unrecovered_;
            std::copy(held_ + 1, held_ + kHeld, held_); --held_n_;
        }
        held_[held_n_++] = {qpc, dx, dy, silent};
    }

    // Silent background counts the foreground has not matched within kSilentGrace: passed on once, at their own time, no more
    // than the background saw beyond what was passed on; the foreground stays in use. now: the time reached (a report's stamp or
    // the reader's pass).
    void recover_due(std::int64_t now) {
        if (!unrecovered_) return;
        if (active_ != fgmouse::kSourceForeground) { unrecovered_ = 0; return; }
        if (now - silent_last_ < ticks(kSilentGrace)) return;
        long sum[2] = {0, 0};
        std::int64_t q = 0;
        for (int i = 0; i < held_n_; ++i) {
            if (!held_[i].silent) continue;
            held_[i].silent = false;
            if (now - held_[i].qpc > ticks(kHeldMaxAge)) { stats_.discarded += std::labs(held_[i].dx) + std::labs(held_[i].dy); continue; }
            sum[0] += held_[i].dx; sum[1] += held_[i].dy;
            q = std::max(q, held_[i].qpc);
        }
        unrecovered_ = 0;
        long take[2] = {0, 0};
        for (int a = 0; a < 2; ++a) {
            const long excess = seen_[fgmouse::kSourceBackground][a] - out_[a];  // (the background saw this much more than was passed on)
            if (sum[a] && excess && (excess > 0) == (sum[a] > 0))
                take[a] = std::min(std::labs(excess), std::labs(sum[a])) * (sum[a] > 0 ? 1 : -1);
        }
        if (!take[0] && !take[1]) return;  // (all matched by the foreground meanwhile)
        for (int a = 0; a < 2; ++a) {  // (a reversal against an older credit: that one will not be matched now)
            if (take[a] && credit_[a] && (credit_[a] > 0) != (take[a] > 0)) { stats_.unmatched += std::labs(credit_[a]); credit_[a] = 0; }
            credit_[a] += take[a];
        }
        credit_until_ = now + ticks(kCreditWindow);
        ++stats_.recoveries;
        stats_.recovered += std::labs(take[0]) + std::labs(take[1]);
        last_recovery_ = {q, fg_.last, now, take[0], take[1]};
        pass(q, take[0], take[1], fgmouse::kSourceBackground);
    }

    void fault(std::int64_t now, Fallback why) {
        ++stats_.faults[why];
        last_fault_ = why;
        backoff_ = backoff_until_ && now - backoff_until_ < ticks(kBackoffMax) ? std::min(kBackoffMax, backoff_ * 2) : kBackoffMin;
        backoff_until_ = now + ticks(backoff_);
        if (active_ == fgmouse::kSourceForeground) force_background(now, why);
    }

    // Mid-movement to the background source: nothing passed on twice, nothing stale passed on.
    void force_background(std::int64_t now, Fallback why) {
        switch_to(now, fgmouse::kSourceBackground, why, true);
        unrecovered_ = 0;  // (the catch-up below covers them)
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
    bool available_ = false, rested_ = false, fg_ok_ = false;
    Fallback why_unavailable_ = fgmouse::kFallbackNoChannel, last_fault_ = fgmouse::kFallbackNone;
    std::int64_t epoch_ = kNoEpoch;
    std::int64_t any_last_ = 0, out_last_ = 0;
    Intervals fg_, bg_;
    Delivery delivery_;
    double slow_ = 0;
    long seen_[2][2] = {}, out_[2] = {}, pending_[2] = {}, credit_[2] = {}, late_[2] = {};
    std::int64_t pending_until_ = 0, credit_until_ = 0, late_until_ = 0, silent_last_ = 0;
    Held held_[kHeld] = {};
    int held_n_ = 0, miss_run_ = 0, unrecovered_ = 0;
    double backoff_ = kBackoffMin;
    std::int64_t backoff_until_ = 0, stale_ = 0;
    Stats stats_;
    Switch last_switch_;
    Recovery last_recovery_;
};

}  // namespace fw
