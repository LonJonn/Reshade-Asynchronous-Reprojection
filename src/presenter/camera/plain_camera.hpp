#pragma once
// The camera LARR falls back on (self_check.hpp, E146): it glides from the game's last image but one to its last, and uses nothing LARR has
// learned: no mouse, no delays, no pivot, not even the images' times, only when they came. So whatever of that is wrong, this one is right.
// The price is time: about a game frame behind the newest image, and more where the images come unevenly.
#include "presenter/camera/pose.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>

namespace fw {

class PlainCamera {
public:
    // An image: its number, when it came (s), the camera it was drawn with. cut: nothing leads to it from the one before.
    void image(std::uint64_t id, double came, const CameraBasis& basis, bool cut) {
        if (!images_.empty() && id == images_.back().id) return;
        const double since = images_.empty() ? 0 : came - images_.back().came;
        if (images_.empty() || cut || id < images_.back().id || since <= 0 || since > 0.25) {
            images_.clear();
            if (cut || since > 1) period_ = 0;
            images_.push_back({id, came, came, basis});
            return;
        }
        // (images come early and late by what the game and the card had to do: their even times are the period carried on, drawn to when they came)
        const double n = double(std::min<std::uint64_t>(id - images_.back().id, 4)), one = since / n;
        period_ = period_ <= 0 ? one : period_ + 0.06 * std::clamp(one - period_, -0.5 * period_, 0.5 * period_);
        const double due = images_.back().even + n * period_, off = came - due;
        const double even = std::fabs(off) > 3 * period_ ? came : std::max(due + 0.12 * off, images_.back().even + 0.25 * period_);
        // how far behind the shown moment has to be for the next image to be there when this one is reached
        late_.push_back(came - images_.back().even);
        if (late_.size() > 48) late_.pop_front();
        auto sorted = late_;
        const auto most = sorted.begin() + std::ptrdiff_t((sorted.size() - 1) * 9 / 10);
        std::nth_element(sorted.begin(), most, sorted.end());
        wanted_ = std::min(*most, 4 * period_);
        images_.push_back({id, came, even, basis});
        if (images_.size() > 6) images_.pop_front();
    }
    bool ready() const { return images_.size() >= 2 && late_.size() >= 8; }
    // The camera to show at t. Its turn is told from the newest image, as PoseModel's.
    Prediction at(double t, Vec3 up) {
        Prediction p;
        if (images_.empty()) return p;
        const double dt = std::clamp(t - last_, 0.0, 0.05);
        last_ = t;
        behind_ = behind_ <= 0 ? wanted_ : behind_ + std::clamp(wanted_ - behind_, -0.03 * dt, 0.06 * dt);  // (3 to 6 % off the pace: not to be seen)
        const double shown = t - behind_;
        const Image& newest = images_.back();
        std::size_t k = images_.size() - 1;
        while (k > 0 && images_[k - 1].even > shown) --k;
        if (k == 0 || shown >= newest.even) p.camera = shown >= newest.even ? newest.basis : images_.front().basis;
        else p.camera = between(images_[k - 1].basis, images_[k].basis, (shown - images_[k - 1].even) / (images_[k].even - images_[k - 1].even));
        p.yaw = yaw_between(newest.basis.fwd, p.camera.fwd, up);
        p.pitch = elevation(p.camera.fwd, up) - elevation(newest.basis.fwd, up);
        p.horizon = std::min(0.0, shown - newest.even);
        return p;
    }
    static CameraBasis between(const CameraBasis& a, const CameraBasis& b, double s) {
        s = std::clamp(s, 0.0, 1.0);
        CameraBasis c;
        c.pos = a.pos + (b.pos - a.pos) * s;
        // (along the arc at one pace: the chord of a flick's turn is not)
        const double angle = 2 * std::asin(std::clamp(length(b.fwd - a.fwd) / 2, 0.0, 1.0));
        const double q = angle < 1e-4 || angle > 3 ? s : std::sin(s * angle) / (std::sin(s * angle) + std::sin((1 - s) * angle));
        c.fwd = normalize(a.fwd + (b.fwd - a.fwd) * q);
        const Vec3 up = a.up + (b.up - a.up) * q;
        c.up = normalize(up - c.fwd * dot(up, c.fwd));
        // (whichever hand the game's axes have)
        const Vec3 right = cross(c.fwd, c.up);
        c.right = dot(right, a.right) < 0 ? right * -1.0 : right;
        return c;
    }

private:
    struct Image { std::uint64_t id; double came, even; CameraBasis basis; };
    std::deque<Image> images_;
    std::deque<double> late_;
    double period_ = 0, wanted_ = 0, behind_ = 0, last_ = 0;
};

}  // namespace fw
