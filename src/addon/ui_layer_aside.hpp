// (E030) ui_layer's own Direct3D 11 HUD discovery standing aside while a trusted game adapter gives the HUD
// (adapters/host.hpp hud_aside). The adapter's word on the back buffer already comes first (claims_back_buffer_hud), and
// on Anomaly none of ui_layer's Direct3D 11 patterns was ever found (eight Lab runs, 21 December 2026), yet its events
// took about 0.5 ms of every game frame on the render thread. Standing aside, its bind, pipeline, clear and draw events
// return at once. Decided at each present, for the next frame: when the adapter is no longer trusted (probation after a
// resize, let go, switched off) discovery resumes - what it followed per context forgotten, since the binds made meanwhile
// were not seen - exactly as on a fresh start. Never on another API.
#pragma once
#include <cstdint>

namespace fw::ui_layer {

struct Aside {
    enum class Change { kNone, kEnter, kLeave };
    bool on = false;
    std::uint32_t entered = 0, left = 0;
    // wanted: the adapter gives the HUD now (and [FrameWarp] HudDiscoveryAside is not 0); d3d11: the game's device.
    Change update(bool wanted, bool d3d11) {
        const bool now = wanted && d3d11;
        if (now == on) return Change::kNone;
        on = now;
        if (now) { ++entered; return Change::kEnter; }
        ++left;
        return Change::kLeave;
    }
};

}  // namespace fw::ui_layer
