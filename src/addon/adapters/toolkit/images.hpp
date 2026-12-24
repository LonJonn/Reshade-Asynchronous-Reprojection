#pragma once
// The engine's views against the images that show them, as plain values. An image's camera is what the game hands an upscaler (Streamline's
// constants): it comes later than the view, on another thread, in the same order.
//
// The axes are compared as they are: both must be in the engine's world axes (Streamline's constants are the game's own).
#include "addon/adapters/host_logic.hpp"
#include "addon/adapters/toolkit/view.hpp"
#include "shared/input_feed.hpp"
#include <algorithm>
#include <array>
#include <cstdint>

namespace fw::adapters::toolkit {

// The engine's views against Streamline's cameras, which come later, on another thread, in the same order: the host's own trust
// (Health). A frame says something only while the camera turns - a still one would agree with any view.
class ViewCheck {
public:
    static constexpr int kKept = 16;
    static constexpr double kAgree = 2e-4;  // rad: Streamline's axes are floats
    static constexpr double kTurning = 1e-3;
    struct Match { std::uint64_t seq = 0; int behind = 0; double off = 0; std::int64_t made = 0; Verdict verdict = Verdict::kNotSeen; };

    void add(const EngineView& v) { views_[v.seq % kKept] = v; newest_ = v.seq; }
    // The view the camera shows: the oldest, not older than the last one matched, that agrees; else seq 0 and the nearest one's angle.
    Match camera(const Camera& c) {
        Match m;
        if (!newest_) return m;
        double nearest = 10;
        const std::uint64_t oldest = newest_ >= kKept ? newest_ - kKept + 1 : 1;
        for (std::uint64_t s = std::max(oldest, last_); s <= newest_; ++s) {
            const EngineView& v = views_[s % kKept];
            const double off = std::max(angle_between(v.forward, c.fwd), angle_between(v.up, c.up));
            nearest = std::min(nearest, off);
            if (off > kAgree) continue;
            m.seq = s; m.behind = static_cast<int>(newest_ - s); m.off = off; m.made = v.qpc;
            break;
        }
        bool turning = false;
        if (have_camera_) turning = angle_between(last_forward_, c.fwd) > kTurning;
        std::copy(c.fwd, c.fwd + 3, last_forward_);
        have_camera_ = true;
        if (m.seq) last_ = m.seq;
        else { m.off = nearest; last_ = 0; }
        m.verdict = !turning ? Verdict::kNotSeen : m.seq ? Verdict::kConfirmed : Verdict::kContradicted;
        if (turning) (m.seq ? agreed_ : disagreed_)++;
        health_.add(m.verdict);
        return m;
    }
    Health::State state() const { return health_.state(); }
    std::uint64_t agreed() const { return agreed_; }
    std::uint64_t disagreed() const { return disagreed_; }

private:
    std::array<EngineView, kKept> views_{};
    std::uint64_t newest_ = 0, last_ = 0, agreed_ = 0, disagreed_ = 0;
    float last_forward_[3]{};
    bool have_camera_ = false;
    Health health_;
};

// The game makes a view, and Streamline hears of the image some views later, with a number of its own. Both count on by one, so the
// difference is fixed until something is left out: it says which view the image must be, and the image's camera must agree. After a jump
// the camera alone may say it, where only one view agrees. Never the likeliest: an image that could be a turned view and is not surely
// one is lost (not to be shown as if the camera were known), and nothing is turned until the images have been told apart again.
class Pairing {
public:
    static constexpr int kKept = 32, kNeed = 10, kBehind = 8;  // (an image is at most this many views late)
    enum Kind { kPaired, kPlain, kLost };  // kPlain: not told which, but none it can be was turned
    struct Result { Kind kind = kPlain; std::uint64_t seq = 0; CameraUpdate update{}; };

    // rendered: as handed to the renderer (turned); seq counts on by one.
    void add(const EngineView& rendered, const CameraUpdate& update) {
        views_[rendered.seq % kKept] = {rendered, update};
        newest_ = rendered.seq;
        if (!first_) first_ = newest_;
    }
    // A view passed on unread: no image can be told to be it, and the count stays in step.
    void skip(std::uint64_t seq) {
        views_[seq % kKept] = {};
        newest_ = seq;
        if (!first_) first_ = seq;
    }
    Result image(std::uint64_t frame, const Camera& c) {
        if (have_ && frame == frame_) return result_;  // (told again: the same image)
        have_ = true;
        frame_ = frame;
        result_ = find(frame, c);
        return result_;
    }
    bool ready() const { return streak_ >= kNeed; }
    void restart() { streak_ = 0; }
    std::uint64_t paired() const { return paired_; }
    std::uint64_t plain() const { return plain_; }
    std::uint64_t lost() const { return lost_; }

private:
    struct Entry { EngineView view; CameraUpdate update{}; };
    static bool was_turned(const Entry& e) { return view_mode(e.update.active); }
    static bool agrees(const Entry& e, const Camera& c) {
        return e.view.seq && std::max(angle_between(e.view.forward, c.fwd), angle_between(e.view.up, c.up)) <= ViewCheck::kAgree;
    }
    Result find(std::uint64_t frame, const Camera& c) {
        const std::uint64_t oldest = std::max({first_, newest_ > kBehind ? newest_ - kBehind : 1, last_ + 1});
        int agreeing = 0;
        std::uint64_t only = 0;
        bool turned_agrees = false, turned_any = false;
        if (newest_)
            for (std::uint64_t s = oldest; s <= newest_; ++s) {
                const Entry& e = views_[s % kKept];
                turned_any |= was_turned(e);
                if (!agrees(e, c)) continue;
                ++agreeing;
                only = s;
                turned_agrees |= was_turned(e);
            }
        const std::uint64_t expected = frame - offset_;
        if (known_ && newest_ && expected >= oldest && expected <= newest_ && agrees(views_[expected % kKept], c)) {
            ++streak_;
            return pair(expected);
        }
        streak_ = 0;
        if (agreeing == 1) {
            offset_ = frame - only;
            known_ = true;
            return pair(only);
        }
        known_ = false;
        if (agreeing ? turned_agrees : turned_any) { ++lost_; return {kLost}; }
        ++plain_;
        return {kPlain};
    }
    Result pair(std::uint64_t s) {
        last_ = s;
        ++paired_;
        return {kPaired, s, views_[s % kKept].update};
    }
    std::array<Entry, kKept> views_{};
    std::uint64_t newest_ = 0, first_ = 0, last_ = 0, offset_ = 0, frame_ = 0, paired_ = 0, plain_ = 0, lost_ = 0;
    int streak_ = 0;
    bool known_ = false, have_ = false;
    Result result_;
};

}  // namespace fw::adapters::toolkit
