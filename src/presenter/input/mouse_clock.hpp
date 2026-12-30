#pragma once
// When the mouse was read into each image, and what a count turns, for a game whose engine does not say (no adapter) - learned from its
// camera against the raw mouse counts (E066, E071).
//
// Such an image is stamped when it comes, 30 to 50 ms after the game read the mouse for it and some milliseconds unevenly
// (S.T.A.L.K.E.R. 2 without Reflex, Fallout 4), or by the game's own mark of its simulation's start, which need not be the read either.
// Two things are learned, per axis:
//  - the wait: of all waits, the one at which the counts made between two images' reads explain the turns between them best;
//  - the turn per count, over several images, where the unevenness of the stamps hardly counts.
// With both, a turning image tells its own read: the moment at which the counts add up to its camera. That holds only for a camera that
// turns by the counts and nothing else. So every turning image is checked - the counts must add up to its camera within kLate before and
// kSlack after the usual read - and nothing is told before kProve images did, or once too many do not (a smoothed camera, a stick).
// Another turn per count (a scope) is found from the last kWindow images; until then an image says less than it seems to. Where the picture's
// field of view is known, it says so before any image does (E142, ZoomLaw).
#include "presenter/camera/pose.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <vector>

namespace fw {

// How a game's turn per count goes with its field of view (E142). Of every field of view the picture rested at, the counts per radian found there
// are kept; a rule that all of them follow - in proportion to the angle (X-Ray), to its tangent, or not at all - holds for the others too, and
// while the view is on its way. A scope that follows none (Fallout 4's, S.T.A.L.K.E.R. 2's) is known from its second time on.
class ZoomLaw {
public:
    // The counts per radian expected at `fov` (radians, vertical) by those in use at `from`; 0: nothing to go by. rests: the picture stays there.
    double expect(double fov, double from, double per, bool rests) const {
        if (rests) if (const Place* p = find(fov)) return p->per;
        if (const int rule = follows(); rule >= 0) {
            const Place* closest = nullptr;  // (from the place nearest: a rule that holds within kHolds is off by less there)
            for (const Place& p : places_) if (p.fov > 0 && (!closest || std::fabs(std::log(p.fov / fov)) < std::fabs(std::log(closest->fov / fov)))) closest = &p;
            return closest->per * shape(rule, closest->fov) / shape(rule, fov);
        }
        // (never zoomed so far: a strong scope most likely turns less by about as much as it magnifies. A little zoom: wait and see)
        const bool strong = fov * kStrong < from || from * kStrong < fov;
        return rests && strong ? per * from / fov : 0.0;
    }
    void found(double fov, double per) {
        Place* p = const_cast<Place*>(find(fov));
        if (!p) { p = &places_[next_++ % places_.size()]; p->fov = fov; }
        p->per = per;
    }
    static bool same(double a, double b, double within = kSame) { return b > 0 && std::fabs(a / b - 1) < within; }

private:
    struct Place { double fov = 0, per = 0; };
    static constexpr double kSame = 0.02, kStrong = 1.5, kHolds = 0.04, kApart = 1.08;
    static constexpr int kRules = 3;
    static double shape(int rule, double fov) { return rule == 0 ? fov : rule == 1 ? std::tan(fov * 0.5) : 1.0; }
    const Place* find(double fov) const {
        for (const Place& p : places_) if (same(fov, p.fov)) return &p;
        return nullptr;
    }
    // The rule the places follow, all of them, and the best of those; -1: none, or only one place so far.
    int follows() const {
        int best = -1;
        double least = kHolds;
        for (int r = 0; r < kRules; ++r) {
            double low = 1e300, high = 0, narrow = 1e300, wide = 0;
            for (const Place& p : places_) if (p.fov > 0) {
                const double k = std::fabs(p.per) * shape(r, p.fov);
                low = std::min(low, k); high = std::max(high, k);
                narrow = std::min(narrow, p.fov); wide = std::max(wide, p.fov);
            }
            if (wide < narrow * kApart) return -1;
            if (high / low - 1 < least) { least = high / low - 1; best = r; }
        }
        return best;
    }
    std::array<Place, 8> places_{};
    std::size_t next_ = 0;
};

class MouseClock {
public:
    // read: s (0: nothing told); gain: radians per count (0: none). lend: the same for the mouse lead (E140), kept through doubts about
    // single images as long as the last of them add up as a whole.
    struct Told { double read = 0, gain[2] = {}, pending_pitch = 0, lend[2] = {}; };

