// E028 (development, opt-in): the add-on's cost on the game's threads - see game_cost.hpp.
//
// Files (FrameWarp\logs, written by this file's own thread only, every window - FW_GAME_COST_MS, default 250 ms):
//   game_cost.json          the mode, window, QPC frequency, the calibration (what one Scope costs) and the category table
//   game_cost_windows.csv   one row per window: QPC span, whether it was timed, the settings at its end (and whether they changed
//                           within it), presents, Present's wall time (present event to finish_present) and the frame intervals
//   game_cost.csv           per window, thread and category with calls: calls, exclusive / inclusive microseconds, and for heavy
//                           categories the microseconds the thread ran within them
//   game_cost_threads.csv   per window and thread: the thread's own CPU time (all of it, the game's included)
// Rows are only written for what happened: a few dozen a window at most. Nothing here allocates on the game's threads.
#include "addon/game_cost.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <thread>

namespace fw::game_cost {
namespace {

ThreadSlot g_slots[kMaxSlots];
std::atomic<int> g_slot_count{0};
Frames g_frames;
std::atomic<bool> g_marks{false};

std::uint64_t qpc() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return static_cast<std::uint64_t>(q.QuadPart); }
double qpc_freq() { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return double(f.QuadPart); }

struct Writer {
    std::wstring dir;
    SettingsReader reader = nullptr;
    int mode = 0;
    int window_ms = 250;
    HANDLE stop_event = nullptr;
    std::thread thread;
};
Writer* g_writer = nullptr;

void read_settings(SettingsReader reader, SettingsView& v) {
    v = SettingsView{};
    if (reader) reader(v);
}
bool same(const SettingsView& a, const SettingsView& b) {
    return a.valid == b.valid && a.enabled == b.enabled && a.show_original == b.show_original && a.dev_off == b.dev_off &&
           a.frame_cap == b.frame_cap && a.predict_camera == b.predict_camera && a.warp_engine == b.warp_engine &&
           a.game_hud_layers == b.game_hud_layers && a.hud_learn == b.hud_learn && a.record_diagnostics == b.record_diagnostics &&
           a.overlay_open == b.overlay_open;
}

struct FramesSnapshot {
    std::uint64_t presents, finishes, span, interval;
};
FramesSnapshot frames_snapshot() {
    return {g_frames.presents.load(std::memory_order_relaxed), g_frames.finishes.load(std::memory_order_relaxed),
            g_frames.span.load(std::memory_order_relaxed), g_frames.interval.load(std::memory_order_relaxed)};
}

// What one Scope costs on this machine: an empty timed Scope, light and heavy, measured with the real code path on this thread
// (its own slot, never written to the files). total: the whole cost a call adds; inside: what of it lands inside the measured span.
struct Calibration {
    double light_total_ns = 0, light_inside_ns = 0, heavy_total_ns = 0, heavy_inside_ns = 0, ticks_per_us = 0;
};
Calibration calibrate() {
    Calibration cal;
    static ThreadSlot mine;  // (not one of g_slots: never reported)
    ThreadState saved = tl_state;
    tl_state = ThreadState{&mine, 0, 0, 0};
    const bool timing = g_timing.exchange(true);
    const std::uint64_t q0 = qpc(), t0 = __rdtsc();
    constexpr int kLight = 200000, kHeavy = 20000;
    std::uint64_t a = __rdtsc();
    for (int i = 0; i < kLight; ++i) { Scope s(kOther); }
    std::uint64_t b = __rdtsc();
    const std::uint64_t light_ticks = b - a;
    a = __rdtsc();
    for (int i = 0; i < kHeavy; ++i) { Scope s(kPacingCap); }
    b = __rdtsc();
    const std::uint64_t heavy_ticks = b - a;
    // (and an empty loop's own ticks, taken off both)
    a = __rdtsc();
    for (volatile int i = 0; i < kLight; ++i) {}
    const std::uint64_t loop_ticks = __rdtsc() - a;
    Sleep(50);  // (a span long enough for the TSC rate)
    const std::uint64_t q1 = qpc(), t1 = __rdtsc();
    g_timing.store(timing);
    tl_state = saved;
    cal.ticks_per_us = double(t1 - t0) / (double(q1 - q0) * 1e6 / qpc_freq());
    const double tpn = cal.ticks_per_us / 1000.0;
    const double loop_per = double(loop_ticks) / kLight;
    cal.light_total_ns = std::max(0.0, double(light_ticks) / kLight - loop_per) / tpn;
    cal.heavy_total_ns = std::max(0.0, double(heavy_ticks) / kHeavy - loop_per) / tpn;
    cal.light_inside_ns = double(mine.c[kOther].excl.load()) / kLight / tpn;
    cal.heavy_inside_ns = double(mine.c[kPacingCap].excl.load()) / kHeavy / tpn;
    return cal;
}

void write_meta(const Writer& w, const Calibration& cal, std::uint64_t qpc_start) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, (w.dir + L"\\game_cost.json").c_str(), L"wb") || !f) return;
    std::fprintf(f, "{\n  \"tool\": \"game_cost\", \"version\": 1, \"pid\": %lu, \"mode\": \"%s\", \"window_ms\": %d,\n",
                 GetCurrentProcessId(), w.mode == 2 ? "ab" : "1", w.window_ms);
    std::fprintf(f, "  \"qpc_frequency\": %.0f, \"qpc_start\": %llu, \"ticks_per_us\": %.3f,\n", qpc_freq(),
                 static_cast<unsigned long long>(qpc_start), cal.ticks_per_us);
    std::fprintf(f, "  \"calibration\": {\"light_total_ns\": %.2f, \"light_inside_ns\": %.2f, \"heavy_total_ns\": %.2f, \"heavy_inside_ns\": %.2f},\n",
                 cal.light_total_ns, cal.light_inside_ns, cal.heavy_total_ns, cal.heavy_inside_ns);
    std::fprintf(f, "  \"note\": \"exclusive times: each tick under the innermost category; game_original is the game's own code inside a detour, not the add-on's; cycles_us and threads cpu_us assume the thread cycle counter runs at the TSC rate\",\n");
    std::fprintf(f, "  \"categories\": [\n");
    for (int i = 0; i < kCount; ++i)
        std::fprintf(f, "    {\"id\": %d, \"name\": \"%s\", \"group\": \"%s\", \"kind\": \"%s\", \"hook\": \"%s\", \"heavy\": %s}%s\n", i, kInfo[i].name,
                     kInfo[i].group, kind_name(kInfo[i].kind), hook_name(kInfo[i].hook), kInfo[i].heavy ? "true" : "false",
                     i + 1 < kCount ? "," : "");
    std::fprintf(f, "  ]\n}\n");
    std::fclose(f);
}

