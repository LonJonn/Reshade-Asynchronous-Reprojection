#pragma once
// Whether what was turned for the renderer reaches it, as plain values. For an engine whose renderer keeps a copy of each model's place that
// the adapter can read: how the copy is laid out is the adapter's (look's `holds`).
#include "addon/adapters/toolkit/view.hpp"
#include <algorithm>
#include <cstdint>
#include <cstring>

namespace fw::adapters::toolkit {

// The renderer's own copy of a model's place against the places the engine had at the
// last views, as sent. It must hold one of those: untouched first, over kNeed views in which the place changed, before anything is
// turned; then the turned one. Holding the untouched place of a view that was turned means the hands stayed behind.
class SceneCheck {
public:
    static constexpr int kKept = 8, kBack = 5, kNeed = 30, kBad = 8;
    enum Held { kNothing, kSent, kBehind, kOther };
    void sent(const void* component, std::uint64_t seq, const Pose& plain, const Pose& as_sent, bool was_turned) {
        rows_[seq % kKept] = {component, seq, plain, as_sent, was_turned};
    }
    // At view `seq`, before sent(): what the renderer holds now - holds(place): whether its copy is that place.
    template <class Holds> Held look(const void* component, std::uint64_t seq, const Holds& holds) {
        Held held = kNothing;
        held_seq_ = 0;
        bool any = false, moved = false, turned_lately = false;
        const Row* last = nullptr;
        for (int k = 1; k <= kBack && std::uint64_t(k) < seq; ++k) {
            const Row& r = rows_[(seq - k) % kKept];
            if (r.component != component || r.seq != seq - k) break;
            any = true;
            turned_lately |= r.turned;
            if (last && std::memcmp(&last->sent, &r.sent, sizeof(Pose))) moved = true;
            last = &r;
            if (held == kNothing && holds(r.sent)) { held = kSent; held_seq_ = r.seq; }
        }
        if (!any) return kNothing;
        if (held == kNothing) {
            held = kOther;
            for (int k = 1; k <= kBack && std::uint64_t(k) < seq; ++k) {
                const Row& r = rows_[(seq - k) % kKept];
                if (r.component != component || r.seq != seq - k) break;
                if (r.turned && holds(r.plain)) { held = kBehind; held_seq_ = r.seq; }
            }
        }
        if (!moved) return held;  // (all the same place: says nothing)
        if (held == kSent) { ++good_; bad_ = std::max(0, bad_ - 1); }
        else if (turned_lately) bad_ += 1;
        else if (!failed()) good_ /= 2;
        if (held == kBehind) ++behind_;
        if (held == kSent && turned_lately) ++followed_;
        return held;
    }
    bool ready() const { return good_ >= kNeed && !failed(); }
    bool failed() const { return bad_ >= kBad || failed_; }
    void latch() { failed_ |= bad_ >= kBad; }
    std::uint64_t followed() const { return followed_; }
    std::uint64_t behind() const { return behind_; }
    const Pose& plain(std::uint64_t seq) const { return rows_[seq % kKept].plain; }
    std::uint64_t held_seq() const { return held_seq_; }  // (look's: the view whose place it is, 0: none)
    int good() const { return good_; }

private:
    struct Row { const void* component = nullptr; std::uint64_t seq = 0; Pose plain{}, sent{}; bool turned = false; };
    Row rows_[kKept];
    int good_ = 0, bad_ = 0;
    bool failed_ = false;
    std::uint64_t followed_ = 0, behind_ = 0, held_seq_ = 0;
};

}  // namespace fw::adapters::toolkit
