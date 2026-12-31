#pragma once
// LARR judges its own picture (E149, watch only): the game's next image tells what should have been shown. PictureWatch (render/picture_watch.hpp)
// turns the image before to the new one's camera, as LARR shows it between two images, and measures on tiles how far that is from the new image -
// and how far each other way LARR has would have been. A tile counts only where another way was clearly nearer: what the game itself changed
// (light, people, smoke) no way explains, and it is no fault of LARR's.
// What stays on the screen is wrong on the same tiles in every image, whatever passes under it: so each tile keeps its own share of images.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include <utility>

namespace fw {

class PictureJudge {
public:
    // A tile's sums from the GPU (errors in 1/kScale of the picture's brightness). near, held, lost, gone: samples; shift: 1/16 of the small picture's pixels.
    enum Value { kSamples, kShown, kTurned, kStill, kFurther, kLess, kHeld, kLost, kShift, kValues };
    static constexpr double kScale = 1024;
    enum Fault { kNone, kCarried, kStuck, kTooLittle, kTooFar, kFaults };
    static const char* text(int fault) {
        static const char* const words[] = {"nothing", "something that stays on the screen is turned with the scenery", "scenery is held still on the screen",
                                            "the scenery is turned too little", "the scenery is turned too far"};
        return words[fault];
    }
    struct Found { int fault = kNone; double share = 0, x = 0, y = 0; };  // (of the screen; its middle, 0 to 1)

    static constexpr int kLeast = 48;              // samples that make a tile (of 256): fewer are the edge the turn uncovers, or hidden before
    static constexpr double kMoving = 3;           // the small picture's pixels: slower, all ways are the same
    static constexpr double kFloor = 0.006, kPart = 0.35;  // clearly nearer: by this much, and this part of the error (Data/runs/picture-watch-idea)
    static constexpr double kRate = 1.0 / 24;      // how fast a tile's share follows
    static constexpr double kFaulty = 0.5;         // ...and from which it is wrong there
    static constexpr int kTiles = 3;               // tiles side by side that make a fault
    static constexpr double kWhole = 0.4;          // the turn itself: this part of the tiles that say anything
    static constexpr int kStretch = 40;            // judged images (60 named a fault 4.2 to 4.7 s after it began: a view does not turn all the time)
    static constexpr int kOf = 4, kBad = 3;        // three of the last four stretches