    static constexpr double kLeast = -0.5, kStep = 0.1;  // the waits tried, in frames: kLeast and on by kStep
    static constexpr int kWaits = 56, kBack = 8;
    static constexpr double kSlack = 0.008, kLate = 0.015;  // s: an image's read lies at most kSlack after and kLate before the usual one
    static constexpr int kProve = 30;       // turning images that must agree first
    static constexpr std::size_t kWindow = 12;
    static constexpr double kDelay = 0.05;  // an image teaches this long after its stamp: then all the mouse's reports of its time are in

    // One image: its stamp (s), its camera's yaw (unwrapped) and pitch, whether its camera goes on from the one before (no cut;
    // images missing in between do no harm) and the mouse was the game's.
    // frames: how many of the game's frames on from the image before (images missing in between).
    // fov: the picture's vertical field of view (radians; 0: not known).
    Told add(double t, double yaw, double pitch, bool follows, const MouseHistory& mouse, int frames = 1, double fov = 0) {
        take(mouse);
        waiting_.push_back(stamped(t, yaw, pitch, follows && have_last_ && t > last_t_, frames));
        have_last_ = true;
        last_t_ = t;
        while (!waiting_.empty() && (waiting_.front().t < t - kDelay || waiting_.size() > 16)) {
            learn(waiting_.front());
            waiting_.pop_front();
        }
        zoomed(fov);
        const Told r = tell(newest_);
        if (Axis& x = axis_[0]; resting_ && x.proven && x.fits >= kFits) law_.found(fov, x.per);
        return r;
    }
    bool proven() const { return axis_[0].proven; }
    double wait(int k = 0) const { return newest_.t - newest_.read(axis_[k].wait); }  // (s, of the newest image)
    double gain(int k = 0) const { return axis_[k].per != 0 ? 1 / axis_[k].per : 0.0; }
    double contradicted(int k = 0) const { return axis_[k].wrong; }
    // The stamps are the reads themselves, as far as can be told (a simulation start where the game reads the mouse: X-Ray).
    bool at_stamp() const { return axis_[0].have_wait && std::fabs(axis_[0].wait) < kApart; }
    void reset() { *this = MouseClock{}; }

private:
    // The game's stamps before an image's own, and its usual frame time. A game reads the mouse at one point of its own rhythm: so many whole
    // frames before the image, and a part of one (S.T.A.L.K.E.R. 2: 2.5 frames, 30 to 60 ms with the load; by those stamps it is within
    // about 1 ms, by a fixed time within 4 - E071).
    struct Image {
        double t = 0, theta[2] = {};
        bool follows = false;
        double back[kBack] = {}, frame = 0;
        double read(double wait) const {
            if (wait <= 0) return t - wait * frame;
            const int k = std::min(static_cast<int>(wait), kBack - 3);
            return back[k] - (wait - k) * (2 * (back[k] - back[k + 1]) + (back[k + 1] - back[k + 2])) / 3;
        }
    };
    struct Report { double ts, t, sum[2]; };  // (sum: all counts up to its end)
    struct Point { Image image; double theta, count, noise; };
    struct Axis {
        std::array<double, kWaits> uu{}, uy{}, uu_late{}, uy_late{};  // (over the last 100 turning images or so, and over the last few)
        double yy = 0, yy_late = 0, seen = 0;
        double wait = 0;
        bool have_wait = false, proven = false;
        // What the counts stood at when the mouse was read into the newest image (`at`) and the counts per radian, with their covariance:
        // a Kalman filter over the images, each measured by the counts at its stamp less the wait.
        double at = 0, theta = 0, per = 0, paa = 0, pap = 0, ppp = 0;
        bool running = false;
        std::deque<Point> recent;
        std::array<double, 4> known{};  // (the counts per radian used before: a scope and back)
        double usual = 0, trouble = 0;  // (counts per radian over the last kKeep images; contradictions of late)
        int off = 0, late = 0, noticed = 0;
        double wrong = 0.5;
        int agreed = 0, fits = 0;  // (fits: turning images in a row that agreed, at this field of view)
    };