void run(Writer* w) {
    const Calibration cal = calibrate();
    FILE* windows = nullptr;
    FILE* costs = nullptr;
    FILE* threads = nullptr;
    _wfopen_s(&windows, (w->dir + L"\\game_cost_windows.csv").c_str(), L"wb");
    _wfopen_s(&costs, (w->dir + L"\\game_cost.csv").c_str(), L"wb");
    _wfopen_s(&threads, (w->dir + L"\\game_cost_threads.csv").c_str(), L"wb");
    if (!windows || !costs || !threads) {
        if (windows) std::fclose(windows);
        if (costs) std::fclose(costs);
        if (threads) std::fclose(threads);
        g_timing.store(false);
        return;
    }
    std::fprintf(windows, "window,qpc0,qpc1,timed,settings_changed,valid,enabled,show_original,dev_off,frame_cap,predict_camera,warp_engine,"
                          "game_hud_layers,hud_learn,record_diagnostics,overlay_open,presents,finishes,present_span_us,frame_interval_us,"
                          "frame_interval_max_us,ticks_per_us\n");
    std::fprintf(costs, "window,tid,present_thread,cat,calls,excl_us,incl_us,cycles_us\n");
    std::fprintf(threads, "window,tid,present_thread,cpu_us\n");

    static SlotSnapshot before[kMaxSlots], after[kMaxSlots];
    HANDLE handles[kMaxSlots] = {};
    std::uint32_t handle_tid[kMaxSlots] = {};
    std::uint64_t cpu_before[kMaxSlots] = {};
    const auto thread_cpu = [&](int i, std::uint32_t tid) -> std::uint64_t {
        if (handle_tid[i] != tid) {
            if (handles[i]) CloseHandle(handles[i]);
            handles[i] = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid);
            handle_tid[i] = tid;
            cpu_before[i] = 0;
        }
        ULONG64 c = 0;
        if (handles[i]) QueryThreadCycleTime(handles[i], &c);
        return c;
    };

    std::uint64_t window = 0;
    g_timing.store(window_timed(w->mode, window));
    std::uint64_t q0 = qpc(), t0 = __rdtsc();
    write_meta(*w, cal, q0);
    for (int i = 0; i < kMaxSlots; ++i) {
        snapshot(g_slots[i], before[i]);
        const std::uint32_t tid = g_slots[i].tid.load();
        if (tid && tid != ~0u) cpu_before[i] = thread_cpu(i, tid);
    }
    FramesSnapshot f0 = frames_snapshot();
    SettingsView s0;
    read_settings(w->reader, s0);
    int since_flush = 0;
    for (;;) {
        const bool stopping = WaitForSingleObject(w->stop_event, DWORD(w->window_ms)) == WAIT_OBJECT_0;
        const bool timed = window_timed(w->mode, window);
        // (the next window's timing switched first: a Scope open across the switch is counted whole in the window it ends in)
        g_timing.store(!stopping && window_timed(w->mode, window + 1));
        const std::uint64_t q1 = qpc(), t1 = __rdtsc();
        const double us = double(q1 - q0) * 1e6 / qpc_freq();
        const double tpu = us > 0 ? double(t1 - t0) / us : cal.ticks_per_us;
        const FramesSnapshot f1 = frames_snapshot();
        const std::uint64_t max_interval = g_frames.interval_max.exchange(0, std::memory_order_relaxed);
        SettingsView s1;
        read_settings(w->reader, s1);
        std::fprintf(windows, "%llu,%llu,%llu,%d,%d,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%llu,%llu,%.1f,%.1f,%.1f,%.3f\n",
                     static_cast<unsigned long long>(window), static_cast<unsigned long long>(q0), static_cast<unsigned long long>(q1),
                     timed ? 1 : 0, same(s0, s1) ? 0 : 1, s1.valid, s1.enabled, s1.show_original, s1.dev_off, s1.frame_cap,
                     s1.predict_camera, s1.warp_engine, s1.game_hud_layers, s1.hud_learn, s1.record_diagnostics, s1.overlay_open,
                     static_cast<unsigned long long>(f1.presents - f0.presents), static_cast<unsigned long long>(f1.finishes - f0.finishes),
                     double(f1.span - f0.span) / tpu, double(f1.interval - f0.interval) / tpu, double(max_interval) / tpu, tpu);
        const std::uint32_t present_tid = g_frames.present_tid.load(std::memory_order_relaxed);
        for (int i = 0; i < kMaxSlots; ++i) {
            const std::uint32_t tid = g_slots[i].tid.load();
            if (!tid) continue;
            snapshot(g_slots[i], after[i]);
            write_rows(costs, window, tid, tid == present_tid, before[i], after[i], tpu);
            before[i] = after[i];
            if (tid != ~0u) {
                const std::uint64_t c = thread_cpu(i, tid);
                if (cpu_before[i] && c >= cpu_before[i])
                    std::fprintf(threads, "%llu,%u,%d,%.1f\n", static_cast<unsigned long long>(window), tid, tid == present_tid ? 1 : 0,
                                 double(c - cpu_before[i]) / tpu);
                cpu_before[i] = c;
            }
        }
        if (++since_flush >= 8 || stopping) {
            std::fflush(windows); std::fflush(costs); std::fflush(threads);
            since_flush = 0;
        }
        if (stopping) break;
        ++window;
        q0 = q1; t0 = t1; f0 = f1; s0 = s1;
    }
    for (HANDLE h : handles) if (h) CloseHandle(h);
    std::fclose(windows); std::fclose(costs); std::fclose(threads);
}

}  // namespace

