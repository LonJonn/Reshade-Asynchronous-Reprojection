// The Creation Engine adapter's live side: see creation_view.hpp.
#include "addon/adapters/creation/creation_view.hpp"
#include "addon/adapters/toolkit/aim.hpp"
#include "addon/adapters/toolkit/play_check.hpp"
#include "addon/adapters/toolkit/table_hook.hpp"
#include "addon/diagnostics/constants_probe.hpp"
#include "addon/diagnostics/diag.hpp"
#include "addon/diagnostics/frame_points.hpp"
#include "addon/diagnostics/game_cost.hpp"
#include "addon/camera/input_feed.hpp"
#include <reshade.hpp>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace fw::adapters::creation_view {
namespace {

using namespace toolkit;
using UpdateFn = void (*)(void* self, void* data);
using RebuildFn = void (*)(void* self);
using RawFn = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);

constexpr int kMaxCameras = 24;
constexpr double kPitchLimit = 85.0 * kDegree;
constexpr DWORD kVtableProtect = PAGE_EXECUTE_READWRITE;
constexpr DWORD kIatProtect = PAGE_READWRITE;

std::int64_t qpc_frequency() {
    static const std::int64_t f = [] {
        LARGE_INTEGER q;
        QueryPerformanceFrequency(&q);
        return q.QuadPart;
    }();
    return f;
}

// --- hooks and lifecycle (under g_table) ---------------------------------------------------------------------------
std::mutex g_table;
const creation::Description* g_desc = nullptr;
bool g_found = false;
std::string g_find_error_storage;
const char* g_find_error = "not installed";

void** g_vtable = nullptr;
void** g_raw_slot = nullptr;
std::atomic<UpdateFn> g_original_update{nullptr};
RebuildFn g_rebuild = nullptr;
std::atomic<RawFn> g_original_raw{nullptr};
bool g_update_in = false, g_raw_in = false;

std::atomic<DWORD> g_game_thread{0};  // latched once from hook_raw (GetRawInputData: 100% main thread in Fallout 4)
std::atomic<bool> g_leaving{false};
std::atomic<bool> g_feed_on{false};
std::atomic<bool> g_turn_on{false};
std::atomic<bool> g_camera_on{false};
std::atomic<bool> g_faulted{false};

template <class Fn>
bool hook_slot(void** entry, Fn ours, std::atomic<Fn>& orig, bool& in, DWORD protect) {
    if (in) return true;
    orig.store(reinterpret_cast<Fn>(*entry), std::memory_order_release);
    return in = toolkit::patch(entry, reinterpret_cast<void*>(ours), protect);
}

template <class Fn>
void unhook_slot(void** entry, Fn ours, const std::atomic<Fn>& orig, bool& in, DWORD protect) {
    if (*entry == reinterpret_cast<void*>(ours) &&
        toolkit::patch(entry, reinterpret_cast<void*>(orig.load(std::memory_order_acquire)), protect))
        in = false;
}

// --- mouse reads (observed in hook_raw, rolled over at Present) ----------------------------------------------------
std::mutex g_raw_mutex;
long g_cur_dx = 0, g_cur_dy = 0;
std::int64_t g_cur_read_qpc = 0;

// --- game-thread state ---------------------------------------------------------------------------------------------
struct FrameCam {
    void* self = nullptr;
    int calls = 0;
    float near_p = 0;
};
FrameCam g_frame_cams[kMaxCameras]{};
int g_frame_cam_count = 0;

void* g_world_camera = nullptr;
int g_missing_world_frames = 0;

long g_applied_dx = 0, g_applied_dy = 0;
std::int64_t g_applied_read_qpc = 0;
std::int64_t g_prev_present_qpc = 0, g_last_present_qpc = 0;

bool g_have_aim = false;
const void* g_prev_camera = nullptr;
double g_prev_yaw = 0, g_prev_pitch = 0;

ZoomGain g_gain[2];
AimTime g_aim_time;
Ledger g_ledger;
PlayCheck g_play;

// The world camera as it was last updated this frame: what the picture is rendered from (kCapDirectCamera).
constexpr double kCutDistance = 300.0;  // game units (4 m) in one frame: a door, fast travel
creation::CameraData g_shown;
const void* g_shown_camera = nullptr;  // (nullptr: not updated this frame)
const void* g_sent_camera = nullptr;   // (the last frame's, nullptr: none)
float g_sent_at[3]{};

