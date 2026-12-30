#pragma once
// LARR watches itself (E146): whatever it has learned of a game can be wrong in a game nobody tried. So every refresh the camera it would show is
// held against what must be so in every game, the measures of the made-up games (tests/presenter/made_up_games.cpp) and of the judge of recorded
// sessions (Research, automation/judge.py), and so is PlainCamera's. Only where the first breaks a rule and the other, over the very same
// refreshes, does not, is LARR to blame: a game that stutters or a hand that jerks shows in both.
#include "presenter/camera/pose.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace fw {

// One camera's refreshes counted: how many could be judged by each rule, and how many broke it.
class Evenness {
public:
    enum Rule { kJerky, kUneven, kBack, kLate, kSteps, kRules };
    struct Count { int of = 0, bad = 0; };
    static const char* text(int rule) {
        static const char* const words[] = {"jerky turning", "images that begin with a jump", "turning back", "the walk shown late", "the walk in steps"};
        return words[rule];
    }

    // A refresh: t (s), the number of the image it is made from, and the camera shown. walk: the way from the image before to this one (0: none
    // to judge by), newest: where this one is. Counts are given out once their image is over, as only then it is known whether the game stood still.
    void refresh(double t, std::uint64_t image, const CameraBasis& c, Vec3 newest, Vec3 walk, double period) {
        const double dt = t - at_[6].t;
        if (dt <= 0 || dt > 0.5) { *this = Evenness{}; at_[6] = {t, 0, image, c.fwd}; pos_ = c.pos; return; }
        usual_dt_ = usual_dt_ <= 0 ? dt : usual_dt_ + 0.02 * std::clamp(dt - usual_dt_, -0.5 * usual_dt_, 0.5 * usual_dt_);
        const bool whole = dt > 0.5 * usual_dt_ && dt < 1.6 * usual_dt_;
        if (image != at_[6].image) over(t, period);
        for (int k = 0; k < 6; ++k) at_[std::size_t(k)] = at_[std::size_t(k + 1)];
        const double step = 2 * std::asin(std::min(1.0, length(c.fwd - at_[5].look) / 2)) / dt;
        at_[6] = {t, whole ? step : -1, image, c.fwd};
        // the fourth of seven against the others
        double around = 0;
        bool fair = true;
        for (int k = 0; k < 7; ++k) {
            fair = fair && at_[std::size_t(k)].pace >= 0;
            if (k != 3) around += at_[std::size_t(k)].pace / 6;
        }
        if (fair && around > kSlowest && around < kFastest) {
            const double pace = at_[3].pace;
            count(kJerky, pace < 0.4 * around || pace > 1.6 * around);
            const Vec3 net = at_[6].look - before_;
            if (length(net) > 0.6 * (6 * around + pace) * usual_dt_) count(kBack, dot(at_[3].look - at_[2].look, net) < 0 && pace > 0.1 * around);
        }
        before_ = at_[0].look;
        // the image's own turn: its first refresh, and the rest
        if (whole) { if (refreshes_ == 0) first_ = step; sum_ += step; } else first_ = -1;
        ++refreshes_;
        const double way = length(walk);
        if (whole && way > 0 && period > 0) {
            const Vec3 along = walk * (1 / way);
            // (a frame behind as an image comes, up to a refresh more until it is seen, and some for a delay that varies)
            count(kLate, dot(newest - c.pos, along) / way > 1.7 + 0.5 * usual_dt_ / period);
            count(kSteps, dot(c.pos - pos_, along) / dt < 0.1 * way / period);
        }
        pos_ = c.pos;
    }
    Count take(int rule) { const Count c = done_[std::size_t(rule)]; done_[std::size_t(rule)] = {}; return c; }
    const Count& seen(int rule) const { return done_[std::size_t(rule)]; }

private:
    static constexpr double kSlowest = 0.7, kFastest = 26;  // rad/s: slower the steps are a pixel's, faster it is no hand
    struct At { double t = -1; double pace = -1; std::uint64_t image = 0; Vec3 look{}; };
    void count(int rule, bool bad) { ++now_[std::size_t(rule)].of; now_[std::size_t(rule)].bad += bad; }
    void over(double t, double period) {
        const double lasted = t - began_;
        // (the game stood still: an image up three times as long as is usual, and the jump out of it, are not LARR's)
        const bool stalled = began_ < 0 || lasted > std::max(3 * period, 4.5 * usual_dt_);
        if (!stalled && !stalled_) {
            if (refreshes_ >= 3 && refreshes_ <= 12 && first_ >= 0 && sum_ / refreshes_ > kSlowest && sum_ / refreshes_ < kFastest)
                count(kUneven, first_ > 1.5 * sum_ / refreshes_);
            for (int k = 0; k < kRules; ++k) { done_[std::size_t(k)].of += now_[std::size_t(k)].of; done_[std::size_t(k)].bad += now_[std::size_t(k)].bad; }
        }
        now_ = {};
        stalled_ = stalled;
        began_ = t;
        refreshes_ = 0; first_ = -1; sum_ = 0;
    }
    std::array<At, 7> at_{};
    std::array<Count, kRules> now_{}, done_{};
    Vec3 before_{}, pos_{};
    double usual_dt_ = 0, began_ = -1, first_ = -1, sum_ = 0;
    int refreshes_ = 0;
    bool stalled_ = true;
};

