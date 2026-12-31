#pragma once
// E149: the picture watch in regular play. It looks for some seconds of turning now and then, not at every image: the first look a minute after play
// begins, then one every five minutes; between them nothing of it runs. A fault is looked at again soon, and only what two looks one after the other
// name is told (the menu, a picture, the last while of play). Two sound looks take the word back. It changes nothing that is shown.
#include "presenter/detect/picture_judge.hpp"
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>

namespace fw {

class LightCheck {
public:
    struct Times { double first = 60, rest = 300, again = 45; };  // seconds of play
    static constexpr int kImages = PictureJudge::kStretch * PictureJudge::kOf;  // judged in a look: enough for the judge to name a fault
    static constexpr int kMore = 2 * PictureJudge::kStretch;                    // so many more where a picture of the fault is still wanted
    static constexpr double kTurns = 2;  // the small picture's pixels: with the view (nearly) still an image is not even looked at

    void set_times(const Times& t) { times_ = t; }
    // Whether to look, asked with every image in play. begins: a new look, its judge starts afresh.
    bool looks(double now, bool& begins) {
        if (due_ < 0) due_ = now + times_.first;
        begins = !looking_ && now >= due_;
        if (begins) { looking_ = true; began_ = now; ++looks_; }
        return looking_;
    }
    bool looking() const { return looking_; }
    // The fault a picture is wanted of: the one this look names as the last one did, if it was not told yet.
    int wants(const PictureJudge& judge) const {
        const int f = looking_ ? standing(judge) : 0;
        return f && f == last_ && f != told_ ? f : 0;
    }
    // After an image was judged; pictured: the picture wanted is there. true: the look is over.
    bool judged(const PictureJudge& judge, bool pictured, double now) {
        if (!looking_ || judge.images() < std::uint64_t(kImages)) return false;
        if (wants(judge) && !pictured && judge.images() < std::uint64_t(kImages + kMore)) return false;
        looking_ = false;
        const int f = standing(judge), before = told_;
        const PictureJudge::Found at = f ? judge.last(f) : PictureJudge::Found{};
        sound_ = f ? 0 : sound_ + 1;
        if (f && f == last_) { told_ = f; where_ = at; }
        if (sound_ >= 2) { told_ = 0; where_ = {}; }
        last_ = f;
        fresh_ = told_ && told_ != before;
        const double wait = f != told_ ? times_.again : times_.rest;  // (not sure yet, either way)
        due_ = now + wait;
        char s[320], what[160] = "nothing wrong";
        if (f) std::snprintf(what, sizeof what, "%s, %.1f %% of the screen round %.2f, %.2f", PictureJudge::text(f), 100 * at.share, at.x, at.y);
        std::snprintf(s, sizeof s, "light check: look %d, %d images in %.1f s: %s%s; the next in %.0f s", looks_, int(judge.images()), now - began_, what,
                      fresh_ ? " - told" : before && !told_ ? " - over" : "", wait);
        said_ = s;
        return true;
    }
    int told() const { return told_; }                          // PictureJudge::Fault, 0: nothing
    const PictureJudge::Found& where() const { return where_; }
    bool fresh() { return std::exchange(fresh_, false); }       // told by the look just over, once
    std::string said() { return std::exchange(said_, {}); }     // the look just over, once

private:
    // (the turn itself first: with that wrong the rest is too)
    static int standing(const PictureJudge& judge) {
        for (const int f : {int(PictureJudge::kTooLittle), int(PictureJudge::kTooFar), int(PictureJudge::kCarried), int(PictureJudge::kStuck)}) if (judge.standing(f)) return f;
        return 0;
    }
    Times times_;
    double due_ = -1, began_ = 0;
    bool looking_ = false, fresh_ = false;
    int looks_ = 0, last_ = 0, told_ = 0, sound_ = 0;
    PictureJudge::Found where_;
    std::string said_;
};

// How far the view turned since the image before: the picture's middle far away, in pixels of a picture of that size (row vectors).
inline double turned_px(const float (&clip_to_prev)[16], bool depth_inverted, double width, double height) {
    const float* const m = clip_to_prev;
    const double z = depth_inverted ? 0 : 1, w = z * m[11] + m[15];
    if (w <= 0) return 0;
    return std::hypot((z * m[8] + m[12]) / w * 0.5 * width, (z * m[9] + m[13]) / w * 0.5 * height);
}

}  // namespace fw
