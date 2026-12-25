#include "addon/capture_timer.hpp"
#include "addon/fence_wait.hpp"
#include "addon/frame_cap_control.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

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

// The panel's timed captures (capture_timer.hpp): none before the delay, then as many as asked, each once and apart.
static void timed_captures() {
    CaptureTimer t;
    EXPECT(!t.due(1000), "a press without the button");
    t.start(1000, 3);
    std::vector<double> at;
    for (double now = 1000; now < 1040; now += 1.0 / 64) if (t.due(now)) at.push_back(now - 1000);
    EXPECT(at.size() == 3 && at[0] == 5 && at[1] == 8 && at[2] == 11, "%zu presses, the first after %.2f s", at.size(), at.empty() ? 0.0 : at[0]);
    t.start(2000, 3);
    EXPECT(t.due(2009) && !t.due(2009), "one press after a long frame, not two");
    t.stop();
    EXPECT(!t.due(2100), "a press after Stop");
}

// A wait given up after a slow frame: its event fires later, into the next wait, which must still wait for its own frame.
static void fence_wait_ignores_an_earlier_event() {
    struct Fence {
        std::uint64_t reached = 0, late = 0;
        int looks = 0;
        // (the frame waited for is done at the third look: before the wait, after the earlier wait's event, after its own)
        std::uint64_t GetCompletedValue() { if (late && ++looks == 3) reached = late; return reached; }
        HRESULT SetEventOnCompletion(std::uint64_t, HANDLE event) { if (late) SetEvent(event); return S_OK; }
    } fence;
    const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    EXPECT(fence_wait(&fence, 1, event, 1) == S_FALSE, "a frame not done in time must be given up");
    fence.reached = 1;
    SetEvent(event);  // (the wait given up: its frame is done now)
    fence.late = 2;
    EXPECT(fence_wait(&fence, 2, event, 1000) == S_OK && fence.reached == 2, "the wait ended at frame %llu, not 2", static_cast<unsigned long long>(fence.reached));
    CloseHandle(event);
}

// The wait after the GPU has done the frame before: a game with cpu_ms of its own work a frame and one frame queued at most.
struct TrimRun { double period = 0, idle = 0, queued = 0; };
static TrimRun trim_run(QueueTrim& trim, int frames, bool on, double cpu_ms, double (*gpu_ms)(int)) {
    double release = 0, before_done = 0, done = 0;  // (frame n - 1's release and its GPU's end, and the end of the one before it)
    TrimRun out;
    double from = 0;
    for (int n = 0; n < frames; ++n) {
        const double present = release + cpu_ms, start = std::max(present, before_done);
        done = start + gpu_ms(n);
        if (n == frames / 2) from = done;
        if (n > frames / 2) { out.idle += start - before_done; out.queued += start - present; }
        const double wait = trim.update(before_done - present);
        release = std::max(present, before_done) + (on ? wait : 0.0);
        before_done = done;
    }
    const int counted = frames - frames / 2 - 1;
    out.period = (done - from) / counted; out.idle /= counted; out.queued /= counted;
    return out;
}
static void trim_empties_the_queue_for_no_frame_rate() {
    auto run = [](const char* what, double cpu, double (*gpu)(int), double most_queued, double most_cost) {
        QueueTrim a, b;
        const TrimRun off = trim_run(a, 4000, false, cpu, gpu), on = trim_run(b, 4000, true, cpu, gpu);
        EXPECT(on.period <= off.period * (1 + most_cost), "%s: %.3f ms a frame instead of %.3f", what, on.period, off.period);
        EXPECT(on.queued <= most_queued, "%s: a frame waits %.2f ms for the GPU (%.2f without)", what, on.queued, off.queued);
    };
    run("GPU 16, CPU 1", 1.0, [](int) { return 16.0; }, 2.1, 0.0005);
    run("GPU 11.5, CPU 8", 8.0, [](int) { return 11.5; }, 2.1, 0.0005);
    run("uneven frames", 1.0, [](int n) { return 16.0 + 1.5 * std::sin(n * 2.4); }, 4.0, 0.002);
    run("load up and down", 1.0, [](int n) { return n / 100 % 2 ? 11.0 : 21.0; }, 5.0, 0.01);
    run("bound by the CPU", 16.0, [](int) { return 8.0; }, 0.01, 0.0005);
    QueueTrim c;
    trim_run(c, 1000, true, 1.0, [](int) { return 16.0; });
    EXPECT(c.wait() > 10.0, "a wait to let go of (%.2f)", c.wait());
    int n = 0;
    for (; n < 100 && c.wait() > 0; ++n) c.update(-8.0);
    EXPECT(n <= 4, "the wait gone %d frames after the GPU ran out of work", n);
}

int main() {
    timed_captures();
    fence_wait_ignores_an_earlier_event();
    trim_empties_the_queue_for_no_frame_rate();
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
