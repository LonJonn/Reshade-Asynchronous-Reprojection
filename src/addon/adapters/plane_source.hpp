#pragma once
// The game adapter's plane signal (adapter.hpp PlaneSignal) followed through the producer's frames: the plane copied where the game hands
// its depth on (or, a G-buffer target, where it finishes writing it), measured at the frame's present, judged by the adapter, and turned
// into the frame's coverage once it is trusted. Header-only and without ReShade: host.cpp uses it in the game, the tests on their device.
#include "addon/adapters/host_logic.hpp"
#include "addon/transport/producer.hpp"
#include "addon/viewmodel/viewmodel_cover12.hpp"
#include <cmath>
#include <functional>
#include <mutex>

namespace fw::adapters {

// The picture's rectangle on the back buffer: the whole of it where the shapes agree; else unknown (w 0) - the bars round a picture
// of another shape are not guessed.
inline viewmodel_cover12::Rect whole_picture(std::uint32_t w, std::uint32_t h, std::uint32_t render_w, std::uint32_t render_h) {
    if (!w || !h || !render_w || !render_h) return {};
    const double a = double(w) * render_h, b = double(h) * render_w;
    return std::abs(a - b) <= 0.01 * a ? viewmodel_cover12::Rect{0, 0, w, h} : viewmodel_cover12::Rect{};
}
// The depth value at `distance` in front of the camera (projection: row vectors, clip.w = +-z); < 0: none.
inline float depth_at(const float (&p)[16], float distance) {
    const float z = p[11] < 0 ? -distance : distance;
    const float w = z * p[11];
    const float d = w > 0 ? (z * p[10] + p[14]) / w : -1.0f;
    return d >= 0 && d <= 1 ? d : -1.0f;
}

// kDepth: of this many of a frame's pixels one may lie in the gap (a blade of grass, a spark) and it still counts as empty.
constexpr std::uint32_t kGapStray = 5000;

class PlaneSource final : public FrameTap {
public:
    using Rect = viewmodel_cover12::Rect;
    // run: calls into the adapter under the host's lock and fault guard; wanted: the mask is wanted now; picture: where the rendered image
    // lies on the back buffer (empty function: whole_picture).
    PlaneSource(HostCore& core, std::function<bool(const std::function<void()>&)> run, std::function<bool()> wanted,
                std::function<Rect(const SlotMeta&)> picture = {})
        : core_(core), run_(std::move(run)), wanted_(std::move(wanted)), picture_(std::move(picture)) {}

