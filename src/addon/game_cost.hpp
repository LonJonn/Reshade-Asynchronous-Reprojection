#pragma once
// E028 (development, opt-in): what the add-on costs on the game's own threads, by category, for fw_bench's configurations.
//
// Off unless the game is started with FW_GAME_COST in its environment (1: every window timed; ab: timed and untimed windows
// alternate, the untimed ones the control for what the timing itself costs). Nothing is saved, no setting or protocol field
// changes, and the add-on behaves the same either way: every hook only gains a Scope, which with the timing off is one load and
// one branch.
//
// A Scope adds the time between its start and its end (TSC ticks) to its category, less what Scopes inside it took: each tick is
// counted once, under the innermost category it was spent in (exclusive time), so the categories add up to the add-on's whole
// time without nesting counting anything twice. The game's own code inside our detours (the engine function a hook passes on to,
// DLSS's evaluation) is its own category, kGameOriginal, reported apart and never counted as the add-on's. Categories marked
// heavy (present-level hooks and waits, a few calls a frame) also read the thread's cycle count, for how much of their wall time
// the thread actually ran (the rest it was blocked: in a wait, a driver call that blocks, or preempted).
//
// Counters live in one slot per thread, written only by that thread with plain atomic stores (no locked instructions, no
// allocation, no lock); a writer thread reads them every window and writes FrameWarp\logs\game_cost_*.csv. See game_cost.cpp for
// the files, and Research/evaluation/game_cost_report.py for the analysis against fw_bench's timeline.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <intrin.h>
#include <string>