const char* kind_name(Kind k) {
    switch (k) {
        case Kind::kCompute: return "compute";
        case Kind::kDriver: return "driver";
        case Kind::kWait: return "wait";
        case Kind::kGame: return "game";
    }
    return "?";
}
const char* hook_name(Hook h) {
    switch (h) {
        case Hook::kPresent: return "present";
        case Hook::kDraw: return "draw";
        case Hook::kEngine: return "engine";
        case Hook::kResource: return "resource";
        case Hook::kInner: return "inner";
    }
    return "?";
}

ThreadSlot* claim_slot() {
    const int i = g_slot_count.fetch_add(1, std::memory_order_relaxed);
    if (i >= kMaxSlots - 1) {
        ThreadSlot& last = g_slots[kMaxSlots - 1];
        last.shared = true;
        last.tid.store(~0u);
        return &last;
    }
    g_slots[i].tid.store(GetCurrentThreadId());
    return &g_slots[i];
}

std::uint64_t thread_cycles() {
    ULONG64 c = 0;
    QueryThreadCycleTime(GetCurrentThread(), &c);
    return c;
}

Frames& frames() { return g_frames; }

void mark_present() {
    if (!g_marks.load(std::memory_order_relaxed)) return;
    Frames& f = g_frames;
    const std::uint64_t now = __rdtsc();
    if (f.last_present && now > f.last_present) {
        const std::uint64_t dt = now - f.last_present;
        f.interval.store(f.interval.load(std::memory_order_relaxed) + dt, std::memory_order_relaxed);
        if (dt > f.interval_max.load(std::memory_order_relaxed)) f.interval_max.store(dt, std::memory_order_relaxed);
    }
    f.last_present = now;
    f.open_present = now;
    f.presents.store(f.presents.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    f.present_tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
}

void mark_finish_present() {
    if (!g_marks.load(std::memory_order_relaxed)) return;
    Frames& f = g_frames;
    if (!f.open_present) return;
    const std::uint64_t now = __rdtsc();
    if (now > f.open_present) f.span.store(f.span.load(std::memory_order_relaxed) + (now - f.open_present), std::memory_order_relaxed);
    f.open_present = 0;
    f.finishes.store(f.finishes.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

int parse_mode(const wchar_t* v) {
    if (!v || !v[0]) return 0;
    if ((v[0] == L'a' || v[0] == L'A') && (v[1] == L'b' || v[1] == L'B') && !v[2]) return 2;
    if (v[0] == L'1' && !v[1]) return 1;
    return 0;
}

void snapshot(const ThreadSlot& s, SlotSnapshot& out) {
    for (int c = 0; c < kCount; ++c) {
        out.calls[c] = s.c[c].calls.load(std::memory_order_relaxed);
        out.excl[c] = s.c[c].excl.load(std::memory_order_relaxed);
        out.incl[c] = s.c[c].incl.load(std::memory_order_relaxed);
        out.cycles[c] = s.c[c].cycles.load(std::memory_order_relaxed);
    }
    for (int h = 0; h < kHooks; ++h) {
        out.root_calls[h] = s.root[h].calls.load(std::memory_order_relaxed);
        out.root_excl[h] = s.root[h].excl.load(std::memory_order_relaxed);
    }
}

int write_rows(std::FILE* f, std::uint64_t window, std::uint32_t tid, bool present_thread, const SlotSnapshot& a, const SlotSnapshot& b,
               double ticks_per_us) {
    int rows = 0;
    const double k = ticks_per_us > 0 ? 1.0 / ticks_per_us : 0.0;
    for (int c = 0; c < kCount; ++c) {
        if (b.calls[c] <= a.calls[c]) continue;
        std::fprintf(f, "%llu,%u,%d,%s,%llu,%.2f,%.2f,%.2f\n", static_cast<unsigned long long>(window), tid, present_thread ? 1 : 0,
                     kInfo[c].name, static_cast<unsigned long long>(b.calls[c] - a.calls[c]), double(b.excl[c] - a.excl[c]) * k,
                     double(b.incl[c] - a.incl[c]) * k, double(b.cycles[c] - a.cycles[c]) * k);
        ++rows;
    }
    // (by the outermost hook: "@present", "@draw", ... - the add-on's time under each, its own categories only)
    for (int h = 0; h < kHooks; ++h) {
        if (b.root_calls[h] <= a.root_calls[h] && b.root_excl[h] <= a.root_excl[h]) continue;
        std::fprintf(f, "%llu,%u,%d,@%s,%llu,%.2f,%.2f,0.00\n", static_cast<unsigned long long>(window), tid, present_thread ? 1 : 0,
                     hook_name(static_cast<Hook>(h)), static_cast<unsigned long long>(b.root_calls[h] - a.root_calls[h]),
                     double(b.root_excl[h] - a.root_excl[h]) * k, double(b.root_excl[h] - a.root_excl[h]) * k);
        ++rows;
    }
    return rows;
}

bool start(const std::wstring& logs_dir, SettingsReader reader) {
    if (g_writer) return true;
    wchar_t v[8] = {};
    const DWORD n = GetEnvironmentVariableW(L"FW_GAME_COST", v, 8);
    const int mode = n > 0 && n < 8 ? parse_mode(v) : 0;
    if (!mode) return false;
    auto* w = new Writer;
    w->dir = logs_dir;
    w->reader = reader;
    w->mode = mode;
    wchar_t ms[8] = {};
    const DWORD m = GetEnvironmentVariableW(L"FW_GAME_COST_MS", ms, 8);
    if (m > 0 && m < 8) w->window_ms = std::clamp(_wtoi(ms), 50, 5000);
    w->stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!w->stop_event) { delete w; return false; }
    CreateDirectoryW(logs_dir.c_str(), nullptr);
    g_marks.store(true);
    w->thread = std::thread(run, w);
    g_writer = w;
    return true;
}

void stop() {
    Writer* w = g_writer;
    if (!w) return;
    g_writer = nullptr;
    SetEvent(w->stop_event);
    if (w->thread.joinable()) w->thread.join();
    g_timing.store(false);
    g_marks.store(false);
    CloseHandle(w->stop_event);
    delete w;
}

}  // namespace fw::game_cost
