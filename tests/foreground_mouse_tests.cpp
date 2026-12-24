// The foreground mouse observer (addon/adapters/toolkit/mouse_observer.cpp, E022) on real Windows, in this process standing in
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
//
// E030: the judge of whether the engine holds the mouse (addon/adapters/toolkit/mouse_capture.hpp) on recorded passes, the
// presenter's mouse gate built on it (shared/game_input.hpp), and the observer publishing its verdict - never claimed here: the test
// process is not the foreground and its build observes no engine reads.
#include <windows.h>

#include "addon/adapters/toolkit/mouse_capture.hpp"
#include "addon/adapters/toolkit/mouse_observer.hpp"
#include "shared/game_input.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

namespace xm = fw::adapters::mouse_observer;
namespace fg = fw::fgmouse;
namespace xc = fw::adapters::mouse_capture;
namespace gi = fw::gameinput;

namespace {

xc::EngineReads g_engine;  // (an adapter's evidence: its engine's reads, no hook on them)
const xc::Evidence g_evidence{"a test engine", "", &g_engine};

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


// --- E030: the judge on recorded passes (100 ms apart, as the maintenance thread runs) ---
struct Game {
    static constexpr std::int64_t kFreq = 10'000'000, kPass = kFreq / 10;
    xc::Pass p;
    xc::CaptureJudge judge;
    Game() {
        p.freq = kFreq; p.qpc = 100 * kFreq;
        p.enabled = p.hooked = p.foreground = p.registration = true;
    }
    // One pass: the engine read `reads` times (the last just now) and received `counts`; the game's raw mouse moved `raw`.
    xc::CaptureJudge::Result pass(std::int64_t reads = 6, std::int64_t counts = 0, std::int64_t raw = 0) {
        p.qpc += kPass;
        p.reads += reads;
        if (reads) p.ok_qpc = p.qpc - kPass / 20;
        p.counts += counts;
        p.raw_counts += raw;
        return judge.judge(p);
    }
};

void capture_judge_tests() {
    using R = xc::CaptureJudge::Result;
    {   // switched off, no hook: never claimed
        Game g;
        g.p.enabled = false;
        R r = g.pass(6, 40, 40);
        EXPECT(r.capture == gi::kCaptureOff && r.why == gi::kWhyOff, "switched off: %ld/%ld", r.capture, r.why);
        g.p.enabled = true; g.p.hooked = false;
        r = g.pass(6, 40, 40);
        EXPECT(r.capture == gi::kCaptureNot && r.why == gi::kWhyNoHook, "no hook on the engine's reads: %ld/%ld", r.capture, r.why);
    }
    {   // the window, its registration, the engine's reads: each one missing is a reason
        Game g;
        g.pass();
        R r = g.pass(6, 40, 40);
        EXPECT(r.capture == gi::kCaptureEngine && r.proved, "reads that received movement prove it: %ld/%ld", r.capture, r.why);
        r = g.pass();
        EXPECT(r.capture == gi::kCaptureEngine && !r.proved, "held through a still mouse: %ld/%ld", r.capture, r.why);
        g.p.foreground = false;
        r = g.pass(6, 40, 40);
        EXPECT(r.capture == gi::kCaptureNot && r.why == gi::kWhyNotForeground, "not the foreground: %ld", r.why);
        g.p.foreground = true;
        r = g.pass();
        EXPECT(r.capture == gi::kCaptureNot && r.why == gi::kWhyUnproven, "the foreground again: proven again first: %ld", r.why);
        r = g.pass(6, 12, 12);
        EXPECT(r.capture == gi::kCaptureEngine, "proven again: %ld", r.why);
        g.p.minimized = true;
        EXPECT(g.pass().why == gi::kWhyMinimized, "minimized");
        g.p.minimized = false;
        g.pass(6, 5, 5);
        g.p.registration = false;
        EXPECT(g.pass().why == gi::kWhyNoRegistration, "the engine's mouse not acquired (no registration)");
        g.p.registration = true;
        g.pass(6, 5, 5);
        EXPECT(g.pass(0).capture == gi::kCaptureEngine && g.pass(0).capture == gi::kCaptureEngine,
               "200 ms without a read (a hitch) is within the read window");
        r = g.pass(0);
        EXPECT(r.capture == gi::kCaptureNot && r.why == gi::kWhyNoReads, "no read for over 250 ms (loading): %ld", r.why);
        EXPECT(g.pass(6, 5, 5).capture == gi::kCaptureEngine, "reading and receiving again");
        g.p.fail_qpc = g.p.qpc + Game::kPass / 2;  // (a read failed after the last good one: not acquired, input lost)
        r = g.pass(0);
        EXPECT(r.capture == gi::kCaptureNot && r.why == gi::kWhyReadFailing, "the last read failed: %ld", r.why);
        r = g.pass(6, 0, 0);
        EXPECT(r.capture == gi::kCaptureNot && r.why == gi::kWhyUnproven, "a good read after it: proven again first: %ld", r.why);
    }
    {   // never moved: unproven, whatever the cursor
        Game g;
        for (int i = 0; i < 20; ++i) g.pass();
        const R r = g.pass();
        EXPECT(r.capture == gi::kCaptureNot && r.why == gi::kWhyUnproven, "reads without movement prove nothing: %ld", r.why);
    }
    {   // starved: the raw mouse moves, the engine reads on and receives none (an overlay takes the mouse); then it gets it back
        Game g;
        g.pass();
        g.pass(6, 30, 30);
        R r = g.pass(6, 0, 20);
        EXPECT(r.capture == gi::kCaptureEngine, "the first pass of missed movement is not yet starvation: %ld", r.why);
        r = g.pass(6, 0, 20);
        EXPECT(r.capture == gi::kCaptureNot && r.why == gi::kWhyStarved && r.starved, "starved after reads that missed 40 counts over 200 ms: %ld/%ld",
               r.capture, r.why);
        r = g.pass(6, 0, 20);
        EXPECT(r.why == gi::kWhyStarved && !r.starved, "still starved, counted once");
        r = g.pass(6, 0, 0);
        EXPECT(r.why == gi::kWhyStarved, "a still mouse does not end it");
        r = g.pass(6, 25, 25);
        EXPECT(r.capture == gi::kCaptureEngine && r.proved, "the engine receives movement again: claimed again: %ld", r.why);
    }
    {   // a slow engine (a hitch, few reads) or a small movement is not starvation
        Game g;
        g.pass();
        g.pass(6, 30, 30);
        R r = g.pass(1, 0, 30);
        r = g.pass(1, 0, 30);
        EXPECT(r.capture == gi::kCaptureEngine, "two reads since the movement began: not starved yet: %ld", r.why);
        r = g.pass(2, 60, 0);
        EXPECT(r.capture == gi::kCaptureEngine && !r.starved, "it read the movement late: never starved: %ld", r.why);
        for (int i = 0; i < 10; ++i) r = g.pass(6, 0, i == 0 ? 4 : 0);
        EXPECT(r.capture == gi::kCaptureEngine, "4 counts missed are too few to judge by: %ld", r.why);
        r = g.pass(6, 0, 40);  // (the engine flushed its buffer as a dialog opened: 40 counts never read, then a still mouse)
        for (int i = 0; i < 10; ++i) r = g.pass(6, 0, 0);
        EXPECT(r.capture == gi::kCaptureEngine && !r.starved, "movement missed once, then still, is not starvation: %ld", r.why);
    }
}

void gate_tests() {
    gi::State s{};
    const std::int64_t f = 10'000'000, now = 1000 * f;
    gi::Verdict v = gi::verdict(&s, now, f);
    EXPECT(!v.present && !v.captured, "no state (wrong magic): nothing");
    s.magic = gi::kMagic; s.version = gi::kVersion + 1;
    EXPECT(!gi::verdict(&s, now, f).present, "another version: nothing");
    s.version = gi::kVersion;
    s.capture = gi::kCaptureEngine;
    s.judged_qpc = now - f / 10;
    v = gi::verdict(&s, now, f);
    EXPECT(v.present && v.fresh && v.captured, "a fresh claim");
    s.judged_qpc = now - f * 6 / 10;
    EXPECT(!gi::verdict(&s, now, f).captured, "a claim older than 0.5 s is not used");
    s.judged_qpc = now - f / 10;
    s.capture = gi::kCaptureNot; s.why = gi::kWhyStarved;
    v = gi::verdict(&s, now, f);
    EXPECT(v.fresh && !v.captured && v.why == gi::kWhyStarved, "a fresh refusal");
    s.capture = gi::kCaptureEngine;
    const gi::Verdict yes = gi::verdict(&s, now, f), no{};
    // cursor visible, bench, verdict, foreground, ReShade menu
    EXPECT(gi::mouse_gate_open(false, false, no, false, true), "no cursor: open, as before");
    EXPECT(gi::mouse_gate_open(true, true, no, false, false), "the test bench: open, as before");
    EXPECT(!gi::mouse_gate_open(true, false, no, true, false), "a cursor and no claim: closed, as before");
    EXPECT(gi::mouse_gate_open(true, false, yes, true, false), "a cursor and the engine's claim: open");
    EXPECT(!gi::mouse_gate_open(true, false, yes, false, false), "...not with the game behind another window");
    EXPECT(!gi::mouse_gate_open(true, false, yes, true, true), "...not with the ReShade menu open");
    EXPECT(gi::gate_basis(true, false, yes, true, false) == gi::kBasisEngine && gi::gate_basis(true, false, no, true, false) == gi::kBasisCursorVisible &&
           gi::gate_basis(false, false, yes, true, false) == gi::kBasisCursorHidden && gi::gate_basis(true, true, no, true, false) == gi::kBasisBench,
           "what decided the gate");
}

}  // namespace

