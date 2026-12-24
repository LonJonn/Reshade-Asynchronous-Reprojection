#pragma once
// With the game's frame generation on, a game starts its frames well before the ones ahead of them are through its render thread: the
// presents wait for frame generation's pacing, and the frames queue up behind them with old input. S.T.A.L.K.E.R. 2 (24 December 2026):
// without frame generation a frame starts as the one before hands its camera to the upscaler (0-2 ms after); with it 35 ms before that,
// two frames early, and it reached FrameWarp 80 ms after its start instead of 17.
//
// Here: a frame does not start before the last one got that far - what the game does by itself without frame generation. Held on the game's
// thread where NVIDIA Reflex sleeps (before the frame's clock and input), or at its simulation start marker where the game has no such call.
#include <windows.h>
#include <atomic>
#include <cstdint>

namespace fw {

class FrameHold {
public:
    static constexpr DWORD kLongestMs = 100;  // (a frame that never gets there - a loading screen - must not stop the game)
    FrameHold() : reached_event_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}
    FrameHold(const FrameHold&) = delete;
    FrameHold& operator=(const FrameHold&) = delete;
    ~FrameHold() { if (reached_event_) CloseHandle(reached_event_); }

    // The frame's camera went to the upscaler (any thread).
    void reached(std::uint32_t frame) {
        reached_.store(frame);
        reached_any_.store(true);
        SetEvent(reached_event_);
    }
    // The game's thread, where Reflex sleeps. Only on the thread the frames start on.
    void at_sleep(bool on) {
        if (!started_any_ || GetCurrentThreadId() != thread_ || slept_) return;
        slept_ = true;
        hold(on);
    }
    // The game's thread, a frame starts. Held here when it was not at the sleep.
    void at_start(std::uint32_t frame, bool on) {
        if (!slept_) hold(on);
        slept_ = false;
        thread_ = GetCurrentThreadId();
        started_ = frame;
        started_any_ = true;
    }

    struct Report { std::uint32_t frames = 0, held = 0, given_up = 0; double ms = 0; };  // (ms: held in all)
    Report take_report() { const Report r = report_; report_ = {}; return r; }           // (on the game's thread)
    std::uint32_t frames() const { return report_.frames; }
    bool active() const { return active_.load(std::memory_order_relaxed); }
    float held_ms() const { return held_ms_.load(std::memory_order_relaxed); }  // (per frame, averaged)

private:
    void hold(bool on) {
        LARGE_INTEGER f, t0, t1;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&t0);
        // (three in a row that never came: left alone for two seconds)
        on = on && started_any_ && reached_any_.load() && t0.QuadPart >= aside_until_;
        active_.store(on, std::memory_order_relaxed);
        if (!on) return;
        ++report_.frames;
        bool waited = false, there = true;
        while (std::int32_t(reached_.load() - started_) < 0) {
            QueryPerformanceCounter(&t1);
            const double left = kLongestMs - double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart);
            if (left <= 0) { there = false; break; }
            waited = true;
            WaitForSingleObject(reached_event_, DWORD(left) + 1);
        }
        QueryPerformanceCounter(&t1);
        const double ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart);
        if (waited) { ++report_.held; report_.ms += ms; }
        held_ms_.store(held_ms_.load(std::memory_order_relaxed) * 0.95f + float(waited ? ms : 0.0) * 0.05f, std::memory_order_relaxed);
        if (there) { missed_ = 0; return; }
        ++report_.given_up;
        if (++missed_ >= 3) { missed_ = 0; aside_until_ = t1.QuadPart + 2 * f.QuadPart; }
    }
    HANDLE reached_event_;
    std::atomic<std::uint32_t> reached_{0};
    std::atomic<bool> reached_any_{false}, active_{false};
    std::atomic<float> held_ms_{0.0f};
    // (the game's thread only)
    std::uint32_t started_ = 0;
    DWORD thread_ = 0;
    bool started_any_ = false, slept_ = false;
    int missed_ = 0;
    std::int64_t aside_until_ = 0;
    Report report_;
};

}  // namespace fw
