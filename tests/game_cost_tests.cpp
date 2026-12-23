// The game-thread cost recorder (src/addon/game_cost.hpp, E028): exclusive accounting without double counting, the game's own
// code kept apart, one slot per thread and a shared one beyond, nothing recorded while off, no allocation while timing, the
// files' rows, and the writer's windows end to end (FW_GAME_COST=ab, alternating timed and untimed windows).
#include "addon/game_cost.hpp"
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <thread>
#include <vector>

static int failures = 0;
#define EXPECT(cond, msg) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } } while (0)

// (every allocation in this program counted: the timing must make none)
static std::atomic<long long> g_allocations{0};
void* operator new(std::size_t n) {
    ++g_allocations;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace gc = fw::game_cost;

namespace {

std::uint64_t qpc() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return std::uint64_t(q.QuadPart); }
void spin_us(double us) {
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    const std::uint64_t end = qpc() + std::uint64_t(us * 1e-6 * double(f.QuadPart));
    while (qpc() < end) YieldProcessor();
}

// The core with explicit timestamps: a present hook [100, 1100] holding a copy [300, 700] and the game's own code [800, 900].
void exclusive_accounting() {
    gc::ThreadSlot slot;
    gc::ThreadState t{&slot, 0, 0, 0};
    gc::Frame outer, copy, game;
    gc::open(t, outer, gc::kPresentAddon, 100, 50);
    gc::open(t, copy, gc::kDriverCopy, 300);
    gc::close(t, copy, 700);
    gc::open(t, game, gc::kGameOriginal, 800);
    gc::close(t, game, 900);
    gc::close(t, outer, 1100, 250);
    const auto& o = slot.c[gc::kPresentAddon];
    EXPECT(o.calls == 1 && o.incl == 1000 && o.excl == 500, "the present hook's own ticks exclude what ran inside it");
    EXPECT(slot.c[gc::kDriverCopy].excl == 400 && slot.c[gc::kDriverCopy].incl == 400, "the copy keeps its own ticks");
    EXPECT(slot.c[gc::kGameOriginal].excl == 100, "the game's code inside a detour is its own category");
    EXPECT(o.excl + slot.c[gc::kDriverCopy].excl + slot.c[gc::kGameOriginal].excl == o.incl, "the exclusive ticks add up to the outer span exactly");
    EXPECT(o.cycles == 200, "a heavy category records the thread's cycles over its span");
    EXPECT(slot.c[gc::kDriverCopy].cycles == 0, "a light one does not");
    EXPECT(t.child == 1000, "the depth-0 total is left for a parent there is none of");
    EXPECT(t.depth == 0, "every Scope closed");
    const auto& present = slot.root[int(gc::Hook::kPresent)];
    EXPECT(present.calls == 1 && present.excl == 900, "under the Present hook: the add-on's 900 ticks, not the game's 100");

    // three deep, then a sibling at depth 0: nothing carried from the first
    gc::Frame a, b, c, d;
    gc::open(t, a, gc::kAdapterEvents, 2000);
    gc::open(t, b, gc::kWeaponReplay, 2010);
    gc::open(t, c, gc::kDriverPass, 2020);
    gc::close(t, c, 2070);
    gc::close(t, b, 2100);
    gc::close(t, a, 2200);
    gc::open(t, d, gc::kAdapterEvents, 3000);
    gc::close(t, d, 3010);
    EXPECT(slot.c[gc::kAdapterEvents].calls == 2 && slot.c[gc::kAdapterEvents].excl == 110 + 10, "the adapter's own ticks, both calls");
    EXPECT(slot.c[gc::kWeaponReplay].excl == 40 && slot.c[gc::kDriverPass].excl == 50, "each level its own share");
    // a heavy Scope's cycle reads [4000, 4010] and [4090, 4100] around its span [4010, 4090]: the parent leaves out all 100 ticks
    gc::Frame p, h;
    gc::open(t, p, gc::kAdapterEvents, 3900);
    gc::open(t, h, gc::kDriverSignal, 4010, 7);
    h.outer0 = 4000;
    gc::close(t, h, 4090, 57, 4100);
    gc::close(t, p, 4200);
    EXPECT(slot.c[gc::kDriverSignal].excl == 80 && slot.c[gc::kDriverSignal].cycles == 50, "the heavy Scope's own span and cycles");
    EXPECT(slot.c[gc::kAdapterEvents].excl == 120 + 200, "its parent without the child's reads");
    const auto& draw = slot.root[int(gc::Hook::kDraw)];
    EXPECT(draw.calls == 3 && draw.excl == 210 + 280, "under draw events: the outer calls, with what ran inside them");
    EXPECT(slot.root[int(gc::Hook::kInner)].calls == 0, "nothing counted as an outermost inner Scope");
}

void off_records_nothing() {
    gc::g_timing.store(false);
    { gc::Scope s(gc::kPresentAddon); spin_us(50); }
    EXPECT(gc::tl_state.slot == nullptr, "with the timing off a Scope claims no slot");
}

int add(int x, int y) { return x + y; }
void bump(int& v) { ++v; }

void real_scopes() {
    gc::g_timing.store(true);
    { gc::Scope warm(gc::kOther); }
    gc::ThreadSlot* slot = gc::tl_state.slot;
    EXPECT(slot != nullptr && slot->tid == GetCurrentThreadId(), "the first timed Scope claims this thread's slot");
    if (!slot) return;
    gc::SlotSnapshot s0, s1;
    gc::snapshot(*slot, s0);
    {
        gc::Scope outer(gc::kPresentAdapter);
        spin_us(800);
        {
            gc::Scope inner(gc::kWeaponPresent);
            spin_us(400);
        }
    }
    gc::snapshot(*slot, s1);
    const auto excl = [&](gc::Cat c) { return s1.excl[c] - s0.excl[c]; };
    const auto incl = [&](gc::Cat c) { return s1.incl[c] - s0.incl[c]; };
    EXPECT(excl(gc::kPresentAdapter) + excl(gc::kWeaponPresent) == incl(gc::kPresentAdapter), "real scopes: exclusive ticks add up exactly");
    EXPECT(incl(gc::kWeaponPresent) < incl(gc::kPresentAdapter) && excl(gc::kWeaponPresent) > 0, "real scopes: the inner span inside the outer");
    EXPECT(s1.cycles[gc::kPresentAdapter] > s0.cycles[gc::kPresentAdapter], "a heavy category's cycles (the thread ran while spinning)");

    // wrapped free functions: values and references passed through, the calls counted
    gc::snapshot(*slot, s0);
    int v = 1;
    EXPECT(FW_TIMED(kOther, add)(2, 3) == 5, "a wrapped function returns its value");
    FW_TIMED(kOther, bump)(v);
    EXPECT(v == 2, "a wrapped function gets its reference");
    EXPECT(FW_TIMED(kOther, add) == FW_TIMED(kOther, add), "the same expression names the same function (register = unregister)");
    gc::snapshot(*slot, s1);
    EXPECT(s1.calls[gc::kOther] - s0.calls[gc::kOther] == 2, "the wrapped calls counted");

    // no allocation while timing
    const long long before = g_allocations.load();
    for (int i = 0; i < 20000; ++i) {
        gc::Scope a(gc::kAdapterEvents);
        gc::Scope b(gc::kWeaponReplay);
        FW_TIMED(kHudLayerEvents, add)(i, 1);
    }
    gc::mark_present();
    gc::mark_finish_present();
    EXPECT(g_allocations.load() == before, "timing allocates nothing");
}

void threads_and_overflow() {
    gc::g_timing.store(true);
    // each thread its own slot (its own id); beyond the slots, one shared slot whose counts are added, never lost
    constexpr int kThreads = 80;
    std::vector<std::uint32_t> slot_tid(kThreads);
    for (int i = 0; i < kThreads; ++i) {
        std::thread th([&, i] {
            for (int k = 0; k < 10; ++k) { gc::Scope s(gc::kShaderScan); }
            slot_tid[i] = gc::tl_state.slot ? gc::tl_state.slot->tid.load() : 0;
        });
        th.join();
    }
    // (sum over every slot: claimed slots are the first ones, the shared one is the last)
    std::uint64_t calls = 0;
    int own = 0, shared = 0;
    for (int i = 0; i < kThreads; ++i) {
        if (slot_tid[i] == ~0u) ++shared;
        else if (slot_tid[i]) ++own;
    }
    // walk the slots through a Scope of this thread's: its slot's address is the base's neighbour - use the shared one via a thread
    gc::ThreadSlot* last = nullptr;
    std::thread finder([&] { gc::Scope s(gc::kShaderScan); last = gc::tl_state.slot; });
    finder.join();
    EXPECT(own > 0 && shared > 0 && own + shared == kThreads, "threads beyond the slots share the last one");
    EXPECT(last && last->shared && last->tid == ~0u, "the shared slot is marked");
    if (last) {
        gc::ThreadSlot* first = last - (gc::kMaxSlots - 1);
        for (int i = 0; i < gc::kMaxSlots; ++i) calls += first[i].c[gc::kShaderScan].calls.load();
    }
    EXPECT(calls == std::uint64_t(kThreads * 10 + 1), "no call lost across own and shared slots");
}

void modes_and_rows() {
    EXPECT(gc::parse_mode(L"1") == 1 && gc::parse_mode(L"ab") == 2 && gc::parse_mode(L"AB") == 2, "FW_GAME_COST values");
    EXPECT(gc::parse_mode(L"0") == 0 && gc::parse_mode(L"") == 0 && gc::parse_mode(L"yes") == 0 && gc::parse_mode(nullptr) == 0,
           "anything else is off");
    EXPECT(gc::window_timed(1, 0) && gc::window_timed(1, 7), "mode 1: every window timed");
    EXPECT(gc::window_timed(2, 0) && !gc::window_timed(2, 1) && gc::window_timed(2, 2), "mode ab: even windows timed");
    EXPECT(!gc::window_timed(0, 0), "off: none");

    gc::SlotSnapshot a{}, b{};
    b.calls[gc::kDriverCopy] = 3; b.excl[gc::kDriverCopy] = 2500; b.incl[gc::kDriverCopy] = 2500;
    a.calls[gc::kPacingCap] = 5; b.calls[gc::kPacingCap] = 7; a.excl[gc::kPacingCap] = 1000; b.excl[gc::kPacingCap] = 4000;
    a.incl[gc::kPacingCap] = 1000; b.incl[gc::kPacingCap] = 9000; b.cycles[gc::kPacingCap] = 1500;
    a.calls[gc::kOther] = b.calls[gc::kOther] = 9;  // (no new calls: no row)
    b.root_calls[int(gc::Hook::kPresent)] = 2; b.root_excl[int(gc::Hook::kPresent)] = 5500;
    char path[MAX_PATH] = {};
    char dir[MAX_PATH] = {};
    GetTempPathA(MAX_PATH, dir);
    GetTempFileNameA(dir, "fwc", 0, path);
    FILE* f = nullptr;
    fopen_s(&f, path, "w+");
    EXPECT(f != nullptr, "temp file");
    if (!f) return;
    const int rows = gc::write_rows(f, 12, 4242, true, a, b, 1000.0);
    std::fflush(f);
    std::rewind(f);
    char text[512] = {};
    const size_t n = std::fread(text, 1, sizeof(text) - 1, f);
    text[n] = 0;
    std::fclose(f);
    DeleteFileA(path);
    EXPECT(rows == 3, "a row for each category with calls in the window only, and each outermost hook");
    EXPECT(std::strcmp(text, "12,4242,1,pacing_cap,2,3.00,8.00,1.50\n12,4242,1,driver_copy,3,2.50,2.50,0.00\n12,4242,1,@present,2,5.50,5.50,0.00\n") == 0,
           "the rows' text");
    if (std::strstr(text, "pacing_cap") == nullptr) std::printf("got: %s\n", text);
}

std::string read_file(const std::wstring& p) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, p.c_str(), L"rb") || !f) return {};
    std::string s;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
    std::fclose(f);
    return s;
}
std::vector<std::string> lines_of(const std::string& s) {
    std::vector<std::string> out;
    size_t a = 0;
    while (a < s.size()) {
        const size_t b = s.find('\n', a);
        out.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos) break;
        a = b + 1;
    }
    return out;
}