// The last frames' world camera, as the game had it and as rendered, for the hands' constants (E099).
constexpr int kPairs = 4;
std::mutex g_pairs_mutex;
creation::ViewPair g_pairs[kPairs];  // (oldest first)
int g_pair_count = 0;
bool g_pair_open = false;            // the newest is this frame's
std::atomic<int> g_pairs_turned{0};  // how many of them are turned: none, and no constants are looked at
std::uint32_t g_hands_turned = 0, g_hands_seen = 0;
std::int64_t g_hands_said = 0;

void forget_pairs() {
    std::lock_guard lock(g_pairs_mutex);
    g_pair_count = 0;
    g_pair_open = false;
    g_pairs_turned.store(0, std::memory_order_relaxed);
}
void note_pair(const float* game, const float* shown) {
    std::lock_guard lock(g_pairs_mutex);
    if (!g_pair_open) {
        if (g_pair_count == kPairs) std::move(g_pairs + 1, g_pairs + kPairs, g_pairs);
        else ++g_pair_count;
        g_pair_open = true;
    }
    creation::ViewPair& p = g_pairs[g_pair_count - 1];
    std::memcpy(p.game, game, sizeof(p.game));
    std::memcpy(p.shown, shown, sizeof(p.shown));
    int turned = 0;
    for (int i = 0; i < g_pair_count; ++i) turned += std::memcmp(g_pairs[i].game, g_pairs[i].shown, sizeof(p.game)) != 0;
    g_pairs_turned.store(turned, std::memory_order_release);
}

bool g_frame_begun = false;
double g_turn_now[2]{};
bool g_turned = false;
void* g_turned_camera = nullptr;
float g_saved_rotate[12]{};
float g_turned_rotate[12]{};
std::int64_t g_logged = 0;

void reset_runtime_state() {
    g_frame_cam_count = 0;
    g_world_camera = nullptr;
    g_missing_world_frames = 0;
    g_applied_dx = g_applied_dy = 0;
    g_applied_read_qpc = 0;
    g_prev_present_qpc = g_last_present_qpc = 0;
    g_shown_camera = g_sent_camera = nullptr;
    g_have_aim = false;
    g_prev_camera = nullptr;
    g_prev_yaw = g_prev_pitch = 0;
    g_gain[0].reset();
    g_gain[1].reset();
    g_aim_time = {};
    g_ledger = {};
    g_play.reset();
    forget_pairs();
    g_frame_begun = false;
    g_turn_now[0] = g_turn_now[1] = 0;
    g_turned = false;
    g_turned_camera = nullptr;
    g_logged = 0;
    std::lock_guard lock(g_raw_mutex);
    g_cur_dx = g_cur_dy = 0;
    g_cur_read_qpc = 0;
}

// --- SEH-guarded helpers (no C++ objects with destructors in __try functions: C2712) -------------------------------
// Checks both that the object still carries NiCamera's exact vtable and that rotate_offset still holds the turned
// matrix we wrote, so freed/reused memory or an engine-overwritten camera is never written to.
void restore_now(bool with_rebuild) {
    if (!g_turned || !g_turned_camera || !g_desc || !g_rebuild || !g_vtable) {
        g_turned = false;
        g_turned_camera = nullptr;
        return;
    }
    void* cam = g_turned_camera;
    g_turned = false;
    g_turned_camera = nullptr;
    if (*reinterpret_cast<void* const*>(cam) != static_cast<void*>(g_vtable)) return;
    auto* r = reinterpret_cast<float*>(static_cast<std::uint8_t*>(cam) + g_desc->rotate_offset);
    if (std::memcmp(r, g_turned_rotate, sizeof(g_turned_rotate)) != 0) return;
    std::memcpy(r, g_saved_rotate, sizeof(g_saved_rotate));
    if (with_rebuild) g_rebuild(cam);
}

void guarded_restore(bool with_rebuild = true) {
    if (!g_turned) return;
    __try {
        restore_now(with_rebuild);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_turned = false;
        g_turned_camera = nullptr;
        g_faulted.store(true, std::memory_order_relaxed);
    }
}

