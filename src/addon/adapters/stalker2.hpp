#pragma once
// The S.T.A.L.K.E.R. 2 adapter (Stalker2-Win64-Shipping.exe, Unreal Engine 5.5.4, Direct3D 12). Plain values only (adapter.hpp).
//
// The game hands over its exact camera and HUD-less picture through Streamline: neither is offered again here (no kCapDirectCamera,
// no kCapHud). What the adapter gives (docs/game-adapters.md "S.T.A.L.K.E.R. 2"):
// - kCapForegroundMouse: the game's own raw mouse input, observed (stalker2_view.hpp).
// - kCapInputFeed, kCapViewTurn: the predictive view, the hands and weapon turned with it (stalker2_view.hpp; off until switched on).
// - kCapFirstPerson: the hands and weapon, told from the frame's planes and not from draws (stalker2_first_person.hpp).
#include "addon/adapters/adapter.hpp"
#include "addon/adapters/stalker2_first_person.hpp"

namespace fw::adapters {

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
    Stalker2FirstPerson first_;
};

bool stalker2_matches(const GameInfo& game);
std::unique_ptr<GameAdapter> stalker2_create();

}  // namespace fw::adapters
