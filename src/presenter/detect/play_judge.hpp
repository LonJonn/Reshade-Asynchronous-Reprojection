#pragma once
// Whether the player is in play, judged without a game adapter (E065): only from the camera that came with each image and the mouse since
// the image before. For games whose engine does not tell (Shared::game_play kPlayUnknown); where it does, its word stands.
//
// Not in play: the mouse went a clear way sideways and the camera stood still - neither turned nor moved - for long enough after it that no
// game's own delay explains it. Then there is nothing to turn the picture for, and it is shown as the game made it. In play again with the
// first image whose camera turned or moved, whatever turned it (the mouse, a stick, recoil, a car), and after a cut or a pause between
// images. So it cannot hold a camera that does anything, and to hold again it asks for all its evidence again: that is what keeps it from
// flickering.
//
// Beside the pose model's update_follows, which takes the mouse out of the turn after 3 degrees' worth in 0.3 s of unbroken images at a known
// gain: a loading screen with an image every 100 ms and more never gives it that, and the turn went on (E065). This one asks for no unbroken
// images and, with a camera the game gives, no gain.
//
// Not told, by design: a hidden world whose camera does follow the mouse behind an opaque menu (that looks like play: an adapter's to
// tell), a menu before the mouse has moved in it (nothing is turned then either), a menu over a world that goes on moving, a cutscene whose
// camera moves.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>

namespace fw {

class PlayJudge {
public:
    static constexpr double kStill = 5e-5, kStillEstimated = 2e-3;  // rad: a camera within this has not turned (one the game gives; an estimated one)
    static constexpr double kCounts = 40;                           // counts sideways, net: a mouse that surely went somewhere
    static constexpr double kWorth = 0.0175, kWorthEstimated = 0.052;  // rad: ...and worth this at the fitted gain, where there is one
    static constexpr double kLate = 0.15;  // s: a count the camera has not answered by then - and kLateImages images - was ignored
    static constexpr int kLateImages = 4;
    static constexpr double kGap = 0.5;      // s between images: what was seen before says nothing any more
    static constexpr double kMoving = 0.02;  // of the fastest the camera has gone: moving, not the sway of breathing

    struct Image {
        double t = 0;  // s
        double fwd[3] = {}, up[3] = {}, pos[3] = {};
        bool cut = false;        // the game's own word
        std::uint32_t epoch = 0;  // of its positions: another one, a cut
        bool estimated = false;  // the camera is worked out from the picture's motion...
        bool trusted = true;     // ...and explains it
        double counts = 0;       // sideways since the image before
        double gain = 0;         // rad per count, 0: not known
    };

    // One image. True: not in play.
    bool add(const Image& i) {
        if (!i.trusted || (i.estimated && i.gain == 0)) { reset(); return false; }
        const double gap = i.t - last_.t;
        if (!seen_ || i.cut || i.epoch != last_.epoch || !(gap > 0) || gap > kGap) { start(i); return false; }
        const double speed = std::hypot(i.pos[0] - last_.pos[0], i.pos[1] - last_.pos[1], i.pos[2] - last_.pos[2]) / gap;
        // (kept up for three images: a jump is not how fast it goes)
        fastest_ = std::max(fastest_, std::min({speed, speed_[0], speed_[1]}));
        speed_[1] = speed_[0]; speed_[0] = speed;
        if (std::max(angle(stood_.fwd, i.fwd), angle(stood_.up, i.up)) > (i.estimated ? kStillEstimated : kStill) || speed > kMoving * fastest_) {
            start(i);
            return false;
        }
        last_ = i;
        sum_ += i.counts;
        waiting_.push_back({i.t, sum_});
        while (waiting_.size() > std::size_t(kLateImages) && i.t - waiting_.front().t >= kLate) {
            least_ = std::min(least_, waiting_.front().sum);
            most_ = std::max(most_, waiting_.front().sum);
            waiting_.pop_front();
        }
        const double ignored = most_ - least_;
        if (ignored >= kCounts && (i.gain == 0 || ignored * std::fabs(i.gain) >= (i.estimated ? kWorthEstimated : kWorth))) held_ = true;
        return held_;
    }
    bool held() const { return held_; }
    double last() const { return last_.t; }  // the image before's time: Image::counts go from there
    // (something else decides now - the ReShade menu open, an adapter's word: nothing seen under it counts)
    void reset() { const double f = fastest_; *this = PlayJudge(); fastest_ = f; }

private:
    struct Count { double t, sum; };
    static double angle(const double a[3], const double b[3]) {
        return 2 * std::asin(std::min(1.0, 0.5 * std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2])));
    }
    // The camera stands here from now on; no count before says anything about it.
    void start(const Image& i) {
        stood_ = last_ = i;
        seen_ = true;
        held_ = false;
        waiting_.clear();
        sum_ = least_ = most_ = 0;
    }
    Image stood_, last_;  // where the camera has stood since; the image before
    bool seen_ = false, held_ = false;
    std::deque<Count> waiting_;  // the counts so far as of each image, not yet kLate old
    double sum_ = 0, least_ = 0, most_ = 0;  // net counts since the camera stood; their reach, of those old enough
    double speed_[2] = {}, fastest_ = 0;
};

}  // namespace fw
