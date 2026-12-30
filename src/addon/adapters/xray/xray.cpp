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
    case EventKind::kDestroyResource: steps_.forget(e.resource); break;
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
    switch (steps_.draw({e.context, bb, e.pixel_shader, e.vertices, e.blend != Blend::kNone, e.keeps_opacity})) {
    case fw::fourth::Act::Take: out.hud_before_d3d11(e.context, bb, HudBefore::kCopyNow); break;
    case fw::fourth::Act::GiveUp: out.hud_before_d3d11(e.context, bb, HudBefore::kGivenUp); break;
    case fw::fourth::Act::None: break;
    }
}

void XRayAdapter::presented(Output& out) {
    ended_ = steps_.present();
    if (ended_.kept) out.hud_before_d3d11(ended_.context, ended_.kept, HudBefore::kOpacityKept);
    if (ended_.none) out.hud_before_d3d11(ended_.context, ended_.none, HudBefore::kNoHudThisFrame);
}

bool XRayAdapter::first_person_draw(const AdapterEvent& e) const {
    if (e.kind != EventKind::kDraw || !e.writes_colour || steps_.took()) return false;  // (after the HUD copy: the HUD's)
    const Ctx* c = find(e.context);
    if (!c || !c->near_view) return false;
    // GAMMA leaves the near viewport active for two screen passes after the weapon.
    // Replaying either quad into the coverage mask would hold the whole picture still.
    if (e.blend != Blend::kNone || e.vertices > kMaxPictureVertices) return true;
    return !c->bound_known || c->bound.depth;
}

Verdict XRayAdapter::end_frame() {
    const Verdict v = ended_.gave_up ? Verdict::kContradicted : (ended_.took || ended_.none) ? Verdict::kConfirmed : Verdict::kNotSeen;
    ended_ = {};
    return v;
}

void XRayAdapter::reset() {
    ctx_.clear();
    last_ = nullptr;
    last_id_ = 0;
    steps_.reset();
    ended_ = {};
}

// S.T.A.L.K.E.R. Anomaly's Direct3D 11 executables (AnomalyDX11.exe, AnomalyDX11AVX.exe; the modded ones keep the names).
bool xray_matches(const GameInfo& game) { return exe_name(game.exe_path).rfind(L"anomalydx11", 0) == 0; }
std::unique_ptr<GameAdapter> xray_create() { return std::make_unique<XRayAdapter>(); }

}  // namespace fw::adapters
