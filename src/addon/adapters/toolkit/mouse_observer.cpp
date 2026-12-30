// The foreground mouse observer: see mouse_observer.hpp.
#include <windows.h>
#include "addon/diagnostics/game_cost.hpp"

#include "addon/adapters/toolkit/mouse_observer.hpp"
#include "addon/adapters/toolkit/mouse_capture.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

namespace fw::adapters::mouse_observer {
namespace {

using fgmouse::Channel;

// (made once, never released while the process lives - the hook writes here from the game's input thread)
Channel* g_channel = nullptr;
HANDLE g_signal = nullptr;
HMODULE g_module = nullptr;

std::mutex g_mutex;          // (install / remove)
HANDLE g_stop = nullptr;     // (the maintenance thread's stop event; made once)
HANDLE g_thread = nullptr;   // (the maintenance thread while it runs)
const char* g_result = "not installed";

std::atomic<DWORD> g_writer{0};       // the hooked thread: the only one whose reports are written
std::atomic<int> g_in_hook{0};        // hook calls writing now (a re-hook waits for them: one writer at a time)
std::atomic<bool> g_accept_sink{false};
std::atomic<bool (*)(const MSG&)> g_listener{nullptr};
thread_local bool tl_reading = false;

// E030: whether the engine holds the mouse (toolkit/mouse_capture.hpp), judged on the maintenance thread and published for the
// presenter (shared/game_input.hpp). The state is made with the channel and, like it, never released while the process lives.
gameinput::State* g_capture = nullptr;
const mouse_capture::Evidence* g_evidence = nullptr;  // (the adapter's, if it has any - set once, before the maintenance thread starts)
const char* g_capture_hook = "not installed";  // (the engine's reads observed: nullptr, else why not)
std::atomic<std::int64_t> g_raw_counts{0};     // the game's raw mouse movement observed (|dx| + |dy|), for the judge

LONG64 qpc() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q.QuadPart; }

// One WM_INPUT, as the hooked thread removes it from its queue. Reads only: GetRawInputData leaves the input to the game.
void observe(const MSG& m) {
    Channel* c = g_channel;
    if (GET_RAWINPUT_CODE_WPARAM(m.wParam) != RIM_INPUT && !g_accept_sink.load(std::memory_order_relaxed)) {
        InterlockedIncrement64(&c->sink_ignored);
        return;
    }
    const HRAWINPUT handle = reinterpret_cast<HRAWINPUT>(m.lParam);
    RAWINPUTHEADER header{};
    UINT size = sizeof(header);
    if (GetRawInputData(handle, RID_HEADER, &header, &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) {
        InterlockedIncrement64(&c->errors);
        return;
    }
    if (header.dwType != RIM_TYPEMOUSE) return;  // (the game's keyboard or another device)
    RAWINPUT raw{};
    size = sizeof(raw);
    if (GetRawInputData(handle, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) {
        InterlockedIncrement64(&c->errors);
        return;
    }
    const LONG64 now = qpc();
    if (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) {
        InterlockedIncrement64(&c->absolute_ignored);
        return;
    }
    if (!raw.data.mouse.lLastX && !raw.data.mouse.lLastY) return;  // (a button or wheel alone)
    g_raw_counts.fetch_add(std::int64_t(std::labs(raw.data.mouse.lLastX)) + std::labs(raw.data.mouse.lLastY), std::memory_order_relaxed);
    const LONG64 n = c->written;
    c->events[n % fgmouse::kRing] = {now, std::int32_t(raw.data.mouse.lLastX), std::int32_t(raw.data.mouse.lLastY)};
    InterlockedExchange64(&c->written, n + 1);  // (the entry first, then the count)
    c->heartbeat_qpc = now;
    if (InterlockedExchange(&c->reader_waiting, 0)) SetEvent(g_signal);
}

// (no C++ objects here: a fault in the observer is caught on the game's thread, the message still passes on)
void observe_guarded(const MSG* m) {
    __try {
        const auto listener = g_listener.load(std::memory_order_acquire);
        if (listener && listener(*m)) return;
        tl_reading = true;
        observe(*m);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        InterlockedIncrement64(&g_channel->errors);
    }
    tl_reading = false;
}

LRESULT CALLBACK get_message_hook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && wp == PM_REMOVE && lp) {
        const MSG* m = reinterpret_cast<const MSG*>(lp);
        if (m->message == WM_INPUT && GetCurrentThreadId() == g_writer.load(std::memory_order_acquire)) {
            game_cost::Scope cost(game_cost::kCameraInput);  // (E028)
            g_in_hook.fetch_add(1, std::memory_order_acq_rel);
            if (GetCurrentThreadId() == g_writer.load(std::memory_order_acquire)) observe_guarded(m);
            g_in_hook.fetch_sub(1, std::memory_order_acq_rel);
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// The game's raw mouse registration now, and the thread its WM_INPUT reaches (0: none found).
DWORD find_thread(LONG& state, LONG& flags, LONG& has_window) {
    flags = 0; has_window = 0;
    UINT count = 0;
    if (GetRegisteredRawInputDevices(nullptr, &count, sizeof(RAWINPUTDEVICE)) == UINT(-1) && GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        state = fgmouse::kObserverNoRegistration;
        return 0;
    }
    std::vector<RAWINPUTDEVICE> devices(count ? count : 1);
    if (count) {
        UINT got = count;
        const UINT n = GetRegisteredRawInputDevices(devices.data(), &got, sizeof(RAWINPUTDEVICE));
        count = n == UINT(-1) ? 0 : n;
    }
    const RAWINPUTDEVICE* mouse = nullptr;
    for (UINT i = 0; i < count; ++i)
        if (devices[i].usUsagePage == 0x01 && devices[i].usUsage == 0x02 && !(devices[i].dwFlags & RIDEV_REMOVE)) mouse = &devices[i];
    if (!mouse) {
        state = fgmouse::kObserverNoRegistration;
        return 0;
    }
    flags = LONG(mouse->dwFlags);
    has_window = mouse->hwndTarget != nullptr;
    // (no window named: WM_INPUT goes to the window with the keyboard focus - the game's foreground window's thread)
    const HWND window = mouse->hwndTarget ? mouse->hwndTarget : GetForegroundWindow();
    DWORD pid = 0;
    const DWORD tid = window ? GetWindowThreadProcessId(window, &pid) : 0;
    if (!tid || pid != GetCurrentProcessId()) {
        state = fgmouse::kObserverNoThread;
        return 0;
    }
    return tid;
}

struct Hooked {
    HHOOK hook = nullptr;
    DWORD tid = 0;
    HANDLE thread = nullptr;  // (SYNCHRONIZE: a thread that ended took its hook with it)
};

void unhook(Hooked& h) {
    if (!h.tid) return;
    g_writer.store(0, std::memory_order_release);
    for (int spin = 0; g_in_hook.load(std::memory_order_acquire) && spin < 1000; ++spin) Sleep(0);
    if (h.hook) UnhookWindowsHookEx(h.hook);  // (fails harmlessly if the thread ended: its hook went with it)
    if (h.thread) CloseHandle(h.thread);
    h = {};
    InterlockedIncrement64(&g_channel->epoch);
    InterlockedExchange(&g_channel->thread_id, 0);
}

// E030: one judgement of who holds the mouse (toolkit/mouse_capture.hpp), published for the presenter, and the evidence logged when
// the verdict changes, when the Windows cursor shows or hides while the game is in the foreground, and every 30 s.
struct CaptureLog {
    LONG capture = -1, why = -1;   // last logged
    ULONGLONG logged_at = 0, summary_at = 0;
    LONG cursor = -1;              // the Windows cursor as last logged (CURSOR_SHOWING), while in the foreground
    ULONGLONG cursor_at = 0;
    std::int64_t passes = 0, captured = 0;
};

void capture_log(const char* text, bool warning = false) {
    if (g_evidence && g_evidence->log) g_evidence->log(warning, text);
}
const char* engine_name() { return g_evidence ? g_evidence->engine : ""; }

void capture_pass(mouse_capture::CaptureJudge& judge, CaptureLog& cl, bool registration, LONG reg_flags) {
    gameinput::State* s = g_capture;
    if (!s) return;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    mouse_capture::Pass p;
    p.qpc = qpc();
    p.freq = f.QuadPart;
    static const mouse_capture::EngineReads none;
    const mouse_capture::EngineReads& e = g_evidence && g_evidence->reads ? *g_evidence->reads : none;
    p.hooked = e.hooked.load(std::memory_order_relaxed);
    const HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    p.foreground = fg && GetWindowThreadProcessId(fg, &pid) && pid == GetCurrentProcessId();
    p.minimized = p.foreground && IsIconic(fg);
    p.registration = registration;
    p.raw_counts = g_raw_counts.load(std::memory_order_relaxed);
    p.reads = e.reads.load(std::memory_order_acquire);
    p.ok_qpc = e.ok_qpc.load(std::memory_order_relaxed);
    p.failures = e.failures.load(std::memory_order_acquire);
    p.fail_qpc = e.fail_qpc.load(std::memory_order_relaxed);
    p.counts = e.counts.load(std::memory_order_relaxed);
    const mouse_capture::CaptureJudge::Result r = judge.judge(p);

    // (the evidence beside the verdict: the Windows cursor and its clip as the game's process sees them - what the engine's
    // activation sets: hidden, clipped to the window)
    CURSORINFO ci{sizeof(ci)};
    const LONG cursor = GetCursorInfo(&ci) ? LONG(ci.flags) : -1;
    RECT clip{}, client{};
    LONG clip_is_window = -1;
    if (GetClipCursor(&clip) && p.foreground && GetClientRect(fg, &client)) {
        MapWindowPoints(fg, nullptr, reinterpret_cast<POINT*>(&client), 2);
        // (the engine clips to its window's rectangle: the client area, give or take a border)
        clip_is_window = clip.left >= client.left - 16 && clip.top >= client.top - 40 && clip.right <= client.right + 16 &&
                         clip.bottom <= client.bottom + 16 && clip.right - clip.left >= (client.right - client.left) / 2 &&
                         clip.bottom - clip.top >= (client.bottom - client.top) / 2;
    }
    s->foreground = p.foreground; s->minimized = p.minimized;
    s->registration = registration; s->reg_flags = reg_flags;
    s->cursor_flags = cursor; s->clip_is_window = clip_is_window;
    s->clip = clip; s->window = client;
    s->engine_reads = p.reads; s->engine_failures = p.failures; s->engine_counts = p.counts;
    s->engine_error = e.error.load(std::memory_order_relaxed);
    s->raw_counts = p.raw_counts;
    if (r.proved) InterlockedIncrement64(&s->proofs);
    if (r.starved) InterlockedIncrement64(&s->starvations);
    if (r.capture == gameinput::kCaptureEngine) InterlockedIncrement64(&s->captured_passes);
    InterlockedExchange(&s->capture, r.capture);
    InterlockedExchange(&s->why, r.why);
    InterlockedIncrement64(&s->judgements);
    InterlockedExchange64(&s->judged_qpc, p.qpc);  // (last: the verdict before its time)

    ++cl.passes;
    if (r.capture == gameinput::kCaptureEngine) ++cl.captured;
    const ULONGLONG tick = GetTickCount64();
    const double good_ms = p.ok_qpc ? double(p.qpc - p.ok_qpc) * 1000.0 / double(p.freq) : -1.0;
    char evidence[480];
    std::snprintf(evidence, sizeof evidence,
                  "foreground %d%s, raw mouse registration %s (flags 0x%lx), engine reads %lld (failed %lld, last error 0x%08lx; last good "
                  "%.0f ms ago), counts received %lld, raw counts %lld, proofs %lld, starved %lld; Windows cursor %s, clip %s",
                  int(p.foreground), p.minimized ? " (minimized)" : "", registration ? "present" : "absent", reg_flags,
                  static_cast<long long>(p.reads), static_cast<long long>(p.failures), static_cast<unsigned long>(s->engine_error), good_ms,
                  static_cast<long long>(p.counts), static_cast<long long>(p.raw_counts), static_cast<long long>(s->proofs),
                  static_cast<long long>(s->starvations), cursor < 0 ? "unknown" : (cursor & CURSOR_SHOWING) ? "showing" : "hidden",
                  clip_is_window < 0 ? "unknown" : clip_is_window ? "the window's" : "not the window's");
    char text[720];
    // (a change of verdict: logged at once when the claim begins or ends, other changes of reason at most twice a second - a
    // change held back is logged at a later pass if it lasts)
    const bool claim_changed = (r.capture == gameinput::kCaptureEngine) != (cl.capture == gameinput::kCaptureEngine);
    if ((r.capture != cl.capture || r.why != cl.why) && (claim_changed || tick - cl.logged_at >= 500)) {
        std::snprintf(text, sizeof text, "LARR: %s input capture - %s%s | %s", engine_name(),
                      r.capture == gameinput::kCaptureEngine ? "the engine holds the mouse: a visible Windows cursor does not close the "
                                                               "mouse gate"
                                                             : "not claimed, the Windows cursor decides: ",
                      r.capture == gameinput::kCaptureEngine ? "" : gameinput::why_text(r.why), evidence);
        capture_log(text, r.why == gameinput::kWhyStarved);
        cl.capture = r.capture; cl.why = r.why;
        cl.logged_at = tick;
    }
    // (the Windows cursor shown or hidden while the game is in the foreground: what closed the gate in E029 - its clip says whether
    // the engine's activation (hide, clip to the window) is in effect)
    const LONG showing = cursor < 0 ? -1 : (cursor & CURSOR_SHOWING) ? 1 : 0;
    if (p.foreground && showing != cl.cursor && tick - cl.cursor_at >= 1000) {
        std::snprintf(text, sizeof text, "LARR: %s input capture - Windows cursor %s with the game in the foreground (clip %ld,%ld-%ld,%ld, "
                      "game client area %ld,%ld-%ld,%ld) | %s | %s",
                      engine_name(), showing < 0 ? "unknown" : showing ? "SHOWING" : "hidden", clip.left, clip.top, clip.right, clip.bottom, client.left,
                      client.top, client.right, client.bottom,
                      r.capture == gameinput::kCaptureEngine ? "the engine holds the mouse" : gameinput::why_text(r.why), evidence);
        capture_log(text);
        cl.cursor = showing;
        cl.cursor_at = tick;
    } else if (!p.foreground) {
        cl.cursor = -1;
    }
    if (tick - cl.summary_at >= 30000) {
        if (cl.summary_at) {
            std::snprintf(text, sizeof text, "LARR: %s input capture - %lld of %lld passes claimed in the last 30 s | %s", engine_name(),
                          static_cast<long long>(cl.captured), static_cast<long long>(cl.passes), evidence);
            capture_log(text);
        }
        cl.summary_at = tick;
        cl.passes = cl.captured = 0;
    }
}

DWORD WINAPI maintain(void*) {
    Hooked h;
    mouse_capture::CaptureJudge judge;
    CaptureLog capture_log_state;
    ULONGLONG retry_at = 0;  // (a refused hook is tried again after a while, not every pass)
    DWORD refused_tid = 0;
    for (;;) {
        Channel* c = g_channel;
        if (h.thread && WaitForSingleObject(h.thread, 0) == WAIT_OBJECT_0) unhook(h);
        LONG state = fgmouse::kObserverWatching, flags = 0, has_window = 0;
        const DWORD tid = find_thread(state, flags, has_window);
        const bool registration = state != fgmouse::kObserverNoRegistration;
        InterlockedExchange(&c->reg_flags, flags);
        InterlockedExchange(&c->reg_has_window, has_window);
        if (tid != h.tid) {
            unhook(h);
            if (tid && (tid != refused_tid || GetTickCount64() >= retry_at)) {
                HANDLE thread = OpenThread(SYNCHRONIZE, FALSE, tid);
                g_writer.store(tid, std::memory_order_release);  // (before the hook can be reached)
                // (no module: the thread is this process's own. With one named, Windows keeps the DLL's path in a small table shared by the
                // whole session, and an entry could stay behind after the process: with the table full it refused every such hook on the
                // PC until the next sign-in, LARR's and other programs' - E141, 30 December 2026, after a day of test runs from new folders)
                HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, get_message_hook, nullptr, tid);
                if (hook) {
                    h = {hook, tid, thread};
                    refused_tid = 0;
                    InterlockedIncrement64(&c->epoch);
                    InterlockedIncrement64(&c->hooks);
                    InterlockedExchange(&c->thread_id, LONG(tid));
                } else {
                    g_writer.store(0, std::memory_order_release);
                    if (thread) CloseHandle(thread);
                    refused_tid = tid;
                    retry_at = GetTickCount64() + 2000;
                    state = fgmouse::kObserverHookFailed;
                }
            } else if (tid) {
                state = fgmouse::kObserverHookFailed;
            }
        }
        InterlockedExchange(&c->state, h.tid ? LONG(fgmouse::kObserverWatching) : state);
        c->heartbeat_qpc = qpc();
        capture_pass(judge, capture_log_state, registration, flags);
        if (WaitForSingleObject(g_stop, kMaintainMs) == WAIT_OBJECT_0) break;
    }
    unhook(h);
    InterlockedExchange(&g_channel->state, fgmouse::kObserverStopped);
    if (g_capture) {  // (no more judgements: the presenter's cursor decides again - it would also find this one stale)
        InterlockedExchange(&g_capture->capture, gameinput::kCaptureUnknown);
        InterlockedExchange(&g_capture->why, gameinput::kWhyNone);
    }
    return 0;
}

const char* make_channel() {
    if (g_channel) return nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&get_message_hook), &g_module);
    const DWORD pid = GetCurrentProcessId();
    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Channel), fgmouse::map_name(pid).c_str());
    if (!map) return "the channel could not be made";
    const bool existed = GetLastError() == ERROR_ALREADY_EXISTS;
    auto* c = static_cast<Channel*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Channel)));
    if (!c) { CloseHandle(map); return "the channel could not be mapped"; }
    HANDLE signal = CreateEventW(nullptr, FALSE, FALSE, fgmouse::signal_name(pid).c_str());
    if (!signal) { UnmapViewOfFile(c); CloseHandle(map); return "the channel's signal could not be made"; }
    if (!existed || c->magic != fgmouse::kMagic || c->version != fgmouse::kVersion) {
        std::memset(c, 0, sizeof(Channel));
        c->version = fgmouse::kVersion;
        MemoryBarrier();
        c->magic = fgmouse::kMagic;
    }
    g_signal = signal;
    g_channel = c;  // (the mapping's handle is kept open for the process's life)
    return nullptr;
}