    Image stamped(double t, double yaw, double pitch, bool follows, int frames) {
        Image b;
        b.t = t; b.theta[0] = yaw; b.theta[1] = pitch; b.follows = follows;
        const double gap = t - last_t_;
        if (!have_last_ || !(gap > 0) || gap > 0.5 || frames < 1 || frames > 8) { stamps_.clear(); }
        else {
            for (int i = frames - 1; i > 0; --i) stamps_.push_back(t - gap * i / frames);
            gaps_[gap_next_++ % kGaps] = gap / frames;
        }
        stamps_.push_back(t);
        while (stamps_.size() > kBack) stamps_.pop_front();
        std::array<double, kGaps> v = gaps_;
        const std::size_t n = std::min<std::size_t>(gap_next_, kGaps);
        std::nth_element(v.begin(), v.begin() + n / 2, v.begin() + std::max<std::size_t>(n, 1));
        b.frame = n ? v[n / 2] : 0;
        for (int k = 0; k < kBack; ++k) {
            const std::size_t have = stamps_.size();
            b.back[k] = std::size_t(k) < have ? stamps_[have - 1 - k] : stamps_.front() - (k - double(have) + 1) * b.frame;
        }
        newest_ = b;
        return b;
    }
    void take(const MouseHistory& mouse) {
        for (auto& v : raw_) v.clear();
        mouse.copy_since(reports_.empty() ? -1e300 : reports_.back().t, raw_[0], raw_[1], raw_[2], raw_[3]);
        for (std::size_t i = 0; i < raw_[1].size(); ++i) {
            if (!reports_.empty() && raw_[1][i] <= reports_.back().t) continue;
            const double x = reports_.empty() ? 0 : reports_.back().sum[0], y = reports_.empty() ? 0 : reports_.back().sum[1];
            reports_.push_back({raw_[0][i], raw_[1][i], {x + raw_[2][i], y + raw_[3][i]}});
        }
        while (reports_.size() > 2 && reports_[1].t < reports_.back().t - 1.0) reports_.pop_front();
    }
    // All counts up to t, each report spread over its gap (MouseHistory).
    double counts(int k, double t) const {
        auto it = std::upper_bound(reports_.begin(), reports_.end(), t, [](double v, const Report& r) { return v < r.t; });
        const double before = it == reports_.begin() ? 0.0 : std::prev(it)->sum[k];
        if (it == reports_.end() || t <= it->ts) return before;
        return before + (it->sum[k] - before) * (t - it->ts) / (it->t - it->ts);
    }

