// The presenter's choice of raw mouse source (presenter/mouse_arbiter.hpp, E022 and E023), fed simulated streams: a foreground source
// reporting every 1 ms as the game retrieves it, and a background source merging the same movement into 8 ms reports. Every
// scenario checks that what is passed on adds up to the movement made (nothing twice, nothing lost beyond the stated bound) and
// that output times never go backwards.
#include "presenter/mouse_arbiter.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

using namespace fw;
using fgmouse::kSourceBackground;
using fgmouse::kSourceForeground;

namespace {

constexpr std::int64_t kFreq = 10'000'000;  // (QPC at 10 MHz)
std::int64_t ms(double v) { return std::int64_t(v * 10'000.0); }

struct Sink {
    std::vector<MouseArbiter::Out> out;
    long x = 0, y = 0;
    bool ordered = true;
    long from[2] = {0, 0};  // (counts passed on per source)
    void take(const MouseArbiter::Out& o) {
        if (!out.empty() && o.qpc < out.back().qpc) ordered = false;
        out.push_back(o);
        x += o.dx; y += o.dy;
        from[o.source] += std::labs(o.dx) + std::labs(o.dy);
    }
};

struct Rig {
    Sink sink;
    MouseArbiter a{kFreq, [this](const MouseArbiter::Out& o) { sink.take(o); }};
    std::int64_t epoch = 1;
    bool available = true;
    fgmouse::Fallback why = fgmouse::kFallbackNone;
    long truth_x = 0, truth_y = 0;
    void state(std::int64_t now) { a.set_foreground(now, available, why, epoch); }
};

// One movement of `vx` counts a millisecond along x from t0 for `len` ms, both sources reporting it:
// the foreground every 1 ms (arriving 0.1 ms after its stamp; fg_until: it stops reporting after this time),
// the background every 8 ms, merged, stamped as it arrives (8 ms after the start of what it covers, plus `bg_lag` ms).
// Events are processed in arrival order; the channel's state is set before each foreground report as the reader does.
void move(Rig& r, double t0, double len, long vx, double fg_until = 1e9, double bg_lag = 0.3, bool background = true,
          double fg_gap_every = 0, double fg_burst = 0) {
    struct Ev { double at; bool fg; std::int64_t qpc; long dx; };
    std::vector<Ev> evs;
    for (double t = 1; t <= len; t += 1) {
        const double stamp = t0 + t;
        double at = stamp + 0.1;
        if (fg_gap_every > 0) {  // (retrieved once a "frame": every report waits for the next multiple of fg_gap_every)
            const double frame = (std::floor((stamp - t0) / fg_gap_every) + 1) * fg_gap_every + t0;
            at = frame + fg_burst * (t - std::floor((stamp - t0) / fg_gap_every) * fg_gap_every);
            evs.push_back({at, true, ms(at), vx});
        } else if (stamp <= fg_until) {
            evs.push_back({at, true, ms(stamp), vx});
        }
    }
    if (background)
        for (double t = 8; t <= len + 0.001; t += 8) evs.push_back({t0 + t + bg_lag, false, ms(t0 + t + bg_lag), vx * 8});
    std::stable_sort(evs.begin(), evs.end(), [](const Ev& p, const Ev& q) { return p.at < q.at; });
    for (const Ev& e : evs) {
        if (e.fg) { r.state(ms(e.at)); r.a.foreground(ms(e.at), e.qpc, e.dx, 0); }
        else r.a.background(e.qpc, e.dx, 0);
    }
    r.truth_x += long(len) * vx;
}

void rest(Rig& r, double at) { r.state(ms(at)); r.a.tick(ms(at)); }

// Background only: a game without an observer.
void test_background_only() {
    Rig r;
    r.available = false; r.why = fgmouse::kFallbackNoChannel;
    rest(r, 0);
    move(r, 10, 96, 2, -1);
    EXPECT(r.sink.x == r.truth_x, "background alone passes everything on: %ld of %ld", r.sink.x, r.truth_x);
    EXPECT(r.sink.from[kSourceForeground] == 0, "nothing from the foreground");
    EXPECT(r.a.fallback(ms(200)) == fgmouse::kFallbackNoChannel, "reason: no channel");
    EXPECT(r.sink.ordered, "ordered");
}

// Proven at a rest, not mid-movement; then the foreground alone; no movement twice across the switch.
void test_switch_at_rest() {
    Rig r;
    rest(r, 0);
    move(r, 10, 120, 1);  // (proving: 119 intervals of 1 ms)
    EXPECT(r.a.active() == kSourceBackground, "never switched mid-movement");
    EXPECT(r.sink.x == r.truth_x, "first movement whole from the background: %ld of %ld", r.sink.x, r.truth_x);
    EXPECT(r.sink.from[kSourceForeground] == 0, "no foreground counts before the rest");
    EXPECT(r.a.fallback(ms(131)) == fgmouse::kFallbackWaitingRest, "ready, waiting for a rest: %d", int(r.a.fallback(ms(131))));
    rest(r, 170);
    EXPECT(r.a.active() == kSourceForeground, "switched at the rest");
    const long before = r.sink.x;
    move(r, 200, 96, -3);
    EXPECT(r.sink.x == r.truth_x, "second movement whole from the foreground, once: %ld of %ld", r.sink.x, r.truth_x);
    EXPECT(r.sink.x - before == -288, "exactly the second movement");
    EXPECT(r.a.stats().taken[kSourceBackground] == 15, "no background report passed on after the switch: %lld", (long long)r.a.stats().taken[kSourceBackground]);
    EXPECT(r.a.fallback(ms(300)) == fgmouse::kFallbackNone, "in use");
    EXPECT(r.sink.ordered, "ordered");
    EXPECT(r.a.fg_median() > 0.0009 && r.a.fg_median() < 0.0011, "foreground median 1 ms: %f", r.a.fg_median());
    EXPECT(r.a.bg_median() > 0.0079 && r.a.bg_median() < 0.0081, "background median 8 ms: %f", r.a.bg_median());
}

// Reports retrieved once a 16 ms frame (all a frame's reports together): the median is tiny, the wait is the frame - not proven.
void test_bursty_not_proven() {
    Rig r;
    rest(r, 0);
    move(r, 10, 160, 1, 1e9, 0.3, true, 16.0, 0.01);
    rest(r, 220);
    EXPECT(r.a.fg_median() < 0.0005, "the bursts' median looks fast: %f", r.a.fg_median());
    EXPECT(r.a.fg_wait() > 0.010, "their wait is the frame: %f", r.a.fg_wait());
    EXPECT(r.a.active() == kSourceBackground, "not taken");
    EXPECT(r.a.fallback(ms(220)) == fgmouse::kFallbackSlow, "reason: slow (%d)", int(r.a.fallback(ms(220))));
    EXPECT(r.sink.x == r.truth_x, "all from the background: %ld of %ld", r.sink.x, r.truth_x);
}

Rig& proven(Rig& r) {
    rest(r, 0);
    move(r, 10, 120, 1);
    rest(r, 170);
    return r;
}

// Focus lost mid-movement: the background takes over at once; what the foreground already passed on is held back from it.
void test_forced_focus_loss() {
    Rig r;
    proven(r);
    const long start = r.sink.x, truth0 = r.truth_x;
    // (the foreground reports until 250.5, then the game loses the focus: the observer gets no more RIM_INPUT)
    struct { double at; } loss{250.5};
    // run the movement in two halves around the loss
    move(r, 200, 50, 2, 1e9, 0.3, false);  // fg only for the first 50 ms (bg below)
    // background reports for the same first 48 ms (6 reports), then focus loss, then the rest of the movement on the background
    for (double t = 8; t <= 48; t += 8) r.a.background(ms(200 + t + 0.3), 16, 0);
    r.available = false; r.why = fgmouse::kFallbackNotForeground;
    r.state(ms(loss.at));
    EXPECT(r.a.active() == kSourceBackground, "background at once");
    for (double t = 56; t <= 96; t += 8) r.a.background(ms(200 + t + 0.3), 16, 0);
    r.truth_x = truth0 + 96 * 2;
    EXPECT(r.sink.x - start == 192, "the movement whole, nothing twice: %ld of 192", r.sink.x - start);
    EXPECT(r.a.stats().suppressed == 4, "the 2 ms the background lagged held back: %lld", (long long)r.a.stats().suppressed);
    EXPECT(r.a.fallback(ms(300)) == fgmouse::kFallbackNotForeground, "reason: not foreground");
    EXPECT(r.sink.ordered, "ordered");
    // (focus back: proven still - same epoch - so the foreground again at the next rest)
    r.available = true; r.why = fgmouse::kFallbackNone;
    rest(r, 400);
    EXPECT(r.a.active() == kSourceForeground, "foreground again after a rest");
}

long long fault_count(const MouseArbiter& a) {
    long long n = 0;
    for (auto f : a.stats().faults) n += f;
    return n;
}

// E023, the E022 live pattern (run 20261219-235447-e7edc2): a lone short background report the foreground has not matched.
// Recovered once, kSilentGrace after it arrived and no sooner, at its own time - and the foreground stays in use: no fault, no
// switch, no back-off.
void test_fine_movement() {
    Rig r;
    proven(r);
    const long start = r.sink.x;
    const auto switches = r.a.stats().switches;
    r.a.background(ms(200), 1, 0);
    rest(r, 205);
    EXPECT(r.sink.x == start, "allow the foreground report to arrive");
    rest(r, 211.9);
    EXPECT(r.sink.x == start, "not before the grace");
    rest(r, 212.5);
    EXPECT(r.sink.x == start + 1, "a single missing count recovered once the grace is over: %ld", r.sink.x - start);
    EXPECT(r.sink.out.back().qpc == ms(200) && r.sink.out.back().source == kSourceBackground, "at its own time");
    EXPECT(r.a.active() == kSourceForeground, "the foreground still in use");
    EXPECT(fault_count(r.a) == 0 && r.a.stats().forced == 0 && r.a.stats().switches == switches, "no fault, no switch");
    EXPECT(r.a.stats().recoveries == 1 && r.a.stats().recovered == 1, "counted as a recovery");
    rest(r, 300);
    EXPECT(r.sink.x == start + 1, "no duplicate at rest");
    EXPECT(r.a.active() == kSourceForeground && r.a.fallback(ms(300)) == fgmouse::kFallbackNone, "no back-off after a rest");
    EXPECT(r.sink.ordered, "ordered");

    // (the foreground reports it inside the grace: matched, nothing recovered)
    Rig paired;
    proven(paired);
    paired.a.background(ms(200), 0, -1);
    paired.state(ms(205)); paired.a.foreground(ms(205), ms(204), 0, -1);
    rest(paired, 220);
    EXPECT(paired.a.active() == kSourceForeground && paired.sink.y == -1, "foreground match within the grace counted once");
    EXPECT(paired.a.stats().recoveries == 0, "nothing recovered");
}

// E023: the foreground reports it after the recovery (delayed, not missed): matched against the recovery, not passed on again -
// also after a rest, within kCreditWindow. A recovery the foreground never reports is counted as unmatched.
void test_recovery_delayed_match() {
    Rig r;
    proven(r);
    const long start = r.sink.x;
    r.a.background(ms(200), 3, 0);
    rest(r, 213);
    EXPECT(r.sink.x == start + 3, "recovered: %ld", r.sink.x - start);
    r.state(ms(240)); r.a.foreground(ms(240.1), ms(240), 2, 0);  // (after a rest: the delayed report, in two parts)
    r.state(ms(241)); r.a.foreground(ms(241.1), ms(241), 1, 0);
    EXPECT(r.sink.x == start + 3, "the delayed report not passed on again: %ld", r.sink.x - start);
    EXPECT(r.a.stats().matched == 3, "matched 3: %lld", (long long)r.a.stats().matched);
    r.state(ms(242)); r.a.foreground(ms(242.1), ms(242), 1, 0);
    EXPECT(r.sink.x == start + 4, "beyond the recovery: passed on");
    EXPECT(r.a.active() == kSourceForeground && fault_count(r.a) == 0, "foreground throughout, no fault");

    Rig late;  // (the delayed report arrives between the grace and the reader's next pass: recovered first, then matched)
    proven(late);
    const long s2 = late.sink.x;
    late.a.background(ms(200), 2, 0);
    late.state(ms(214)); late.a.foreground(ms(214.1), ms(214), 2, 0);
    rest(late, 215);
    EXPECT(late.sink.x == s2 + 2, "once: %ld", late.sink.x - s2);
    EXPECT(late.a.stats().recoveries == 1 && late.a.stats().matched == 2, "recovered, then matched");

    Rig never;
    proven(never);
    never.a.background(ms(200), 1, 0);
    rest(never, 213);
    rest(never, 400);
    EXPECT(never.a.stats().unmatched == 1 && never.a.stats().matched == 0, "never reported: unmatched");
    const long s3 = never.sink.x;
    never.state(ms(500)); never.a.foreground(ms(500.1), ms(500), 1, 0);
    EXPECT(never.sink.x - s3 == 1 && never.a.stats().matched == 0, "a new movement after the window is not matched");
}

// E023: both axes and reversals. Only what the background saw beyond what was passed on is recovered, per axis.
void test_recovery_axes_reversal() {
    Rig r;
    proven(r);
    const long x0 = r.sink.x, y0 = r.sink.y;
    r.a.background(ms(200), 2, -1);
    r.state(ms(205)); r.a.foreground(ms(205.1), ms(205), 2, 0);  // (x seen; y missed)
    rest(r, 213);
    EXPECT(r.sink.x - x0 == 2 && r.sink.y - y0 == -1, "x once, y recovered: %ld,%ld", r.sink.x - x0, r.sink.y - y0);
    EXPECT(r.a.stats().recovered == 1, "only y recovered: %lld", (long long)r.a.stats().recovered);
    r.state(ms(230)); r.a.foreground(ms(230.1), ms(230), 0, -1);
    EXPECT(r.sink.y - y0 == -1, "y's delayed report matched");

    Rig part;  // (3 in one background report, the foreground matching 1 of them in the grace: 2 recovered)
    proven(part);
    const long p0 = part.sink.x;
    part.a.background(ms(200), 3, 0);
    part.state(ms(204)); part.a.foreground(ms(204.1), ms(204), 1, 0);
    rest(part, 213);
    EXPECT(part.sink.x - p0 == 3 && part.a.stats().recovered == 2, "partly matched: %ld, recovered %lld", part.sink.x - p0,
           (long long)part.a.stats().recovered);

    Rig rev;  // (+1 missed, then the hand reverses: -1 seen; then the background's -1)
    proven(rev);
    const long s = rev.sink.x;
    rev.a.background(ms(200), 1, 0);
    rev.state(ms(206)); rev.a.foreground(ms(206.1), ms(206), -1, 0);
    rest(rev, 213);
    EXPECT(rev.sink.x == s, "+1 recovered, -1 passed on: net %ld", rev.sink.x - s);
    EXPECT(rev.a.stats().recovered == 1, "the +1 recovered");
    rev.a.background(ms(214), -1, 0);
    rest(rev, 300);
    EXPECT(rev.sink.x == s, "the background's -1 not passed on: net %ld", rev.sink.x - s);
    EXPECT(rev.a.active() == kSourceForeground && fault_count(rev.a) == 0, "no fault");

    Rig rv2;  // (a recovery, then the foreground reverses: the credit is not taken from the opposite movement)
    proven(rv2);
    const long s3 = rv2.sink.x;
    rv2.a.background(ms(200), 1, 0);
    rest(rv2, 213);
    rv2.state(ms(220)); rv2.a.foreground(ms(220.1), ms(220), -2, 0);
    EXPECT(rv2.sink.x - s3 == -1, "reversal passed on whole: %ld", rv2.sink.x - s3);
    EXPECT(rv2.a.stats().unmatched == 1, "the recovery unmatched");
}

// E023: isolated misses, each after a movement the foreground reported, over several seconds: recovered every time, never a fault.
void test_repeated_isolated_misses() {
    Rig r;
    proven(r);
    double t = 200;
    for (int i = 0; i < 8; ++i, t += 700) {
        move(r, t, 40, 1);
        rest(r, t + 60);
        r.a.background(ms(t + 100), 1, 0);  // (lone, 60 ms after the movement)
        r.truth_x += 1;
        rest(r, t + 106); rest(r, t + 116); rest(r, t + 150);
    }
    EXPECT(r.sink.x == r.truth_x, "everything once: %ld of %ld", r.sink.x, r.truth_x);
    EXPECT(r.a.stats().recoveries == 8, "eight recoveries: %lld", (long long)r.a.stats().recoveries);
    EXPECT(fault_count(r.a) == 0 && r.a.stats().forced == 0, "no fault");
    EXPECT(r.a.active() == kSourceForeground, "the foreground throughout");
    EXPECT(r.sink.ordered, "ordered");
}

// E023: a sustained silence across rests - lone background reports, the foreground reporting none of them: recovered at first,
// then the third in a row faults (back-off), and is caught up once.
void test_sustained_sparse_silence() {
    Rig r;
    proven(r);
    const long start = r.sink.x;
    for (int i = 0; i < 3; ++i) {
        r.a.background(ms(200 + 100 * i), 1, 0);
        rest(r, 200 + 100 * i + 15);
        rest(r, 200 + 100 * i + 60);
    }
    EXPECT(r.sink.x - start == 3, "every count once: %ld", r.sink.x - start);
    EXPECT(r.a.stats().recoveries == 2, "two recovered: %lld", (long long)r.a.stats().recoveries);
    EXPECT(r.a.stats().faults[fgmouse::kFallbackSilent] == 1, "the third faults");
    EXPECT(r.a.active() == kSourceBackground && r.a.fallback(ms(500)) == fgmouse::kFallbackSilent, "background, backing off");
    EXPECT(r.a.last_switch().forced && r.a.last_switch().why == fgmouse::kFallbackSilent, "switch reason recorded");
}

// E023: the background lagging the foreground at a rest delivers the rest of the movement afterwards: absorbed, never passed on
// twice or recovered - whichever source is in use by then. More than it owed is recovered.
void test_late_background() {
    for (int variant = 0; variant < 3; ++variant) {
        Rig r;
        proven(r);
        const long start = r.sink.x;
        move(r, 200, 40, 1, 1e9, 0.3, false);
        for (double t = 8; t <= 32; t += 8) r.a.background(ms(200 + t + 0.3), 8, 0);
        rest(r, 270);  // (passed on 40, the background reported 32)
        if (variant == 1) { r.available = false; r.why = fgmouse::kFallbackNotForeground; rest(r, 280); }
        const long extra = variant == 2 ? 2 : 0;
        r.a.background(ms(290), 8 + extra, 0);
        rest(r, 305); rest(r, 400);
        EXPECT(r.sink.x - start == 40 + extra, "variant %d: the movement once: %ld", variant, r.sink.x - start);
        EXPECT(r.a.stats().late_absorbed == 8, "variant %d: 8 absorbed: %lld", variant, (long long)r.a.stats().late_absorbed);
        EXPECT(r.a.stats().recovered == extra, "variant %d: recovered %lld", variant, (long long)r.a.stats().recovered);
        EXPECT(fault_count(r.a) == 0, "variant %d: no fault", variant);
    }
}

// A movement as events: the foreground one report a ms (vx,vy each) from t0+1 to t0+len, live or - from batch_from to batch_to -
// retrieved once a `frame`; the background merging it every 8 ms; the reader's passes every 5 ms.
struct Ev { double at; int kind; double stamp; long dx, dy; };
std::vector<Ev> stream(double t0, double len, long vx, long vy, double batch_from = 1e9, double batch_to = -1, double frame = 16) {
    std::vector<Ev> e;
    int in_frame = 0;
    double frame_at = -1, last = -1;
    for (double t = 1; t <= len; t += 1) {
        const double made = t0 + t;
        double stamp = made;
        if (made >= batch_from && made < batch_to) {
            const double f = std::ceil((made - batch_from + 0.001) / frame) * frame + batch_from;
            if (f != frame_at) { frame_at = f; in_frame = 0; }
            stamp = f + 0.01 * in_frame++;
        }
        stamp = std::max(stamp, last + 0.01);  // (retrieved in order: none before the batch still waiting)
        last = stamp;
        e.push_back({stamp + 0.1, 0, stamp, vx, vy});
    }
    for (double t = 8; t <= len + 0.001; t += 8) e.push_back({t0 + t + 0.3, 1, t0 + t + 0.3, vx * 8, vy * 8});
    for (double t = t0; t <= t0 + len + 60; t += 5) e.push_back({t, 2, t, 0, 0});
    return e;
}
void run(Rig& r, std::vector<Ev> e, long truth_x, long truth_y) {
    std::stable_sort(e.begin(), e.end(), [](const Ev& p, const Ev& q) { return p.at < q.at; });
    for (const Ev& v : e) {
        if (v.kind == 0) { r.state(ms(v.at)); r.a.foreground(ms(v.at), ms(v.stamp), v.dx, v.dy); }
        else if (v.kind == 1) r.a.background(ms(v.stamp), v.dx, v.dy);
        else rest(r, v.at);
    }
    r.truth_x += truth_x; r.truth_y += truth_y;
}

// E023: once proven, a slow, sparse movement (a report every 10 ms, the background reporting each) and long rests keep the
// foreground: no movement there says anything about delivery. (E022 judged it slow: wait 10 ms against the background's 10.)
void test_sparse_keeps_foreground() {
    Rig r;
    proven(r);
    const long start = r.sink.x;
    std::vector<Ev> e;
    for (int k = 0; k < 40; ++k) {
        const double t = 200 + 10 * k;
        e.push_back({t + 0.1, 0, t, 1, k % 3 == 0 ? 1 : 0});
        e.push_back({t + 4, 1, t + 4, 1, k % 3 == 0 ? 1 : 0});
        e.push_back({t + 7, 2, t + 7, 0, 0});
    }
    run(r, e, 40, 14);
    rest(r, 700); rest(r, 5000);
    EXPECT(r.a.active() == kSourceForeground, "the foreground kept across the sparse movement and the rests");
    EXPECT(r.a.fg_wait() > MouseArbiter::kFgMaxWait, "(every interval: looks slow, %f)", r.a.fg_wait());
    EXPECT(r.a.fg_delivery() <= 0.0011, "delivery: no wait, %f", r.a.fg_delivery());
    EXPECT(r.sink.x - start == 40, "whole: %ld", r.sink.x - start);
    EXPECT(r.a.stats().recoveries == 0 && fault_count(r.a) == 0 && r.a.stats().slow_demotions == 0, "nothing else");
    run(r, stream(5100, 80, 2, 0), 160, 0);
    EXPECT(r.sink.x == r.truth_x && r.sink.y == r.truth_y, "all once: %ld,%ld of %ld,%ld", r.sink.x, r.sink.y, r.truth_x, r.truth_y);
    EXPECT(r.a.stats().switches == 1, "never switched back: %lld", (long long)r.a.stats().switches);
}

// E023: a short spell of poor cadence (the game reading its input once a 16 ms frame for 6 frames, a hitch) inside a long
// movement: the foreground kept. Sustained once-a-frame reading (a second of it): given up at the next rest - not mid-movement -
// as slow, and not taken again until proven.
void test_cadence() {
    Rig r;
    proven(r);
    run(r, stream(200, 1000, 1, 0, 600, 696), 1000, 0);
    EXPECT(r.a.active() == kSourceForeground && r.a.stats().slow_demotions == 0, "kept through a hitch");
    EXPECT(r.sink.x == r.truth_x, "whole: %ld of %ld", r.sink.x, r.truth_x);
    EXPECT(r.sink.ordered, "ordered");

    Rig b;
    proven(b);
    const auto switches = b.a.stats().switches;
    run(b, stream(200, 1200, 1, 0, 300, 1400), 1200, 0);
    EXPECT(b.a.stats().slow_demotions == 1, "judged slow once: %lld", (long long)b.a.stats().slow_demotions);
    EXPECT(b.a.active() == kSourceBackground, "background after the rest");
    EXPECT(b.a.stats().switches == switches + 1 && !b.a.last_switch().forced && b.a.last_switch().why == fgmouse::kFallbackSlow,
           "one switch, at a rest, slow");
    EXPECT(b.a.stats().forced == 0 && fault_count(b.a) == 0, "not a fault");
    EXPECT(b.sink.x == b.truth_x, "whole: %ld of %ld", b.sink.x, b.truth_x);
    EXPECT(b.a.fallback(ms(5000)) == fgmouse::kFallbackSlow, "reason: slow");
    rest(b, 5000);
    EXPECT(b.a.active() == kSourceBackground, "not taken again unproven");
}

// The observer goes silent mid-movement (another reader took the input): after three background reports with no foreground
// report in 20 ms it faults; the background's own recent reports are caught up once, at their times - the movement whole.
void test_silent() {
    Rig r;
    proven(r);
    const long start = r.sink.x;
    move(r, 200, 96, 1, 250.0);  // (the foreground stops at 250)
    EXPECT(r.a.active() == kSourceBackground, "background after the silence");
    EXPECT(r.sink.x - start == 96, "the movement whole: %ld of 96", r.sink.x - start);
    EXPECT(r.a.stats().faults[fgmouse::kFallbackSilent] == 1, "one silent fault");
    EXPECT(r.a.stats().caught_up > 0 && r.a.stats().caught_up <= 40, "caught up within the held reports: %lld", (long long)r.a.stats().caught_up);
    EXPECT(r.a.fallback(ms(300)) == fgmouse::kFallbackSilent, "reason: silent, backing off");
    EXPECT(r.sink.ordered, "ordered");
    rest(r, 400);
    EXPECT(r.a.active() == kSourceBackground, "not again during the back-off");
    rest(r, 1400);
    EXPECT(r.a.active() == kSourceForeground, "again after the back-off, at a rest");
}

// The reader overflowed mid-movement: the background takes over, nothing passed on twice.
void test_overflow() {
    Rig r;
    proven(r);
    const long start = r.sink.x;
    move(r, 200, 40, 1, 1e9, 0.3, true);  // (5 background reports seen, 40 fg passed on)
    r.a.overflow(ms(240.5));
    EXPECT(r.a.active() == kSourceBackground, "background after an overflow");
    EXPECT(r.a.stats().faults[fgmouse::kFallbackOverflow] == 1, "counted");
    // (what the background still has of it: nothing - it reported to 40.3; the movement continues on it)
    for (double t = 48; t <= 96; t += 8) r.a.background(ms(200 + t + 0.3), 8, 0);
    EXPECT(r.sink.x - start == 96, "the movement whole, nothing twice: %ld of 96", r.sink.x - start);
    EXPECT(r.sink.ordered, "ordered");
}

// A foreground report that reaches the reader 50 ms late: never passed on; the background takes over.
void test_stall() {
    Rig r;
    proven(r);
    const long start = r.sink.x;
    r.state(ms(201)); r.a.foreground(ms(201.1), ms(201), 5, 0);
    r.a.foreground(ms(260), ms(202), 5, 0);  // (stale)
    EXPECT(r.a.active() == kSourceBackground, "background after a stall");
    EXPECT(r.a.stale() == 1, "one stale report");
    EXPECT(r.sink.x - start == 5, "the stale report not passed on");
    r.a.background(ms(208.3), 10, 0);  // (the background's report of both: 5 already passed on, held back)
    EXPECT(r.sink.x - start == 10, "the background's remainder only: %ld", r.sink.x - start);
}

// The observer re-hooks (new epoch) mid-movement: a break - background, and the new hook is proven again.
void test_epoch_break() {
    Rig r;
    proven(r);
    move(r, 200, 30, 1);
    r.epoch = 2;
    r.state(ms(230.5));
    EXPECT(r.a.active() == kSourceBackground, "background after a re-hook");
    EXPECT(r.a.stats().faults[fgmouse::kFallbackBreak] == 1, "counted as a break");
    rest(r, 1400);
    EXPECT(r.a.active() == kSourceBackground, "not before the new hook is proven");
    EXPECT(r.a.fallback(ms(1400)) == fgmouse::kFallbackUnproven, "reason: unproven (%d)", int(r.a.fallback(ms(1400))));
}

// A menu: the game drops its raw mouse registration (observer not watching) - background throughout, no fault.
void test_menu() {
    Rig r;
    proven(r);
    r.available = false; r.why = fgmouse::kFallbackObserver;
    rest(r, 180);
    const long start = r.sink.x;
    move(r, 200, 64, 1, -1);
    EXPECT(r.a.active() == kSourceBackground, "background in the menu");
    EXPECT(r.sink.x - start == 64, "whole");
    long long faults = 0;
    for (auto f : r.a.stats().faults) faults += f;
    EXPECT(faults == 0, "no fault for an observer that is plainly not watching");
    r.available = true; r.why = fgmouse::kFallbackNone;
    rest(r, 300);
    EXPECT(r.a.active() == kSourceForeground, "back after the menu");
}

// Faults in quick succession back off longer, to kBackoffMax.
void test_backoff() {
    Rig r;
    proven(r);
    r.a.overflow(ms(200));
    EXPECT(r.a.fallback(ms(1100)) == fgmouse::kFallbackOverflow, "1 s");
    EXPECT(r.a.fallback(ms(1300)) != fgmouse::kFallbackOverflow, "over after 1 s");
    r.a.overflow(ms(1300));
    EXPECT(r.a.fallback(ms(3200)) == fgmouse::kFallbackOverflow, "doubled: 2 s");
    r.a.overflow(ms(3400));
    r.a.overflow(ms(3401));
    EXPECT(r.a.fallback(ms(3401 + 7900)) == fgmouse::kFallbackOverflow, "capped at 8 s");
    EXPECT(r.a.fallback(ms(3401 + 8100)) != fgmouse::kFallbackOverflow, "not beyond 8 s");
}

// A movement after a long rest: never preceded by anything from before the rest (no stale burst), and nothing at a rest.
void test_no_stale_burst() {
    Rig r;
    proven(r);
    r.a.background(ms(180), 7, 0);  // (a background report straggling after the switch, at the rest: the foreground is in use)
    const std::size_t before = r.sink.out.size();
    rest(r, 2000);
    EXPECT(r.sink.out.size() == before, "nothing passed on at a rest");
    move(r, 2100, 16, 1);
    EXPECT(r.sink.out.front().qpc <= ms(130), "(sanity)");
    for (std::size_t i = before; i < r.sink.out.size(); ++i)
        EXPECT(r.sink.out[i].qpc >= ms(2100), "only the new movement after the rest");
}

}  // namespace

int main() {
    test_background_only();
    test_switch_at_rest();
    test_bursty_not_proven();
    test_forced_focus_loss();
    test_fine_movement();
    test_recovery_delayed_match();
    test_recovery_axes_reversal();
    test_repeated_isolated_misses();
    test_sustained_sparse_silence();
    test_late_background();
    test_sparse_keeps_foreground();
    test_cadence();
    test_silent();
    test_overflow();
    test_stall();
    test_epoch_break();
    test_menu();
    test_backoff();
    test_no_stale_burst();
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::printf("mouse arbiter tests passed\n");
    return 0;
}
