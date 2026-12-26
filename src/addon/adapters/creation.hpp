#pragma once
// The Creation Engine adapter (Direct3D 11). Plain values only (adapter.hpp): tests replay event sequences into it.
// What differs between games (the exe's name, its first-person depth ceiling, its engine build) lives in the game's
// files (fallout4.hpp, fallout4_build.hpp).
//
// HUD (kCapHud): the finished picture reaches the back buffer without a draw (a copy), then the game alpha-blends its
// HUD onto it (Scaleform drawn into a layer of its own, composited with a blended draw). So, on a back buffer each frame:
// - the first alpha-blended draw writing colour: the HUD's turn - copy the back buffer now (HudBefore::kCopyNow);
// - an overwriting draw writing colour after that copy: the picture drawn again, the copy is not HUD-less (kGivenUp).
// The picture's own arrival is never seen, so "no HUD this frame" is never said (the producer's own paths judge those).
// Verdict per frame: confirmed when a copy was kept, contradicted when it was given up, not seen otherwise.
//
// First person (kCapFirstPerson): the hands, weapon and Pip-Boy are drawn with viewport 0's depth range [0, max_depth]
// (Fallout 4: [0, 0.01]; scenery: [0.01, 1]) into the G-buffer with a depth buffer bound. A colour draw with a pixel
// shader in that viewport (MaxDepth > 0: Scaleform uses [0, 0]) and a depth buffer bound, not on a back buffer, before
// this frame's HUD copy, is first-person. The depth pre-pass has no pixel shader and is left out so each model is drawn
// once into the mask.
//
// Input feed, exact mouse timing, play state, exact camera and view turn (kCapInputFeed, kCapDirectCamera, kCapViewTurn): creation_view.hpp.
// Foreground mouse (kCapForegroundMouse): toolkit/mouse_observer.hpp.
#include "addon/adapters/adapter.hpp"
#include <unordered_map>

namespace fw::adapters {

struct CreationRenderDesc {
    float first_person_max_depth = 0.0101f;  // (0.01, plus rounding)
};

class CreationAdapter final : public GameAdapter {
public:
    explicit CreationAdapter(CreationRenderDesc desc = {}) : desc_(desc) {}

    std::uint32_t capabilities() const override {
        return kCapHud | kCapFirstPerson | kCapInputFeed | kCapViewTurn | kCapForegroundMouse | kCapDirectCamera;
    }
    void on_event(const AdapterEvent& event, Output& out) override;
    Verdict end_frame() override;
    void reset() override;
    bool first_person_draw(const AdapterEvent& e) const override;
    bool first_person_depth(float& lo, float& hi) const override {
        lo = 0.0f;
        hi = desc_.first_person_max_depth;
        return hi > lo;
    }
    // (E030) A draw matters only on a context with a back buffer bound (the HUD steps) or with viewport 0 in the near
    // depth range and a depth buffer bound (first person). Everything else (3D scenery, shadows, post, Scaleform [0, 0])
    // is skipped before taking the host lock.
    bool draws_matter(std::uint64_t context) const override;
    bool needs_target_details() const override { return false; }

private:
    struct Ctx {
        std::uint64_t target = 0;  // render target 0 (0: none)
        bool back_buffer = false;
        bool depth = false;        // a depth-stencil bound
        bool near_view = false;    // viewport 0 in (0, first_person_max_depth]
    };
    void drawn(const AdapterEvent& e, Output& out);
    Ctx& ctx(std::uint64_t context);
    const Ctx* find(std::uint64_t context) const;

    CreationRenderDesc desc_;
    std::unordered_map<std::uint64_t, Ctx> ctx_;
    mutable std::uint64_t last_id_ = 0;
    mutable Ctx* last_ = nullptr;
    std::unordered_map<std::uint64_t, bool> copied_;  // per back buffer, this frame: HUD copy taken
    bool took_ = false, gave_up_ = false;             // this frame
};

}  // namespace fw::adapters
