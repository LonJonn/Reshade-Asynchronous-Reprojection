#include "addon/adapters/creation/creation.hpp"

namespace fw::adapters {

void CreationAdapter::on_event(const AdapterEvent& e, Output& out) {
    switch (e.kind) {
    case EventKind::kBindTargets: {
        Ctx& c = ctx(e.context);
        c.target = e.target_count ? e.targets[0].resource : 0;
        c.back_buffer = e.target_count && e.targets[0].back_buffer;
        c.depth = e.depth.resource != 0;
        break;
    }
    case EventKind::kDraw: drawn(e, out); break;
    case EventKind::kPresent: copied_.clear(); break;
    case EventKind::kDestroyResource: copied_.erase(e.resource); break;
    case EventKind::kViewport:
        ctx(e.context).near_view = e.max_depth > 0.0f && e.max_depth <= desc_.first_person_max_depth && e.min_depth <= 0.0f;
        break;
    }
}

CreationAdapter::Ctx& CreationAdapter::ctx(std::uint64_t context) {
    if (last_ && last_id_ == context) return *last_;
    Ctx& c = ctx_[context];
    last_id_ = context;
    last_ = &c;
    return c;
}

const CreationAdapter::Ctx* CreationAdapter::find(std::uint64_t context) const {
    if (last_ && last_id_ == context) return last_;
    const auto it = ctx_.find(context);
    if (it == ctx_.end()) return nullptr;
    last_id_ = context;
    last_ = const_cast<Ctx*>(&it->second);
    return last_;
}

bool CreationAdapter::draws_matter(std::uint64_t context) const {
    const Ctx* c = find(context);
    return c && ((c->back_buffer && c->target) || (c->near_view && c->depth && !c->back_buffer));
}

void CreationAdapter::drawn(const AdapterEvent& e, Output& out) {
    if (!e.writes_colour || e.deferred) return;
    const Ctx* c = find(e.context);
    if (!c || !c->back_buffer || !c->target) return;
    const std::uint64_t bb = c->target;
    bool& copied = copied_[bb];
    if (!copied && e.blend == Blend::kAlpha) {
        copied = true;
        took_ = true;
        out.hud_before_d3d11(e.context, bb, HudBefore::kCopyNow);
    } else if (copied && e.blend == Blend::kNone && !gave_up_) {
        gave_up_ = true;
        out.hud_before_d3d11(e.context, bb, HudBefore::kGivenUp);
    }
}

bool CreationAdapter::first_person_draw(const AdapterEvent& e) const {
    if (e.kind != EventKind::kDraw || !e.writes_colour || !e.pixel_shader || took_) return false;
    const Ctx* c = find(e.context);
    return c && c->near_view && c->depth && !c->back_buffer;
}

Verdict CreationAdapter::end_frame() {
    const Verdict v = gave_up_ ? Verdict::kContradicted : took_ ? Verdict::kConfirmed : Verdict::kNotSeen;
    took_ = gave_up_ = false;
    return v;
}

void CreationAdapter::reset() {
    ctx_.clear();
    last_ = nullptr;
    last_id_ = 0;
    copied_.clear();
    took_ = gave_up_ = false;
}

}  // namespace fw::adapters
