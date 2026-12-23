#pragma once
// The S.T.A.L.K.E.R. 2 adapter (Stalker2-Win64-Shipping.exe, Unreal Engine 5.5.4, Direct3D 12). Plain values only (adapter.hpp).
//
// The game hands over its exact camera and HUD-less picture through Streamline: neither is offered again here (no kCapDirectCamera,
// no kCapHud). What the adapter gives (docs/game-adapters.md "S.T.A.L.K.E.R. 2"):
// - kCapForegroundMouse: the game's own raw mouse input, observed (stalker2_view.hpp).
// - kCapInputFeed: listed so the panel can say why there is no predictive view yet; it turns nothing (kCapViewTurn is not offered).
// - kCapFirstPerson, where a classifier for it is passed in: everything it needs goes straight to it.
#include "addon/adapters/adapter.hpp"

namespace fw::adapters {

class Stalker2Adapter final : public GameAdapter {
public:
    // first_person: classifies the hands and weapon (its other capabilities are not passed on); nullptr: none offered.
    explicit Stalker2Adapter(std::unique_ptr<GameAdapter> first_person = nullptr) : first_person_(std::move(first_person)) {}

    std::uint32_t capabilities() const override {
        return kCapForegroundMouse | kCapInputFeed | (first_person_ ? first_person_->capabilities() & kCapFirstPerson : 0u);
    }
    void on_event(const AdapterEvent& e, Output& out) override { if (first_person_) first_person_->on_event(e, out); }
    Verdict end_frame() override { return first_person_ ? first_person_->end_frame() : Verdict::kNotSeen; }
    void reset() override { if (first_person_) first_person_->reset(); }
    bool first_person_draw(const AdapterEvent& e) const override { return first_person_ && first_person_->first_person_draw(e); }
    bool first_person_depth(float& lo, float& hi) const override { return first_person_ && first_person_->first_person_depth(lo, hi); }
    bool draws_matter(std::uint64_t context) const override { return first_person_ && first_person_->draws_matter(context); }
    bool needs_target_details() const override { return first_person_ && first_person_->needs_target_details(); }

private:
    std::unique_ptr<GameAdapter> first_person_;
};

bool stalker2_matches(const GameInfo& game);
std::unique_ptr<GameAdapter> stalker2_create();

}  // namespace fw::adapters
