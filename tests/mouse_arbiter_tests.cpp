// The presenter's choice of raw mouse source (presenter/mouse_arbiter.hpp, E022), fed simulated streams: a foreground source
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

void test_fine_movement() {
    Rig r;
    proven(r);
    const long start = r.sink.x;
    r.a.background(ms(200), 1, 0);
    r.state(ms(210));
    EXPECT(r.sink.x == start, "allow the foreground report to arrive");
    r.state(ms(220));
    EXPECT(r.a.active() == kSourceBackground && r.sink.x == start + 1, "recover a single missing count");
    rest(r, 300);
    EXPECT(r.sink.x == start + 1, "no duplicate at rest");

    Rig paired;
    proven(paired);
    paired.a.background(ms(200), 0, -1);
    paired.a.foreground(ms(205), ms(204), 0, -1);
    paired.state(ms(220));
    EXPECT(paired.a.active() == kSourceForeground && paired.sink.y == -1, "late foreground match counted once");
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