// E030: the published verdict (shared/game_input.hpp), made beside the channel and kept likewise. Without it nothing is claimed.
void make_capture_state() {
    if (g_capture) return;
    const DWORD pid = GetCurrentProcessId();
    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(gameinput::State), gameinput::map_name(pid).c_str());
    if (!map) return;
    const bool existed = GetLastError() == ERROR_ALREADY_EXISTS;
    auto* st = static_cast<gameinput::State*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(gameinput::State)));
    if (!st) { CloseHandle(map); return; }
    if (!existed || st->magic != gameinput::kMagic || st->version != gameinput::kVersion) {
        std::memset(st, 0, sizeof(gameinput::State));
        st->version = gameinput::kVersion;
        MemoryBarrier();
        st->magic = gameinput::kMagic;
    }
    g_capture = st;  // (the mapping's handle is kept open for the process's life)
}

// E030: the adapter's hook on the engine's mouse reads - once; without evidence the reads are not observed and nothing is claimed.
void bind_capture(const mouse_capture::Evidence* b) {
    static bool bound = false;
    if (bound) return;
    bound = true;
    g_evidence = b;
    if (!b || !b->install_reads) g_capture_hook = "not available in this build";
    else g_capture_hook = b->install_reads();
    char text[240];
    if (g_capture_hook)
        std::snprintf(text, sizeof text, "LARR: %s input capture - the engine's mouse reads not observed (%s): nothing claimed, "
                      "the Windows cursor decides", engine_name(), g_capture_hook);
    else
        std::snprintf(text, sizeof text, "LARR: %s input capture - the engine's mouse reads observed (passed on unchanged), "
                      "judged every %u ms with the foreground and the game's raw mouse", engine_name(), kMaintainMs);
    capture_log(text, g_capture_hook != nullptr);
}

