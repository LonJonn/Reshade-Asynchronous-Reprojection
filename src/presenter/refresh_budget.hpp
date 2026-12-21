#pragma once
// The warp's share of the GPU (E025; tests/refresh_budget_tests.cpp). A warped refresh is drawn on the presenter's high-priority
// queue. Before E025 it was drawn on every refresh, whatever it cost and even when the result could only be the same picture
// as the one already on screen.
// GAMMA, E024, 2026-12-21 (Data/runs/20261221-gamma-148369064906/E024-freeze.md): a stall in the game left one frame shown for
// seconds, turned 17-30 degrees. Each refresh redrew that same warp at 3.9-4.1 ms on a 4.17 ms refresh (240 Hz), using 95-100%
// of the GPU. The game got 1-2% of it, made 0-1 frames a second, and was frozen for 5-10 s. Each freeze ended in the same second
// the warp stopped.
// Two rules, decided before anything is recorded for the refresh (work recorded can no longer be dropped - Renderer::skip_frame):
//  1. Repeat: the warp would draw exactly what is on screen - the same frame shown and taken in, the same transform, the same
//     moving-object state - so nothing is drawn and the picture on screen stays (as a frame shown as it is already did).
//  2. Thin: the warp's measured cost would take more than `share` of the GPU at this refresh rate, so a refresh is drawn only
//     when its credit allows (credit fills by share x refresh period per refresh). A refresh that shows a new game frame is
//     always drawn. With cost C and budget B = share x period, about B/C of the refreshes are drawn: the warp's average use
//     stays at `share`.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace fw {

// What a warped refresh would draw, as far as it can change the picture.
struct PictureKey {
    bool valid = false;
    std::uint64_t shown = 0;   // the game frame shown
    std::uint64_t taken = 0;   // ...and the newest taken in (the background memory follows it)
    float m[16] = {};          // the warp's source clip -> target clip
    float m_input[16] = {};    // the input's part (two shares), when used
    bool input = false;
    int generated = -1;        // the game's own generated image shown (-1: none)
    float held_back = 0;       // moving things and the held weapon: their moment
    bool held_between = false;
    int objects = 0;           // objects between frames (0 off, 1 shift, 2 blend)
    std::uint32_t w = 0, h = 0;

    bool same_as(const PictureKey& o) const {
        if (!valid || !o.valid || shown != o.shown || taken != o.taken || input != o.input || generated != o.generated ||
            held_back != o.held_back || held_between != o.held_between || objects != o.objects || w != o.w || h != o.h)
            return false;
        for (int i = 0; i < 16; ++i)
            if (m[i] != o.m[i] || (input && m_input[i] != o.m_input[i])) return false;
        return true;
    }
};

struct RefreshBudget {
    enum Decision { kDraw = 0, kRepeat = 1, kThin = 2 };
    double share = 0.5;        // of the GPU's time the warp may use on average (0: no thinning; repeats still skipped)
    double cost_ms = 0;        // the warp's measured GPU time, smoothed
    double credit_ms = 0;
    bool thinning = false;     // (this refresh: its period known and a share set)
    PictureKey on_screen;      // the warp picture presented last (invalid: what is on screen is anything else)
    std::uint32_t drawn = 0, repeated = 0, thinned = 0;  // (since the last report)

    // A warped refresh's measured GPU time (once per measurement).
    void measured(double ms) {
        if (!(ms > 0) || !std::isfinite(ms)) return;
        cost_ms = cost_ms > 0 ? 0.75 * cost_ms + 0.25 * ms : ms;
    }
    // Every refresh, before deciding: its share of the GPU added (period_ms 0: the refresh rate is not known - no thinning).
    void refresh(double period_ms) {
        thinning = period_ms > 0 && share > 0;
        if (!thinning) { credit_ms = 0; return; }
        const double budget = share * period_ms;
        // (capped at one refresh's budget beyond one warp: what a refresh drawn leaves over carries on - the share holds closely -
        // but a long still spell saves up no burst)
        credit_ms = std::min(credit_ms + budget, budget + cost_ms);
    }
    // A refresh that would draw a warp. may_hold: nothing for this refresh needs drawing besides the warp (no debug view, recording,
    // frame counter change, ...) and the picture on screen is still the one presented last.
    Decision decide(const PictureKey& want, bool may_hold) {
        if (may_hold && want.same_as(on_screen)) { ++repeated; return kRepeat; }
        const bool new_frame = !on_screen.valid || want.shown != on_screen.shown;
        if (may_hold && !new_frame && on_screen.valid && thinning && cost_ms > 0 && credit_ms < cost_ms) { ++thinned; return kThin; }
        credit_ms = std::max(credit_ms - cost_ms, -cost_ms);
        ++drawn;
        return kDraw;
    }
    // What was presented: a warp drawn with this key, or anything else (forget it).
    void presented(const PictureKey& key) { on_screen = key; }
    void presented_other() { on_screen.valid = false; }
};

}  // namespace fw
