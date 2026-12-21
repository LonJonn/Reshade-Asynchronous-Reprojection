// The X-Ray adapter's foreground mouse: see xray_mouse.hpp.
#include <windows.h>
#include "addon/game_cost.hpp"

#include "addon/adapters/xray_mouse.hpp"

#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

namespace fw::adapters::xray_mouse {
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
    const LONG64 n = c->written;
    c->events[n % fgmouse::kRing] = {now, std::int32_t(raw.data.mouse.lLastX), std::int32_t(raw.data.mouse.lLastY)};
    InterlockedExchange64(&c->written, n + 1);  // (the entry first, then the count)
    c->heartbeat_qpc = now;
    if (InterlockedExchange(&c->reader_waiting, 0)) SetEvent(g_signal);
}

// (no C++ objects here: a fault in the observer is caught on the game's thread, the message still passes on)
void observe_guarded(const MSG* m) {
    __try {
        observe(*m);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        InterlockedIncrement64(&g_channel->errors);
    }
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

DWORD WINAPI maintain(void*) {
    Hooked h;
    ULONGLONG retry_at = 0;  // (a refused hook is tried again after a while, not every pass)
    DWORD refused_tid = 0;
    for (;;) {
        Channel* c = g_channel;
        if (h.thread && WaitForSingleObject(h.thread, 0) == WAIT_OBJECT_0) unhook(h);
        LONG state = fgmouse::kObserverWatching, flags = 0, has_window = 0;
        const DWORD tid = find_thread(state, flags, has_window);
        InterlockedExchange(&c->reg_flags, flags);
        InterlockedExchange(&c->reg_has_window, has_window);
        if (tid != h.tid) {
            unhook(h);
            if (tid && (tid != refused_tid || GetTickCount64() >= retry_at)) {
                HANDLE thread = OpenThread(SYNCHRONIZE, FALSE, tid);
                g_writer.store(tid, std::memory_order_release);  // (before the hook can be reached)
                HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, get_message_hook, g_module, tid);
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
        if (WaitForSingleObject(g_stop, kMaintainMs) == WAIT_OBJECT_0) break;
    }
    unhook(h);
    InterlockedExchange(&g_channel->state, fgmouse::kObserverStopped);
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

}  // namespace

const char* install() {
    std::lock_guard lock(g_mutex);
    if (g_thread && WaitForSingleObject(g_thread, 0) == WAIT_OBJECT_0) { CloseHandle(g_thread); g_thread = nullptr; }  // (a removal that timed out)
    if (g_thread) return g_result;
    if (const char* error = make_channel()) return g_result = error;
    if (!g_stop) g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stop) return g_result = "no stop event";
    ResetEvent(g_stop);
    g_thread = CreateThread(nullptr, 0, maintain, nullptr, 0, nullptr);
    if (!g_thread) return g_result = "the maintenance thread did not start";
    SetThreadPriority(g_thread, THREAD_PRIORITY_BELOW_NORMAL);
    return g_result = nullptr;
}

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

void set_accept_background_for_tests(bool accept) { g_accept_sink.store(accept, std::memory_order_relaxed); }

}  // namespace fw::adapters::xray_mouse