const char* start(const mouse_capture::Evidence* evidence) {
    std::lock_guard lock(g_mutex);
    if (g_thread && WaitForSingleObject(g_thread, 0) == WAIT_OBJECT_0) { CloseHandle(g_thread); g_thread = nullptr; }  // (a removal that timed out)
    if (g_thread) return g_result;
    if (const char* error = make_channel()) return g_result = error;
    make_capture_state();
    bind_capture(evidence);
    if (!g_stop) g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stop) return g_result = "no stop event";
    ResetEvent(g_stop);
    g_thread = CreateThread(nullptr, 0, maintain, nullptr, 0, nullptr);
    if (!g_thread) return g_result = "the maintenance thread did not start";
    SetThreadPriority(g_thread, THREAD_PRIORITY_BELOW_NORMAL);
    return g_result = nullptr;
}

}  // namespace

const char* install() { return start(nullptr); }
const char* install(const mouse_capture::Evidence& evidence) { return start(&evidence); }

void remove() {
    std::lock_guard lock(g_mutex);
    if (!g_thread) return;
    SetEvent(g_stop);
    // (bounded: the thread unhooks within one pass; should it not end in time - the loader lock held - its handle is kept, and
    // install starts no second thread before it has)
    g_result = "removed";
    if (WaitForSingleObject(g_thread, 1000) != WAIT_OBJECT_0) return;
    CloseHandle(g_thread);
    g_thread = nullptr;
}

const fgmouse::Channel* channel() { return g_channel; }

const gameinput::State* capture_state() { return g_capture; }

void set_listener(bool (*listener)(const MSG&)) { g_listener.store(listener, std::memory_order_release); }
bool reading() { return tl_reading; }

void set_accept_background_for_tests(bool accept) { g_accept_sink.store(accept, std::memory_order_relaxed); }

}  // namespace fw::adapters::mouse_observer