    void learn(const Image& b) {
        const Image a = learned_;
        const bool pair = have_learned_ && b.follows;
        learned_ = b;
        have_learned_ = true;
        for (int k = 0; k < 2; ++k) {
            Axis& x = axis_[k];
            if (!pair) continue;
            const double y = b.theta[k] - a.theta[k];
            const double reach = std::fabs(counts(k, b.read(kLeast)) - counts(k, a.read(kLeast + kStep * kWaits)));
            if (std::fabs(y) > 0.3 || (y == 0 && reach > 0) || (reach < 2 && std::fabs(y) > 1e-5)) continue;  // (not the mouse's turn, or not turned by it)
            if (reach < 2) continue;
            for (double& v : x.uu) v *= kKeep;
            for (double& v : x.uy) v *= kKeep;
            const double weight = 1 / ((2 + 0.1 * reach) * (2 + 0.1 * reach));  // (one fast flick is one image's word, not a hundred's)
            for (double& v : x.uu_late) v *= kKeepLate;
            for (double& v : x.uy_late) v *= kKeepLate;
            x.yy_late = x.yy_late * kKeepLate + weight * y * y;
            x.yy = x.yy * kKeep + weight * y * y;
            x.seen += 1;
            for (int i = 0; i < kWaits; ++i) {
                const double w = kLeast + kStep * i, u = counts(k, b.read(w)) - counts(k, a.read(w));
                x.uu[i] += weight * u * u;
                x.uy[i] += weight * u * y;
                x.uu_late[i] += weight * u * u;
                x.uy_late[i] += weight * u * y;
            }
            find_wait(x);
        }
    }
    // Another wait of late (the game's latency setting switched: S.T.A.L.K.E.R. 2 from 2.5 frames to 0.8): the last few images are told well
    // by it and badly by the one in use. The long memory starts over from them - it would go there over a hundred images.
    static void notice(Axis& x) {
        if (!x.have_wait) return;
        auto fit = [&](int i) { return x.uu_late[i] > 0 ? x.uy_late[i] * x.uy_late[i] / x.uu_late[i] / std::max(x.yy_late, 1e-30) : 0.0; };
        int best = 0;
        for (int i = 1; i < kWaits; ++i) if (fit(i) > fit(best)) best = i;
        const int used = std::clamp(static_cast<int>(std::lround((x.wait - kLeast) / kStep)), 0, kWaits - 1);
        const bool other = best > 0 && best < kWaits - 1 && std::fabs(best - used) * kStep > 0.5 && fit(best) > 0.85 && 1 - fit(used) > 3 * (1 - fit(best)) + 0.1 &&
                           x.uy_late[best] * x.per > 0;
        x.noticed = other ? x.noticed + 1 : 0;
        if (x.noticed < 4) return;
        x.noticed = 0;
        x.uu = x.uu_late; x.uy = x.uy_late; x.yy = x.yy_late;
    }
    void find_wait(Axis& x) {
        notice(x);
        auto fit = [&](int i) { return x.uu[i] > 0 ? x.uy[i] * x.uy[i] / x.uu[i] / std::max(x.yy, 1e-30) : 0.0; };
        int best = 0;
        for (int i = 1; i < kWaits; ++i) if (fit(i) > fit(best)) best = i;
        const bool good = x.seen >= kSeen && best > 0 && best < kWaits - 1 && fit(best) > (x.have_wait ? 0.4 : 0.55);
        if (!good) { if (x.have_wait && !x.proven) lose(x); return; }  // (a proven one is given up by check() alone)
        const double l = fit(best - 1), m = fit(best), r = fit(best + 1), bend = l - 2 * m + r;
        const double w = kLeast + kStep * (best + (bend < 0 ? std::clamp(0.5 * (l - r) / bend, -0.5, 0.5) : 0.0));
        x.usual = x.uu[best] / x.uy[best];
        if (x.per == 0 || x.per * x.usual < 0) { x.per = x.usual; x.ppp = 0.01 * x.per * x.per; x.running = false; }
        if (!x.have_wait || std::fabs(w - x.wait) > kApart) {
            x.wait = w; x.have_wait = true; x.recent.clear();
        }
        else x.wait += kFollow * (w - x.wait);
    }
    static void lose(Axis& x) { x.have_wait = x.proven = x.running = false; x.per = x.trouble = 0; x.agreed = 0; x.wrong = 0.5; x.seen = 0; }

