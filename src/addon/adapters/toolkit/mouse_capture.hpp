#pragma once
// Whether the engine holds the mouse, from an adapter's evidence (E030; shared/game_input.hpp says what the presenter does with it). For an
// engine whose Windows cursor says nothing about who has the mouse, and whose own mouse reads the adapter can count (X-Ray: xray_input.hpp).
//
// Judged every pass of the mouse observer's maintenance thread (mouse_observer.cpp, ~100 ms), all of it observed through Windows and those
// reads:
// - the game's own window is the foreground window and not minimized;
// - the engine's mouse is acquired: a raw mouse registration in the game's process and the engine's own consuming reads of its relative
//   mouse succeeding, the last one recent;
// - the engine's reads receive the mouse: movement it read since it was last in the foreground (proof), and not "the game's own raw
//   input kept moving and the engine read again and again and received none of it" (starved - an overlay inside the game taking the
//   mouse, ReShade's menu). Movement missed once and then still (the engine flushing its buffer as a dialog opens) is not
//   starvation. Proof is dropped with the foreground, an unacquired mouse or starvation, and must come again.
// Without an adapter's evidence nothing is claimed: the Windows cursor decides.
// Plain values only: the tests drive CaptureJudge with recorded passes.
#include <windows.h>
#include <atomic>
#include <cstdint>

#include "shared/game_input.hpp"

namespace fw::adapters::mouse_capture {

// The engine's consuming reads of its relative mouse (written by the adapter's hook on them, which passes every read on unchanged; read by
// the judge). One writer at a time (the hook's lock); plain relaxed atomics.
struct EngineReads {
    std::atomic<bool> hooked{false};                  // the hook is in place
    std::atomic<std::int64_t> reads{0}, ok_qpc{0};    // reads that succeeded, the last one's time
    std::atomic<std::int64_t> failures{0}, fail_qpc{0};
    std::atomic<std::int64_t> counts{0};              // |dx| + |dy| received
    std::atomic<long> error{0};                       // the last failure's HRESULT
};

inline void note_engine_read(EngineReads& engine, std::int64_t qpc, long hr, long dx, long dy) {
    if (hr == 0 || hr == 1) {  // (S_OK, S_FALSE: DirectInput's DI_OK and DI_BUFFEROVERFLOW - the read took what was buffered)
        engine.counts.fetch_add(std::int64_t(dx < 0 ? -dx : dx) + std::int64_t(dy < 0 ? -dy : dy), std::memory_order_relaxed);
        engine.ok_qpc.store(qpc, std::memory_order_relaxed);
        engine.reads.fetch_add(1, std::memory_order_release);
    } else {
        engine.error.store(hr, std::memory_order_relaxed);
        engine.fail_qpc.store(qpc, std::memory_order_relaxed);
        engine.failures.fetch_add(1, std::memory_order_release);
    }
}

// What an adapter gives the judge (mouse_observer::install): its engine's reads and the hook on them, the switch, and the log.
struct Evidence {
    const char* engine = "";                   // for the log
    const char* switch_key = "";               // the switch's name in [FrameWarp], for the log
    EngineReads* reads = nullptr;
    bool (*enabled)() = nullptr;               // (nullptr: on)
    const char* (*install_reads)() = nullptr;  // the engine's mouse reads observed (once; nullptr: installed, else why not)
    void (*log)(bool warning, const char* text) = nullptr;  // the add-on's diagnostics log (only while recording)
};

// One pass's observations.
struct Pass {
    std::int64_t qpc = 0, freq = 0;
    bool enabled = true, hooked = false;
    bool foreground = false, minimized = false, registration = false;
    std::int64_t raw_counts = 0;  // the game's raw mouse movement so far (|dx| + |dy|)
    std::int64_t reads = 0, ok_qpc = 0, failures = 0, fail_qpc = 0, counts = 0;  // EngineReads, as read
};

class CaptureJudge {
public:
    static constexpr double kReadFresh = 0.25;   // the engine's last good read at most this old (s; a frame is ~17 ms)
    static constexpr std::int64_t kStarveCounts = 12;  // raw movement, without a still pass, the engine's reads must have missed...
    static constexpr std::int64_t kStarveReads = 3;    // ...over at least this many of its reads since it began...
    static constexpr double kStarveAge = 0.15;          // ...and for at least this long (s)

    struct Result { LONG capture = gameinput::kCaptureUnknown, why = gameinput::kWhyNone; bool proved = false, starved = false; };

    Result judge(const Pass& p) {
        Result r;
        r.capture = gameinput::kCaptureNot;
        const bool first = !have_;
        const std::int64_t d_raw = first ? 0 : p.raw_counts - last_.raw_counts;
        const std::int64_t d_counts = first ? 0 : p.counts - last_.counts;
        last_ = p;
        have_ = true;
        if (!p.enabled) { reset(); r.capture = gameinput::kCaptureOff; r.why = gameinput::kWhyOff; return r; }
        if (!p.hooked) { reset(); r.why = gameinput::kWhyNoHook; return r; }
        if (!p.foreground) { reset(); r.why = gameinput::kWhyNotForeground; return r; }
        if (p.minimized) { reset(); r.why = gameinput::kWhyMinimized; return r; }
        if (!p.registration) { reset(); r.why = gameinput::kWhyNoRegistration; return r; }
        const std::int64_t fresh = std::int64_t(kReadFresh * double(p.freq));
        if (!p.ok_qpc || p.freq <= 0 || p.qpc - p.ok_qpc > fresh) { reset(); r.why = gameinput::kWhyNoReads; return r; }
        if (p.fail_qpc > p.ok_qpc) { reset(); r.why = gameinput::kWhyReadFailing; return r; }
        // (movement the engine received proves it; raw movement it kept missing, read after read, starves it)
        if (d_counts > 0 && !first) {
            r.proved = !proven_;
            proven_ = true;
            pending_ = 0; pending_since_ = 0; pending_reads_ = 0;
        } else if (d_raw > 0 && !first) {
            if (!pending_) { pending_since_ = prev_qpc_; pending_reads_ = p.reads; }
            pending_ += d_raw;
        } else {
            pending_ = 0; pending_since_ = 0; pending_reads_ = 0;  // (the mouse still: what was missed is not held against it)
        }
        prev_qpc_ = p.qpc;
        if (pending_ >= kStarveCounts && p.reads - pending_reads_ >= kStarveReads &&
            double(p.qpc - pending_since_) >= kStarveAge * double(p.freq)) {
            r.starved = proven_ || !starved_;
            proven_ = false;
            starved_ = true;
            r.why = gameinput::kWhyStarved;
            return r;
        }
        if (!proven_) { r.why = starved_ ? gameinput::kWhyStarved : gameinput::kWhyUnproven; return r; }
        starved_ = false;
        r.capture = gameinput::kCaptureEngine;
        r.why = gameinput::kWhyNone;
        return r;
    }
    bool proven() const { return proven_; }

private:
    void reset() { proven_ = starved_ = false; pending_ = 0; pending_since_ = 0; pending_reads_ = 0; prev_qpc_ = last_.qpc; }

    Pass last_{};
    bool have_ = false, proven_ = false, starved_ = false;
    std::int64_t pending_ = 0, pending_since_ = 0, pending_reads_ = 0, prev_qpc_ = 0;
};

}  // namespace fw::adapters::mouse_capture
