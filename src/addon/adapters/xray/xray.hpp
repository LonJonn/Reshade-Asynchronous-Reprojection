#pragma once
// The X-Ray engine adapter (S.T.A.L.K.E.R. Anomaly, Direct3D 11 renderer). Plain values only (adapter.hpp): the tests
// replay event sequences into it.
//
// HUD (kCapHud): X-Ray draws the finished picture onto the back buffer with one full-screen draw (6 vertices or fewer, no
// blending), then blends its HUD straight onto it, a depth buffer bound all along. That is the fourth HUD pattern
// (fourth_pattern.hpp), whose steps this adapter shares - but ui_layer's own Direct3D 11 use of it takes only draws without
// a depth buffer bound, to tell a HUD from transparent 3D drawn into the back buffer, and X-Ray binds one. The stand-in rule
// here (the picture is a draw of 6 vertices or fewer) is tuned on Anomaly alone, so it lives in this adapter. It tells the
// producer:
// - the first blended draw after the picture draw, alpha-blended or additive (E117): the HUD's turn - copy the back buffer now
//   (HudBefore::kCopyNow);
// - the picture's pixel shader drawing again after that copy: the copy is not HUD-less after all (kGivenUp);
// - every draw after that copy blended with its opacity kept in the back buffer's alpha: said at the present (kOpacityKept). A scope is such
//   a draw, a picture over most of the screen: from the two pictures alone it came out 40% see-through (E107);
// - a picture draw and no HUD before the present: the back buffer itself is HUD-less (kNoHudThisFrame).
// Draws writing no colour (X-Ray's occlusion queries draw onto the back buffer that way) are left out.
// Verdict per frame: confirmed when the sequence held (a copy kept, or no HUD), contradicted when a copy had to be given
// up, not seen otherwise (menus, loading screens).
//
// First person (kCapFirstPerson). X-Ray draws the hands and weapon into the near end of the depth range
// (viewport 0 MaxDepth 0.02, rmNear, plus rounding). Track colour draws in that viewport before the HUD copy.
// Exclude unblended draws of at most six vertices without a depth buffer, as GAMMA uses these for screen passes.
// The models leave depth in [0, kFirstPersonMaxDepth] (measured in Anomaly with SSS).
//
// Input feed (kCapInputFeed): X-Ray reads its mouse through DirectInput 8 - xray_input.hpp.
// View turn (kCapViewTurn): the rendered camera turned without the game's aim, by hooks on the engine - xray_view.hpp.
// Foreground mouse (kCapForegroundMouse): the raw input DirectInput takes the mouse from, observed on its thread - toolkit/mouse_observer.hpp.
// Direct camera (kCapDirectCamera, E030): Device's verified camera captured as each frame's rendering starts - xray_view.hpp.
#include "addon/adapters/adapter.hpp"
#include "addon/hud/fourth_pattern.hpp"
#include <unordered_map>

namespace fw::adapters {

class XRayAdapter final : public GameAdapter {
public:
    static constexpr std::uint32_t kMaxPictureVertices = 6;  // (a full-screen quad as two triangles, or fewer)

    static constexpr float kFirstPersonMaxDepth = 0.0201f;

    std::uint32_t capabilities() const override {
        return kCapHud | kCapFirstPerson | kCapInputFeed | kCapViewTurn | kCapForegroundMouse | kCapDirectCamera;
    }
    void on_event(const AdapterEvent& event, Output& out) override;
    Verdict end_frame() override;
    void reset() override;
    bool first_person_draw(const AdapterEvent& e) const override;
    bool first_person_depth(float& lo, float& hi) const override { lo = 0.0f; hi = kFirstPersonMaxDepth; return true; }
    // (E030) A draw matters only on a context with a back buffer bound (the HUD's steps) or with viewport 0 squashed into the
    // near depth (first person): every other draw - the 3D scene, shadows, post-processing - leaves the adapter as it is.
    bool draws_matter(std::uint64_t context) const override;
    bool needs_target_details() const override { return false; }  // (render target 0's handle and back-buffer bit, and the depth buffer's handle)

private:
    struct Bound {
        std::uint64_t target = 0;  // render target 0 (0: none)
        bool back_buffer = false;
        bool depth = false;  // a depth-stencil bound
    };
    // What each context was told: its targets (once bound) and whether viewport 0 is squashed into the near depth.
    struct Ctx {
        Bound bound;
        bool bound_known = false;
        bool near_view = false;
    };
    void drawn(const AdapterEvent& e, Output& out);
    void presented(Output& out);
    Ctx& ctx(std::uint64_t context);
    const Ctx* find(std::uint64_t context) const;

    std::unordered_map<std::uint64_t, Ctx> ctx_;  // per context (nodes stay put: the last one looked up is kept below)
    mutable std::uint64_t last_id_ = 0;
    mutable Ctx* last_ = nullptr;
    std::unordered_map<std::uint64_t, fw::fourth::State> steps_;  // per back buffer, this frame
    bool seen_ = false;               // the HUD has been seen drawn this way (before that, "no HUD" is never said); kept over a reset
    std::uint64_t hud_context_ = 0;   // the context the picture or the HUD was last drawn on
    bool took_ = false, gave_up_ = false, none_ = false;  // this frame
    bool opacity_kept_ = false;  // ...every draw since the copy kept its opacity
};

bool xray_matches(const GameInfo& game);
std::unique_ptr<GameAdapter> xray_create();

}  // namespace fw::adapters
