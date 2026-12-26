#include "addon/panel/capture_timer.hpp"
#include "addon/pacing/fence_wait.hpp"
#include "addon/pacing/frame_cap_control.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace fw;

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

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
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::printf("frame_cap tests passed\n");
    return 0;
}
