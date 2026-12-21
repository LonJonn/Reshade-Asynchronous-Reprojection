#pragma once
// Who holds the mouse (E030): the game's engine, by its adapter's own evidence, or not known - for the presenter's mouse gate.
//
// Why: the presenter closes its mouse gate while Windows shows a cursor (GetCursorInfo, CURSOR_SHOWING), taking that for a menu or
// another window having the mouse. In X-Ray (S.T.A.L.K.E.R. Anomaly) the Windows cursor says neither: the engine hides it and clips
// it to its window only when its window is activated, and shows it again only when deactivated (device.cpp, OnWM_Activate - a
// ShowCursor count); its own menus, inventory and PDA draw a cursor of their own (CUICursor) with the Windows one hidden. A Windows
// cursor left showing in play (E029, run 20261221-171926-333fdc: all 5,969 bench frames gated off, "cursor visible") therefore
// closed the gate for the whole session while the camera followed the mouse as always.
//
// So an adapter that can show its engine has the mouse publishes that here, and the presenter takes it in place of the cursor -
// never in place of anything else: the gate still closes on a visible cursor whenever this is absent, stale, not claimed, switched
// off, or the game not in the foreground or the ReShade menu open (mouse_gate_open). Menus, loading screens, pauses and cutscenes
// inside the engine keep their own checks (the pose model's camera_follows_mouse, the view turn's gain check, frames without depth):
// the Windows cursor never saw them in X-Ray.
//
// A named mapping of its own (not Shared, not the foreground mouse channel): made once by the adapter and never unmapped while the
// process lives; one writer (the adapter's maintenance thread), any reader. A presenter without it, or an adapter without it, simply
// finds nothing and the cursor decides, as before.
#include <windows.h>
#include <cstdint>
#include <string>