class SelfCheck {
public:
    static constexpr double kSettle = 9;  // s after a start, a pause or a change before anything is judged: all is learned by then
    // How much makes a stretch, and the share (%) from which a rule is broken in it.
    static constexpr std::array<int, Evenness::kRules> kLeast{300, 40, 300, 500, 500};
    static constexpr std::array<double, Evenness::kRules> kMost{10, 10, 3, 25, 15};
    static constexpr int kOf = 4, kBad = 3;             // three of the last four stretches of a rule: LARR's fault
    static constexpr int kSound = 8, kSoundMost = 64;   // so many without one to go back, twice as many each time it was for nothing

    // Every refresh: what LARR would show and what the plain camera would. True where the plain one is to be shown.
    bool refresh(double t, std::uint64_t image, int response, const CameraBasis& own, const CameraBasis& plain, Vec3 newest) {
        if (t - last_ > 0.5 || t < last_ || response != response_) { start(t, response); }
        last_ = t;
        if (image != image_) {
            walk_ = {};
            if (image == image_ + 1 && came_ > 0 && t - came_ < 0.25) {
                const double since = t - came_;
                // (up slowly: a game that drops to a few images a second for a while stands still, and is not to be judged)
                period_ = period_ <= 0 ? since : period_ + (since > period_ ? 0.006 : 0.05) * std::clamp(since - period_, -0.5 * period_, 0.5 * period_);
                const Vec3 way = newest - newest_;
                const double reach = length(way);
                // (the usual step of a walk, near the longest: a stop or a teleport is no step to judge by. Standing still it stays what it was: the
                // view's sway was taken for a walk within seconds, and judged)
                if (reach > usual_) usual_ += 0.1 * std::min(reach - usual_, usual_ > 0 ? usual_ : reach);
                else if (reach > 0.4 * usual_) usual_ += 0.003 * (reach - usual_);
                if (reach > 0.4 * usual_ && reach < 2.5 * usual_ && ++walked_ > 100) walk_ = way;
            }
            image_ = image; came_ = t; newest_ = newest;
        }
        own_.refresh(t, image, own, newest, walk_, period_);
        plain_.refresh(t, image, plain, newest, walk_, period_);
        if (t - since_ < kSettle) { for (int k = 0; k < Evenness::kRules; ++k) { own_.take(k); plain_.take(k); } return fallen_; }
        for (int k = 0; k < Evenness::kRules; ++k)
            if (own_.seen(k).of >= kLeast[std::size_t(k)] && plain_.seen(k).of >= kLeast[std::size_t(k)] / 2) stretch(k, own_.take(k), plain_.take(k));
        return fallen_;
    }
    bool fallen() const { return fallen_; }
    int rule() const { return rule_; }                  // what was broken
    std::uint32_t falls() const { return falls_; }
    // What it was, once after each change (empty: none).
    std::string said() { std::string s; s.swap(said_); return s; }

private:
    void start(double t, int response) {
        if (response != response_) fallen_ = false;  // (another response is another camera: a chance of its own)
        since_ = t; response_ = response;
        own_ = {}; plain_ = {};
        walk_ = {}; came_ = 0; walked_ = 0;
        history_ = {}; sound_ = 0;
    }
    void stretch(int rule, Evenness::Count own, Evenness::Count plain) {
        const double a = 100.0 * own.bad / own.of, b = 100.0 * plain.bad / plain.of;
        const bool broken = a > kMost[std::size_t(rule)], larr = broken && b < 0.5 * a;
        if (fallen_) {
            if (rule != rule_) return;
            sound_ = broken ? 0 : sound_ + 1;
            if (sound_ < need_) return;
            fallen_ = false;
            history_ = {};
            char s[200];
            std::snprintf(s, sizeof s, "self-check: %s is over for %d stretches, LARR's own camera again", Evenness::text(rule), sound_);
            said_ = s;
            return;
        }
        auto& h = history_[std::size_t(rule)];
        h = ((h << 1) | unsigned(larr)) & ((1u << kOf) - 1);
        int bad = 0;
        for (int k = 0; k < kOf; ++k) bad += (h >> k) & 1;
        if (bad < kBad) return;
        need_ = falls_ ? std::min(2 * need_, kSoundMost) : kSound;
        ++falls_;
        fallen_ = true; rule_ = rule; sound_ = 0;
        char s[240];
        std::snprintf(s, sizeof s, "self-check: %s, %.0f %% (at most %.0f), a camera that only glides between the game's images %.0f %%: that one is shown", Evenness::text(rule), a, kMost[std::size_t(rule)], b);
        said_ = s;
    }
    Evenness own_, plain_;
    std::array<unsigned, Evenness::kRules> history_{};
    double last_ = -1, since_ = 0, came_ = 0, period_ = 0, usual_ = 0;
    std::uint64_t image_ = 0;
    Vec3 newest_{}, walk_{};
    int response_ = -1, rule_ = 0, sound_ = 0, need_ = kSound, walked_ = 0;
    std::uint32_t falls_ = 0;
    bool fallen_ = false;
    std::string said_;
};

