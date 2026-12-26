#pragma once
// Automatic present lead: how long before a refresh its picture is started - as late as it still gets there. No Direct3D: the tests and
// replays of recorded sessions run it as it is.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <vector>

namespace fw::presenter {

// How long the game's frames have waited to be taken in (ticks): one is due after a whole refresh, whether or not it fits before the next.
// Counted from the first frame not taken in, not from the newest: a game faster than the display has a new one every refresh, none of them
// ever a refresh old - Anomaly's pause menu at 240 fps was shown at 1-8 a second (E114).
struct FrameWait {
    std::int64_t since = 0;  // (0: none waiting)
    bool overdue(std::int64_t now, double period) {
        if (!since) since = now;
        return double(now - since) > period;
    }
    void taken() { since = 0; }
};

// Per warped frame, the time from the planned wake-up to its GPU work finished (ready, a window of them), and the refreshes from its target
// refresh to the screen: the usual count (the most common of a window) or more (late: missed its refresh).
// target = p99 of ready + kFinished + margin, at most one refresh; the margin grows with late frames and shrinks slowly while there are none.
// The lead in use glides towards the target a little each refresh (a jump would move the camera's time by
// as much in one refresh: a visible hitch).
// A display that needs its pictures earlier than kFinished shows every one of them a refresh late, with no late frame to see: the lead is
// then raised step by step until they arrive (the margin that took is kept), or up to its limit once - that room is then known not to help.
struct PresentLead {
    // A picture finished this long before a refresh is shown at it, ms (E074: 80 recorded sessions at 240 Hz, 2 million refreshes. The lead
    // was counted from 2.5 ms after the refresh before, where DWM was taken to compose.)
    static constexpr double kFinished = 0.2;
    double lead_ms = 2.0, target_ms = 2.0, margin_ms = 0.75;
    double most_ms = 8.0;
    std::vector<double> ready;
    int refreshes[8] = {}, matched = 0, late = 0, usual = -1;
    int late_logged = 0, matched_logged = 0, prev_r = -1;
    double floor_ms = 0.5;                          // the margin does not shrink below this
    double low_ms = 2.0;                            // the shortest lead of this window
    int from = -1;                                  // trying a longer lead: the refresh count it began with
    double before_ms = 0;                           // ...and the margin
    int accepted = 0;                               // tried without success: this many refreshes late is the display's own,
    double refused_ms = 0;                          // with this much room between a picture finished and its refresh
    double period = 0;
    unsigned prev_count = 0, stat_count = 0, stat_refresh = 0;