namespace fw::gameinput {

constexpr std::uint32_t kMagic = 0x49474657;  // 'FWGI'
constexpr std::uint32_t kVersion = 1;
// A judgement older than this is not used (the adapter judges every ~100 ms, on a thread below normal priority).
constexpr double kFreshSeconds = 0.5;

inline std::wstring map_name(DWORD pid) { return L"Local\\FrameWarpGameInput_" + std::to_wstring(pid); }

// The adapter's verdict (State::capture).
enum Capture : LONG {
    kCaptureUnknown = 0,  // not judged yet
    kCaptureEngine = 1,   // the engine holds the mouse: a visible Windows cursor is not a menu or another window
    kCaptureNot = 2,      // not shown (State::why): the cursor decides
    kCaptureOff = 3,      // switched off ([FrameWarp] XRayInputCapture=0): the cursor decides
};
// Why not (State::why), in the order checked.
enum Why : LONG {
    kWhyNone = 0,
    kWhyOff,             // switched off
    kWhyNoHook,          // the engine's mouse reads are not observed (the hook not installed, or failed)
    kWhyNotForeground,   // the game's window is not the foreground window
    kWhyMinimized,       // ...or it is minimized
    kWhyNoRegistration,  // the engine's mouse is not acquired (no raw mouse registration in the game's process)
    kWhyNoReads,         // the engine has not read its mouse lately (loading, a hitch, a blocking dialog)
    kWhyReadFailing,     // its last read failed (not acquired, input lost)
    kWhyUnproven,        // its reads have not received any movement since it was last in the foreground
    kWhyStarved,         // the mouse moved and the engine's reads received none (something else takes it: an overlay)
    kWhyCount,
};
inline const char* why_text(LONG w) {
    switch (w) {
        case kWhyNone: return "the engine holds the mouse";
        case kWhyOff: return "switched off (XRayInputCapture=0)";
        case kWhyNoHook: return "the engine's mouse reads are not observed";
        case kWhyNotForeground: return "the game is not the foreground window";
        case kWhyMinimized: return "the game is minimized";
        case kWhyNoRegistration: return "the engine's mouse is not acquired";
        case kWhyNoReads: return "the engine has not read its mouse lately";
        case kWhyReadFailing: return "the engine's mouse reads fail";
        case kWhyUnproven: return "the engine's reads have not received movement yet";
        case kWhyStarved: return "the mouse moved but the engine's reads received none";
        default: return "?";
    }
}

struct State {
    std::uint32_t magic, version;
    volatile LONG capture;        // Capture
    volatile LONG why;            // Why
    volatile LONG64 judged_qpc;   // the pass that judged (QPC)
    volatile LONG64 judgements;   // passes so far
    // --- the evidence, for the logs and the panel ---
    volatile LONG foreground, minimized, registration, reg_flags;  // (reg_flags: the engine's raw mouse registration, RIDEV_*)
    volatile LONG cursor_flags;   // GetCursorInfo in the game's process (CURSOR_SHOWING 1)
    volatile LONG clip_is_window; // 1: the cursor clip is the game window's (the engine's activation clip), 0 not, -1 not known
    RECT clip, window;            // GetClipCursor; the foreground window's client area on the screen
    volatile LONG64 engine_reads, engine_failures, engine_counts;  // the engine's consuming mouse reads: done, failed, counts received
    volatile LONG engine_error;   // the last failed read's HRESULT
    volatile LONG pad0;
    volatile LONG64 raw_counts;   // the game's own raw mouse movement observed (|dx| + |dy|, RIM_INPUT)
    volatile LONG64 proofs, starvations;  // times the engine's reads were shown to receive the mouse, and found starved
    volatile LONG64 captured_passes;      // passes judged kCaptureEngine
};

// The presenter's view of State: whether the engine holds the mouse now, and why not.
struct Verdict {
    bool captured = false;
    LONG capture = kCaptureUnknown, why = kWhyNone;
    bool present = false;  // a State was found
    bool fresh = false;    // ...and judged within kFreshSeconds
};
inline Verdict verdict(const State* s, std::int64_t now, std::int64_t freq) {
    Verdict v;
    if (!s || s->magic != kMagic || s->version != kVersion) return v;
    v.present = true;
    const LONG64 judged = s->judged_qpc;
    v.fresh = judged && freq > 0 && now >= judged && double(now - judged) <= kFreshSeconds * double(freq);
    v.capture = s->capture;
    v.why = s->why;
    v.captured = v.fresh && v.capture == kCaptureEngine;
    return v;
}

// The presenter's mouse gate: open unless Windows shows a cursor - and then open only while the test bench drives the mouse, or
// the game's engine fresh-ly holds the mouse with the game in the foreground and the ReShade menu closed.
inline bool mouse_gate_open(bool cursor_visible, bool bench_owned, const Verdict& v, bool game_foreground, bool overlay_open) {
    if (!cursor_visible || bench_owned) return true;
    return v.captured && game_foreground && !overlay_open;
}

// What decided the gate (for the presenter's log).
enum Basis : int { kBasisCursorHidden = 0, kBasisBench, kBasisEngine, kBasisCursorVisible };
inline Basis gate_basis(bool cursor_visible, bool bench_owned, const Verdict& v, bool game_foreground, bool overlay_open) {
    if (!cursor_visible) return kBasisCursorHidden;
    if (bench_owned) return kBasisBench;
    return mouse_gate_open(cursor_visible, bench_owned, v, game_foreground, overlay_open) ? kBasisEngine : kBasisCursorVisible;
}

// The presenter's reader: opens the game's State when there is one (looked for again every half second), read-only.
class Reader {
public:
    Reader() = default;
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;
    ~Reader() { close(); }
    const State* get(DWORD pid) {
        if (pid != pid_) { close(); pid_ = pid; }
        if (state_ || !pid) return state_;
        const ULONGLONG tick = GetTickCount64();
        if (tick < retry_at_) return nullptr;
        retry_at_ = tick + 500;
        map_ = OpenFileMappingW(FILE_MAP_READ, FALSE, map_name(pid).c_str());
        if (!map_) return nullptr;
        state_ = static_cast<const State*>(MapViewOfFile(map_, FILE_MAP_READ, 0, 0, sizeof(State)));
        if (!state_) { CloseHandle(map_); map_ = nullptr; }
        return state_;
    }
    void close() {
        if (state_) UnmapViewOfFile(state_);
        if (map_) CloseHandle(map_);
        state_ = nullptr; map_ = nullptr; retry_at_ = 0;
    }

private:
    DWORD pid_ = 0;
    HANDLE map_ = nullptr;
    const State* state_ = nullptr;
    ULONGLONG retry_at_ = 0;
};

}  // namespace fw::gameinput