    // The image against the counts: whether they add up, and what they say of the read and the turn per count.
    void check(Axis& x, int k, const Image& b) {
        if (!x.have_wait || x.per == 0) return;
        const double t = b.read(x.wait), c = counts(k, t), step = b.theta[k] - x.theta;
        const double lo = counts(k, t - kLate) - c, soon = counts(k, t - kSlack) - c, hi = counts(k, t + kSlack) - c;
        const double noise = 0.35 * std::max(std::fabs(soon), std::fabs(hi)) + 0.6;  // (a stamp is off by a third of the slack or so)
        x.theta = b.theta[k];
        if (!x.running || !b.follows) {
            x.recent.clear();
            x.recent.push_back({b, b.theta[k], c, noise});
            x.at = c; x.paa = noise * noise; x.pap = 0; x.running = true; x.off = 0;
            return;
        }
        if (x.recent.empty() || step != 0 || std::fabs(c - x.recent.back().count) > 0.5) x.recent.push_back({b, b.theta[k], c, noise});
        if (x.recent.size() > kWindow) x.recent.pop_front();
        const double per = x.per;
        x.at += step * per;
        x.paa += 2 * step * x.pap + step * step * x.ppp + 0.02;
        x.pap += step * x.ppp;
        x.ppp = std::min(x.ppp + (step != 0 ? kDrift * kDrift * per * per : 0.0), 0.01 * per * per);
        const double d = c - x.at, all = x.paa + noise * noise;
        const double over = std::max(d - std::max(-lo, -hi), std::min(-lo, -hi) - d);
        const bool agrees = over <= 1.5 + 0.03 * std::fabs(step * per), turning = std::fabs(c - counts(k, t - 0.1)) >= 10, close = d * d <= 9 * all;
        if (turning && std::fabs(step) > 1e-6) {  // (a camera that stands: a menu, says nothing of how it turns)
            x.wrong += 0.02 * ((agrees && close ? 0.0 : 1.0) - x.wrong);
            x.agreed = std::min(x.agreed + 1, 1000000);
            x.fits = agrees && close ? std::min(x.fits + 1, 1000000) : 0;
            if (!x.proven && x.agreed >= kProve && x.wrong < 0.15) x.proven = true;
            if (x.proven && x.wrong > 0.35) { x.proven = false; x.agreed = 0; x.wrong = 0.5; }
        }
        x.off = agrees ? 0 : x.off + 1;
        x.trouble = turning || !agrees ? 0.8 * x.trouble + (agrees ? close ? 0.0 : 0.4 : 1.0) : x.trouble;
        x.late = close ? 0 : x.late + 1;
        if (x.trouble > 0.9) settle(x, k);
        if (!agrees || x.late >= 5) { x.late = 0; x.at = c; x.paa = noise * noise; x.pap = 0; return; }  // (recoil, a menu, a scope: from here anew)
        const double most = 2.5 * std::sqrt(all), e = std::fabs(d) > most ? d * most * most / (d * d) * 0.3 : d, ka = x.paa / all, kp = x.pap / all;
        x.at += ka * e;
        x.per += std::clamp(kp * e, -0.005 * std::fabs(x.per), 0.005 * std::fabs(x.per));
        x.ppp -= kp * x.pap; x.pap *= 1 - ka; x.paa *= 1 - ka;
    }
    // Contradicted lately: another turn per count (a scope)? Only where the one in use does not explain the last images at any wait - a wait
    // that is off looks like one, where a turn starts or ends - and another does, well.
    void settle(Axis& x, int k) {
        const std::size_t n = x.recent.size();
        if (n < kWindow || x.recent.back().image.t - x.recent.front().image.t > 1.0) return;
        double own = 0;
        const auto off = [&](double per, bool free) {  // (rms, in what the stamps leave open)
            double least = 1e9;
            for (double by = -kLate; by <= kSlack + 1e-9; by += 0.002) {
                double w = 0, a = 0, c = 0, aa = 0, ac = 0, e = 0, at[kWindow];
                for (std::size_t i = 0; i < n; ++i) {
                    const Point& p = x.recent[i];
                    at[i] = counts(k, p.image.read(x.wait) + by);
                    const double q = 1 / (p.noise * p.noise);
                    w += q; a += q * p.theta; c += q * at[i];
                }
                a /= w; c /= w;
                for (std::size_t i = 0; i < n; ++i) { const Point& p = x.recent[i]; const double q = 1 / (p.noise * p.noise); aa += q * (p.theta - a) * (p.theta - a); ac += q * (p.theta - a) * (at[i] - c); }
                if (!(aa > 0) || std::fabs(per) * std::sqrt(aa) < 12) return least;  // (too short a turn to tell)
                const double g = free ? ac / aa : per;
                for (std::size_t i = 0; i < n; ++i) { const Point& p = x.recent[i]; e += std::pow((at[i] - c - g * (p.theta - a)) / p.noise, 2); }
                e = std::sqrt(e / double(n));
                if (e < least) { least = e; if (free) own = g; }
            }
            return least;
        };
        const double now = off(x.per, false);
        if (now < 1.5 || now > 1e8) return;
        double best = 0, least = 0.8;
        for (double v : x.known) if (v != 0) { const double e = off(v, false); if (e < least) { least = e; best = v; } }
        // (a new one only smaller: a scope turns less a count. A camera moved by itself looks like a larger one)
        if (best == 0 && off(x.per, true) < 0.4 && own / x.per > 1.09 && own / x.per < 6) best = own;
        if (best == 0) return;
        remember(x, x.per);
        x.per = best; x.trouble = 0; x.fits = 0;
        x.ppp = 0.0004 * best * best; x.pap = 0;
    }
    // E142: into a scope and out the turn per count changes at once, and settle() takes ten turning images or more to see it. The field of view
    // tells it with the image itself. Wrong, it is contradicted like any other.
    void zoomed(double fov) {
        const double before = last_fov_;
        last_fov_ = fov;
        resting_ = fov > 0 && ZoomLaw::same(fov, before, 1e-3);
        if (!(fov > 0)) return;
        Axis& x = axis_[0];
        if (!(at_fov_ > 0) || x.per == 0) { at_fov_ = fov; return; }
        if (ZoomLaw::same(fov, at_fov_, resting_ ? 0.005 : 1e-3)) return;
        const double per = law_.expect(fov, at_fov_, x.per, resting_);
        if (resting_) x.fits = 0;
        if (per == 0) { if (resting_) at_fov_ = fov; return; }
        at_fov_ = fov;
        const double by = per / x.per;
        if (!(by > 0) || std::fabs(by - 1) < 1e-4) return;
        for (Axis& a : axis_) {
            if (a.per == 0) continue;
            if (std::fabs(by - 1) > 0.08) remember(a, a.per);
            a.per *= by; a.ppp *= by * by; a.pap *= by; a.trouble = 0;
            for (Point& p : a.recent) p.theta = a.theta + (p.theta - a.theta) / by;  // (the last images as if turned by the new one: they still add up)
        }
        held_per_ *= by;
    }
    static void remember(Axis& x, double per) {
        for (double& v : x.known) if (v != 0 && std::fabs(per / v - 1) < 0.08) { v = per; return; }
        std::rotate(x.known.begin(), x.known.end() - 1, x.known.end());
        x.known[0] = per;
    }