    bool signal(PlaneSignal& s) const {
        bool have = false;
        return wanted_ && wanted_() && run_([&] { have = core_.first_person_plane(s); }) && have;
    }
    void tagged(std::uint64_t frame, Tex kind, ID3D12Resource* source, D3D12_RESOURCE_STATES state, const TexInfo& a, ID3D12GraphicsCommandList* list) override {
        PlaneSignal s;
        if (kind != kDepth || !signal(s) || s.source != PlaneSignal::kStencil) return;
        viewmodel_cover12::take(frame, source, state, list, true, {a.ext_x, a.ext_y, a.ext_w, a.ext_h});
    }
    // (kTarget, from the host's barrier event: the target the game just finished writing)
    void written(std::uint64_t frame, ID3D12Resource* source, D3D12_RESOURCE_STATES state, ID3D12GraphicsCommandList* list) {
        viewmodel_cover12::take(frame, source, state, list, false, {});
    }
    bool presenting(const Present& p, Cover& out) override {
        PlaneSignal s;
        if (!signal(s)) return false;
        for (viewmodel_cover12::Measured m; viewmodel_cover12::poll(m);) {
            PlaneMeasure pm{m.pixels, m.marked, m.marked_near, m.near_all, m.depth_min, m.depth_max, m.marked_tested, m.marked_carried,
                                  m.marked_world, m.rest_tested, m.rest_carried};
            // (measured before the signal was changed for another: says nothing of this one)
            if (!s.depth_too && m.by_depth != (s.source == PlaneSignal::kDepth)) continue;
            pm.by_depth = m.by_depth;
            static_assert(sizeof(pm.bins) == sizeof(m.bins) && viewmodel_cover12::kBinsPerOctave == 6);
            for (unsigned i = 0; i < viewmodel_cover12::kBins; ++i) pm.bins[i] = {m.bins[i].pixels, m.bins[i].carried, m.bins[i].world};
            run_([&] { core_.first_person_measured(pm); });
            measured_frame_ = m.frame;
        }
        if (!signal(s)) return false;  // (kDepth: how near is what the numbers above made it)
        const Camera& c = p.meta->camera;
        const TexInfo &d = p.meta->tex[kDepth], &v = p.meta->tex[kMotion], &b = p.meta->tex[kBackbuffer];
        const bool marks_near = s.depth_too && viewmodel_cover12::whole(p.meta->frame_id, {d.ext_x, d.ext_y, d.ext_w, d.ext_h}, d.width, d.height);
        if (s.depth_too && !marks_near) {  // (no copy of this frame: by distance)
            s.source = PlaneSignal::kDepth;
            s.near_distance = s.else_near; s.gap = s.else_gap; s.most = s.else_most;
        }
        const bool by_depth = s.source == PlaneSignal::kDepth;
        // (the game's own camera and full motion only: an estimated one was made from the very pixels judged by it)
        const bool camera = c.valid && !c.estimated && !c.reset;
        const float limit = camera && s.near_distance > 0 ? depth_at(c.view_to_clip, s.near_distance) : -1.0f;
        const float guard = by_depth && limit > 0 && s.gap > s.near_distance ? depth_at(c.view_to_clip, s.gap) : -1.0f;
        if (!p.depth || !p.motion || !camera || (!by_depth && limit < 0)) return false;
        viewmodel_cover12::Frame f;
        f.frame = p.meta->frame_id;
        f.depth = p.depth; f.motion = p.motion; f.picture = p.backbuffer;
        f.depth_ext = {d.ext_x, d.ext_y, d.ext_w, d.ext_h};
        f.motion_ext = {v.ext_x, v.ext_y, v.ext_w, v.ext_h};
        f.out_w = b.width; f.out_h = b.height;
        f.picture_rect = picture_ ? picture_(*p.meta) : whole_picture(b.width, b.height, d.ext_w, d.ext_h);
        std::copy(c.clip_to_prev_clip, c.clip_to_prev_clip + 16, f.clip_to_prev);
        for (int i = 0; i < 2; ++i) { f.mv_scale[i] = c.mvec_scale[i]; f.jitter[i] = c.jitter[i]; }
        f.jitter_sign = s.jitter_sign;
        f.margin = s.margin;
        f.near_depth = by_depth && !(guard > 0) ? 0.0f : limit;
        if (by_depth || marks_near) {
            const float (&m)[16] = c.view_to_clip;
            if (!(std::abs(m[11]) > 0) || !(std::abs(m[14]) > 0)) return false;
            f.by_depth = by_depth;
            f.bins = f.near_only = marks_near;
            f.guard_depth = guard;
            f.guard_limit = d.ext_w * d.ext_h / kGapStray;
            f.most = s.most;
            f.distance[0] = m[14] / m[11];
            f.distance[1] = -m[10] / m[11];
        }
        f.depth_inverted = c.depth_inverted != 0;
        f.mark = {s.channel, s.mask, s.value};
        if (!viewmodel_cover12::measure(f, p.list)) return false;
        // (the last judgement at most 8 frames old: a stall, or the numbers no longer coming, and it says nothing of this frame)
        bool given = false;
        run_([&] { given = core_.first_person_depth(out.lo, out.hi); });
        if (!given || f.frame - measured_frame_ > 8 || !(f.near_depth > 0) || (marks_near && !s.use_marks)) return false;
        // (the slice is what may be marked, not a range measured on an earlier frame)
        if (by_depth || marks_near) { out.lo = f.depth_inverted ? limit : 0.0f; out.hi = f.depth_inverted ? 1.0f : limit; }
        out.texture = viewmodel_cover12::cover(f, p.list);
        return out.texture != nullptr;
    }

private:
    HostCore& core_;
    std::function<bool(const std::function<void()>&)> run_;
    std::function<bool()> wanted_;
    std::function<Rect(const SlotMeta&)> picture_;
    std::uint64_t measured_frame_ = 0;
};

}  // namespace fw::adapters