// The hands and weapon known by their layer of depth (NearLayer), lost and found again and again: the weapon is seen to flicker between held and
// turned with the scenery. One loss is a wall in the way. So many in so short a time, and the older way, by their motion, is taken for a while.
class WeaponCheck {
public:
    static constexpr int kMost = 10;
    static constexpr double kWithin = 30, kBrief = 2, kAway = 120, kAwayMost = 1800;  // (s)
    // A game frame in play at t. held: the layer is held. lost: something is there, and it is not. Neither: nothing that near.
    bool frame(double t, bool held, bool lost) {
        if (away_) {
            if (t < until_) return true;
            away_ = false;
            found_ = {}; was_lost_ = -1;
            said_ = "self-check: the hands and weapon by their layer of depth tried again";
        }
        if (lost && was_held_ && was_lost_ < 0) was_lost_ = t;
        if (held) {
            if (was_lost_ >= 0 && t - was_lost_ < kBrief) {
                std::rotate(found_.begin(), found_.begin() + 1, found_.end());
                found_.back() = t;
                if (found_.front() > 0 && t - found_.front() < kWithin) {
                    away_ = true; ++falls_;
                    until_ = t + length_;
                    length_ = std::min(2 * length_, kAwayMost);
                    char s[200];
                    std::snprintf(s, sizeof s, "self-check: the weapon lost and found %d times in %.0f s, for %.0f s it is held by its motion", kMost, t - found_.front(), until_ - t);
                    said_ = s;
                }
            }
            was_lost_ = -1;
        }
        if (held || lost) was_held_ = was_held_ || held;
        return away_;
    }
    bool away() const { return away_; }
    std::uint32_t falls() const { return falls_; }
    std::string said() { std::string s; s.swap(said_); return s; }

private:
    std::array<double, kMost> found_{};
    double was_lost_ = -1, until_ = 0, length_ = kAway;
    bool was_held_ = false, away_ = false;
    std::uint32_t falls_ = 0;
    std::string said_;
};

}  // namespace fw
