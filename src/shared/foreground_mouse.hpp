#pragma once
// The foreground mouse channel (E022): the game's own raw mouse input, observed inside the game and handed to the presenter
// between the game's frames.
//
// Why: Windows delivers raw mouse input to a background receiver (the presenter's RIDEV_INPUTSINK window) merged into ~8 ms
// reports, while the foreground process gets every report (E021, live run 20261219-214624-27360: foreground 0.995 ms, background
// 8 ms). The game is the foreground process, so a game adapter that can see the game's own WM_INPUT (adapters/toolkit/mouse_observer.hpp)
// observes it - never consuming, re-registering or changing it - and writes each report here, stamped as the game's input thread
// retrieves it.
//
// One writer (the adapter's observer, on the game's input thread), one reader (the presenter's foreground reader thread). The
// presenter alone decides which source drives its pose and the predictive feed (presenter/input/mouse_arbiter.hpp: one writer of
// PredictFeed::raw); its decision and counters come back in the reader half for the add-on's panel and the logs.
//
// A named mapping of its own, not part of Shared: it is made once by the observer and never unmapped while the process lives (the
// add-on is pinned), so the hook never writes into memory that has gone, and either side without the other simply finds nothing
// (an older presenter ignores it; a presenter without it keeps the background source).
#include <windows.h>
#include <cstdint>
#include <string>

namespace fw::fgmouse {

constexpr std::uint32_t kMagic = 0x4D474657;  // 'FWGM'
constexpr std::uint32_t kVersion = 1;
constexpr int kRing = 4096;  // (an 8 kHz mouse: 0.5 s; the reader wakes at each report)

inline std::wstring map_name(DWORD pid) { return L"Local\\FrameWarpForegroundMouse_" + std::to_wstring(pid); }
inline std::wstring signal_name(DWORD pid) { return L"Local\\FrameWarpForegroundMouseSignal_" + std::to_wstring(pid); }

// The observer's state (Channel::state).
enum ObserverState : LONG {
    kObserverOff = 0,          // not installed (the adapter capability is off, or no adapter)
    kObserverNoRegistration,   // the game has no raw mouse registration now (DirectInput not acquired, a menu, another API)
    kObserverNoThread,         // a registration, but its window's thread is not the game's or not known (no focus window)
    kObserverHookFailed,       // SetWindowsHookEx refused the thread
    kObserverWatching,         // hooked on the thread that receives the game's WM_INPUT
    kObserverStopped,          // removed (the add-on going)
};
inline const char* observer_state_text(LONG s) {
    switch (s) {
        case kObserverOff: return "off";
        case kObserverNoRegistration: return "the game has no raw mouse registration";
        case kObserverNoThread: return "the game's raw mouse window is not on a known thread";
        case kObserverHookFailed: return "the message hook was refused";
        case kObserverWatching: return "watching the game's raw mouse input";
        case kObserverStopped: return "stopped";
        default: return "?";
    }
}

// Which source drives the presenter's mouse (Channel::active_source) and why not the foreground one (Channel::fallback).
enum Source : LONG { kSourceBackground = 0, kSourceForeground = 1 };
enum Fallback : LONG {
    kFallbackNone = 0,       // the foreground source is in use
    kFallbackNoChannel,      // no observer in this game (no adapter that offers it, or switched off)
    kFallbackObserver,       // the observer is not watching (see Channel::state)
    kFallbackNotForeground,  // the game is not the foreground window
    kFallbackUnproven,       // not enough foreground reports yet to judge their rate
    kFallbackSlow,           // the observed reports come no sooner than the background ones (retrieved once a frame?) - or,
                             // once proven, their delivery stayed slow for MouseArbiter::kSlowSustain of movement (E023)
    kFallbackSilent,         // the background source moved while the observer saw nothing
    kFallbackOverflow,       // the reader fell a whole ring behind
    kFallbackStall,          // foreground reports reached the reader too late
    kFallbackBreak,          // the observer re-hooked or the channel restarted mid-movement
    kFallbackWaitingRest,    // ready, switching at the next rest
    kFallbackBench,          // the test bench drives the mouse
    kFallbackCount,
};
inline const char* fallback_text(LONG f) {
    switch (f) {
        case kFallbackNone: return "in use";
        case kFallbackNoChannel: return "no foreground observer in this game";
        case kFallbackObserver: return "observer not watching";
        case kFallbackNotForeground: return "game not in the foreground";
        case kFallbackUnproven: return "measuring the foreground rate";
        case kFallbackSlow: return "foreground reports no sooner than background";
        case kFallbackSilent: return "observer silent while the mouse moved";
        case kFallbackOverflow: return "reader overflow";
        case kFallbackStall: return "foreground reports arrived late";
        case kFallbackBreak: return "observer restarted";
        case kFallbackWaitingRest: return "switching at the next rest";
        case kFallbackBench: return "test bench drives the mouse";
        default: return "?";
    }
}

struct Event { std::int64_t qpc; std::int32_t dx, dy; };

struct Channel {
    std::uint32_t magic, version;
    // --- writer half: the observer in the game ---
    volatile LONG64 written;     // reports written (the entry before the count)
    Event events[kRing];
    volatile LONG state;         // ObserverState
    volatile LONG thread_id;     // the hooked thread (0: none)
    volatile LONG reg_flags;     // the game's raw mouse registration's flags (RIDEV_*), as found
    volatile LONG reg_has_window;  // 1: the registration names a window (else: the focus window's thread)
    volatile LONG64 epoch;       // +1 at every (re)hook or stop: reports across a change are not one stream
    volatile LONG64 heartbeat_qpc;  // the observer's maintenance (every ~100 ms) and every report
    volatile LONG64 hooks;       // times hooked
    volatile LONG64 sink_ignored;   // RIM_INPUTSINK reports (the game in the background) left out
    volatile LONG64 absolute_ignored;  // absolute (tablet, remote desktop) reports left out
    volatile LONG64 errors;      // GetRawInputData failures
    volatile LONG reader_waiting;  // the reader is about to wait: the writer signals (then clears it)
    volatile LONG pad0;
    // --- reader half: the presenter's arbitration, for the panel and logs ---
    volatile LONG reader_alive;  // 1 while the presenter reads this channel
    volatile LONG active_source;  // Source
    volatile LONG fallback;      // Fallback (why the background source drives, or kFallbackNone)
    volatile LONG pad1;
    float fg_rate_hz, bg_rate_hz;      // reports a second while moving (from the median interval)
    float fg_wait_ms, bg_wait_ms;      // the time-weighted interval while moving (sum iv^2 / sum iv): how long, from a random
                                       // moment, until the next report - bursts retrieved once a frame show here, not in the median.
                                       // While the foreground source is in use, fg_wait_ms is its delivery wait instead (E023: gaps
                                       // before batched reports only - a gap with no movement in it is not a wait)
    volatile LONG64 reader_qpc;        // the reader's last pass
    volatile LONG64 fg_taken, bg_taken;  // reports passed on to the pose and the feed, per source
    volatile LONG64 switches, forced_switches;
    volatile LONG64 suppressed_counts;  // counts held back after a switch (already delivered by the other source)
    volatile LONG64 caught_up_counts;   // counts passed on after a forced switch (seen only by the background source)
    volatile LONG64 discarded_counts;   // counts dropped: reports from neither the source in use nor caught up
    volatile LONG64 faults[kFallbackCount];  // times each fallback reason forced the background source
};

}  // namespace fw::fgmouse