    Told tell(const Image& b) {
        Told r;
        for (int k = 0; k < 2; ++k) {
            check(axis_[k], k, b);
        }
        const Axis &x = axis_[0], &p = axis_[1];
        relate();
        // (taken up and dropped while the mouse rests: the shown moment moves by the wait)
        if (telling_ != x.proven && std::fabs(counts(0, b.t) - counts(0, b.t - 0.2)) + std::fabs(counts(1, b.t) - counts(1, b.t - 0.2)) < 2) telling_ = x.proven;
        if (x.have_wait && x.per != 0) held_wait_ = x.wait, held_per_ = x.per;
        if (!telling_) return r;
        if (!x.have_wait || x.per == 0) {  // (lost in the middle of a turn: as it was, until the mouse rests)
            r.read = b.read(held_wait_); r.gain[0] = 1 / held_per_;
            if (related_ >= kRelated) r.gain[1] = 1 / (held_per_ * ratio_);
            if (!lending_) return r;
            r.lend[0] = r.gain[0]; r.lend[1] = r.gain[1];
            return r;
        }
        r.read = b.read(x.wait);
        if (x.trouble < 1.7) r.gain[0] = 1 / x.per;
        double path = 0;
        const bool sound = adds_up(x, std::max(stopped_, b.t - kRecent), path);
        if (lending_ && x.trouble >= 1.7 && !sound) { lending_ = false; stopped_ = b.t; }
        else if (!lending_ && sound && (x.trouble < 1.3 || path >= kShown)) lending_ = true;
        if (x.running && x.off == 0) {
            // Of all reads the likeliest: the counts' distance from the camera's against the read's from the usual one. (Not the nearest moment
            // the counts agree at: where a turn reverses that may be far off, or none.)
            const double usual = r.read, doubt = x.paa + 0.25;
            const auto cost = [&](double by) { const double c = counts(0, usual + by) - x.at; return c * c / doubt + by * by / (kUneven * kUneven); };
            int best = 0;
            for (int i = -30; i <= 12; ++i) if (cost(0.001 * i) < cost(0.001 * best)) best = i;
            const double l = cost(0.001 * (best - 1)), m = cost(0.001 * best), h = cost(0.001 * (best + 1)), bend = l - 2 * m + h;
            r.read = usual + 0.001 * (best + (bend > 0 ? std::clamp(0.5 * (l - h) / bend, -0.5, 0.5) : 0.0));
        }
        const bool own = p.proven && p.trouble < 1.7, tied = related_ >= kRelated;
        if (own || (tied && r.gain[0] != 0)) {
            const double per = tied && r.gain[0] != 0 ? x.per * ratio_ : p.per, wait = own ? p.wait : x.wait + later_, at = b.read(wait);
            r.gain[1] = 1 / per;
            // A pitch read a view before the yaw (Unreal): what the counts have turned the aim by since.
            if (wait - x.wait > 0.3) {
                const double c = counts(1, r.read);
                double least = 0, most = 0;
                for (int i = -4; i <= 4; ++i) {
                    const double d = c - counts(1, at + kSlack * i / 4);
                    if (i == -4) least = most = d;
                    least = std::min(least, d); most = std::max(most, d);
                }
                r.pending_pitch = std::clamp(own && p.running ? c - p.at : c - counts(1, at), least, most) / per;
            }
        }
        if (lending_) {
            r.lend[0] = 1 / x.per;
            r.lend[1] = r.gain[1] != 0 ? r.gain[1] : tied ? 1 / (x.per * ratio_) : 0;
        }
        return r;
    }
    // Whether the turn per count in use still explains the last images as a whole. `trouble` alone does not tell: a view that sways while the
    // mouse rests adds to it, only a turn takes from it, and so each turn after a rest began without the lead (Anomaly, 30 December). A
    // camera that stands while the mouse moves (a menu), or turns by another count (a scope), does not add up. path: the counts gone by.
    static bool adds_up(const Axis& x, double since, double& path) {
        if (x.recent.empty()) return true;
        const Point& b = x.recent.back();
        for (std::size_t i = x.recent.size() - 1; i-- > 0;) {
            const Point& a = x.recent[i];
            if (a.image.t < since) break;
            path += std::fabs(x.recent[i + 1].count - a.count);
            if (std::fabs((b.count - a.count) - (b.theta - a.theta) * x.per) > 3 + kStray * std::fabs(x.per) + 0.1 * path + 2 * (a.noise + b.noise)) return false;
        }
        return true;
    }
    // Pitch and yaw turn by their counts in one proportion, scope or not, and are read a fixed time apart: once seen, the yaw tells for both
    // (a player turns far more than they look up: the pitch alone is found late and lost often).
    void relate() {
        Axis &x = axis_[0], &p = axis_[1];
        if (!x.proven || !p.proven || x.trouble > 0.5 || p.trouble > 0.5) return;
        const double q = p.per / x.per, l = p.wait - x.wait;
        if (related_ == 0) { ratio_ = q; later_ = l; }
        if (std::fabs(q / ratio_ - 1) > 0.05) { if (--related_ <= 0) related_ = 0; return; }  // (it does not hold: found anew)
        const double k = std::max(0.01, 1.0 / (related_ + 1));
        ratio_ += k * (q - ratio_); later_ += k * (l - later_);
        related_ = std::min(related_ + 1, 4 * kRelated);
    }