void fail_fault(const char* what) {
    if (g_faulted.exchange(true)) return;
    g_turn_on.store(false, std::memory_order_relaxed);
    g_feed_on.store(false, std::memory_order_relaxed);
    guarded_restore();
    input_feed::end_view();
    input_feed::set_view_status(kViewFault);
    input_feed::set_game_play(kPlayUnknown);
    char text[220];
    std::snprintf(text, sizeof(text), "FrameWarp: Creation Engine view hook faulted (%s) - disabled for this run", what);
    diag_log(reshade::log::level::warning, text);
}

struct ReadArgs {
    void* self;
    creation::CameraData* out;
    bool ok;
};
void do_read_camera(void* arg) {
    auto& a = *static_cast<ReadArgs*>(arg);
    a.ok = creation::read_camera(a.self, *g_desc, *a.out);
}
struct WriteArgs {
    void* self;
    const float* game;
    const float* turned;
};
void do_write_and_rebuild(void* arg) {
    auto& a = *static_cast<WriteArgs*>(arg);
    if (!g_vtable || *reinterpret_cast<void* const*>(a.self) != static_cast<void*>(g_vtable)) return;
    auto* r = reinterpret_cast<float*>(static_cast<std::uint8_t*>(a.self) + g_desc->rotate_offset);
    std::memcpy(g_saved_rotate, a.game, sizeof(g_saved_rotate));
    std::memcpy(g_turned_rotate, a.turned, sizeof(g_turned_rotate));
    g_turned_camera = a.self;
    g_turned = true;
    std::memcpy(r, a.turned, sizeof(float) * 12);
    g_rebuild(a.self);
}

