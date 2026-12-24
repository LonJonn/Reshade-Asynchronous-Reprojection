// frame_hold.hpp: a frame starts once the one before it reached the upscaler, and never waits for one that does not come.
#include "addon/frame_hold.hpp"
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <thread>

static int g_failed = 0;
#define EXPECT(c, ...) do { if (!(c)) { ++g_failed; std::printf("FAILED: "); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)
using Clock = std::chrono::steady_clock;
static double ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }
static void work(double t) { const auto e = Clock::now() + std::chrono::duration<double, std::milli>(t); while (Clock::now() < e) std::this_thread::yield(); }

struct Result { double delay, interval; fw::FrameHold::Report report; };
// A game: its thread works 6 ms a frame and may be two frames ahead; the render thread works 6 ms, hands the camera over, and its present
// takes until 22 ms after the last one (frame generation's pacing). Mean delay from a frame's start to its camera, and between frames.
static Result game(bool on, bool sleeps) {
    fw::FrameHold hold;
    std::mutex m;
    std::condition_variable cv;
    std::deque<std::pair<std::uint32_t, Clock::time_point>> queue;
    constexpr std::uint32_t kFirst = 0xFFFFFFE0u, kFrames = 70;  // (the frame numbers run over)
    double delay = 0;
    int counted = 0;
    Clock::time_point first, last;
    std::thread render([&] {
        Clock::time_point present = Clock::now();
        for (std::uint32_t n = 0; n < kFrames; ++n) {
            std::pair<std::uint32_t, Clock::time_point> f;
            { std::unique_lock l(m); cv.wait(l, [&] { return !queue.empty(); }); f = queue.front(); }
            work(6);
            hold.reached(f.first);
            const auto now = Clock::now();
            if (n == 20) first = now;
            if (n >= 20) { delay += ms(now - f.second); ++counted; last = now; }
            std::this_thread::sleep_until(present + std::chrono::milliseconds(22));
            present = Clock::now();
            { std::lock_guard l(m); queue.pop_front(); }
            cv.notify_all();
        }
    });
    for (std::uint32_t n = 0; n < kFrames; ++n) {
        if (sleeps) hold.at_sleep(on);
        hold.at_start(kFirst + n, on);
        const auto start = Clock::now();
        work(6);
        std::unique_lock l(m);
        cv.wait(l, [&] { return queue.size() < 2; });
        queue.push_back({kFirst + n, start});
        cv.notify_all();
    }
    render.join();
    return {delay / counted, ms(last - first) / (counted - 1), hold.take_report()};
}

int main() {
    Result off, slept, marked;
    off = game(false, true);
    slept = game(true, true);
    marked = game(true, false);
    std::printf("start to camera: %.1f ms free, %.1f held at the sleep, %.1f held at the start; between frames %.1f, %.1f, %.1f ms\n", off.delay, slept.delay, marked.delay,
                off.interval, slept.interval, marked.interval);
    EXPECT(off.report.frames == 0, "off: nothing held");
    EXPECT(slept.delay < off.delay - 25 && marked.delay < off.delay - 25, "the queue is gone (%.1f, %.1f of %.1f ms)", slept.delay, marked.delay, off.delay);
    EXPECT(slept.interval < off.interval * 1.05 && marked.interval < off.interval * 1.05, "at the same rate (%.1f, %.1f, %.1f ms)", off.interval, slept.interval, marked.interval);
    EXPECT(slept.report.given_up == 0 && marked.report.given_up == 0, "none given up on");

    // Frames that never reach the upscaler (a loading screen): three waits of 100 ms at most, then left alone.
    fw::FrameHold h;
    h.at_start(1, true);
    h.reached(1);
    const auto t0 = Clock::now();
    for (std::uint32_t n = 2; n < 30; ++n) { h.at_sleep(true); h.at_start(n, true); }
    const double spent = ms(Clock::now() - t0);
    EXPECT(spent < 400 && h.take_report().given_up == 3, "a frame that never comes: given up after three (%.0f ms)", spent);
    // Another thread's sleep holds nothing.
    fw::FrameHold o;
    o.at_start(1, true); o.reached(0);
    std::thread([&] { o.at_sleep(true); }).join();
    EXPECT(o.take_report().frames == 0, "another thread is not held");
    std::printf(g_failed ? "frame hold tests FAILED\n" : "frame hold tests passed\n");
    return g_failed != 0;
}
