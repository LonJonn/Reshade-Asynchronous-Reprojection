#pragma once
// The S.T.A.L.K.E.R. 2 adapter (Stalker2-Win64-Shipping.exe, Unreal Engine 5.5.4, Direct3D 12). Plain values only (adapter.hpp).
//
// The game hands over its exact camera and HUD-less picture through Streamline: neither is offered again here (no kCapDirectCamera,
// no kCapHud). What the adapter gives (docs/game-adapters.md "S.T.A.L.K.E.R. 2"):
// - kCapForegroundMouse: the game's own raw mouse input, observed (toolkit/mouse_observer.hpp).
// - kCapInputFeed, kCapViewTurn: the predictive view, the hands and weapon turned with it (unreal5_view.hpp; off until switched on).
// - kCapFirstPerson: the hands and weapon, by the mark the game writes on them itself (E052: bit 0x40 of the third G-buffer target's alpha,
//   the evidence in stalker2.cpp), with depth to stand in; judged by toolkit/first_person.hpp.
//
// What the live side needs to know of this build is in stalker2_build.hpp.
#include "addon/adapters/adapter.hpp"
#include "addon/adapters/toolkit/first_person.hpp"

namespace fw::adapters {

// What marks the hands: the setting ([FrameWarp] AdapterFirstPersonSignal names another signal, alone, without a build - "depth": as before
// E052), given before the adapter is made, else the game's own mark.
void stalker2_set_signal(const std::string& text);
PlaneSignal stalker2_hands();

class Stalker2Adapter final : public GameAdapter {
public:
    std::uint32_t capabilities() const override { return kCapForegroundMouse | kCapInputFeed | kCapViewTurn | first_.capability(); }
    void on_event(const AdapterEvent&, Output&) override {}
    Verdict end_frame() override { return Verdict::kNotSeen; }
    void reset() override { first_.reset(); }
    bool first_person_plane(PlaneSignal& s) const override { return first_.plane(s); }
    Verdict first_person_measured(const PlaneMeasure& m) override { return first_.measured(m); }
    const char* first_person_note() const override { return first_.note(); }
    bool first_person_depth(float& lo, float& hi) const override { return first_.depth(lo, hi); }
    bool draws_matter(std::uint64_t) const override { return false; }
    bool needs_target_details() const override { return false; }

private:
    toolkit::FirstPersonPlane first_{stalker2_hands()};
};

// Extra graphics devices kept: against the black screen as it starts (E050). The remembered scenery: made and measured for this game (E049).
constexpr GameTraits kStalker2Traits = {true, true, true};

bool stalker2_matches(const GameInfo& game);
std::unique_ptr<GameAdapter> stalker2_create();

}  // namespace fw::adapters
