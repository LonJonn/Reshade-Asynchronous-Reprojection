#include "addon/frame_cap_control.hpp"
#include <cmath>
#include <cstdio>

using namespace fw;

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// Anomaly shared-GPU ceiling case: after seeing a queue at 10.5 ms, a queue-free window with
// frame_ms=10.6 and start_to_done_ms=7.8 must NOT take the 0.85 or 0.97 jump (near_ceiling
// restricts it to the gentle 0.995 creep). Three free->queued bounces within 12 windows must
// transition cleanly to aside() == true.
static void anomaly_ceiling_and_bounce() {
    FrameCapController c;
    FrameCapWindow w{};
    w.capping = true;
    w.now_s = 1.0;
    w.frame_ms = 10.5;
    w.start_to_done_ms = 7.8;
    w.queued_share = 0.0;
    w.cap_wait_ms = 0.0;
    w.queue_held_share = 0.0;
    c.update(w);
    EXPECT(!c.aside() && std::fabs(c.interval() - 10.5 * 1.05e-3) < 1e-9, "initial interval %.6f", c.interval());

    // Bounce #1: free -> queued at 10.5 ms establishes ceiling_interval_ = 0.0105.
    w.now_s = 2.0;
    w.queued_share = 0.40;
    c.update(w);
    EXPECT(!c.aside(), "not aside after 1 bounce");
    EXPECT(std::fabs(c.ceiling_interval() - 0.0105) < 1e-9, "ceiling recorded at 10.5 ms (got %.6f)", c.ceiling_interval());

    // Queue-free window near ceiling: start_to_done_ms=7.8 < 0.75*10.6=7.95 and cap_wait_ms >= 0.1*interval,
    // but near_ceiling must block both 0.85 and 0.97 and creep by 0.995 only.
    const double before_creep = c.interval();
    w.now_s = 3.0;
    w.frame_ms = 10.6;
    w.start_to_done_ms = 7.8;
    w.queued_share = 0.0;
    w.cap_wait_ms = 2.0;
    c.update(w);
    EXPECT(!c.aside(), "still capping during creep");
    EXPECT(std::fabs(c.interval() - before_creep * 0.995) < 1e-9,
           "near_ceiling restricts to 0.995 creep (got %.6f, expected %.6f)", c.interval(), before_creep * 0.995);

    // Bounce #2: free -> queued
    w.now_s = 4.0;
    w.frame_ms = 10.5;
    w.queued_share = 0.40;
    w.cap_wait_ms = 0.0;
    c.update(w);
    EXPECT(!c.aside(), "not aside after 2 bounces");

    // Free window
    w.now_s = 5.0;
    w.frame_ms = 10.6;
    w.queued_share = 0.0;
    c.update(w);
    EXPECT(!c.aside(), "not aside on free window");

    // Bounce #3 within 12 windows -> limit_cycling stands aside cleanly.
    w.now_s = 6.0;
    w.frame_ms = 10.5;
    w.queued_share = 0.40;
    c.update(w);
    EXPECT(c.aside() && c.interval() == 0.0, "3 free->queued bounces within 12 windows stands aside");
}

// QueueLimit caught queueing (queue_held_share > 0.25) even when cap_wait_ms == 0:
// must increment bound_windows and stand aside after 3 windows (fixes bound_windows deadlock).
static void queue_limit_bound_stands_aside() {
    FrameCapController c;
    FrameCapWindow w{};
    w.capping = true;
    w.now_s = 1.0;
    w.frame_ms = 16.0;
    w.start_to_done_ms = 14.0;
    w.queued_share = 0.0;
    w.cap_wait_ms = 0.0;
    w.queue_held_share = 0.0;
    c.update(w);

    w.queue_held_share = 0.40;
    w.now_s = 2.0;
    c.update(w);
    EXPECT(!c.aside() && c.bound_windows() == 1, "bound_windows == 1 (got %d)", c.bound_windows());

    w.now_s = 3.0;
    c.update(w);
    EXPECT(!c.aside() && c.bound_windows() == 2, "bound_windows == 2 (got %d)", c.bound_windows());

    w.now_s = 4.0;
    c.update(w);
    EXPECT(c.aside() && c.interval() == 0.0, "stands aside after 3 queue_held_share > 0.25 windows");
}

// Loading screen recovery: stale ceiling at 33 ms clears immediately when start_to_done_ms drops
// below 0.60 * ceiling (12 < 19.8 ms), allowing fast 0.85 acceleration.
static void loading_screen_recovery() {
    FrameCapController c;
    FrameCapWindow w{};
    w.capping = true;
    w.now_s = 1.0;
    w.frame_ms = 33.0;
    w.start_to_done_ms = 30.0;
    w.queued_share = 0.0;
    c.update(w);

    w.now_s = 2.0;
    w.queued_share = 0.40;
    c.update(w);
    EXPECT(std::fabs(c.ceiling_interval() - 0.033) < 1e-9, "ceiling set to 33 ms (got %.6f)", c.ceiling_interval());
    const double before = c.interval();

    w.now_s = 3.0;
    w.frame_ms = 33.0;
    w.start_to_done_ms = 12.0;
    w.queued_share = 0.0;
    c.update(w);
    EXPECT(c.ceiling_interval() == 0.0, "stale ceiling cleared on lighter scene (got %.6f)", c.ceiling_interval());
    EXPECT(std::fabs(c.interval() - before * 0.85) < 1e-9,
           "fast 0.85 acceleration after ceiling clear (got %.6f, expected %.6f)", c.interval(), before * 0.85);
}

