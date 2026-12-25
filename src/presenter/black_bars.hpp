#pragma once
// E078: where the game's picture is in its back buffer when black bars surround it (16:9 on a 21:9 screen, a letterbox). Two things
// together say so: the camera and the depth share a shape the back buffer does not have (centred, that gives the place), and on several
// frames the pixels are black right up to both edges of that place and lit from there on. Anything less: the whole back buffer.
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace fw {

struct PictureArea {
    std::uint32_t x = 0, y = 0, w = 0, h = 0;
    bool operator==(const PictureArea& o) const { return x == o.x && y == o.y && w == o.w && h == o.h; }
};

class BlackBars {
public:
    // cs_bars' counts of lit pixels: just inside the two edges, just outside them, in the bars sampled all over.
    enum { kInLo, kInHi, kOutLo, kOutHi, kBar, kCounts };

    // Once a game frame: the picture's area. aspect: of what the game renders, 0 not known this frame (nothing changes).
    // The place confirmed last is taken again at once when a cutscene's bars come back.
    PictureArea update(std::uint32_t w, std::uint32_t h, double aspect) {
        if (w == whole_.w && h == whole_.h && !(aspect > 0)) return area_;
        PictureArea at{0, 0, w, h};
        if (aspect > 0 && aspect * h < w) at.w = std::uint32_t(std::lround(aspect * h));
        else if (aspect > 0) at.h = std::uint32_t(std::lround(w / aspect));
        at.x = (w - at.w) / 2; at.y = (h - at.h) / 2;
        const bool resized = w != whole_.w || h != whole_.h;  // (the picture may keep its size and still lie elsewhere)
        if (resized) confirmed_ = {};
        whole_ = {0, 0, w, h};
        if (at.x < kMinBar && at.y < kMinBar) at = whole_;
        if (resized || std::abs(int(at.w) - int(place_.w)) > 4 || std::abs(int(at.h) - int(place_.h)) > 4) {  // (a render size's rounding: the same place)
            place_ = at; lit_ = filled_ = 0; ++id_;
        }
        return area_ = place_ == confirmed_ ? place_ : whole_;
    }
    PictureArea area() const { return area_; }
    PictureArea place() const { return place_; }
    std::uint32_t id() const { return id_; }  // (which place counts belong to)
    bool has_bars() const { return !(area_ == whole_); }
    bool due() { return !(place_ == whole_) && (!has_bars() || ++turn_ % 4 == 0); }

    // The counts for the place `id`: `strip` pixels were looked at along each edge, `bars` in the bars.
    void feed(const std::uint32_t* n, std::uint32_t id, double strip, double bars) {
        if (id != id_) return;
        const bool lit = n[kInLo] > 0.05 * strip && n[kInHi] > 0.05 * strip;  // (a dark frame says nothing)
        if (place_ == confirmed_) {
            // (a picture there: in much of the bars, or past both edges at once. A HUD or subtitles: less, or one side)
            const bool filled = n[kBar] > 0.3 * bars || (lit && n[kOutLo] > 0.25 * n[kInLo] && n[kOutHi] > 0.25 * n[kInHi]);
            if ((filled_ = filled ? filled_ + 1 : 0) >= 3) { confirmed_ = {}; lit_ = filled_ = 0; needed_ *= 2; }
        } else if (n[kBar] > 0.1 * bars || n[kOutLo] > 0.05 * n[kInLo] || n[kOutHi] > 0.05 * n[kInHi]) {
            lit_ = 0;
        } else if (lit && ++lit_ >= needed_) {
            confirmed_ = place_;
        }
    }

private:
    static constexpr std::uint32_t kMinBar = 24;  // px a side: a shape this close to the screen's is the screen's
    PictureArea whole_, area_, place_, confirmed_;
    std::uint32_t id_ = 0, turn_ = 0;
    int lit_ = 0, filled_ = 0, needed_ = 8;
};

}  // namespace fw