    static constexpr int kFits = 12;                // (turning images in a row before a turn per count is that field of view's)
    static constexpr int kRelated = 30;             // (images on which both must have held first)
    static constexpr double kKeep = 1 - 1.0 / 100;  // (the memory of the search for the wait: turning images)
    static constexpr double kKeepLate = 1 - 1.0 / 15;       // (the short one: another wait of late)
    static constexpr double kFollow = 0.1;          // (how fast the wait in use goes to the one found)
    static constexpr double kDrift = 0.001;         // (how much the turn per count may change by itself, a share per image)
    static constexpr double kUneven = 0.002;        // (s: how far a stamp usually is from its read plus the wait)
    static constexpr double kApart = 0.35;          // (frames: another wait altogether, not the same one better known)
    static constexpr double kStray = 0.015;         // (rad: a camera that moves a little by itself - a sway, a step)
    static constexpr double kShown = 30;            // (counts of a turn that adds up: enough to lend again)
    static constexpr double kRecent = 0.4;          // (s: how far back they are asked)
    static constexpr int kSeen = 40;         // (turning images before a wait is looked for)
    static constexpr int kGaps = 5;           // (images the usual frame time is taken over)
    std::deque<double> stamps_;
    std::array<double, kGaps> gaps_{};
    std::size_t gap_next_ = 0;
    Image newest_;
    double held_wait_ = 0, held_per_ = 0;
    std::deque<Image> waiting_;
    std::deque<Report> reports_;
    std::vector<double> raw_[4];
    Axis axis_[2];
    Image learned_;
    double ratio_ = 0, later_ = 0;  // relate(): the pitch's counts per radian by the yaw's, and how much longer before the image it is read (s)
    int related_ = 0;
    ZoomLaw law_;
    double last_fov_ = 0, at_fov_ = 0;  // (the last image's; the one the turn per count in use is for)
    bool resting_ = false;
    bool telling_ = false, lending_ = false, have_learned_ = false, have_last_ = false;
    double last_t_ = 0, stopped_ = -1e300;  // (stopped_: the image at which the lead last lost its turn per count)
};

// A learned read as the presenter uses it, for an image stamped `stamp`: a little late on purpose. One taken too early counts mouse twice, and
// the turn passes its end when it stops; one taken too late is that much behind and nothing else (E075).
inline double read_in_use(double read, double stamp) { return std::max(read, std::min(read + 0.002, stamp - 1e-4)); }

// The pitch's turn per count while only the yaw's is learned: the fitted one's direction, and no more than the yaw turns - games turn the pitch
// as much a count or less. The fit, made on images timed by when they come, can be several times off (E075: 3.3 times, up to 13 degrees a
// refresh). 0: neither known.
inline double pitch_until_learned(double yaw, double fitted) { return std::copysign(std::min(std::fabs(yaw), std::fabs(fitted)), fitted); }

}  // namespace fw
