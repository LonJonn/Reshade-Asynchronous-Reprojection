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
long g_fed_x = 0, g_fed_y = 0;
long g_asked_x = 0, g_asked_y = 0;  // (asked for by a read, not yet placed)

}  // namespace

void set_shared(Shared* shared) { g_shared.store(shared, std::memory_order_release); }
void set_allowed(bool allowed) { g_allowed.store(allowed, std::memory_order_relaxed); }
void set_install_error(const char* error) { g_install_error.store(error, std::memory_order_release); }

void change_at_read(int& dx, int& dy) {
    dx = dy = 0;
    Shared* s = g_shared.load(std::memory_order_acquire);
    if (!s) return;
    InterlockedIncrement(&s->feed.reads);
    double target[2];
    LONG reason = kFeedOff;
    const bool change = feed_target(s->feed, s->settings, s->overlay_open != 0, g_allowed.load(std::memory_order_relaxed), qpc_now(),
                                    s->qpc_frequency, target, reason);
    g_reason.store(reason, std::memory_order_relaxed);
    if (!change) return;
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
    if (!s) return;
    PredictFeed& f = s->feed;
    const LONG64 n = f.fed_count;
    f.fed[n % PredictFeed::kRing] = {qpc_now(), std::int32_t(dx), std::int32_t(dy)};
    InterlockedExchange(&f.fed_x, LONG(g_fed_x));
    InterlockedExchange(&f.fed_y, LONG(g_fed_y));
    InterlockedIncrement(&f.fed_reads);
    InterlockedExchange64(&f.fed_count, n + 1);  // (after the entry and the totals: a full barrier)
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
    std::lock_guard lock(g_mutex);
    st.fed_x = g_fed_x; st.fed_y = g_fed_y;
    return st;
}

}  // namespace fw::input_feed
