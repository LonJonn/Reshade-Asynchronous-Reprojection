#include "addon/adapters/xray/xray.hpp"
#include "addon/adapters/host_logic.hpp"

namespace fw::adapters {

void XRayAdapter::on_event(const AdapterEvent& e, Output& out) {
    switch (e.kind) {
    case EventKind::kBindTargets: {
        Ctx& c = ctx(e.context);
        c.bound_known = true;
        c.bound.target = e.target_count ? e.targets[0].resource : 0;
        c.bound.back_buffer = e.target_count && e.targets[0].back_buffer;
        c.bound.depth = e.depth.resource != 0;
        break;
    }
    case EventKind::kDraw: drawn(e, out); break;
    case EventKind::kPresent: presented(out); break;
    case EventKind::kDestroyResource: steps_.erase(e.resource); break;
    case EventKind::kViewport: ctx(e.context).near_view = e.max_depth <= kFirstPersonMaxDepth; break;
    }
}

XRayAdapter::Ctx& XRayAdapter::ctx(std::uint64_t context) {
    if (last_ && last_id_ == context) return *last_;
    Ctx& c = ctx_[context];
    last_id_ = context;
    last_ = &c;
    return c;
}
const XRayAdapter::Ctx* XRayAdapter::find(std::uint64_t context) const {
    if (last_ && last_id_ == context) return last_;
    const auto it = ctx_.find(context);
    if (it == ctx_.end()) return nullptr;
    last_id_ = context;
    last_ = const_cast<Ctx*>(&it->second);
    return last_;
}

bool XRayAdapter::draws_matter(std::uint64_t context) const {
    const Ctx* c = find(context);
    return c && ((c->bound_known && c->bound.back_buffer && c->bound.target) || c->near_view);
}

void XRayAdapter::drawn(const AdapterEvent& e, Output& out) {
    if (!e.writes_colour) return;  // (an occlusion query: not the picture, not the HUD)
    const Ctx* c = find(e.context);
    if (!c || !c->bound_known || !c->bound.back_buffer || !c->bound.target) return;
    const std::uint64_t bb = c->bound.target;
    fw::fourth::State& s = steps_[bb];
    // (X-Ray's rule: before the copy, only a draw of a full-screen quad or less is the picture; after it, any overwriting
    // draw is judged by its shader - the picture's drawn again gives the copy up, another's is an opaque part of the HUD)
    const bool overwriting = e.blend == Blend::kNone && (s.step == 2 || e.vertices <= kMaxPictureVertices);
    if (s.step == 2 && !e.keeps_opacity) opacity_kept_ = false;
    // (E117: the HUD may start with any blending, ROMEO's health bar is additive)
    const fw::fourth::Act act = fw::fourth::step(s, overwriting, e.blend != Blend::kNone, e.pixel_shader);
    if (s.step == 1) hud_context_ = e.context;  // (the picture's: what "no HUD" is said with)
    switch (act) {
    case fw::fourth::Act::Take:
        hud_context_ = e.context;
        took_ = true;
        opacity_kept_ = e.keeps_opacity;
        out.hud_before_d3d11(e.context, bb, HudBefore::kCopyNow);
        break;
    case fw::fourth::Act::GiveUp:
        gave_up_ = true;
        out.hud_before_d3d11(e.context, bb, HudBefore::kGivenUp);
        break;
    case fw::fourth::Act::None: break;
    }
}

void XRayAdapter::presented(Output& out) {
    // (a back buffer the picture was drawn onto with no HUD after it: no HUD this frame - once the HUD has been seen drawn
    // this way at all, so a game that never draws one like this is never told "no HUD")
    std::uint64_t no_hud = 0;
    if (took_ && !gave_up_ && opacity_kept_)
        for (const auto& [bb, s] : steps_)
            if (s.step == 2) out.hud_before_d3d11(hud_context_, bb, HudBefore::kOpacityKept);
    for (const auto& [bb, s] : steps_)
        if (s.step == 1 && seen_ && hud_context_) no_hud = bb;
    steps_.clear();
    if (no_hud) {
        none_ = true;
        out.hud_before_d3d11(hud_context_, no_hud, HudBefore::kNoHudThisFrame);
    }
}

bool XRayAdapter::first_person_draw(const AdapterEvent& e) const {
    if (e.kind != EventKind::kDraw || !e.writes_colour || took_) return false;  // (after the HUD copy: the HUD's)
    const Ctx* c = find(e.context);
    if (!c || !c->near_view) return false;
    // GAMMA leaves the near viewport active for two screen passes after the weapon.
    // Replaying either quad into the coverage mask would hold the whole picture still.
    if (e.blend != Blend::kNone || e.vertices > kMaxPictureVertices) return true;
    return !c->bound_known || c->bound.depth;
}

Verdict XRayAdapter::end_frame() {
    const Verdict v = gave_up_ ? Verdict::kContradicted : (took_ || none_) ? Verdict::kConfirmed : Verdict::kNotSeen;
    if (took_ && v == Verdict::kConfirmed) seen_ = true;  // E121: only a copy kept through the frame proves the HUD pattern.
    took_ = gave_up_ = none_ = opacity_kept_ = false;
    return v;
}

void XRayAdapter::reset() {
    ctx_.clear();
    last_ = nullptr;
    last_id_ = 0;
    steps_.clear();
    // (E117: seen_ stays, it is about the game, not the swap chain. Forgotten, a game with its HUD hidden was never trusted again)
    hud_context_ = 0;
    took_ = gave_up_ = none_ = opacity_kept_ = false;
}

// S.T.A.L.K.E.R. Anomaly's Direct3D 11 executables (AnomalyDX11.exe, AnomalyDX11AVX.exe; the modded ones keep the names).
bool xray_matches(const GameInfo& game) { return exe_name(game.exe_path).rfind(L"anomalydx11", 0) == 0; }
std::unique_ptr<GameAdapter> xray_create() { return std::make_unique<XRayAdapter>(); }

}  // namespace fw::adapters