namespace fw::game_cost {

enum Cat : std::uint8_t {
    // present-level hooks (the rest of each, after the categories inside it)
    kPresentAddon,
    kPresentAdapter,
    kPresentDepthChoice,
    kFinishPresent,
    kReshadePresent,
    kPresenterCheck,
    kOutputEffects,
    // pacing and the waits inside it
    kPacingCap,
    kPacingCeiling,
    kWaitSleep,
    kWaitGpuQueue,
    // frame intake on the game's thread
    kIntakePresent,
    kIntakeSignal,
    kIntakeTags,
    kUpscalerHook,
    kTagEvents,
    // Direct3D calls the add-on makes on the game's context (copies, its own compute passes, fence signals and flushes)
    kDriverCopy,
    kDriverPass,
    kDriverSignal,
    // weapon / viewmodel mask
    kWeaponReplay,
    kWeaponPresent,
    kWeaponIntake,
    // HUD
    kHudLayerEvents,
    kHudLearnEvents,
    kHudPresent,
    kHudIntake,
    // game adapter's per-draw and state events
    kAdapterEvents,
    // camera: the engine's camera hooks, the mouse read, the camera search, the ReShade depth feed and the motion search
    kCameraView,
    kCameraInput,
    kCameraFeed,
    kCameraSearchEvents,
    kFeedEffects,
    kDepthChoiceEvents,
    kMotionProbeEvents,
    // diagnostics
    kDiagProbeEvents,
    kDiagProbePresent,
    kDiagLog,
    kOverlay,
    // other
    kResourceEvents,
    kShaderScan,
    kOther,
    // the game's own work inside a detour of ours: not the add-on's
    kGameOriginal,
    kCount
};

enum class Kind : std::uint8_t { kCompute, kDriver, kWait, kGame };
enum class Hook : std::uint8_t { kPresent, kDraw, kEngine, kResource, kInner };
constexpr int kHooks = 5;

struct CatInfo {
    const char* name;
    const char* group;  // present, pacing, wait, intake, driver, weapon, hud, adapter, camera, diagnostics, other, game
    Kind kind;
    Hook hook;          // what fires it: a present event, a draw/state event, an engine or DLL detour, a resource event, or code inside one of those
    bool heavy;         // also reads the thread's cycle count (a few calls a frame only)
};

inline constexpr CatInfo kInfo[kCount] = {
    {"present_addon", "present", Kind::kCompute, Hook::kPresent, true},
    {"present_adapter", "present", Kind::kCompute, Hook::kPresent, true},
    {"present_depth_choice", "present", Kind::kCompute, Hook::kPresent, false},
    {"finish_present", "present", Kind::kCompute, Hook::kPresent, true},
    {"reshade_present", "present", Kind::kCompute, Hook::kPresent, true},
    {"presenter_check", "present", Kind::kCompute, Hook::kInner, false},
    {"output_effects", "present", Kind::kCompute, Hook::kInner, false},
    {"pacing_cap", "pacing", Kind::kCompute, Hook::kInner, true},
    {"pacing_ceiling", "pacing", Kind::kCompute, Hook::kInner, false},
    {"wait_sleep", "wait", Kind::kWait, Hook::kInner, true},
    {"wait_gpu_queue", "wait", Kind::kWait, Hook::kInner, true},
    {"intake_present", "intake", Kind::kCompute, Hook::kInner, true},
    {"intake_signal", "intake", Kind::kCompute, Hook::kInner, false},
    {"intake_tags", "intake", Kind::kCompute, Hook::kInner, false},
    {"upscaler_hook", "intake", Kind::kCompute, Hook::kEngine, false},
    {"tag_events", "intake", Kind::kCompute, Hook::kDraw, false},
    {"driver_copy", "driver", Kind::kDriver, Hook::kInner, false},
    {"driver_pass", "driver", Kind::kDriver, Hook::kInner, false},
    {"driver_signal", "driver", Kind::kDriver, Hook::kInner, true},
    {"weapon_replay", "weapon", Kind::kCompute, Hook::kInner, false},
    {"weapon_present", "weapon", Kind::kCompute, Hook::kInner, false},
    {"weapon_intake", "weapon", Kind::kCompute, Hook::kInner, false},
    {"hud_layer_events", "hud", Kind::kCompute, Hook::kDraw, false},
    {"hud_learn_events", "hud", Kind::kCompute, Hook::kDraw, false},
    {"hud_present", "hud", Kind::kCompute, Hook::kInner, false},
    {"hud_intake", "hud", Kind::kCompute, Hook::kInner, false},
    {"adapter_events", "adapter", Kind::kCompute, Hook::kDraw, false},
    {"camera_view", "camera", Kind::kCompute, Hook::kEngine, false},
    {"camera_input", "camera", Kind::kCompute, Hook::kEngine, false},
    {"camera_feed", "camera", Kind::kCompute, Hook::kInner, false},
    {"camera_search_events", "camera", Kind::kCompute, Hook::kDraw, false},
    {"feed_effects", "camera", Kind::kCompute, Hook::kPresent, false},
    {"depth_choice_events", "camera", Kind::kCompute, Hook::kDraw, false},
    {"motion_probe_events", "camera", Kind::kCompute, Hook::kDraw, false},
    {"diag_probe_events", "diagnostics", Kind::kCompute, Hook::kDraw, false},
    {"diag_probe_present", "diagnostics", Kind::kCompute, Hook::kInner, false},
    {"diag_log", "diagnostics", Kind::kCompute, Hook::kInner, false},
    {"overlay", "diagnostics", Kind::kCompute, Hook::kPresent, false},
    {"resource_events", "other", Kind::kCompute, Hook::kResource, false},
    {"shader_scan", "other", Kind::kCompute, Hook::kResource, false},
    {"other", "other", Kind::kCompute, Hook::kResource, false},
    {"game_original", "game", Kind::kGame, Hook::kInner, false},
};
const char* kind_name(Kind k);
const char* hook_name(Hook h);

// ---- counters ----------------------------------------------------------------------------------------------------------------
constexpr int kMaxSlots = 64;  // the last one is shared by any threads beyond (its counters added with locked adds)
struct Counter {
    std::atomic<std::uint64_t> calls{0}, excl{0}, incl{0}, cycles{0};
};
struct ThreadSlot {
    std::atomic<std::uint32_t> tid{0};
    bool shared = false;
    Counter c[kCount];
    // By the outermost Scope's hook (what the game called that led into the add-on): its calls, and the add-on's exclusive ticks
    // under it, all categories but the game's own - Present against draw events, without counting anything twice.
    Counter root[kHooks];
};
// Present markers, written by the game's present thread only (the add-on's present event and finish_present).
struct Frames {
    std::atomic<std::uint64_t> presents{0}, finishes{0}, span{0}, interval{0}, interval_max{0};
    std::atomic<std::uint32_t> present_tid{0};
    std::uint64_t last_present = 0, open_present = 0;  // (the present thread's own)
};

// ---- the accounting core: explicit timestamps (tests drive it with their own) ----------------------------------------------
struct ThreadState {
    ThreadSlot* slot;
    std::uint64_t child;  // ticks the Scopes inside the current one took
    std::uint32_t depth;  // open Scopes on this thread
    std::uint32_t root;   // the outermost one's Hook
};
inline void add(std::atomic<std::uint64_t>& a, std::uint64_t v, bool shared) {
    if (shared) a.fetch_add(v, std::memory_order_relaxed);
    else a.store(a.load(std::memory_order_relaxed) + v, std::memory_order_relaxed);
}
struct Frame {
    ThreadSlot* slot = nullptr;
    std::uint64_t saved_child = 0, t0 = 0, cyc0 = 0;
    std::uint64_t outer0 = 0;  // (before the cycle count was read: what the parent leaves out is the Scope's whole span, its reads too)
    Cat cat = kOther;
};
inline void open(ThreadState& t, Frame& f, Cat c, std::uint64_t now, std::uint64_t cycles = 0) {
    if (t.depth++ == 0) t.root = static_cast<std::uint32_t>(kInfo[c].hook);
    f.slot = t.slot;
    f.cat = c;
    f.saved_child = t.child;
    t.child = 0;
    f.cyc0 = cycles;
    f.t0 = f.outer0 = now;
}
// outer_end: after the closing cycle read (0: now) - the parent's exclusive time leaves out [outer0, outer_end], the Scope's own
// reads included, so a heavy Scope's cycle reads land in no category (they are the measurement's, see the calibration).
inline void close(ThreadState& t, Frame& f, std::uint64_t now, std::uint64_t cycles = 0, std::uint64_t outer_end = 0) {
    const std::uint64_t dt = now >= f.t0 ? now - f.t0 : 0;
    const std::uint64_t excl = dt >= t.child ? dt - t.child : 0;
    Counter& c = f.slot->c[f.cat];
    const bool shared = f.slot->shared;
    add(c.calls, 1, shared);
    add(c.excl, excl, shared);
    add(c.incl, dt, shared);
    if (kInfo[f.cat].heavy && cycles >= f.cyc0) add(c.cycles, cycles - f.cyc0, shared);
    const std::uint64_t end = outer_end ? outer_end : now;
    t.child = f.saved_child + (end >= f.outer0 ? end - f.outer0 : dt);
    Counter& r = f.slot->root[t.root < kHooks ? t.root : kHooks - 1];
    if (kInfo[f.cat].kind != Kind::kGame) add(r.excl, excl, shared);
    if (t.depth > 0 && --t.depth == 0) add(r.calls, 1, shared);
}

// ---- the process's recorder ----------------------------------------------------------------------------------------------------
inline std::atomic<bool> g_timing{false};
inline thread_local ThreadState tl_state{nullptr, 0, 0, 0};
ThreadSlot* claim_slot();          // (the thread's first timed Scope)
std::uint64_t thread_cycles();     // QueryThreadCycleTime of the calling thread
Frames& frames();

class Scope {
public:
    explicit Scope(Cat c) noexcept {
        if (!g_timing.load(std::memory_order_relaxed)) return;
        ThreadState& t = tl_state;
        if (!t.slot) t.slot = claim_slot();
        open(t, f_, c, 0);
        if (kInfo[c].heavy) {
            f_.outer0 = __rdtsc();
            f_.cyc0 = thread_cycles();
            f_.t0 = __rdtsc();
        } else {
            f_.t0 = f_.outer0 = __rdtsc();
        }
    }
    ~Scope() {
        if (!f_.slot) return;
        const std::uint64_t now = __rdtsc();
        if (kInfo[f_.cat].heavy) {
            const std::uint64_t cycles = thread_cycles();
            close(tl_state, f_, now, cycles, __rdtsc());
        } else {
            close(tl_state, f_, now);
        }
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    Frame f_;
};

// A ReShade callback (or any free function) wrapped in a Scope of its category: FW_TIMED(kHudLearnEvents, on_draw) - the same
// expression in register_event and unregister_event names the same function.
// (Not once the process ends: the add-on's own objects go then one by one, a texture of the game's device let go there makes ReShade say it
// is destroyed, and the callback read a map already gone - a fault at the exit, E088.)
inline std::atomic<bool> g_process_ending{false};
template <Cat C, auto Fn> struct Timed;
template <Cat C, typename R, typename... A, R (*Fn)(A...)>
struct Timed<C, Fn> {
    static R call(A... a) {
        if (g_process_ending.load(std::memory_order_relaxed)) return R();
        Scope s(C);
        return Fn(a...);
    }
};
#define FW_TIMED(cat, fn) (&::fw::game_cost::Timed<::fw::game_cost::cat, &fn>::call)

// The game's present (the add-on's present event, game swap chain) and its finish_present: frames, Present's wall time.
void mark_present();
void mark_finish_present();

// The settings the windows are labelled with (read by the writer thread from the add-on's shared settings).
struct SettingsView {
    std::uint32_t valid, enabled, show_original, dev_off, frame_cap, predict_camera, game_hud_layers, hud_learn,
        record_diagnostics, overlay_open;
};
using SettingsReader = void (*)(SettingsView&);

// Started from AddonInit when FW_GAME_COST is set (returns whether it started); stopped (files closed) from AddonUninit.
bool start(const std::wstring& logs_dir, SettingsReader reader);
void stop();

// For tests: the mode a FW_GAME_COST value means (0 off, 1 every window, 2 alternating), and whether window n is timed in it.
int parse_mode(const wchar_t* value);
inline bool window_timed(int mode, std::uint64_t window) { return mode == 1 || (mode == 2 && (window % 2) == 0); }

// For tests and the writer: one window's rows from two snapshots of a slot (deltas). Returns the number of rows written.
struct SlotSnapshot {
    std::uint64_t calls[kCount], excl[kCount], incl[kCount], cycles[kCount];
    std::uint64_t root_calls[kHooks], root_excl[kHooks];
};
void snapshot(const ThreadSlot& s, SlotSnapshot& out);
int write_rows(std::FILE* f, std::uint64_t window, std::uint32_t tid, bool present_thread, const SlotSnapshot& before,
               const SlotSnapshot& after, double ticks_per_us);

}  // namespace fw::game_cost
