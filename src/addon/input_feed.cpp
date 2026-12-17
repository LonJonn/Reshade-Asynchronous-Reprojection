// The predicted camera, in the game: see input_feed.hpp.
#include "addon/input_feed.hpp"
#include "shared/input_feed.hpp"

#include <atomic>
#include <cmath>
#include <mutex>

namespace fw::input_feed {
namespace {

std::atomic<Shared*> g_shared{nullptr};
std::atomic<bool> g_allowed{false};
std::atomic<const char*> g_install_error{"not installed (the setting has not been on yet)"};
std::atomic<LONG> g_reason{kFeedOff};
// (the running totals fed; under g_mutex with the ring - a game may read its mouse on more than one thread)
std::mutex g_mutex;
long g_fed_x = 0, g_fed_y = 0;      // (fed into the game's mouse)
long g_asked_x = 0, g_asked_y = 0;  // (asked for by a read, not yet placed)
CameraUpdate g_scope{};
bool g_open = false, g_bound = false, g_paired = false, g_ambiguous = false;
std::uint64_t g_frame = 0;
std::atomic<bool> g_view_allowed{false};
std::atomic<FeedReason> g_view_status{kViewUnavailable};
std::uint32_t g_selection = kCameraOff;
unsigned g_late_frames = 0, g_predicted_frames = 0;

FeedReason view_status() {
    return g_allowed && g_view_allowed ? g_view_status.load(std::memory_order_relaxed) : kFeedNotTrusted;
}

// (under g_mutex, the totals already changed by dx, dy)
void record(Shared& s, std::int64_t qpc, int dx, int dy) {
    PredictFeed& f = s.feed;
    const LONG64 n = f.fed_count;
    f.fed[n % PredictFeed::kRing] = {qpc, std::int32_t(dx), std::int32_t(dy)};
    InterlockedExchange(&f.fed_x, LONG(g_fed_x));
    InterlockedExchange(&f.fed_y, LONG(g_fed_y));
    InterlockedIncrement(&f.fed_reads);
    InterlockedExchange64(&f.fed_count, n + 1);  // (after the entry and the totals: a full barrier)
}

}  // namespace

void set_shared(Shared* shared) {
    if (g_shared.exchange(shared, std::memory_order_acq_rel) == shared) return;
    std::lock_guard lock(g_mutex);
    g_open = g_paired = false;
    g_selection = kCameraOff;
    g_late_frames = g_predicted_frames = 0;
}
void set_allowed(bool allowed) { g_allowed.store(allowed, std::memory_order_relaxed); }
void set_install_error(const char* error) { g_install_error.store(error, std::memory_order_release); }

void change_at_read(int& dx, int& dy) {
    dx = dy = 0;
    Shared* s = g_shared.load(std::memory_order_acquire);
    if (!s) return;
    InterlockedIncrement(&s->feed.reads);
    double target[2]{};
    LONG reason = kFeedOff;
    if (s->overlay_open) { g_reason = kFeedMenu; return; }
    if (s->settings.predict_camera == kCameraLegacy &&
        !feed_target(s->feed, s->settings, false, g_allowed.load(), qpc_now(), s->qpc_frequency, target, reason)) return;
    g_reason.store(reason, std::memory_order_relaxed);
    // Other modes can only repay an outstanding legacy change.
    std::lock_guard lock(g_mutex);
    dx = int(std::lround(target[0]) - (g_fed_x + g_asked_x));
    dy = int(std::lround(target[1]) - (g_fed_y + g_asked_y));
    g_asked_x += dx; g_asked_y += dy;
}

void placed(int asked_x, int asked_y, int dx, int dy) {
    Shared* s = g_shared.load(std::memory_order_acquire);
    std::lock_guard lock(g_mutex);
    g_asked_x -= asked_x; g_asked_y -= asked_y;
    if (!dx && !dy) return;
    g_fed_x += dx; g_fed_y += dy;
    if (s) record(*s, qpc_now(), dx, dy);
}

void set_view_status(FeedReason status) { g_view_status.store(status, std::memory_order_relaxed); }
void set_view_allowed(bool allowed) { g_view_allowed.store(allowed, std::memory_order_relaxed); }

bool observe_reads() {
    const Shared* s = g_shared.load(std::memory_order_acquire);
    return s && s->settings.enabled && view_mode(s->settings.predict_camera) && view_status() == kFeedOn;
}

CameraUpdate begin_view() {
    end_view();
    CameraUpdate u{};
    const Shared* s = g_shared.load(std::memory_order_acquire);
    u.requested = s ? s->settings.predict_camera : kCameraOff;
    u.render_qpc = qpc_now();
    u.reason = !s || !s->settings.enabled || !view_mode(u.requested) ? kFeedOff : view_status();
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
    {
        std::lock_guard lock(g_mutex);
        if (g_fed_x || g_fed_y || g_asked_x || g_asked_y) { u.reason = kViewDraining; return false; }
    }
    u.report_times = s->settings.predict_report_times;
    if (u.requested == kCameraPredict && s->settings.predict_use_margin && s->presenter.overscan_state == 1)
        u.overscan_shown = s->presenter.overscan_shown;
    const double unread[2] = {u.unread[0], u.unread[1]};
    u.reason = view_status();
    if (u.reason != kFeedOn) return false;
    return fw::view_target(s->feed, s->settings, s->overlay_open != 0, true,
                           u.render_qpc, u.read_qpc, s->qpc_frequency, unread, target, u.reason, &u) && u.reason == kFeedOn;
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
CameraUpdate capture(std::uint64_t frame, const Shared& shared) {
    std::lock_guard lock(g_mutex);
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
        auto u = g_scope;
        if (!u.active && (g_fed_x || g_fed_y)) { u.active = kCameraLegacy; u.reason = kViewDraining; }
        return u;
    }
    CameraUpdate u{};
    u.requested = shared.settings.predict_camera;
    u.reason = kFeedOff;
    if (view_mode(u.requested) && shared.settings.enabled) {
        u.reason = view_status();
        if (u.reason == kFeedOn) u.reason = kViewUnpaired;
    }
    if (g_fed_x || g_fed_y) {
        u.active = kCameraLegacy;
        u.reason = u.requested == kCameraLegacy ? kFeedOn : kViewDraining;
    } else if (u.requested == kCameraLegacy) {
        u.reason = g_reason == kFeedOn ? kViewStationary : g_reason.load();
    }
    return u;
}

void missed() {
    if (Shared* s = g_shared.load(std::memory_order_acquire)) InterlockedIncrement(&s->feed.missed);
}

Stats stats() {
    Stats st;
    st.install_error = g_install_error.load(std::memory_order_acquire);
    st.reason = g_reason.load(std::memory_order_relaxed);
    if (Shared* s = g_shared.load(std::memory_order_acquire)) {
        st.reads = s->feed.reads; st.fed_reads = s->feed.fed_reads; st.missed = s->feed.missed;
        st.horizon_ms = s->feed.horizon_ms;
    }
    st.view_status = view_status();
    std::lock_guard lock(g_mutex);
    st.selection = g_selection;
    st.late_frames = g_late_frames;
    st.predicted_frames = g_predicted_frames;
    st.fed_x = g_fed_x; st.fed_y = g_fed_y;
    return st;
}

}  // namespace fw::input_feed
