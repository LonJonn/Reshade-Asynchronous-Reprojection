// The predicted camera, in the game: see input_feed.hpp.
#include "addon/camera/input_feed.hpp"
#include "shared/input_feed.hpp"

#include <atomic>
#include <cmath>
#include <mutex>

namespace fw::input_feed {
namespace {

std::atomic<Shared*> g_shared{nullptr};
std::atomic<bool> g_allowed{false};
std::atomic<const char*> g_install_error{"not installed (the setting has not been on yet)"};
// (the render scope and its counters; under g_mutex - a game may render and read on more than one thread)
std::mutex g_mutex;
CameraUpdate g_scope{};
bool g_open = false, g_bound = false, g_paired = false, g_ambiguous = false;
std::uint64_t g_frame = 0;
// (views in flight: the images bound last, under g_mutex)
struct Bound { std::uint64_t frame = 0; Image image = Image::kPlain; CameraUpdate update{}; bool set = false; };
Bound g_images[16];
std::atomic<bool> g_in_flight{false};
std::atomic<bool> g_view_allowed{false};
std::atomic<FeedReason> g_view_status{kViewUnavailable};
std::uint32_t g_selection = kCameraOff;
unsigned g_late_frames = 0, g_predicted_frames = 0;

FeedReason view_status() {
    return g_allowed && g_view_allowed ? g_view_status.load(std::memory_order_relaxed) : kFeedNotTrusted;
}

}  // namespace

void set_shared(Shared* shared) {
    if (g_shared.exchange(shared, std::memory_order_acq_rel) == shared) return;
    std::lock_guard lock(g_mutex);
    g_open = g_paired = false;
    g_selection = kCameraOff;
    g_late_frames = g_predicted_frames = 0;
}
void set_allowed(bool allowed) {
    if (g_allowed.exchange(allowed, std::memory_order_relaxed) && !allowed) set_game_play(kPlayUnknown);
}
void set_install_error(const char* error) { g_install_error.store(error, std::memory_order_release); }

void set_view_status(FeedReason status) { g_view_status.store(status, std::memory_order_relaxed); }
void set_view_allowed(bool allowed) { g_view_allowed.store(allowed, std::memory_order_relaxed); }

bool observe_reads() {
    const Shared* s = g_shared.load(std::memory_order_acquire);
    return s && s->settings.enabled && s->settings.predict_camera == kCameraPredict && view_status() == kFeedOn;
}

CameraUpdate begin_view() {
    end_view();
    CameraUpdate u{};
    const Shared* s = g_shared.load(std::memory_order_acquire);
    u.requested = s ? s->settings.predict_camera : kCameraOff;
    u.render_qpc = qpc_now();
    u.reason = !s || !s->settings.enabled || u.requested != kCameraPredict ? kFeedOff : view_status();
    // Require evidence of one producer token inside Begin/End before
    // changing a view. A skipped or ambiguous scope restarts qualification.
    std::lock_guard lock(g_mutex);
    if (u.requested != g_selection) {
        g_selection = u.requested;
        g_late_frames = g_predicted_frames = 0;
    }
    if (u.reason != kFeedOn) g_paired = false;
    else if (!g_paired) u.reason = kViewUnpaired;
    return u;
}

bool view_target(CameraUpdate& u, double target[2]) {
    const Shared* s = g_shared.load(std::memory_order_acquire);
    if (!s || u.requested != s->settings.predict_camera) { u.reason = kFeedOff; return false; }
    u.report_times = 1;  // (always since E020 - mouse_speed)
    const double unread[2] = {u.unread[0], u.unread[1]};
    u.reason = view_status();
    if (u.reason != kFeedOn) return false;
    return fw::view_target(s->feed, s->settings, s->overlay_open != 0, true,
                           u.render_qpc, u.read_qpc, s->qpc_frequency, unread, target, u.reason, &u,
                           g_in_flight.load(std::memory_order_acquire)) && u.reason == kFeedOn;
}

void publish_view(const CameraUpdate& u) {
    std::lock_guard lock(g_mutex);
    g_scope = u;
    g_open = true;
    g_bound = g_ambiguous = false;
}
void end_view() {
    std::lock_guard lock(g_mutex);
    if (g_open) g_paired = g_bound && !g_ambiguous;
    g_open = false;
}
void set_in_flight(bool on) {
    std::lock_guard lock(g_mutex);
    for (Bound& b : g_images) b = {};
    g_in_flight.store(on, std::memory_order_release);
}
const Shared* shared() { return g_shared.load(std::memory_order_acquire); }
void set_game_play(LONG play) {
    if (!g_allowed.load(std::memory_order_relaxed)) play = kPlayUnknown;  // (switched off: judged as in a game without an adapter)
    if (Shared* s = g_shared.load(std::memory_order_acquire); s && s->game_play != play) InterlockedExchange(&s->game_play, play);
}
CameraUpdate begin_in_flight() {
    CameraUpdate u{};
    const Shared* s = g_shared.load(std::memory_order_acquire);
    u.requested = s ? s->settings.predict_camera : kCameraOff;
    u.render_qpc = qpc_now();
    u.reason = !s || !s->settings.enabled || u.requested != kCameraPredict ? kFeedOff : view_status();
    std::lock_guard lock(g_mutex);
    if (u.requested != g_selection) {
        g_selection = u.requested;
        g_late_frames = g_predicted_frames = 0;
    }
    return u;
}
void bind_image(std::uint64_t frame, Image image, const CameraUpdate& update) {
    std::lock_guard lock(g_mutex);
    Bound& b = g_images[frame % 16];
    if (image == Image::kPaired && !(b.set && b.frame == frame)) {
        if (update.active == kCameraLate) ++g_late_frames;
        if (update.active == kCameraPredict) ++g_predicted_frames;
    }
    b = {frame, image, update, true};
}
bool lost_image(std::uint64_t frame) {
    if (!g_in_flight.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(g_mutex);
    const Bound& b = g_images[frame % 16];
    return b.set && b.frame == frame && b.image == Image::kLost;
}
// (switched off since: the turn an image was rendered with stays, what the adapter tells of the mouse does not)
CameraUpdate told_now(CameraUpdate u) {
    if (!g_allowed.load(std::memory_order_relaxed)) { u.aim_qpc = 0; u.turn_per_count[0] = u.turn_per_count[1] = 0; u.pending_pitch = 0; }
    return u;
}
CameraUpdate capture(std::uint64_t frame, const Shared& shared) {
    std::lock_guard lock(g_mutex);
    if (g_in_flight.load(std::memory_order_relaxed)) {
        const Bound& b = g_images[frame % 16];
        if (b.set && b.frame == frame && b.image == Image::kPaired) return told_now(b.update);
        g_open = false;  // (below: no scope)
    }
    if (g_open && g_bound && g_frame != frame) g_ambiguous = true;
    if (g_open && (!g_bound || g_frame == frame)) {
        // Count the first association only. These survive opening the menu,
        // where the current image normally has no applied mouse movement.
        if (!g_bound) {
            if (g_scope.active == kCameraLate) ++g_late_frames;
            if (g_scope.active == kCameraPredict) ++g_predicted_frames;
        }
        g_frame = frame;
        g_bound = true;
        return told_now(g_scope);
    }
    CameraUpdate u{};
    u.requested = shared.settings.predict_camera;
    u.reason = kFeedOff;
    if (u.requested == kCameraPredict && shared.settings.enabled) {
        u.reason = view_status();
        if (u.reason == kFeedOn) u.reason = kViewUnpaired;
    }
    return u;
}

Stats stats() {
    Stats st;
    st.install_error = g_install_error.load(std::memory_order_acquire);
    if (Shared* s = g_shared.load(std::memory_order_acquire)) 
        st.horizon_ms = g_in_flight.load(std::memory_order_acquire) ? s->feed.ahead_ms : s->feed.horizon_ms;
    st.view_status = view_status();
    std::lock_guard lock(g_mutex);
    st.selection = g_selection;
    st.late_frames = g_late_frames;
    st.predicted_frames = g_predicted_frames;
    return st;
}

}  // namespace fw::input_feed