bool guarded_call(void (*fn)(void*), void* arg) {
    __try {
        fn(arg);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void publish(CameraUpdate& u) {
    if (!u.active) {
        u.applied[0] = u.applied[1] = 0;
        u.forecast[0] = u.forecast[1] = 0;
    }
    input_feed::publish_view(u);
}

bool apply_camera_turn(void* self, const float* game_rotate, double yaw_right, double pitch_up, CameraUpdate* u) {
    float turned[12];
    creation::turn_rotate(game_rotate, turned, yaw_right, pitch_up);
    if (!creation::valid_rotate(turned)) return false;
    WriteArgs w{self, game_rotate, turned};
    if (!guarded_call(&do_write_and_rebuild, &w)) {
        fail_fault("writing turned camera");
        return false;
    }
    if (u) {
        u->game = creation::axes_of(game_rotate);
        u->render = creation::axes_of(turned);
    }
    return true;
}

void note_frame_camera(void* self, float near_p) {
    for (int i = 0; i < g_frame_cam_count; ++i) {
        if (g_frame_cams[i].self == self) {
            ++g_frame_cams[i].calls;
            g_frame_cams[i].near_p = near_p;
            return;
        }
    }
    if (g_frame_cam_count < kMaxCameras) g_frame_cams[g_frame_cam_count++] = {self, 1, near_p};
}

void process_world_camera(void* self, const creation::CameraData& cam) {
    if (g_frame_begun) {
        if (g_turn_on.load(std::memory_order_acquire) && (g_turn_now[0] != 0.0 || g_turn_now[1] != 0.0))
            apply_camera_turn(self, cam.rotate, g_turn_now[0], g_turn_now[1], nullptr);
        return;
    }
    g_frame_begun = true;
    g_turn_now[0] = g_turn_now[1] = 0.0;

    CameraUpdate u = input_feed::begin_view();
    const std::int64_t now = qpc_now();
    const std::int64_t freq = qpc_frequency();
    u.render_qpc = now;

    const double yaw = creation::yaw_right_of(cam.rotate);
    const double pitch = creation::pitch_of(cam.rotate);

    // (while the view zooms too: sprinting widens it as the mouse turns half as far - E097)
    if (g_have_aim && g_prev_camera == self && std::fabs(g_prev_pitch) < 75.0 * kDegree && std::fabs(pitch) < 75.0 * kDegree) {
        const double zoom = 2.0 / double(cam.frustum[1] - cam.frustum[0]);
        g_gain[0].add(g_applied_dx, creation::wrap_radians(yaw - g_prev_yaw), zoom);
        g_gain[1].add(g_applied_dy, pitch - g_prev_pitch, zoom);
    }
    const bool in_play = g_play.add(PlayCheck::Body::kUnknown, yaw / kDegree, g_applied_dx, now, freq);
    input_feed::set_game_play(in_play ? kPlayOn : kPlayNot);

    g_have_aim = true;
    g_prev_camera = self;
    g_prev_yaw = yaw;
    g_prev_pitch = pitch;

    if (g_prev_present_qpc > 0 && g_last_present_qpc > g_prev_present_qpc) {
        u.aim_qpc = g_aim_time.of(g_last_present_qpc, g_prev_present_qpc, g_applied_read_qpc);
        if (u.aim_qpc) {
            u.turn_per_count[0] = static_cast<float>(g_gain[0].gain());
            u.turn_per_count[1] = static_cast<float>(g_gain[1].gain());
        }
    }
    if (g_applied_dx || g_applied_dy)
        g_ledger.taken(g_applied_read_qpc ? g_applied_read_qpc : (u.aim_qpc ? u.aim_qpc : g_last_present_qpc),
                       g_applied_dx, g_applied_dy);

    const bool want_turn = g_turn_on.load(std::memory_order_acquire) && g_rebuild != nullptr && u.reason == kFeedOn;
    if (!want_turn) {
        if (u.aim_qpc || view_mode(u.requested)) publish(u);
        return;
    }

    const Shared* s = input_feed::shared();
    if (!s) {
        u.reason = kFeedNoPresenter;
        publish(u);
        return;
    }
    u.read_qpc = u.aim_qpc ? u.aim_qpc : g_last_present_qpc;
    if (!u.read_qpc) {
        u.reason = kViewNoRead;
        publish(u);
        return;
    }
    double unread[2]{};
    g_ledger.unread(s->feed, u.render_qpc, u.read_qpc, freq, unread);
    u.unread[0] = static_cast<float>(unread[0]);
    u.unread[1] = static_cast<float>(unread[1]);

    if (!in_play || (!g_gain[0].listening() && !g_gain[1].listening())) {
        u.reason = kFeedNotFollowing;
        publish(u);
        return;
    }
    double target[2]{};
    if (!input_feed::view_target(u, target)) {
        publish(u);
        return;
    }

    const double gain[2] = {g_gain[0].gain(), g_gain[1].gain()};
    long counts[2]{};
    bool predicted = false, learning = false;
    for (int a = 0; a < 2; ++a) {
        if (gain[a] == 0.0) {
            learning |= target[a] != 0.0;
            u.forecast[a] = 0;
            continue;
        }
        const AxisTurn turn = axis_turn(target[a], u.forecast[a], gain[a]);
        counts[a] = turn.counts;
        if (a && std::fabs(pitch + turn.angle) > kPitchLimit) {
            u.forecast[a] = 0;
            continue;
        }
        u.applied[a] = static_cast<float>(turn.angle);
        u.forecast[a] = turn.forecast;
        predicted |= turn.forecast != 0;
    }
    if (g_logged == 0 || now - g_logged > 5 * freq) {
        g_logged = now;
        char text[240];
        std::snprintf(text, sizeof(text),
                      "FrameWarp: %s view turn - yaw %.4f mrad/count (%s), pitch %.4f mrad/count (%s), now %ld, %ld counts",
                      g_desc ? g_desc->name : "Creation", gain[0] * 1000.0, g_gain[0].listening() ? "listening" : "not listening",
                      gain[1] * 1000.0, g_gain[1].listening() ? "listening" : "not listening", counts[0], counts[1]);
        diag_log(reshade::log::level::info, text);
    }
    if (u.applied[0] == 0.0f && u.applied[1] == 0.0f) {
        u.reason = learning ? kViewLearning : kViewStationary;
        publish(u);
        return;
    }
    if (!apply_camera_turn(self, cam.rotate, u.applied[0], u.applied[1], &u)) {
        u.reason = kViewInvalid;
        publish(u);
        return;
    }
    g_turn_now[0] = u.applied[0];
    g_turn_now[1] = u.applied[1];
    u.active = predicted ? kCameraPredict : kCameraLate;
    u.reason = u.active == u.requested ? kFeedOn : kViewNoForecast;
    publish(u);
}

void leave();

void hook_update(void* self, void* data) {
    // Fallout 4 updates NiCameras on a second render/worker thread in most frames (first-person, shadows, rare world
    // syncs). Any thread other than the main thread (latched once from GetRawInputData) passes straight through to the
    // original without touching any shared state, keeping both frame state and concurrent unhook/reload race-free.
    const UpdateFn orig = g_original_update.load(std::memory_order_acquire);
    const DWORD main_tid = g_game_thread.load(std::memory_order_acquire);
    if (!main_tid || GetCurrentThreadId() != main_tid) {
        if (orig) orig(self, data);
        return;
    }
    game_cost::Scope cost(game_cost::kCameraView);
    if (g_turned && g_turned_camera == self) guarded_restore(false);
    {
        game_cost::Scope game(game_cost::kGameOriginal);
        if (orig) orig(self, data);
    }
    if (g_leaving.load(std::memory_order_acquire)) {
        leave();
        return;
    }
    if (!g_feed_on.load(std::memory_order_acquire) || g_faulted.load(std::memory_order_relaxed) || !g_desc) return;
    creation::CameraData cam;
    ReadArgs args{self, &cam, false};
    if (!guarded_call(&do_read_camera, &args)) {
        fail_fault("reading camera");
        return;
    }
    if (!args.ok) {
        if (self == g_world_camera) g_have_aim = false;
        return;
    }
    note_frame_camera(self, cam.frustum[4]);
    if (self == g_world_camera) {
        process_world_camera(self, cam);
        g_shown = cam;
        g_shown_camera = self;
        note_pair(cam.rotate, g_turned && g_turned_camera == self ? g_turned_rotate : cam.rotate);
    }
}

struct RawArgs {
    UINT command;
    LPVOID data;
    UINT result;
    long dx, dy;
    bool mouse;
};
void do_read_raw(void* arg) {
    auto& a = *static_cast<RawArgs*>(arg);
    if (a.command != RID_INPUT || !a.data || a.result == UINT(-1) || a.result < sizeof(RAWINPUTHEADER)) return;
    const auto* r = static_cast<const RAWINPUT*>(a.data);
    if (r->header.dwType != RIM_TYPEMOUSE || (r->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) return;
    a.dx = r->data.mouse.lLastX;
    a.dy = r->data.mouse.lLastY;
    a.mouse = true;
}

UINT WINAPI hook_raw(HRAWINPUT input, UINT command, LPVOID data, PUINT size, UINT header) {
    game_cost::Scope cost(game_cost::kCameraInput);
    const RawFn orig = g_original_raw.load(std::memory_order_acquire);
    UINT result;
    {
        game_cost::Scope game(game_cost::kGameOriginal);
        result = orig ? orig(input, command, data, size, header) : UINT(-1);
    }
    if (!g_feed_on.load(std::memory_order_relaxed) || g_faulted.load(std::memory_order_relaxed)) return result;
    RawArgs a{command, data, result, 0, 0, false};
    if (!guarded_call(&do_read_raw, &a)) {
        fail_fault("reading raw mouse input");
        return result;
    }
    if (a.mouse) {
        DWORD expected = 0;
        g_game_thread.compare_exchange_strong(expected, GetCurrentThreadId(), std::memory_order_acq_rel);
        const std::int64_t now = qpc_now();
        std::lock_guard lock(g_raw_mutex);
        g_cur_dx += a.dx;
        g_cur_dy += a.dy;
        g_cur_read_qpc = now;
    }
    return result;
}

// The frame's camera, handed over at its present (one frame rendered, one capture).
void send_camera() {
    direct_camera::Capture c;
    c.reason = direct_camera::kNoWorld;
    if (g_shown_camera) {
        const float* shown = g_turned && g_turned_camera == g_shown_camera ? g_turned_rotate : g_shown.rotate;
        c = creation::capture_of(g_shown, shown);
        constants_probe::camera(g_shown.rotate, shown, g_shown.translate, g_shown.frustum);
    }
    if (c.reason == direct_camera::kOk) {
        double moved = 0;
        for (int i = 0; i < 3; ++i) { moved += double(c.pos[i] - g_sent_at[i]) * (c.pos[i] - g_sent_at[i]); g_sent_at[i] = c.pos[i]; }
        c.cut = g_sent_camera && (g_sent_camera != g_shown_camera || moved > kCutDistance * kCutDistance);
    }
    g_sent_camera = c.reason == direct_camera::kOk ? g_shown_camera : nullptr;
    g_shown_camera = nullptr;
    direct_camera::begin(c);
}

void on_point(frame_points::Point point, std::uint32_t, const Camera*) {
    if (point != frame_points::kReShadePresent) return;
    // During loading screens Fallout 4 briefly presents from a secondary thread; ignore any non-main Present thread.
    const DWORD main_tid = g_game_thread.load(std::memory_order_acquire);
    if (!main_tid || GetCurrentThreadId() != main_tid) return;
    if (g_camera_on.load(std::memory_order_acquire)) send_camera();
    // Restore the camera before Present returns so game logic, aim and saves never see the turned rotation.
    guarded_restore();
    if (g_leaving.load(std::memory_order_acquire)) {
        leave();
        return;
    }
    if (!g_feed_on.load(std::memory_order_acquire) || g_faulted.load(std::memory_order_relaxed) || !g_desc) return;

    // Pick the world camera from this frame's updates. Once known it stays while the game updates it at all: through a scope, the hands
    // put away, twice a frame (E101: 2597 recorded frames, always the same camera).
    void* best = nullptr;
    int best_calls = 0;
    bool known_seen = false;
    for (int i = 0; i < g_frame_cam_count; ++i) {
        known_seen |= g_frame_cams[i].self == g_world_camera && g_frame_cams[i].near_p >= g_desc->world_near_min;
        if (g_frame_cams[i].near_p >= g_desc->world_near_min && g_frame_cams[i].calls >= g_desc->world_min_calls &&
            g_frame_cams[i].calls > best_calls) {
            best = g_frame_cams[i].self;
            best_calls = g_frame_cams[i].calls;
        }
    }
    g_frame_cam_count = 0;
    if (!best && known_seen) best = g_world_camera;
    if (best) {
        g_world_camera = best;
        g_missing_world_frames = 0;
    } else if (++g_missing_world_frames >= 2) {
        g_world_camera = nullptr;
        g_have_aim = false;
        g_play.reset();
        input_feed::set_game_play(kPlayUnknown);
    }

    // Counts read during this frame will be applied by the engine to the next frame's camera.
    {
        std::lock_guard lock(g_raw_mutex);
        g_applied_dx = g_cur_dx;
        g_applied_dy = g_cur_dy;
        g_applied_read_qpc = g_cur_read_qpc;
        g_cur_dx = g_cur_dy = 0;
        g_cur_read_qpc = 0;
    }
    const std::int64_t now = qpc_now();
    g_prev_present_qpc = g_last_present_qpc;
    g_last_present_qpc = now;
    g_frame_begun = false;
    g_turn_now[0] = g_turn_now[1] = 0.0;
    std::lock_guard lock(g_pairs_mutex);
    g_pair_open = false;
    if (g_hands_seen && now - g_hands_said > 10 * qpc_frequency()) {
        g_hands_said = now;
        char text[160];
        std::snprintf(text, sizeof(text), "FrameWarp: hands' camera - the turn taken out %u times, of %u camera constants written while the view turned", g_hands_turned, g_hands_seen);
        diag_log(reshade::log::level::info, text);
        g_hands_turned = g_hands_seen = 0;
    }
}

void find_hooks_locked(const creation::Description& d) {
    if (g_found && g_desc == &d) return;
    g_desc = &d;
    g_found = true;
    g_vtable = nullptr;
    g_raw_slot = nullptr;
    g_rebuild = nullptr;

    const HMODULE exe = GetModuleHandleW(nullptr);
    const auto* base = reinterpret_cast<const std::uint8_t*>(exe);
    creation::Layout layout;
    g_find_error_storage = creation::find_engine(rtti::image_of(base), d, layout);
    if (!g_find_error_storage.empty()) {
        g_find_error = g_find_error_storage.c_str();
        char text[300];
        std::snprintf(text, sizeof(text), "FrameWarp: %s engine hooks skipped (%s) - generic path in use", d.name, g_find_error);
        diag_log(reshade::log::level::warning, text);
        return;
    }
    g_vtable = reinterpret_cast<void**>(const_cast<std::uint8_t*>(base + layout.vtable));
    g_raw_slot = reinterpret_cast<void**>(const_cast<std::uint8_t*>(base + layout.raw_input_iat));
    g_rebuild = reinterpret_cast<RebuildFn>(const_cast<std::uint8_t*>(base + layout.rebuild));
    g_find_error = nullptr;
    char text[240];
    std::snprintf(text, sizeof(text), "FrameWarp: %s engine verified (NiCamera vtable +0x%x, rebuild +0x%x, GetRawInputData IAT +0x%x)",
                  d.name, layout.vtable, layout.rebuild, layout.raw_input_iat);
    diag_log(reshade::log::level::info, text);
}

void take_out() {
    if (g_vtable && g_desc)
        unhook_slot(&g_vtable[g_desc->slot_update_world_data], &hook_update, g_original_update, g_update_in, kVtableProtect);
    if (g_raw_slot)
        unhook_slot(g_raw_slot, &hook_raw, g_original_raw, g_raw_in, kIatProtect);
    frame_points::Observer expected = &on_point;
    frame_points::g_observer.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

void leave() {
    std::lock_guard lock(g_table);
    if (g_leaving.exchange(false)) {
        guarded_restore();
        take_out();
    }
}

const char* install_hooks(const creation::Description& d) {
    std::lock_guard lock(g_table);
    find_hooks_locked(d);
    if (g_find_error) return g_find_error;
    g_leaving.store(false, std::memory_order_release);
    if (!g_update_in && !g_raw_in) reset_runtime_state();
    if (!hook_slot(g_raw_slot, &hook_raw, g_original_raw, g_raw_in, kIatProtect) ||
        !hook_slot(&g_vtable[d.slot_update_world_data], &hook_update, g_original_update, g_update_in, kVtableProtect)) {
        take_out();
        return "the engine's function table or import entry could not be written";
    }
    frame_points::g_observer.store(&on_point, std::memory_order_release);
    return nullptr;
}

}  // namespace

const char* install_input_feed(const creation::Description& desc) {
    if (const char* err = install_hooks(desc)) return err;
    g_feed_on.store(true, std::memory_order_release);
    return nullptr;
}

const char* install_view_turn(const creation::Description& desc) {
    if (const char* err = install_hooks(desc)) return err;
    g_feed_on.store(true, std::memory_order_release);
    g_turn_on.store(true, std::memory_order_release);
    input_feed::set_view_status(g_faulted.load(std::memory_order_relaxed) ? kViewFault : kFeedOn);
    return nullptr;
}

const char* install_camera(const creation::Description& desc) {
    if (const char* err = install_hooks(desc)) return err;
    g_feed_on.store(true, std::memory_order_release);
    g_camera_on.store(true, std::memory_order_release);
    return nullptr;
}

bool constants_wanted() { return g_pairs_turned.load(std::memory_order_acquire) != 0; }

bool constants_written(float* values) {
    std::lock_guard lock(g_pairs_mutex);
    if (!g_desc || !g_pair_count) return false;
    ++g_hands_seen;
    const bool changed = creation::turn_back_hands(values, g_desc->constants, g_pairs, g_pair_count, g_desc->world_near_min);
    g_hands_turned += changed;
    return changed;
}

void remove_view_turn() {
    g_camera_on.store(false, std::memory_order_release);
    g_turn_on.store(false, std::memory_order_release);
    g_feed_on.store(false, std::memory_order_release);
    {
        std::lock_guard lock(g_table);
        const DWORD game = g_game_thread.load(std::memory_order_relaxed);
        if (!game || game == GetCurrentThreadId()) {
            guarded_restore();
            take_out();
        } else {
            g_leaving.store(true, std::memory_order_release);
        }
    }
    forget_pairs();
    input_feed::set_game_play(kPlayUnknown);
    input_feed::set_view_status(kViewUnavailable);
    input_feed::end_view();
}

}  // namespace fw::adapters::creation_view