void reader(gc::SettingsView& v) { v = {1, 1, 0, 0, 1, 2, 1, 1, 0, 0}; }

void writer_end_to_end() {
    SetEnvironmentVariableW(L"FW_GAME_COST", nullptr);
    EXPECT(!gc::start(L"C:\\nonexistent-fw", reader), "no FW_GAME_COST: nothing starts");
    wchar_t tmp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring dir = std::wstring(tmp) + L"fw_game_cost_test_" + std::to_wstring(GetCurrentProcessId());
    SetEnvironmentVariableW(L"FW_GAME_COST", L"ab");
    SetEnvironmentVariableW(L"FW_GAME_COST_MS", L"100");
    EXPECT(gc::start(dir, reader), "FW_GAME_COST=ab starts the writer");
    // a game loop: present, some work, finish_present, about 200 frames a second for 1.2 s
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    const std::uint64_t until = qpc() + std::uint64_t(1.2 * double(freq.QuadPart));
    while (qpc() < until) {
        gc::mark_present();
        {
            gc::Scope p(gc::kPresentAddon);
            { gc::Scope c(gc::kDriverCopy); spin_us(100); }
            spin_us(100);
        }
        gc::mark_finish_present();
        spin_us(4800);
    }
    gc::stop();
    SetEnvironmentVariableW(L"FW_GAME_COST", nullptr);
    SetEnvironmentVariableW(L"FW_GAME_COST_MS", nullptr);
    EXPECT(!gc::g_timing.load(), "stopped: the timing is off");

    const auto windows = lines_of(read_file(dir + L"\\game_cost_windows.csv"));
    const auto costs = lines_of(read_file(dir + L"\\game_cost.csv"));
    const auto threads = lines_of(read_file(dir + L"\\game_cost_threads.csv"));
    const std::string meta = read_file(dir + L"\\game_cost.json");
    EXPECT(windows.size() >= 8, "about a window every 100 ms");
    EXPECT(!costs.empty() && costs[0] == "window,tid,present_thread,cat,calls,excl_us,incl_us,cycles_us", "the costs' header");
    EXPECT(meta.find("\"mode\": \"ab\"") != std::string::npos && meta.find("\"driver_copy\"") != std::string::npos &&
           meta.find("\"light_total_ns\"") != std::string::npos, "the meta file: mode, categories, calibration");
    EXPECT(threads.size() >= 3, "the threads' CPU time");
    if (const size_t c = meta.find("\"calibration\""); c != std::string::npos)  // (for the record: what a Scope costs here)
        std::printf("%s\n", meta.substr(c, meta.find('\n', c) - c).c_str());
    // windows: timed alternates 1,0,1,...; presents in each; untimed windows carry no cost rows
    int timed = 0, untimed = 0, presents = 0;
    std::vector<int> timed_of;
    for (size_t i = 1; i < windows.size(); ++i) {
        unsigned long long w = 0, q0 = 0, q1 = 0, pres = 0;
        int t = -1, changed = -1;
        if (sscanf_s(windows[i].c_str(), "%llu,%llu,%llu,%d,%d", &w, &q0, &q1, &t, &changed) != 5) continue;
        timed_of.push_back(t);
        (t ? timed : untimed)++;
        EXPECT(windows[i].find(",1,1,0,0,1,2,0,1,1,0,0,") != std::string::npos,
               "settings columns retain the NVIDIA warp_engine value before the HUD flags");
        // presents: the 17th column
        int col = 0;
        size_t pos = 0;
        while (col < 16 && pos != std::string::npos) { pos = windows[i].find(',', pos); if (pos != std::string::npos) ++pos; ++col; }
        if (pos != std::string::npos) pres = std::strtoull(windows[i].c_str() + pos, nullptr, 10);
        presents += int(pres);
        EXPECT(q1 > q0 && changed == 0, "a window's span; the settings did not change");
        EXPECT(t == int(w % 2 == 0), "ab: even windows timed");
    }
    EXPECT(timed > 2 && untimed > 2, "both kinds of window");
    EXPECT(presents > 100, "the presents counted in every window");
    // (an untimed window holds at most the one Scope that was open when the timing switched off - counted where it ends)
    int over_in_untimed = 0, copy_rows = 0;
    for (size_t i = 1; i < costs.size(); ++i) {
        unsigned long long w = 0, calls = 0;
        unsigned tid = 0;
        int present = 0;
        char cat[64] = {};
        if (sscanf_s(costs[i].c_str(), "%llu,%u,%d,%63[^,],%llu", &w, &tid, &present, cat, unsigned(sizeof(cat)), &calls) != 5) continue;
        if (w < timed_of.size() && !timed_of[size_t(w)] && calls > 1) ++over_in_untimed;
        if (std::strcmp(cat, "driver_copy") == 0 && w < timed_of.size() && timed_of[size_t(w)]) ++copy_rows;
    }
    EXPECT(copy_rows >= timed - 1, "a copy row in (nearly) every timed window");
    EXPECT(over_in_untimed == 0, "nothing recorded in untimed windows beyond a Scope open at the switch");
    // (FW_GAME_COST_KEEP=1: the files kept, e.g. for the report's loader - Research/evaluation/game_cost_report.py)
    if (GetEnvironmentVariableW(L"FW_GAME_COST_KEEP", nullptr, 0)) {
        std::printf("kept: %ls\n", dir.c_str());
        return;
    }
    for (const wchar_t* name : {L"game_cost_windows.csv", L"game_cost.csv", L"game_cost_threads.csv", L"game_cost.json"})
        DeleteFileW((dir + L"\\" + name).c_str());
    RemoveDirectoryW(dir.c_str());
}

}  // namespace

int main() {
    exclusive_accounting();
    off_records_nothing();
    real_scopes();
    threads_and_overflow();
    modes_and_rows();
    writer_end_to_end();
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("game_cost: all passed\n");
    return 0;
}
