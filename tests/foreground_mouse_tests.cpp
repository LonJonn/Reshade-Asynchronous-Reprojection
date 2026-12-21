// The X-Ray adapter's foreground mouse observer (addon/adapters/xray_mouse.cpp, E022) on real Windows, in this process standing in
// for the game: a "game" thread registers raw mouse input on a hidden window of its own and pumps its messages (peeking first, as
// many games do); the observer must find that registration by itself, hook only that thread, and see exactly the reports the
// window sees - no more (a peek is never counted), no fewer, with the same counts - while the window still reads every report
// itself and the process's raw input registration is left as it was. Then it must let go: removed, a thread that ended, a
// registration that went.
//
// Real input: a few relative moves through SendInput, balanced to a net zero (the cursor is put back where it was). Where the
// desktop does not take injected input (locked, another session, UIPI) or without FW_TEST_MOUSE_MOVES=1, the input checks are skipped
// and said so - the discovery, hook and lifetime checks still run. The test window is registered with RIDEV_INPUTSINK (it is never
// the foreground), so the observer is told to accept background reports here (set_accept_background_for_tests) - in the game only
// RIM_INPUT is written.
#include <windows.h>

#include "addon/adapters/xray_mouse.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

namespace xm = fw::adapters::xray_mouse;
namespace fg = fw::fgmouse;

namespace {

LONG64 qpc() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q.QuadPart; }

// What the "game" window itself read of each WM_INPUT it was sent.
struct GameSide {
    std::atomic<long> messages{0}, reports{0}, read_failures{0}, x{0}, y{0};
    std::atomic<LONG64> last_qpc{0};
    std::atomic<long> peeks{0};
};
GameSide g_game;

LRESULT CALLBACK game_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INPUT) {
        ++g_game.messages;
        RAWINPUT raw{};
        UINT size = sizeof(raw);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) {
            ++g_game.read_failures;  // (the observer must leave the input readable by the game)
        } else if (raw.header.dwType == RIM_TYPEMOUSE && !(raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) &&
                   (raw.data.mouse.lLastX || raw.data.mouse.lLastY)) {
            ++g_game.reports;
            g_game.x += raw.data.mouse.lLastX;
            g_game.y += raw.data.mouse.lLastY;
            g_game.last_qpc = qpc();
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

struct GameThread {
    std::thread thread;
    std::atomic<DWORD> tid{0};
    std::atomic<HWND> window{nullptr};
    std::atomic<bool> registered{false}, ready{false};
    void start() {
        thread = std::thread([this]() {
            WNDCLASSW wc{};
            wc.lpfnWndProc = game_proc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"FrameWarpForegroundMouseTest";
            RegisterClassW(&wc);
            HWND w = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"fg mouse test", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                     wc.hInstance, nullptr);
            RAWINPUTDEVICE rid{0x01, 0x02, RIDEV_INPUTSINK, w};
            registered = w && RegisterRawInputDevices(&rid, 1, sizeof(rid));
            window = w;
            tid = GetCurrentThreadId();
            ready = true;
            MSG m;
            for (;;) {
                // (wait for input, then peek at it - twice - before taking it, as a game's loop often does: the observer must
                // count only the removal)
                MsgWaitForMultipleObjects(0, nullptr, FALSE, INFINITE, QS_ALLINPUT);
                for (int k = 0; k < 2; ++k)
                    if (PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE) && m.message == WM_INPUT) ++g_game.peeks;
                const BOOL got = GetMessageW(&m, nullptr, 0, 0);
                if (got <= 0) break;
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            if (IsWindow(w)) DestroyWindow(w);
        });
        while (!ready) Sleep(1);
    }
    void stop() {
        PostThreadMessageW(tid, WM_QUIT, 0, 0);
        if (thread.joinable()) thread.join();
    }
};

