// The X-Ray adapter's view turn: see xray_view.hpp.
#include "addon/adapters/xray_view.hpp"
#include "addon/game_cost.hpp"
#include "addon/adapters/rtti.hpp"
#include "addon/adapters/xray_input.hpp"
#include "addon/adapters/xray_view_layout.hpp"
#include "addon/diag.hpp"
#include "addon/input_feed.hpp"
#include "shared/protocol.hpp"
#include <reshade.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <mutex>

namespace fw::adapters::xray_view {
namespace {

using VoidFn = void (*)(void* self);
using CacheXformFn = void (*)(void* self, Matrix& view, Matrix& projection);

// The engine build this knows (IRenderDeviceRender's and CHUDManager's virtual functions, in their declared order).
constexpr int kDeviceFunctions = 36, kSlotBegin = 28, kSlotEnd = 30, kSlotCacheXform = 32, kSlotCacheXformPrev = 33;
constexpr std::uint32_t kCacheXformLength = 41;
constexpr int kHudFunctions = 16, kSlotRenderUI = 15;
constexpr double kRadians = 3.14159265358979 / 180.0;

struct Original { VoidFn begin, end, render_ui; CacheXformFn cache_xform; };
Original g_original{};
void** g_device_table = nullptr;
void** g_hud_table = nullptr;
std::once_flag g_once;
const char* g_result = "not installed";

// (all below: the render thread's)
std::uint8_t* g_device = nullptr;  // &Device.mView, from SetCacheXform
int g_layout_tries = 0;
Layout g_layout;
bool g_turned = false;
Matrix g_view, g_inverse_view, g_full, g_inverse_full, g_saved_view, g_saved_full;  // as the game made them, while turned
Gain g_yaw, g_pitch;
bool g_have_aim = false;
double g_aim_yaw = 0, g_aim_pitch = 0;
std::int64_t g_logged = 0;
void* g_render_device = nullptr;  // (the device object, for the restore at the HUD manager's RenderUI)

std::int64_t qpc_frequency() {
    static const std::int64_t f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return q.QuadPart; }();
    return f;
}
Matrix& at(int offset) { return *reinterpret_cast<Matrix*>(g_device + offset); }

// A new scene can spend several frames without a world camera. Do not
// consume the qualification budget until it has left the origin.
bool find_layout(CameraUpdate& u) {
    constexpr int limit = 600;
    const Vec position = device_vector(g_device, kCameraPosition);
    if (dot(position, position) < 25.0) return false;
    const LayoutCheck check = check_layout(g_device);
    ++g_layout_tries;
    char text[280];
    if (!check.failure) {
        g_layout = check.layout;
        std::snprintf(text, sizeof text, "FrameWarp: camera layout verified after %d checks (saved +%d, inverse view +%d, "
                      "inverse full +%d, projection inverse %s)", g_layout_tries, g_layout.view_saved,
                      g_layout.inverse_view, g_layout.inverse_full(), check.affine ? "4x3" : "4x4");
        diag_log(reshade::log::level::info, text);
        return true;
    }
    const bool failed = g_layout_tries >= limit;
    if (g_layout_tries == 1 || g_layout_tries % 120 == 0 || failed) {
        std::snprintf(text, sizeof text, "FrameWarp: camera layout check %d/%d failed at %s "
                      "(saved %d, inverse views %d, projections %d, complete groups %d)%s",
                      g_layout_tries, limit, check.failure, check.saved, check.views, check.projections, check.matches,
                      failed ? " - view updates disabled for this run" : "");
        diag_log(failed ? reshade::log::level::warning : reshade::log::level::info, text);
    }
    if (failed) {
        u.reason = kViewLayoutFailed;
        input_feed::set_view_status(kViewLayoutFailed);
    }
    return false;
}

void restore(void* self) {
    if (!g_turned) return;
    at(0) = g_view;
    at(kFull) = g_full;
    at(g_layout.inverse_view) = g_inverse_view;
    at(g_layout.inverse_full()) = g_inverse_full;
    g_turned = false;
    g_original.cache_xform(self, at(0), at(kProjection));
}

void try_turn(void* self, CameraUpdate& u, const xray_input::Reads& reads) {
    u.reason = kViewLayout;
    if (!g_device) return;
    if (!g_layout.view_saved) {
        if (!find_layout(u)) return;
    } else if (!valid_view(at(0))) {
        u.reason = kViewInvalid;
        g_have_aim = false;
        return;
    }

    // What the game did with the mouse it read for this frame.
    u.read_qpc = reads.qpc;
    u.unread[0] = float(reads.unread_x); u.unread[1] = float(reads.unread_y);
    if (!reads.qpc || !reads.peeked) {
        g_have_aim = false;
        u.reason = reads.qpc ? kViewPeek : kViewNoRead;
        return;
    }
    const Vec aim = column(at(0), 2);
    const double yaw = yaw_of(aim), pitch = pitch_of(aim);
    if (g_have_aim) {
        g_yaw.add(reads.dx, wrapped(yaw - g_aim_yaw));
        g_pitch.add(reads.dy, pitch - g_aim_pitch);
    }
    g_have_aim = true; g_aim_yaw = yaw; g_aim_pitch = pitch;

    double target[2]{};
    if (!input_feed::view_target(u, target)) return;
    const Gain* gain[2] = {&g_yaw, &g_pitch};
    long counts[2]{};
    bool predicted = false;
    for (int a = 0; a < 2; ++a) {
        if (!gain[a]->following() || gain[a]->gain() == 0.0) { u.forecast[a] = 0; continue; }
        const AxisTurn turn = axis_turn(target[a], u.forecast[a], gain[a]->gain(), std::fabs(at(kProjection).m[a][a]), u.overscan_shown);
        counts[a] = turn.counts;
        target[a] = turn.target;
        if (a && std::fabs(pitch + turn.angle) > 89.0 * kRadians) { u.forecast[a] = 0; continue; }
        u.applied[a] = float(turn.angle);
        u.forecast[a] = turn.forecast;
        predicted |= u.forecast[a] != 0;
    }
    const double by_yaw = u.applied[0], by_pitch = u.applied[1];
    if (g_logged == 0 || reads.qpc - g_logged > 5 * qpc_frequency()) {
        g_logged = reads.qpc;
        char text[240];
        std::snprintf(text, sizeof(text), "FrameWarp: view turn - yaw %.4f mrad/count (%s), pitch %.4f mrad/count (%s), now %ld, %ld counts",
                      g_yaw.gain() * 1000.0, g_yaw.following() ? "following" : "not following", g_pitch.gain() * 1000.0,
                      g_pitch.following() ? "following" : "not following", counts[0], counts[1]);
        diag_log(reshade::log::level::info, text);
    }
    if (by_yaw == 0.0 && by_pitch == 0.0) {
        u.reason = target[0] || target[1] ? kViewLearning : kViewStationary;
        return;
    }
    u.reason = kViewInvalid;

    const Matrix view = at(0), full = at(kFull);
    const Matrix new_view = turned(view, by_yaw, by_pitch), new_full = multiply(new_view, at(kProjection));
    Matrix new_inverse_view, new_inverse_full;
    if (!valid_view(new_view) || !inverse(new_view, new_inverse_view) || !inverse(new_full, new_inverse_full)) return;
    g_view = view; g_full = full;
    g_inverse_view = at(g_layout.inverse_view);
    g_inverse_full = at(g_layout.inverse_full());
    g_saved_view = at(g_layout.view_saved); g_saved_full = at(g_layout.full_saved());
    g_turned = true;
    at(0) = new_view;
    at(kFull) = new_full;
    at(g_layout.inverse_view) = new_inverse_view;
    at(g_layout.inverse_full()) = new_inverse_full;
    at(g_layout.view_saved) = new_view;  // (the next frame's "previous" camera: motion vectors stay true)
    at(g_layout.full_saved()) = new_full;
    g_original.cache_xform(self, at(0), at(kProjection));
    u.game = axes(view);
    u.render = axes(new_view);
    u.active = predicted ? kCameraPredict : kCameraLate;
    u.reason = u.active == u.requested ? kFeedOn : kViewNoForecast;
}

void turn_frame(void* self) {
    CameraUpdate u = input_feed::begin_view();
    const auto reads = xray_input::take_reads(u.reason == kFeedOn);
    if (u.reason == kFeedOn) {
        u.render_qpc = qpc_now();
        try_turn(self, u, reads);
    }
    else g_have_aim = false;
    if (view_mode(u.requested)) {
        if (!u.active) { u.applied[0] = u.applied[1] = 0; u.forecast[0] = u.forecast[1] = 0; }
        input_feed::publish_view(u);
    }
}

void roll_back(void* self) {
    if (!g_turned) return;
    __try {
        at(g_layout.view_saved) = g_saved_view;
        at(g_layout.full_saved()) = g_saved_full;
        restore(self);
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_turned = false; }
}

// A fault here switches the turn off for the run; the game carries on. (No C++ objects in these: C2712.)
bool g_faulted = false;
void guarded(void (*fn)(void*), void* self) {
    if (g_faulted) return;
    __try {
        fn(self);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faulted = true;
        roll_back(self);
        input_feed::end_view();
        input_feed::set_view_status(kViewFault);
        diag_log(reshade::log::level::warning, "FrameWarp: view turn - faulted, switched off for this run");
    }
}

void hook_cache_xform(void* self, Matrix& view, Matrix& projection) {
    game_cost::Scope cost(game_cost::kCameraView);
    // (Device's own matrices are passed by the frame's set-up; other callers pass copies of their own)
    if (reinterpret_cast<std::uint8_t*>(&projection) - reinterpret_cast<std::uint8_t*>(&view) == kProjection &&
        !g_turned && g_device != reinterpret_cast<std::uint8_t*>(&view)) {
        g_device = reinterpret_cast<std::uint8_t*>(&view);
        g_layout = {}; g_layout_tries = 0; g_have_aim = false; g_yaw = {}; g_pitch = {};
    }
    game_cost::Scope game(game_cost::kGameOriginal);  // (E028: the engine's own, not ours)
    g_original.cache_xform(self, view, projection);
}
// (E028: each hook's own work under camera_view, the engine function it passes on to under game_original)
void hook_begin(void* self) {
    game_cost::Scope cost(game_cost::kCameraView);
    g_render_device = self;
    guarded(&restore, self);  // (a frame left turned: put back first)
    {
        game_cost::Scope game(game_cost::kGameOriginal);
        g_original.begin(self);
    }
    guarded(&turn_frame, self);
}
void hook_end(void* self) {
    game_cost::Scope cost(game_cost::kCameraView);
    guarded(&restore, self);
    {
        game_cost::Scope game(game_cost::kGameOriginal);
        g_original.end(self);
    }
    input_feed::end_view();
}
void hook_render_ui(void* self) {
    game_cost::Scope cost(game_cost::kCameraView);
    if (g_render_device) guarded(&restore, g_render_device);
    game_cost::Scope game(game_cost::kGameOriginal);
    g_original.render_ui(self);
}

bool patch(void** table, int slot, void* hook) {
    DWORD protect = 0;
    if (!VirtualProtect(&table[slot], sizeof(void*), PAGE_EXECUTE_READWRITE, &protect)) return false;
    InterlockedExchangePointer(&table[slot], hook);
    VirtualProtect(&table[slot], sizeof(void*), protect, &protect);
    return true;
}

void do_install() {
    if (const char* error = xray_input::install()) { g_result = error; return; }
    const HMODULE exe = GetModuleHandleW(nullptr);
    const rtti::Vtable device = rtti::find_vtable(exe, ".?AVdxRenderDeviceRender@@");
    const rtti::Vtable hud = rtti::find_vtable(exe, ".?AVCHUDManager@@");
    if (!device.table || !hud.table) { g_result = "the engine's render device or HUD manager was not found"; return; }
    if (device.count != kDeviceFunctions || hud.count != kHudFunctions ||
        rtti::function_length(device.table[kSlotCacheXform]) != kCacheXformLength ||
        rtti::function_length(device.table[kSlotCacheXformPrev]) != kCacheXformLength) {
        g_result = "the engine's functions are not the ones known (another engine build)";
        return;
    }
    g_original.begin = reinterpret_cast<VoidFn>(device.table[kSlotBegin]);
    g_original.end = reinterpret_cast<VoidFn>(device.table[kSlotEnd]);
    g_original.cache_xform = reinterpret_cast<CacheXformFn>(device.table[kSlotCacheXform]);
    g_original.render_ui = reinterpret_cast<VoidFn>(hud.table[kSlotRenderUI]);
    g_device_table = device.table;
    g_hud_table = hud.table;
    if (!patch(device.table, kSlotCacheXform, reinterpret_cast<void*>(&hook_cache_xform)) ||
        !patch(device.table, kSlotEnd, reinterpret_cast<void*>(&hook_end)) ||
        !patch(hud.table, kSlotRenderUI, reinterpret_cast<void*>(&hook_render_ui)) ||
        !patch(device.table, kSlotBegin, reinterpret_cast<void*>(&hook_begin))) {  // (last: nothing is turned without the rest)
        remove();
        g_result = "the engine's function tables could not be written";
        return;
    }
    g_result = nullptr;
    input_feed::set_view_status(kFeedOn);
}

}  // namespace

const char* install() {
    std::call_once(g_once, do_install);
    return g_result;
}

void remove() {
    if (g_device_table) {
        if (g_original.begin) patch(g_device_table, kSlotBegin, reinterpret_cast<void*>(g_original.begin));
        if (g_original.end) patch(g_device_table, kSlotEnd, reinterpret_cast<void*>(g_original.end));
        if (g_original.cache_xform) patch(g_device_table, kSlotCacheXform, reinterpret_cast<void*>(g_original.cache_xform));
    }
    if (g_hud_table && g_original.render_ui) patch(g_hud_table, kSlotRenderUI, reinterpret_cast<void*>(g_original.render_ui));
    input_feed::set_view_status(kViewUnavailable);
    input_feed::end_view();
}

}  // namespace fw::adapters::xray_view
