// fw_bench (development, E027): a repeatable in-game measurement of what XPAR costs.
//
// It attaches to a running game's FrameWarp shared memory, waits until the player presses F7 in game, then for each configuration
// of its plan: switches XPAR through the shared settings (enabled, show_original, dev_features_off - none of them saved by the
// add-on), lets it settle with the mouse still, and plays one fixed camera routine with injected relative mouse moves (net zero:
// the view comes back where it was). Meanwhile it records every game present from the add-on's event ring and each process's GPU
// use (PDH "GPU Engine" counters). The settings found at the start are put back at the end, on F8 and on Ctrl+C.
//
// Output (--out, a new folder): timeline.csv (config, phase, qpc span), presents.csv (each game present's qpc), gpu.csv (per
// process and engine type, % every 500 ms), meta.json. Analysis: Research/evaluation/bench_report.py, with the presenter's own
// logs (outputs.csv, presenter.log) of the same session, matched by QPC.
//
// Usage: fw_bench [--exe AnomalyDX11AVX.exe] [--plan quick|features|all] [--out <folder>] [--repeat N]
#include "shared/protocol.hpp"
#include <pdh.h>
#include <pdhmsg.h>
#include <tlhelp32.h>
#include <timeapi.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "pdh.lib")
#pragma comment(lib, "winmm.lib")

namespace {

using fw::Shared;

struct Config {
    const char* name;
    std::uint32_t enabled, show_original, dev_off;
};
// (the configurations: XPAR off, the warp off with the intake on, everything on, and each picture category off on its own)
const Config kOff{"xpar_off", 0, 0, 0}, kWarpOff{"warp_off_intake_on", 1, 1, 0}, kOn{"all_on", 1, 0, 0};
const std::vector<Config> kFeatures = {
    {"off_continuous_warp", 1, 0, fw::kDevTether},     {"off_no_stretch", 1, 0, fw::kDevTetherDither},
    {"off_background_memory", 1, 0, fw::kDevMemory},   {"off_between_frames", 1, 0, fw::kDevBetween},
    {"off_carried_weapon", 1, 0, fw::kDevCarried},     {"off_hud_still", 1, 0, fw::kDevHud},
    {"off_dithered_edges", 1, 0, fw::kDevEdges},       {"off_blend_near_movers", 1, 0, fw::kDevBlendNear},
};

// One camera routine: phases of a constant yaw speed (mouse counts per ms) or stillness. Net zero over the routine.
struct Phase {
    const char* name;
    int ms;
    double counts_per_ms;
};
std::vector<Phase> routine() {
    std::vector<Phase> r = {{"still", 4000, 0}, {"slow_right", 2000, 1}, {"slow_left", 2000, -1}, {"medium_right", 1500, 4},
                            {"medium_left", 1500, -4}};
    for (int i = 0; i < 6; ++i) {
        r.push_back({"flick_right", 150, 15}); r.push_back({"flick_stop", 350, 0});
        r.push_back({"flick_left", 150, -15}); r.push_back({"flick_stop", 350, 0});
    }
    r.push_back({"fast_right", 1000, 8}); r.push_back({"fast_left", 1000, -8}); r.push_back({"still", 3000, 0});
    return r;
}

std::atomic<bool> g_stop{false};
Shared* g_sh = nullptr;
fw::Settings g_saved{};
bool g_saved_set = false;

void set_u32(std::uint32_t& field, std::uint32_t v) { InterlockedExchange(reinterpret_cast<volatile LONG*>(&field), LONG(v)); }
void apply(const Config& c) {
    set_u32(g_sh->settings.dev_features_off, c.dev_off);
    set_u32(g_sh->settings.show_original, c.show_original);
    set_u32(g_sh->settings.enabled, c.enabled);
}
void restore() {
    if (!g_sh || !g_saved_set) return;
    apply({"restore", g_saved.enabled, g_saved.show_original, g_saved.dev_features_off});
    g_saved_set = false;
    std::printf("settings restored (enabled %u, show original %u, feature test %u)\n", g_saved.enabled, g_saved.show_original,
                g_saved.dev_features_off);
}
BOOL WINAPI on_ctrl(DWORD) { g_stop = true; return TRUE; }

DWORD find_pid(const std::wstring& exe) {
    DWORD pid = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W e{sizeof(e)};
    for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e))
        if (_wcsicmp(e.szExeFile, exe.c_str()) == 0) pid = e.th32ProcessID;
    CloseHandle(snap);
    return pid;
}

double qpc_freq() { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return double(f.QuadPart); }

bool key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

// Why the routine must stop now (nullptr: go on).
const char* interrupted(HWND game) {
    if (g_stop) return "stopped (Ctrl+C)";
    if (key(VK_F8)) return "aborted (F8)";
    if (GetForegroundWindow() != game) return "the game lost focus";
    if (g_sh->overlay_open) return "the ReShade menu was opened";
    return nullptr;
}

void move(int dx) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = dx;
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    SendInput(1, &in, sizeof(in));
}

