#pragma once
// The mouse and the aim, as plain values: the exact turn per count, when it was read, what waits unread, and the turn made of it.
//
// Units: counts are the mouse's own, radians an engine's aim. Signs are the engine's: a gain is negative where a count down (or right)
// lowers the angle. Times are QueryPerformanceCounter's ticks.
#include "addon/adapters/toolkit/view.hpp"
#include "shared/input_feed.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace fw::adapters::toolkit {

// Radians of aim per count, one axis, from the engine itself: the change of the aim over the counts it took in the same view. For a game that
// turns by an exact number per count (no smoothing): two measurements that agree are the gain, and one that does not is either
// something else moving the aim (recoil) or a new gain on its way (a scope): the old one is kept for that one view, then none until two
// agree again. A gain it had before is taken at the first view that shows it (aiming, sprinting: the same few again and again), and one on
// its way from one to another (a zoom) is followed, two views nearly alike being enough. Counts that move nothing: the game is not listening (a menu) - none, until one moves it as measured.
class ExactGain {
public:
    static constexpr double kSame = 0.03;   // of the gain
    static constexpr double kNear = 0.15;   // ...of a gain on its way
    static constexpr int kKnown = 4;        // gains remembered
    static constexpr long kCounts = 2;
    static constexpr double kStill = 1e-7;  // rad
    void add(long counts, double angle) {
        if (std::labs(counts) < kCounts) return;
        if (std::fabs(angle) < kStill) { listening_ = false; last_ = 0; return; }
        const double now = angle / double(counts), before = last_;
        last_ = now;
        if (same(now, gain_)) { odd_ = 0; listening_ = true; gain_ = now; remember(now); return; }
        if (same(now, before)) { odd_ = 0; listening_ = true; gain_ = now; remember(now); return; }
        if (known(now) || same(now, before, kNear)) { odd_ = 0; listening_ = true; gain_ = now; return; }
        ++odd_;
    }
    double gain() const { return listening_ && odd_ < 2 ? gain_ : 0.0; }  // 0: none now
    bool listening() const { return listening_; }
    void reset() { *this = {}; }
    double kept() const { return gain_; }  // the last one taken, fitting or not
    bool took(long counts, double angle) const { return std::labs(counts) >= kCounts && listening_ && !odd_ && gain_ == angle / double(counts); }  // (the last add's)
    void expect(double gain) { gain_ = gain; last_ = 0; odd_ = 0; }  // (told from elsewhere: until measurements say otherwise)

private:
    static bool same(double a, double b, double within = kSame) { return b != 0 && std::fabs(a - b) <= within * std::fabs(b); }
    bool known(double a) const { return std::any_of(known_, known_ + kKnown, [&](double k) { return same(a, k); }); }
    void remember(double a) { if (!known(a)) known_[next_++ % kKnown] = a; }
    double known_[kKnown] = {};
    int next_ = 0;
    double gain_ = 0, last_ = 0;
    int odd_ = 0;
    bool listening_ = false;
};

// The same, remembered by zoom: into a scope the turn per count changes at once, and the first turn there was made with the old one, ten times too
// strong in Fallout 4 - the view jumped ahead and back (E102). When the zoom comes to rest at another, the gain is the one it had there; the first
// time, with a zoom much stronger or weaker, the old one by the magnification: too strong or weak still, but near, until measured. While the zoom
// is on its way nothing is guessed. zoom: any measure in proportion to the magnification.
class ZoomGain {
public:
    void add(long counts, double angle, double zoom) {
        const bool rests = within(zoom, last_zoom_, 1e-3);
        last_zoom_ = zoom;
        if (rests && !within(zoom, at_, kSameZoom)) {
            const Slot *here = find(zoom), *before = find(at_);
            if (here && here->xx >= kEnough) gain_.expect(here->xy / here->xx);
            else if (at_ > 0 && (zoom > at_ * kMuch || zoom * kMuch < at_))
                gain_.expect((before && before->xx >= kEnough ? before->xy / before->xx : gain_.kept()) * at_ / zoom);
            at_ = zoom;
        }
        gain_.add(counts, angle);
        if (!rests || !gain_.took(counts, angle)) return;
        Slot* s = find(zoom);
        if (!s) { s = &slots_[next_++ % kSlots]; *s = {zoom, 0, 0}; }
        s->xx = s->xx * kFade + double(counts) * counts;  // (least squares: a scope's sway averages out)
        s->xy = s->xy * kFade + counts * angle;
    }
    double gain() const { return gain_.gain(); }
    bool listening() const { return gain_.listening(); }
    void reset() { *this = {}; }

private:
    static constexpr int kSlots = 6;
    static constexpr double kSameZoom = 0.02, kMuch = 1.5, kFade = 0.95, kEnough = 100;  // (kEnough: counts squared)
    struct Slot { double zoom = 0, xx = 0, xy = 0; };
    static bool within(double a, double b, double part) { return b > 0 && std::fabs(a - b) <= part * b; }
    Slot* find(double zoom) {
        for (Slot& s : slots_) if (within(zoom, s.zoom, kSameZoom)) return &s;
        return nullptr;
    }
    ExactGain gain_;
    Slot slots_[kSlots];
    int next_ = 0;
    double last_zoom_ = 0, at_ = 0;  // the last view's; the last it rested at
};