std::vector<RAWINPUTDEVICE> registrations() {
    UINT n = 0;
    GetRegisteredRawInputDevices(nullptr, &n, sizeof(RAWINPUTDEVICE));
    std::vector<RAWINPUTDEVICE> v(n);
    if (n) {
        const UINT got = GetRegisteredRawInputDevices(v.data(), &n, sizeof(RAWINPUTDEVICE));
        v.resize(got == UINT(-1) ? 0 : got);
    }
    return v;
}
bool same(const std::vector<RAWINPUTDEVICE>& a, const std::vector<RAWINPUTDEVICE>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].usUsagePage != b[i].usUsagePage || a[i].usUsage != b[i].usUsage || a[i].dwFlags != b[i].dwFlags || a[i].hwndTarget != b[i].hwndTarget)
            return false;
    return true;
}

template <class F> bool wait_for(F f, int ms) {
    for (int i = 0; i < ms; ++i) { if (f()) return true; Sleep(1); }
    return f();
}

// Balanced relative moves (net zero); returns how many SendInput accepted.
int inject(int pairs) {
    int sent = 0;
    for (int i = 0; i < pairs; ++i) {
        INPUT in[2]{};
        in[0].type = in[1].type = INPUT_MOUSE;
        in[0].mi.dwFlags = in[1].mi.dwFlags = MOUSEEVENTF_MOVE;
        in[0].mi.dx = (i % 2) ? 0 : 3; in[0].mi.dy = (i % 2) ? 2 : 0;
        in[1].mi.dx = -in[0].mi.dx; in[1].mi.dy = -in[0].mi.dy;
        sent += int(SendInput(1, &in[0], sizeof(INPUT)));
        Sleep(2);
        sent += int(SendInput(1, &in[1], sizeof(INPUT)));
        Sleep(2);
    }
    return sent;
}

}  // namespace

