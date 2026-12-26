#pragma once
#include <algorithm>
#include <cstdint>
#include <deque>

namespace fw {

// When the game's frames happened, for a game that does not say (no simulation-start marker: the ReShade
// path, without DLSS or FSR). All that is known then is when each frame was presented, and that carries
// the presentation's own unevenness: RE2 presents one frame in five or so 30% late while its camera turns
// by the same amount as in the frames around it - the simulation kept its pace, only the presentation
// stuttered. Divided by the presented interval, such a turn looks like the camera slowing down and then
// speeding up, and a warp extrapolating that speed shakes. So frames are timed at the game's steady pace
// (the mean of the recent intervals: Enshrouded presents 8 and 42 ms apart in turn, and the median of that
// swings between them - 10 ms of jitter left over a frame, 4 with the mean), kept in step with the presented times slowly (a tenth of the
// difference per frame), never later than the presented time (a frame cannot have happened after it was
// shown) nor more than one interval before it, and started again from the presented time after a gap or a
// skipped frame.
class FrameClock {
public:
    double next(std::uint64_t frame, double presented) {
        const bool consecutive = have_ && frame == frame_ + 1 && presented > presented_ && presented - presented_ < 0.25;
        if (!consecutive) {
            t_ = presented;
            intervals_.clear();
        } else {
            intervals_.push_back(presented - presented_);
            if (intervals_.size() > 15) intervals_.pop_front();
            double pace = 0;
            for (const double interval : intervals_) pace += interval;
            pace /= static_cast<double>(intervals_.size());
            t_ += pace;
            t_ += (presented - t_) * 0.1;
            // (never far from the presented time: a real change of pace is followed within a frame)
            t_ = std::clamp(t_, presented - pace, presented);
        }
        have_ = true;
        frame_ = frame;
        presented_ = presented;
        return t_;
    }
    void reset() { have_ = false; intervals_.clear(); }

private:
    bool have_ = false;
    std::uint64_t frame_ = 0;
    double presented_ = 0, t_ = 0;
    std::deque<double> intervals_;
};

// The time of a frame whose engine says when it read the mouse for that view (CameraUpdate::aim_qpc). The picture is presented to us some
// 40 ms after that, and not evenly (S.T.A.L.K.E.R. 2: 38 to 52 ms), so the time it is presented says neither how old its aim is nor
// how far apart two frames are. Told, the frame has the time of that read. Not told (a menu, a cutscene, an image not paired), it has the time
// it was presented less the usual wait, so the frames stay on one line of time. Nothing changes before kNeed frames were told.
class EngineClock {
public:
    static constexpr std::size_t kNeed = 8, kKeep = 31;
    static constexpr double kMost = 0.2;  // (a wait longer than this, or none: not this frame's read)
    // presented, read (0: not told): s. move_back: not 0 once, as the engine's times are taken up: by how much the frames so far lie earlier.
    double next(double presented, double read, double& move_back) {
        move_back = 0;
        const bool told = read > 0 && presented > read && presented - read < kMost;
        if (told) {
            waits_.push_back(presented - read);
            if (waits_.size() > kKeep) waits_.pop_front();
        }
        if (!known_ && waits_.size() >= kNeed) { known_ = true; move_back = usual(); }
        if (!known_) return presented;
        double t = told ? read : presented - usual();
        if (t <= last_ && presented > presented_) t = std::min(last_ + 0.001, presented);  // (never back)
        last_ = t;
        presented_ = presented;
        return t;
    }
    bool known() const { return known_; }
    double usual() const {
        if (waits_.empty()) return 0;
        std::deque<double> v = waits_;
        std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
        return v[v.size() / 2];
    }
    // The turn per count told last, for a frame at time t: kept over the frames that do not tell one, for a while (what is learned instead
    // is an average over scopes and all, and was up to 9 degrees off in such gaps - E056). 0: none, the learned one.
    double gain(int axis, double told, double t) {
        if (told != 0) { gain_[axis] = told; gain_t_[axis] = t; }
        else if (!(t - gain_t_[axis] < kGainKept)) gain_[axis] = 0;
        return known_ ? gain_[axis] : 0.0;
    }
    static constexpr double kGainKept = 3.0;
    void reset() { *this = {}; }

private:
    double gain_[2] = {}, gain_t_[2] = {-1e300, -1e300};
    std::deque<double> waits_;
    double last_ = 0, presented_ = 0;
    bool known_ = false;
};

}  // namespace fw