    // Once a refresh. Never a whole refresh: started earlier than that, a picture is shown a refresh before its target, and what is
    // late or not can no longer be told (at 240 Hz the lead went to 8 ms and stayed there: E074). Half a millisecond less while pictures
    // usually come a refresh late: the swapchain then frees the loop just after a refresh, and a wake-up due at that refresh is missed and the
    // next one skipped.
    void glide(double period_ms) {
        if (period > 0 && (period_ms > period * 1.1 || period_ms < period * 0.9)) {  // another refresh rate: learned again
            if (from >= 0) margin_ms = before_ms;
            floor_ms = 0.5; from = -1; accepted = 0; refused_ms = 0;
        }
        period = period_ms;
        most_ms = std::clamp(usual > 0 ? period_ms - 0.5 : period_ms, 1.0, 8.0);
        target_ms = std::min(target_ms, most_ms);
        lead_ms = std::min(lead_ms, std::max(period_ms, 1.0));
        lead_ms += std::clamp(target_ms - lead_ms, -0.01, 0.03);  // per refresh: at 120 Hz at most 1.2 ms/s down, 3.6 ms/s up
        low_ms = std::min(low_ms, lead_ms);
    }
    // A picture finished on the GPU, so long after its planned wake-up. (Kept to the newest few hundred: without matched presents nothing
    // else empties them.)
    void finished(double ms) {
        if (ready.size() >= 480) ready.erase(ready.begin(), ready.begin() + 240);
        ready.push_back(ms);
    }
    // Two frame statistics: presents replaced before they were shown (more presents than refreshes showing them) - with the newest frame
    // shown at each refresh, a frame that missed its refresh.
    void statistics(unsigned present_count, unsigned present_refresh) {
        if (!present_count || present_count == stat_count) return;
        if (stat_count && present_count > stat_count && present_refresh > stat_refresh) {
            const unsigned presents = present_count - stat_count, passed = present_refresh - stat_refresh;
            if (presents > passed && presents - passed < 8) late += static_cast<int>(presents - passed);
        }
        stat_count = present_count; stat_refresh = present_refresh;
    }
    // A present came on screen, so many refreshes after its target.
    void shown(unsigned present_count, long long r) {
        if (r < 0 || r >= 8) return;
        if (from >= 0 && lead_ms < target_ms - 0.05) { prev_count = 0; return; }  // (still on its way to the lead being tried)
        ++refreshes[r]; ++matched;
        // Late (a missed refresh): shown a refresh later than the present just before it.
        if (prev_count + 1 == present_count && r > prev_r) ++late;
        prev_count = present_count; prev_r = static_cast<int>(r);
    }
    // Once a second of matched presents (120 of them): the usual refresh count, and the lead from the warp's measured time.
    // automatic: false with the lead set by hand - counted for the log alone, nothing learned from it.
    void settle(bool automatic = true) {
        if (!automatic) {
            ready.clear();
            if (from >= 0) { margin_ms = before_ms; from = -1; }
        }
        if (matched < 120) return;
        int mode = 0;
        for (int k = 1; k < 8; ++k) if (refreshes[k] > refreshes[mode]) mode = k;
        // (the usual count only from a window that mostly agrees: one of mostly late frames would hide them)
        const bool agreed = refreshes[mode] * 10 >= matched * 9;
        if (automatic) {
            const bool timed = ready.size() >= 60;
            double p99 = 0;
            if (timed) {
                const std::size_t k = std::min(ready.size() - 1, ready.size() * 99 / 100);
                std::nth_element(ready.begin(), ready.begin() + static_cast<std::ptrdiff_t>(k), ready.end());
                p99 = ready[k];
                ready.clear();
            }
            if (!(timed && try_longer(mode, agreed, p99)) && usual >= 0)
                margin_ms = late ? std::max(margin_ms, std::min(margin_ms + (late > 2 ? 0.5 : 0.25), 4.0)) : std::max(margin_ms - 0.05, floor_ms);
            if (timed) target_ms = std::clamp(p99 + kFinished + margin_ms, 1.0, most_ms);
        }
        if (usual < 0 || agreed) usual = mode;
        low_ms = lead_ms;
        late_logged += late; matched_logged += matched;
        std::fill(std::begin(refreshes), std::end(refreshes), 0);
        matched = late = 0;
    }

private:
    // Pictures finished in time and all of them shown late: a longer lead tried. True while it is (the margin is then set here).
    bool try_longer(int mode, bool agreed, double p99) {
        const double room = most_ms - p99;
        if (from < 0) {
            if (agreed && mode < accepted) accepted = mode;
            const int fine = room > refused_ms + 1.0 ? 0 : accepted;  // (more room than was tried: worth another try)
            if (!agreed || mode <= fine || low_ms - p99 < kFinished + 0.25 || lead_ms > most_ms - 0.1) return false;
            from = mode; before_ms = margin_ms;
        } else if (agreed && mode < from) {  // they arrive: the margin that took is kept
            floor_ms = margin_ms; from = -1;
            return true;
        } else if (target_ms > most_ms - 0.05) {  // no lead helps
            accepted = from; refused_ms = room; margin_ms = before_ms; from = -1;
            return true;
        }
        margin_ms = std::max(margin_ms, target_ms - p99 - kFinished) + 0.5;
        return true;
    }
};

}  // namespace fw::presenter