int main() {
    char env[8]{};
    const bool no_injection = GetEnvironmentVariableA("FW_TEST_MOUSE_MOVES", env, sizeof(env)) != 1 || env[0] != '1' ||
                              GetEnvironmentVariableA("FW_NO_INPUT_INJECTION", env, sizeof(env)) != 0;
    POINT cursor{};
    const bool have_cursor = GetCursorPos(&cursor) != 0;

    // --- before the game registers: the observer finds nothing to hook ---
    xm::set_accept_background_for_tests(true);
    EXPECT(xm::install() == nullptr, "observer starts");
    const fg::Channel* c = xm::channel();
    EXPECT(c && c->magic == fg::kMagic && c->version == fg::kVersion, "channel made");
    if (!c) { std::printf("%d failure(s)\n", failures); return 1; }
    EXPECT(wait_for([&] { return c->state == fg::kObserverNoRegistration; }, 1000), "no registration yet: state %ld", c->state);
    {   // (the channel is reachable by name, as the presenter opens it)
        HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, fg::map_name(GetCurrentProcessId()).c_str());
        HANDLE sig = OpenEventW(SYNCHRONIZE, FALSE, fg::signal_name(GetCurrentProcessId()).c_str());
        EXPECT(map && sig, "the channel and its signal open by name");
        if (map) CloseHandle(map);
        if (sig) CloseHandle(sig);
    }

    // --- the game registers raw mouse input on its own thread: found and hooked by itself ---
    GameThread game;
    game.start();
    EXPECT(game.registered, "the test game registered raw mouse input");
    const auto before = registrations();
    EXPECT(wait_for([&] { return c->state == fg::kObserverWatching && DWORD(c->thread_id) == game.tid; }, 2000),
           "hooked the registration's thread: state %ld thread %ld (game %lu)", c->state, c->thread_id, game.tid.load());
    EXPECT(c->reg_has_window == 1 && (c->reg_flags & RIDEV_INPUTSINK), "the registration as found: window %ld flags 0x%lx", c->reg_has_window, c->reg_flags);
    const LONG64 epoch_hooked = c->epoch;
    EXPECT(epoch_hooked >= 1 && c->hooks == 1, "one hook, one epoch: epoch %lld hooks %lld", c->epoch, c->hooks);
    Sleep(300);
    EXPECT(same(before, registrations()), "the process's raw input registration unchanged by the observer");
    EXPECT(c->hooks == 1, "not hooked again while nothing changed");

    // --- real input: the observer sees exactly what the game reads ---
    bool injected = false;
    if (no_injection) {
        std::printf("SKIP cursor movement checks (opt in with FW_TEST_MOUSE_MOVES=1)\n");
    } else {
        const LONG64 w0 = c->written;
        const long r0 = g_game.reports, x0 = g_game.x, y0 = g_game.y, f0 = g_game.read_failures;
        const int sent = inject(40);
        if (have_cursor) SetCursorPos(cursor.x, cursor.y);
        wait_for([&] { return g_game.reports - r0 >= 80; }, 1000);
        Sleep(100);
        const long reports = g_game.reports - r0;
        if (sent == 0 || reports == 0) {
            std::printf("SKIP input checks: the desktop took no injected input (sent %d, game saw %ld)\n", sent, reports);
        } else {
            injected = true;
            const LONG64 seen = c->written - w0;
            long ox = 0, oy = 0;
            for (LONG64 i = w0; i < c->written; ++i) { ox += c->events[i % fg::kRing].dx; oy += c->events[i % fg::kRing].dy; }
            EXPECT(seen == reports, "the observer saw every report the game read, once: %lld of %ld (peeks %ld)", seen, reports, g_game.peeks.load());
            EXPECT(ox == g_game.x - x0 && oy == g_game.y - y0, "the same counts: observer %ld,%ld game %ld,%ld", ox, oy, g_game.x - x0, g_game.y - y0);
            EXPECT(g_game.read_failures == f0, "the game still read every report itself");
            EXPECT(g_game.peeks > 0, "the game peeked at its input before taking it (the peeks were not counted)");
            EXPECT(c->errors == 0, "no read errors in the observer");
            // (stamped as retrieved: never after the game's own read of it, and close to it)
            const fg::Event last = c->events[(c->written - 1) % fg::kRing];
            LARGE_INTEGER f; QueryPerformanceFrequency(&f);
            const double lead_ms = double(g_game.last_qpc - last.qpc) * 1000.0 / double(f.QuadPart);
            EXPECT(lead_ms >= 0.0 && lead_ms < 50.0, "stamped as retrieved, before the game read it: %.3f ms", lead_ms);
            // (several reports a 4 ms injection period: the observer's own intervals are the input's, not batched)
            std::printf("observer: %lld reports, game: %ld, peeks not counted: %ld, stamp lead %.3f ms\n", seen, reports, g_game.peeks.load(), lead_ms);
        }
    }

    // --- removed: the hook goes, the game still reads every report ---
    xm::remove();
    EXPECT(c->state == fg::kObserverStopped && c->thread_id == 0, "stopped: state %ld", c->state);
    EXPECT(c->epoch > epoch_hooked, "a new epoch at the stop");
    if (injected) {
        const LONG64 w1 = c->written;
        const long r1 = g_game.reports;
        inject(10);
        if (have_cursor) SetCursorPos(cursor.x, cursor.y);
        wait_for([&] { return g_game.reports - r1 >= 20; }, 1000);
        EXPECT(c->written == w1, "nothing written after removal: %lld", c->written - w1);
        EXPECT(g_game.reports - r1 > 0, "the game still gets its input");
    }
    EXPECT(same(before, registrations()), "registration unchanged after removal");

    // --- installed again; the game thread ends (its window and hook with it): let go, no fault ---
    EXPECT(xm::install() == nullptr, "observer starts again");
    EXPECT(wait_for([&] { return c->state == fg::kObserverWatching && DWORD(c->thread_id) == game.tid; }, 2000), "hooked again");
    const LONG64 epoch_again = c->epoch;
    game.stop();
    EXPECT(wait_for([&] { return c->state != fg::kObserverWatching; }, 2000), "let go once the thread ended: state %ld", c->state);
    EXPECT(c->epoch > epoch_again, "a new epoch when the thread went");
    // (the registration's window has gone; the test removes its registration, as DirectInput does when it lets the device go)
    RAWINPUTDEVICE gone{0x01, 0x02, RIDEV_REMOVE, nullptr};
    RegisterRawInputDevices(&gone, 1, sizeof(gone));
    EXPECT(wait_for([&] { return c->state == fg::kObserverNoRegistration; }, 1000), "no registration: state %ld", c->state);
    xm::remove();

    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::printf("foreground mouse observer tests passed%s\n", injected ? "" : " (input checks skipped)");
    return 0;
}