// For an engine whose camera takes over the aim's pitch a view late: the pitch the aim has and the camera not yet. The camera shows the aim's pitch of the view before (nearly always), or this one's.
// Whatever else holds them apart - sway, recoil - is left as it is. Degrees in, radians out.
inline double pending_pitch(double camera, double aim, double aim_before) {
    const double change = wrapped_degrees(aim - aim_before);
    return std::fabs(wrapped_degrees(camera - aim_before)) < std::fabs(wrapped_degrees(camera - aim)) ? change * kDegree : 0.0;
}

// When the mouse was last read into a view's aim (qpc). The game reads all there is a few milliseconds before each view. With the mouse
// still nothing says when: then as long before the view as it usually was. (The view before, all that is certain, is a whole frame off:
// walking without turning was shown twice as unevenly - E056.) 0, not told, until the first read is seen: there is no usual wait yet, and the
// view's own time would teach the presenter (EngineClock) that there is none.
class AimTime {
public:
    std::int64_t of(std::int64_t view, std::int64_t view_before, std::int64_t mouse) {
        if (mouse > view_before && mouse <= view) {
            const double wait = double(view - mouse);
            wait_ = wait_ ? wait_ + 0.1 * (wait - wait_) : wait;
            return mouse;
        }
        if (wait_ == 0) return 0;
        return std::max(view_before, view - std::int64_t(wait_));
    }

private:
    double wait_ = 0;
};

// The counts made and not yet taken by the game: all the presenter knows of (PredictFeed::raw) less all the game took, since both last
// rested. The presenter's are often Windows' merged reports, some milliseconds behind: then it knows of fewer than were taken, and
// nothing is claimed. Never more than was reported since shortly before the game's read.
class Ledger {
public:
    static constexpr double kRest = 0.05, kMerged = 0.012;  // s
    void taken(std::int64_t qpc, long dx, long dy) { sum_[0] -= dx; sum_[1] -= dy; taken_qpc_ = qpc; }
    void unread(const PredictFeed& f, std::int64_t now, std::int64_t read, std::int64_t freq, double out[2]) {
        const LONG64 n = f.raw_count;
        if (n < seen_ || n - seen_ > PredictFeed::kRing / 2) { seen_ = n; settled_ = false; }
        for (; seen_ < n; ++seen_) {
            const MouseEvent& e = f.raw[seen_ % PredictFeed::kRing];
            sum_[0] += e.dx; sum_[1] += e.dy;
        }
        const std::int64_t made = n > 0 ? f.raw[(n - 1) % PredictFeed::kRing].qpc : 0;
        if (now - std::max(made, taken_qpc_) > std::int64_t(kRest * double(freq))) { sum_[0] = sum_[1] = 0; settled_ = true; }
        double most[2] = {}, least[2] = {}, after[2] = {};
        const std::int64_t from = read - std::int64_t(kMerged * double(freq));
        for (LONG64 i = n - 1; i >= std::max<LONG64>(0, n - PredictFeed::kRing); --i) {
            const MouseEvent& e = f.raw[i % PredictFeed::kRing];
            if (e.qpc <= from) break;
            const double d[2] = {double(e.dx), double(e.dy)};
            for (int a = 0; a < 2; ++a) {
                (d[a] > 0 ? most : least)[a] += d[a];
                if (e.qpc > read) after[a] += d[a];
            }
        }
        for (int a = 0; a < 2; ++a) out[a] = settled_ ? std::clamp(sum_[a], least[a], most[a]) : after[a];
    }

private:
    double sum_[2] = {};
    std::int64_t taken_qpc_ = 0;
    LONG64 seen_ = 0;
    bool settled_ = false;
};

// One axis of the turn, counts. target and forecast come from view_target, so target - forecast is the measured part that passed
// its gates: zero on an axis it left out (pitch past its limit), whatever the unread counts. The forecast reported is the turn
// beyond that measured part after the cap and rounding - never the raw unread taken from a suppressed zero.
constexpr double kMaxTurn = 0.5;  // radians (a wild estimate is never turned further)
struct AxisTurn { double target; long counts; double angle; float forecast; };  // (target: before cap and rounding)
inline AxisTurn axis_turn(double target, double forecast, double gain) {
    const double measured = target - forecast;
    const double limit = std::floor(kMaxTurn / std::fabs(gain));
    const long counts = std::lround(std::clamp(target, -limit, limit));
    return {target, counts, counts * gain, float(counts - std::lround(std::clamp(measured, -limit, limit)))};
}

}  // namespace fw::adapters::toolkit