    void reset() { *this = PictureJudge{}; }
    // An image's tiles. false: nothing to judge by (the view stood still, or a cut).
    bool image(const std::uint32_t* v, int w, int h) {
        if (w != w_ || h != h_) { const auto keep = said_; reset(); said_ = keep; w_ = w; h_ = h; tiles_.assign(std::size_t(w) * h, {}); }
        shifts_.clear();
        for (int i = 0; i < w * h; ++i)
            if (const std::uint32_t* t = v + i * kValues; t[kSamples] >= std::uint32_t(kLeast)) shifts_.push_back(t[kShift] / 16.0 / t[kSamples]);
        if (int(shifts_.size()) < w * h / 4) return false;
        std::nth_element(shifts_.begin(), shifts_.begin() + std::ptrdiff_t(shifts_.size() / 2), shifts_.end());
        if (shifts_[shifts_.size() / 2] < kMoving) return false;
        int telling = 0, less = 0, further = 0;
        for (int i = 0; i < w * h; ++i) {
            const std::uint32_t* t = v + i * kValues;
            Tile& to = tiles_[std::size_t(i)];
            if (t[kSamples] < std::uint32_t(kLeast)) continue;  // (says nothing: neither for nor against)
            const auto e = [&](Value k) { return t[k] / kScale / t[kSamples]; };
            const double shown = e(kShown), best = std::min({e(kTurned), e(kStill), e(kFurther), e(kLess)});
            const bool worse = shown - best > std::max(kFloor, kPart * shown);
            // (which one, of those as good: a turn by another measure only where neither the turn as it was nor holding still does it)
            const double near_enough = best + 0.25 * (shown - best);
            const int what = !worse ? kNone : e(kStill) <= near_enough && e(kStill) <= e(kTurned) ? kCarried : e(kTurned) <= near_enough ? kStuck
                           : e(kFurther) < e(kLess) ? kTooLittle : kTooFar;
            to.carried += kRate * ((what == kCarried) - to.carried);
            to.stuck += kRate * ((what == kStuck) - to.stuck);
            if (std::max(e(kFurther), e(kLess)) - e(kTurned) > kFloor || what >= kTooLittle) { ++telling; further += what == kTooLittle; less += what == kTooFar; }
        }
        now_[kCarried] = largest(&Tile::carried);
        now_[kStuck] = largest(&Tile::stuck);
        const bool tells = telling >= w * h / 8;
        for (const auto [fault, n] : {std::pair{kTooLittle, further}, std::pair{kTooFar, less}})
            now_[std::size_t(fault)] = tells && n > kWhole * telling ? Found{fault, double(n) / (w * h), 0.5, 0.5} : Found{};
        ++images_;
        for (int k = 1; k < kFaults; ++k)
            if (now_[std::size_t(k)].fault != kNone) { ++seen_[std::size_t(k)]; last_[std::size_t(k)] = now_[std::size_t(k)]; }
        if (images_ % kStretch == 0) stretch();
        return true;
    }
    const Found& now(int fault) const { return now_[std::size_t(fault)]; }  // in the newest image judged
    const Found& last(int fault) const { return last_[std::size_t(fault)]; }  // in the newest that found something
    bool standing(int fault) const { return standing_[std::size_t(fault)]; }  // for several stretches now
    std::uint64_t images() const { return images_; }
    // What began or ended, a line each, once (empty: nothing).
    std::string said() { std::string s; s.swap(said_); return s; }

private:
    struct Tile { double carried = 0, stuck = 0; };
    // The largest patch of tiles side by side that are wrong this way more often than not.
    Found largest(double Tile::*share) {
        done_.assign(tiles_.size(), false);
        Found best;
        for (std::size_t from = 0; from < tiles_.size(); ++from) {
            if (done_[from] || tiles_[from].*share < kFaulty) continue;
            open_.assign(1, int(from));
            done_[from] = true;
            int n = 0;
            double x = 0, y = 0;
            while (!open_.empty()) {
                const int at = open_.back(), tx = at % w_, ty = at / w_;
                open_.pop_back();
                ++n; x += tx + 0.5; y += ty + 0.5;
                for (const auto [dx, dy] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) {
                    const int nx = tx + dx, ny = ty + dy, to = ny * w_ + nx;
                    if (nx < 0 || ny < 0 || nx >= w_ || ny >= h_ || done_[std::size_t(to)] || tiles_[std::size_t(to)].*share < kFaulty) continue;
                    done_[std::size_t(to)] = true;
                    open_.push_back(to);
                }
            }
            if (n >= kTiles && double(n) / double(tiles_.size()) > best.share)
                best = {share == &Tile::carried ? kCarried : kStuck, double(n) / double(tiles_.size()), x / n / w_, y / n / h_};
        }
        return best;
    }
    void stretch() {
        for (int k = 1; k < kFaults; ++k) {
            auto& h = history_[std::size_t(k)];
            h = ((h << 1) | unsigned(seen_[std::size_t(k)] > kStretch / 2)) & ((1u << kOf) - 1);
            seen_[std::size_t(k)] = 0;
            int bad = 0;
            for (int i = 0; i < kOf; ++i) bad += (h >> i) & 1;
            const bool was = standing_[std::size_t(k)], is = was ? bad > 0 : bad >= kBad;
            if (was == is) continue;
            standing_[std::size_t(k)] = is;
            char s[220];
            const Found& f = last_[std::size_t(k)];
            if (is) std::snprintf(s, sizeof s, "picture watch: %s, %.1f %% of the screen round %.2f, %.2f", text(k), 100 * f.share, f.x, f.y);
            else std::snprintf(s, sizeof s, "picture watch: over - %s", text(k));
            if (!said_.empty()) said_ += "\n";
            said_ += s;
        }
    }
    int w_ = 0, h_ = 0;
    std::vector<Tile> tiles_;
    std::vector<double> shifts_;
    std::vector<bool> done_;
    std::vector<int> open_;
    std::array<Found, kFaults> now_{}, last_{};  // (last_: the newest that found something)
    std::array<int, kFaults> seen_{};
    std::array<unsigned, kFaults> history_{};
    std::array<bool, kFaults> standing_{};
    std::uint64_t images_ = 0;
    std::string said_;
};

}  // namespace fw
