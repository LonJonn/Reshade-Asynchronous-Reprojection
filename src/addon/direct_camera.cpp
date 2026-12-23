// E030: the game's side of the direct camera - see direct_camera.hpp.
#include "addon/direct_camera.hpp"
#include "addon/diag.hpp"
#include <atomic>
#include <cstdio>
#include <mutex>

namespace fw::direct_camera {
namespace {

std::mutex g_mutex;
Source g_source;
std::atomic<bool> g_allowed{false};
std::atomic<bool> g_paused{false};
std::uint32_t g_reason = kUnavailable;  // (under g_mutex: the last present's)
long g_verdict = kDirectChecking;
char g_status[160] = "the direct camera: not started";

void count(volatile LONG64& to, std::uint64_t value) { InterlockedExchange64(&to, static_cast<LONG64>(value)); }

}  // namespace

void set_allowed(bool allowed) { g_allowed.store(allowed, std::memory_order_release); }

void begin(const Capture& c) {
    std::lock_guard lock(g_mutex);
    g_source.begin(c);
}

void end() {
    std::lock_guard lock(g_mutex);
    g_source.end();
}

std::uint32_t take(MatrixCandidate* out, std::uint32_t capacity, Shared* shared, bool searched,
                   std::uint32_t (*search_take)(MatrixCandidate*, std::uint32_t, void*), void* ctx) {
    const bool switched_off = shared && dev_off(shared->settings, kDevDirectCamera);
    const long verdict = shared ? shared->direct.verdict : kDirectChecking;
    Source::Take t;
    std::uint32_t reason_before;
    bool paused_before;
    {
        std::lock_guard lock(g_mutex);
        t = g_source.take(out, capacity, g_allowed.load(std::memory_order_acquire) && !switched_off, verdict, searched);
        reason_before = g_reason;
        g_reason = t.reason;
        paused_before = g_paused.load(std::memory_order_relaxed);
        g_paused.store(t.pause_search, std::memory_order_release);
        if (shared) {
            InterlockedExchange(&shared->direct.addon_reason, static_cast<LONG>(t.reason));
            count(shared->direct.captured, g_source.captured());
            count(shared->direct.sent, g_source.sent());
            count(shared->direct.search_skipped, g_source.skipped());
            count(shared->direct.addon_fallback, g_source.fallback());
            for (std::uint32_t r = 0; r < kReasonCount; ++r) count(shared->direct.addon_by_reason[r], g_source.by_reason(r));
        }
        if (t.reason == kOk)
            std::snprintf(g_status, sizeof g_status, "Camera from the engine: %s (%s).", t.pause_search || !searched ? "in use, camera search skipped" : "sent",
                          verdict == kDirectProven ? "proven" : verdict == kDirectRejected ? "rejected by the presenter lately" : "being proven");
        else
            std::snprintf(g_status, sizeof g_status, "Camera from the engine: not this frame (%s) - the camera search and fit as before.", reason_text(t.reason));
        if (verdict != g_verdict) {
            g_verdict = verdict;
            char text[160];
            std::snprintf(text, sizeof text, "FrameWarp: direct camera - the presenter's verdict: %s",
                          verdict == kDirectProven ? "proven" : verdict == kDirectRejected ? "rejected (the camera search and fit meanwhile)" : "being checked");
            diag_log(reshade::log::level::info, text);
        }
    }
    // (the search's values after the block, unless the search sat this frame out: nothing to take then)
    std::uint32_t n = t.count;
    if (searched && search_take && capacity > n) n += search_take(out + n, capacity - n, ctx);
    static ULONGLONG window = 0;
    static int lines = 0;
    const ULONGLONG now = GetTickCount64();
    if (now - window > 10000) { window = now; lines = 0; }
    if ((t.reason != reason_before || t.pause_search != paused_before) && ++lines <= 20) {  // (at most 20 lines in 10 s: a loading screen flips it every frame)
        char text[200];
        std::snprintf(text, sizeof text, "FrameWarp: direct camera - %s%s", t.reason == kOk ? "sent with the frame" : "none: ",
                      t.reason == kOk ? (t.pause_search ? ", the camera search sits out the next frame" : ", the camera search runs") : reason_text(t.reason));
        diag_log(reshade::log::level::info, text);
    }
    return n;
}

bool search_paused() { return g_paused.load(std::memory_order_acquire); }

std::string status() {
    std::lock_guard lock(g_mutex);
    return g_status;
}

}  // namespace fw::direct_camera