int main() {
    capture_judge_tests();
    gate_tests();

    char env[8]{};
    const bool no_injection = GetEnvironmentVariableA("FW_TEST_MOUSE_MOVES", env, sizeof(env)) != 1 || env[0] != '1' ||
                              GetEnvironmentVariableA("FW_NO_INPUT_INJECTION", env, sizeof(env)) != 0;
    POINT cursor{};
    const bool have_cursor = GetCursorPos(&cursor) != 0;

    // --- before the game registers: the observer finds nothing to hook ---
    xm::set_accept_background_for_tests(true);
    EXPECT(xm::install(g_evidence) == nullptr, "observer starts");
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
    {   // E030: the verdict is published by name for the presenter, judged every pass - and never claimed here: this build observes
        // no engine reads, and this process is never the foreground
        const gi::State* st = xm::capture_state();
        EXPECT(st && st->magic == gi::kMagic && st->version == gi::kVersion, "the capture state made");
        gi::Reader reader;
        const gi::State* by_name = reader.get(GetCurrentProcessId());
        EXPECT(by_name != nullptr, "the capture state opens by name, read-only");
        if (st && by_name) {
            const LONG64 j0 = by_name->judgements;
            EXPECT(wait_for([&] { return by_name->judgements >= j0 + 2; }, 1000), "judged every pass: %lld", by_name->judgements);
            EXPECT(by_name->capture == gi::kCaptureNot && by_name->why == gi::kWhyNoHook, "no engine reads observed in this build: %ld/%ld",
                   by_name->capture, by_name->why);
            EXPECT(by_name->registration == 1, "the test game's registration seen as the engine's mouse acquired");
            g_engine.hooked = true;  // (as if the engine's reads were observed: still the foreground missing)
            for (int i = 0; i < 4; ++i) { xc::note_engine_read(g_engine, qpc(), 0, 5, 0); Sleep(50); }
            EXPECT(wait_for([&] { return by_name->why == gi::kWhyNotForeground; }, 500), "a background process is never claimed: %ld", by_name->why);
            EXPECT(!gi::verdict(by_name, qpc(), [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart; }()).captured,
                   "the presenter's verdict: not captured");
            g_engine.hooked = false;
        }
    }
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
    EXPECT(xm::capture_state() && xm::capture_state()->capture == gi::kCaptureUnknown, "no claim once stopped");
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
    EXPECT(xm::install(g_evidence) == nullptr, "observer starts again");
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