// Records the add-on's game presents and the GPU use while the routine runs (its own thread).
struct Recorder {
    FILE* presents = nullptr;
    FILE* gpu = nullptr;
    DWORD game_pid = 0;
    std::thread th;
    std::atomic<bool> run{true};
    LONG64 next = 0;
    std::uint64_t lost = 0;

    void events() {
        const LONG64 count = g_sh->timeline_count;
        if (count - next > fw::kTimeline) { lost += std::uint64_t(count - next - fw::kTimeline); next = count - fw::kTimeline; }
        for (; next < count; ++next) {
            const auto& e = g_sh->timeline[next % fw::kTimeline];
            if (e.kind == fw::kEvPresent) std::fprintf(presents, "%lld,%llu\n", static_cast<long long>(e.qpc), static_cast<unsigned long long>(e.frame));
        }
    }
    void start() {
        next = g_sh->timeline_count;
        th = std::thread([this] {
            PDH_HQUERY q = nullptr;
            PDH_HCOUNTER c = nullptr;
            const bool pdh = PdhOpenQueryW(nullptr, 0, &q) == ERROR_SUCCESS &&
                             PdhAddEnglishCounterW(q, L"\\GPU Engine(*)\\Utilization Percentage", 0, &c) == ERROR_SUCCESS &&
                             PdhCollectQueryData(q) == ERROR_SUCCESS;
            if (!pdh) std::printf("note: GPU engine counters unavailable - gpu.csv stays empty\n");
            std::int64_t last_gpu = fw::qpc_now();
            const double freq = qpc_freq();
            std::vector<unsigned char> buf;
            while (run) {
                events();
                const std::int64_t now = fw::qpc_now();
                if (pdh && double(now - last_gpu) / freq >= 0.5) {
                    last_gpu = now;
                    PdhCollectQueryData(q);
                    DWORD size = 0, n = 0;
                    if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &size, &n, nullptr) == PDH_MORE_DATA) {
                        buf.resize(size);
                        auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
                        if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &size, &n, items) == ERROR_SUCCESS) {
                            const DWORD presenter = DWORD(g_sh->presenter.pid);
                            std::map<std::pair<std::string, std::string>, double> sum;  // (who, engine type) -> %
                            for (DWORD i = 0; i < n; ++i) {
                                const std::wstring name = items[i].szName;
                                const auto p = name.find(L"pid_"), t = name.find(L"engtype_");
                                if (p == std::wstring::npos || t == std::wstring::npos) continue;
                                const DWORD pid = DWORD(_wtoi(name.c_str() + p + 4));
                                const char* who = pid == game_pid ? "game" : pid == presenter && presenter ? "presenter" : nullptr;
                                if (!who) continue;
                                std::string type;
                                for (const wchar_t ch : name.substr(t + 8)) type += char(ch);
                                sum[{who, type}] += items[i].FmtValue.doubleValue;
                            }
                            for (const auto& [k, v] : sum) std::fprintf(gpu, "%lld,%s,%s,%.2f\n", static_cast<long long>(now), k.first.c_str(), k.second.c_str(), v);
                        }
                    }
                }
                Sleep(10);
            }
            events();
            if (q) PdhCloseQuery(q);
        });
    }
    void stop() { run = false; if (th.joinable()) th.join(); }
};

}  // namespace

