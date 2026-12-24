#pragma once
// Above 98% of the GPU budget, disable sight reticle holding and the scenery
// remembered behind the weapon. Allow eight seconds before stepping aside, preserving the two former four-second intervals.
// Restore steps that fit below 90% after five seconds of headroom. Repeated
// shortages increase the wait. Toggling reprojection retries immediately.
#include <algorithm>

namespace fw {

struct GuardReading {
    double polled = -1;     // (the reading's time - a new one each poll)
    double own_mb = 0;      // the presenter's use
    double budget_mb = 0;   // ...and its budget
    const char* who = "presenter";
};

struct MemoryGuard {
    int level = 0;
    bool aside() const { return level == 2; }
    // Shared status reserves 3 for the presenter stepping aside.
    unsigned status() const { return aside() ? 3u : unsigned(level); }
    double changed = -1e9, roomy_since = -1, polled = -1, recovered = -1e9, hold = 5.0;
    double before_mb[3] = {}, freed_mb[3] = {};  // (the use when it stepped up to each level, and what that step freed)
    bool measuring = false;
    // (the retry - see above)
    bool retry_on_toggle = true;
    int retry_level = 0;
    double retry_until = -1, retry_hold = 5.0;
    static constexpr double kRetryWindow = 10.0;
    void (*log)(const char* format, ...) = nullptr;

    static const char* what(int level) {
        return level == 1 ? "sight reticle holding and the scenery behind the weapon" : "reprojection (stepped aside, the game as it is)";
    }
    bool retrying(double now) const { return retry_until > now; }
    // (reprojection turned back on: true when the level changed - everything back)
    bool retry(double now) {
        if (!retry_on_toggle || level == 0) return false;
        retry_level = level; retry_hold = hold;
        if (log) log("video memory: reprojection turned back on - everything back (was: %s let go of), checked again for %.0f s", what(level), kRetryWindow);
        level = 0; changed = now; roomy_since = -1; measuring = false;
        retry_until = now + kRetryWindow;
        return true;
    }
    // (on every new reading; true when the level changed)
    bool update(const GuardReading& v, double now) {
        if (v.polled == polled || v.budget_mb <= 0) return false;
        polled = v.polled;
        if (retry_until >= 0) {
            if (now < retry_until && v.own_mb > 0.98 * v.budget_mb) {
                // (still short: back where it was, in one step - its measured frees kept)
                level = retry_level; hold = retry_hold; changed = now; roomy_since = -1; measuring = false; retry_until = -1;
                if (log) log("video memory still short after the retry: %s %.0f MB of a %.0f MB budget - %s let go of again", v.who, v.own_mb, v.budget_mb, what(level));
                return true;
            }
            if (now >= retry_until) {
                retry_until = -1; hold = 5.0;
                if (log) log("video memory: room after the retry (%s %.0f MB of a %.0f MB budget) - stays back", v.who, v.own_mb, v.budget_mb);
            }
        }
        if (measuring && level > 0 && now - changed >= 2.0) {  // (the step's textures retired by now)
            freed_mb[level] = std::max(0.0, before_mb[level] - v.own_mb);
            measuring = false;
        }
        if (now - recovered > 120.0 && now - changed > 120.0) hold = 5.0;  // (quiet for two minutes: back after 5 s again)
        if (v.own_mb > 0.98 * v.budget_mb && !aside() && now - changed >= (level == 1 ? 8.0 : 4.0)) {
            if (now - recovered < 30.0) hold = std::min(hold * 2.0, 30.0);  // (5, 10, 20, 30 s)
            before_mb[++level] = v.own_mb; freed_mb[level] = 0; measuring = true; changed = now; roomy_since = -1;
            if (log) log("video memory short: %s %.0f MB of a %.0f MB budget - %s let go of", v.who, v.own_mb, v.budget_mb, what(level));
            return true;
        }
        if (level > 0 && !measuring && v.own_mb + freed_mb[level] < 0.9 * v.budget_mb) {
            if (roomy_since < 0) roomy_since = now;
            if (now - roomy_since >= hold) {
                // (every step whose memory fits too, at once)
                double back = 0;
                while (level > 0 && v.own_mb + back + freed_mb[level] < 0.9 * v.budget_mb) {
                    back += freed_mb[level];
                    if (log) log("video memory: room again (%.0f MB used + %.0f MB freed, a %.0f MB budget) - %s back", v.own_mb, back, v.budget_mb, what(level));
                    --level;
                }
                changed = recovered = now; roomy_since = -1;
                return true;
            }
        } else roomy_since = -1;
        return false;
    }
};

}  // namespace fw