// CPU-bound game (queued_share == 0, queue_held_share == 0): never stands aside.
static void cpu_bound_never_aside() {
    FrameCapController c;
    FrameCapWindow w{};
    w.capping = true;
    w.frame_ms = 16.6;
    w.start_to_done_ms = 8.0;
    w.queued_share = 0.0;
    w.queue_held_share = 0.0;
    w.cap_wait_ms = 0.0;
    for (int i = 1; i <= 20; ++i) {
        w.now_s = double(i);
        c.update(w);
        EXPECT(!c.aside() && c.bound_windows() == 0 && c.interval() > 0.0,
               "CPU-bound window %d must remain capping", i);
    }
}

// Trial backoff (20s -> 40s -> 80s) when trials fail, and recovery to capping after 3 queue-free windows.
static void trial_backoff_and_recovery() {
    FrameCapController c;
    FrameCapWindow w{};
    w.capping = true;
    w.frame_ms = 20.0;
    w.start_to_done_ms = 18.0;
    w.queued_share = 0.0;
    w.queue_held_share = 0.0;
    w.now_s = 1.0;
    c.update(w);

    // Stand aside via 3 queue_held_share windows at t = 8, 9, 10 -> next_trial_s_ = 10 + 20 = 30.
    w.queue_held_share = 0.50;
    for (int t = 8; t <= 10; ++t) {
        w.now_s = double(t);
        c.update(w);
    }
    EXPECT(c.aside() && std::fabs(c.trial_wait_s() - 20.0) < 1e-9, "aside with initial 20 s trial wait");

    // Still aside at t = 25; records uncapped_ms = 20.0.
    w.now_s = 25.0;
    w.frame_ms = 20.0;
    c.update(w);
    EXPECT(c.aside(), "still aside before next_trial_s");

    // At t = 30: enters trial #1.
    w.now_s = 30.0;
    c.update(w);
    EXPECT(!c.aside(), "entered trial #1 at t = 30");

    // Fail trial #1 via 3 bound windows (t = 31, 32, 33) -> backs off to 40 s.
    FrameCapDecision dec{};
    for (int t = 31; t <= 33; ++t) {
        w.now_s = double(t);
        dec = c.update(w);
    }
    EXPECT(c.aside() && dec.trial_event == FrameCapTrialEvent::StoodAside &&
           std::fabs(dec.trial_next_wait_s - 40.0) < 1e-9 && std::fabs(c.trial_wait_s() - 40.0) < 1e-9,
           "trial #1 failed -> 40 s backoff (got %.1f)", c.trial_wait_s());

    // At t = 33 + 40 = 73: enters trial #2.
    w.now_s = 73.0;
    c.update(w);
    EXPECT(!c.aside(), "entered trial #2 at t = 73");

    // Fail trial #2 via 3 bound windows (t = 74, 75, 76) -> backs off to 80 s.
    for (int t = 74; t <= 76; ++t) {
        w.now_s = double(t);
        dec = c.update(w);
    }
    EXPECT(c.aside() && dec.trial_event == FrameCapTrialEvent::StoodAside &&
           std::fabs(dec.trial_next_wait_s - 80.0) < 1e-9 && std::fabs(c.trial_wait_s() - 80.0) < 1e-9,
           "trial #2 failed -> 80 s backoff (got %.1f)", c.trial_wait_s());

    // Recovery after 3 queue-free windows well before next trial (t = 80, 81, 82).
    w.queued_share = 0.0;
    w.queue_held_share = 0.0;
    w.now_s = 80.0; c.update(w);
    EXPECT(c.aside(), "still aside after 1 free window");
    w.now_s = 81.0; c.update(w);
    EXPECT(c.aside(), "still aside after 2 free windows");
    w.now_s = 82.0; c.update(w);
    EXPECT(!c.aside() && c.interval() > 0.0 && std::fabs(c.trial_wait_s() - 20.0) < 1e-9,
           "recovered to capping after 3 free windows and reset trial_wait_s to 20 s");
}

// Disabling capping resets controller state cleanly.
static void disable_capping_resets_state() {
    FrameCapController c;
    FrameCapWindow w{};
    w.capping = true;
    w.now_s = 1.0;
    w.frame_ms = 16.0;
    w.start_to_done_ms = 14.0;
    c.update(w);
    w.now_s = 2.0;
    w.queue_held_share = 0.50;
    c.update(w);
    EXPECT(c.interval() > 0.0 && c.bound_windows() == 1 && c.ceiling_interval() > 0.0, "active state populated");

    w.capping = false;
    w.now_s = 3.0;
    c.update(w);
    EXPECT(c.interval() == 0.0 && !c.aside() && c.bound_windows() == 0 && c.ceiling_interval() == 0.0,
           "capping=false resets active state cleanly");

    // Also verify reset from aside state.
    w.capping = true;
    for (int t = 4; t <= 7; ++t) {
        w.now_s = double(t);
        c.update(w);
    }
    EXPECT(c.aside(), "entered aside state");
    w.capping = false;
    w.now_s = 8.0;
    c.update(w);
    EXPECT(c.interval() == 0.0 && !c.aside() && c.bound_windows() == 0 && c.ceiling_interval() == 0.0,
           "capping=false resets aside state cleanly");
}

int main() {
    anomaly_ceiling_and_bounce();
    queue_limit_bound_stands_aside();
    loading_screen_recovery();
    cpu_bound_never_aside();
    trial_backoff_and_recovery();
    disable_capping_resets_state();
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::printf("frame_cap tests passed\n");
    return 0;
}