int wmain(int argc, wchar_t** argv) {
    std::wstring exe = L"AnomalyDX11AVX.exe", plan = L"all", out;
    int repeat = 1;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::wstring a = argv[i];
        if (a == L"--exe") exe = argv[i + 1];
        else if (a == L"--plan") plan = argv[i + 1];
        else if (a == L"--out") out = argv[i + 1];
        else if (a == L"--repeat") repeat = std::max(1, _wtoi(argv[i + 1]));
    }
    if (out.empty()) { std::printf("--out <new folder> is required\n"); return 1; }
    std::vector<Config> configs;
    for (int r = 0; r < repeat; ++r) {
        if (plan == L"quick" || plan == L"all") for (const Config& c : {kOff, kWarpOff, kOn, kOn, kWarpOff, kOff}) configs.push_back(c);
        if (plan == L"features" || plan == L"all") {
            configs.push_back(kOn);
            for (const Config& c : kFeatures) configs.push_back(c);
            configs.push_back(kOn);
        }
    }
    if (configs.empty()) { std::printf("unknown plan\n"); return 1; }
    const auto phases = routine();
    int routine_ms = 0;
    for (const auto& p : phases) routine_ms += p.ms;
    constexpr int kSettleMs = 3000;
    std::printf("plan: %zu configurations x (%.0f s settle + %.0f s routine) = about %.1f min\n", configs.size(), kSettleMs / 1000.0,
                routine_ms / 1000.0, configs.size() * (kSettleMs + routine_ms) / 60000.0);

    std::printf("waiting for %ls...\n", exe.c_str());
    DWORD pid = 0;
    HANDLE map = nullptr;
    SetConsoleCtrlHandler(on_ctrl, TRUE);
    while (!g_stop && !map) {
        pid = find_pid(exe);
        if (pid) map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, fw::map_name(pid).c_str());
        if (!map) Sleep(1000);
    }
    if (!map) return 1;
    g_sh = static_cast<Shared*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared)));
    if (!g_sh || g_sh->magic != fw::kMagic || g_sh->version != fw::kVersion) {
        std::printf("FrameWarp shared memory not usable (magic %08x, protocol %u, this tool %u)\n", g_sh ? g_sh->magic : 0,
                    g_sh ? g_sh->version : 0, fw::kVersion);
        return 1;
    }
    const HWND game = reinterpret_cast<HWND>(g_sh->game_hwnd);
    std::printf("attached to pid %lu. In game, stand somewhere open, close the ReShade menu, then press F7.\n"
                "Do not touch the mouse or keyboard until it says done. F8 aborts.\n", pid);
    while (!g_stop && !(key(VK_F7) && GetForegroundWindow() == game)) Sleep(20);
    if (g_stop) return 1;
    while (key(VK_F7)) Sleep(20);

    if (!CreateDirectoryW(out.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) { std::printf("cannot create --out\n"); return 1; }
    auto open = [&](const wchar_t* name, const char* header) {
        FILE* f = nullptr;
        _wfopen_s(&f, (out + L"\\" + name).c_str(), L"w");
        if (f) std::fprintf(f, "%s\n", header);
        return f;
    };
    FILE* timeline = open(L"timeline.csv", "config_index,config,enabled,show_original,dev_off,phase,qpc_start,qpc_end,counts");
    Recorder rec;
    rec.presents = open(L"presents.csv", "qpc,frame");
    rec.gpu = open(L"gpu.csv", "qpc,who,engtype,percent");
    rec.game_pid = pid;
    if (!timeline || !rec.presents || !rec.gpu) { std::printf("cannot write to --out\n"); return 1; }

    g_saved = g_sh->settings;
    g_saved_set = true;
    timeBeginPeriod(1);
    rec.start();
    const double freq = qpc_freq();
    const std::int64_t t_begin = fw::qpc_now();
    const char* why = nullptr;
    long long injected_total = 0;
    for (std::size_t ci = 0; ci < configs.size() && !why; ++ci) {
        const Config& c = configs[ci];
        std::printf("[%zu/%zu] %s\n", ci + 1, configs.size(), c.name);
        apply(c);
        auto row = [&](const char* phase, std::int64_t a, std::int64_t b, long long counts) {
            std::fprintf(timeline, "%zu,%s,%u,%u,%u,%s,%lld,%lld,%lld\n", ci, c.name, c.enabled, c.show_original, c.dev_off, phase,
                         static_cast<long long>(a), static_cast<long long>(b), counts);
        };
        const std::int64_t s0 = fw::qpc_now();
        while (!why && double(fw::qpc_now() - s0) / freq * 1000.0 < kSettleMs) { why = interrupted(game); Sleep(5); }
        row("settle", s0, fw::qpc_now(), 0);
        for (const Phase& p : phases) {
            if (why) break;
            const std::int64_t p0 = fw::qpc_now();
            long long sent = 0;
            for (;;) {
                const double ms = double(fw::qpc_now() - p0) / freq * 1000.0;
                const long long due = std::llround(p.counts_per_ms * std::min(ms, double(p.ms)));
                if (due != sent) { move(int(due - sent)); sent = due; }
                if (ms >= p.ms) break;
                if ((why = interrupted(game)) != nullptr) break;
                Sleep(1);
            }
            injected_total += sent;
            row(p.name, p0, fw::qpc_now(), sent);
        }
        std::fflush(timeline);
    }
    // (an aborted routine: what was turned put back, so the view returns where it was)
    if (injected_total != 0 && GetForegroundWindow() == game) move(int(-injected_total));
    rec.stop();
    timeEndPeriod(1);
    restore();
    FILE* meta = nullptr;
    _wfopen_s(&meta, (out + L"\\meta.json").c_str(), L"w");
    if (meta) {
        std::fprintf(meta, "{\n  \"tool\": \"fw_bench\", \"protocol\": %u, \"game_pid\": %lu, \"plan\": \"%ls\", \"repeat\": %d,\n"
                           "  \"qpc_frequency\": %.0f, \"qpc_begin\": %lld, \"qpc_end\": %lld, \"routine_ms\": %d, \"settle_ms\": %d,\n"
                           "  \"configs\": %zu, \"completed\": %s, \"stopped_because\": \"%s\", \"present_events_lost\": %llu,\n"
                           "  \"backbuffer\": [%u, %u]\n}\n",
                     fw::kVersion, pid, plan.c_str(), repeat, freq, static_cast<long long>(t_begin), static_cast<long long>(fw::qpc_now()),
                     routine_ms, kSettleMs, configs.size(), why ? "false" : "true", why ? why : "", static_cast<unsigned long long>(rec.lost),
                     g_sh->backbuffer_width, g_sh->backbuffer_height);
        std::fclose(meta);
    }
    std::fclose(timeline); std::fclose(rec.presents); std::fclose(rec.gpu);
    std::printf(why ? "stopped: %s - partial results kept\n" : "done%s\n", why ? why : "");
    return why ? 2 : 0;
}
