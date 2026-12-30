#pragma once
// The hands and weapon without an adapter, by the distance they lie at (E132, Settings::hands_by_motion 2). A first-person model fills a
// layer of depth of its own: squeezed against the near plane (X-Ray, Creation Engine), or simply closer than the player can get to anything
// else (Unreal). Behind it the depth is empty for a good way. That gap is there whether the view turns or not, which the motion is not.
//
// Distance alone would take a wall, a leaf or a person for a hand, so a layer counts only once proven, over kProve frames in which the
// camera moved: what is in it stayed on the screen, and what lies behind it went with the camera. Then its reach is remembered. A frame
// that says otherwise is ridden out; the kDoubt-th with none between that proves the layer takes the mask away (E135: in play single ones
// took it away 20 times in 43 s, about 60 ms each), and a layer that no gap parts from the scenery is not held: the way it was without.
//
// E139: a weapon lags behind as a turn begins, and for some frames goes with the scenery (most losses in play). A layer proven in turns that
// looks as it did when last proven (its bounds, its size) may do so for kSway frames; anything else, a wall in its place, still for kDoubt.
// What is known outlives a switch and the game (recall, worth): held at once, let go at the first frame that contradicts it before one proved
// it. Worth keeping is what kKeep frames of turning proved in full: somebody walking beside the player stays on the screen too, but not in turns.
//
// Distances in near planes (1 / nearness, nearness as cs_analyze has it), 8 bins to a doubling, up to 64 near planes. For each bin the
// shader (cs_near_bins) counts pixels, those the camera's motion tells anything about, and of these the ones that stayed on the screen and
// the ones that went with the camera. A weapon being reloaded does neither: it proves nothing and contradicts nothing.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace fw {

class NearLayer {
public:
    static constexpr int kBins = 48, kValues = (kBins + 1) * 4;  // (the last bin: everything farther)
    static constexpr int kGap = 4;             // empty bins that part two layers: 1.4 times the distance
    static constexpr double kEmpty = 3e-4;     // of all pixels: a bin with fewer is empty (edges between near and far blend into any distance)
    static constexpr double kStays = 0.8;      // of a layer's told pixels: carried by the camera
    static constexpr double kGoes = 0.2;       // ...of them going with the scenery: not (only) the hands
    static constexpr double kScenery = 0.1;    // of the told pixels behind it: more staying, and the frame proves nothing
    static constexpr double kTold = 0.05;      // of all pixels: the scenery has to tell at least this much
    static constexpr double kSmallest = 0.002, kLargest = 0.35;  // of all pixels: a layer to learn; one to hold on the memory alone
    static constexpr int kProve = 10, kDrop = 10, kDoubt = 3, kSway = 10, kKeep = 60;
    enum Why : std::uint32_t { kLearning, kInUse, kNoneNear, kTouching, kContradicted };

    struct Layer { int lo = -1, hi = -1; double pixels = 0, told = 0, stays = 0, goes = 0; };

    // One frame's bins, four values each; turned: the view turned, by enough to tell. True where the frame's layer is to be held.
    bool add(const std::uint32_t* v, bool turned = true) {
        double total = 0, far_told = 0, far_stays = 0;
        for (int b = 0; b <= kBins; ++b) total += v[b * 4];
        ready_ = 0;
        if (total <= 0) return use(kNoneNear);
        first_ = next(v, total, 0);
        first_.pixels /= total; first_.told /= total; first_.stays /= total; first_.goes /= total;
        // from the camera outwards: layers parted by gaps, as long as they are carried
        int reach = -1;
        double share = 0, near_share = 0;
        bool against = false, too_far = false;
        for (Layer l = next(v, total, 0); l.lo >= 0; l = next(v, total, l.hi + 1)) {
            if (l.told < 0.5 * l.pixels) break;
            if (l.stays < kStays * l.told) { (reach < 0 ? against : too_far) = reach_ >= 0 && l.lo <= reach_ + 2 && l.goes >= kGoes * l.told; break; }
            reach = l.hi; near_share += l.pixels / total;
        }
        for (int b = reach + 1; b <= kBins; ++b) { far_told += v[b * 4 + 1]; far_stays += v[b * 4 + 2]; }
        const bool proof = reach >= 0 && kBins - 1 - reach >= kGap && near_share >= kSmallest && far_told >= kTold * total && far_stays <= kScenery * far_told;
        if (proof) {
            if (doubts_ && !contradicted_) ++ridden_;
            contradicted_ = false;
            doubts_ = 0;
            proven_ = first_;
            // (the hands stay, something behind them that is within the reach goes with the scenery: the reach is too long)
            if (!too_far) beyond_ = 0;
            else if (++beyond_ >= (recalled_ ? 1 : kDoubt)) { reach_ = reach; beyond_ = turns_ = 0; }
            // (E147: what is in the hands reaches a little further than known, and this frame proves all of it: held now, learned as before)
            grown_ = reach_ >= 0 && !recalled_ && reach > reach_ + 2 && reach <= reach_ + 2 + kGap && near_lo_ >= 0 && std::abs(first_.lo - near_lo_) <= 1 ? reach : -1;
            if (reach_ >= 0 && reach <= reach_ + 2) {
                near_lo_ = first_.lo;
                against_ = std::max(0, against_ - 1);
                recalled_ = false;
                if (turned && reach >= reach_ - 2) turns_ = std::min(turns_ + 1, kKeep);
            } else {  // (none yet, or a longer weapon: proven like the first)
                longest_ = std::max(longest_, reach);
                if (++proofs_ >= kProve) { reach_ = longest_; proofs_ = turns_ = 0; longest_ = -1; against_ = 0; recalled_ = dropped_ = false; }
            }
        } else if (against) {
            const bool sways = turned && turns_ >= kProve && as_proven();
            if (++doubts_ >= (recalled_ ? 1 : sways ? kSway : kDoubt)) { contradicted_ = true; turns_ = 0; }
            proofs_ = 0; longest_ = grown_ = -1;
            // (one that runs on into the scenery is not held anyway, and says nothing of where the hands are: grass, with the weapon away)
            if (first_.hi <= reach_ + 2 && (!sways || contradicted_) && ++against_ >= kDrop) { forget(); dropped_ = true; }
        }
        if (reach_ < 0) return use(kLearning);
        // this frame's layer: what ends within the reach, with a gap behind it
        int end = -1;
        const int most = std::max(reach_ + 2, grown_);
        for (Layer l = next(v, total, 0); l.lo >= 0 && l.lo <= reach_ + 2; l = next(v, total, l.hi + 1)) {
            if (l.hi > most) return use(kTouching);
            end = l.hi; share += l.pixels / total;
        }
        if (end < 0) {
            // (hands that swing out of the picture and back in a sprint, three times a second: what a frame shows is known some frames later, and
            // those that brought them back went without a mask - E144. So what is known stays ready: nothing seen is that near, nothing is held)
            if (!contradicted_) ready_ = float(std::exp2(-(reach_ + 1) / 8.0));
            return use(kNoneNear);
        }
        if (contradicted_) return use(kContradicted);
        if (share > kLargest && !proof) return use(kTouching);
        cut_ = float(std::exp2(-(end + 1 + kGap / 2) / 8.0));  // (in the middle of the gap)
        return use(kInUse);
    }
    // Pixels nearer than this (their nearness above it) are the layer, also where the last frame had none (kNoneNear); 0: none is to be held.
    float cut() const { return why_ == kInUse ? cut_ : why_ == kNoneNear ? ready_ : 0.0f; }
    Why why() const { return why_; }
    bool proven() const { return reach_ >= 0; }
    // What was known before (a bin, of worth()): held from the first frame on, though none has proved it yet. rest: known, but not looked at for a while.
    void recall(int bin) { forget(); if (bin >= 0 && bin < kBins - kGap) { reach_ = bin; recalled_ = true; } }
    void rest() { recall(reach_); }
    bool recalled() const { return recalled_; }
    // The bin worth remembering for the next start; -1: none yet. dropped: what was known proved wrong, and nothing has taken its place.
    int worth() const { return turns_ >= kKeep ? reach_ : -1; }
    bool dropped() const { return dropped_; }
    // The nearest layer of the last frame, and of the last that proved it (shares of all pixels): what a loss was about.
    const Layer& seen() const { return first_; }
    const Layer& last_proven() const { return proven_; }
    // Doubts since the last proof, and how often some were ridden out.
    int doubts() const { return doubts_; }
    std::uint32_t ridden() const { return ridden_; }
    // How far the layer reaches, in near planes.
    double reach() const { return reach_ < 0 ? 0 : std::exp2((reach_ + 1) / 8.0); }
    void forget() { *this = NearLayer{}; }

private:
    bool as_proven() const {
        return std::abs(first_.lo - proven_.lo) <= 1 && std::abs(first_.hi - proven_.hi) <= 1 && std::abs(first_.pixels - proven_.pixels) <= 0.25 * proven_.pixels;
    }
    static Layer next(const std::uint32_t* v, double total, int from) {
        Layer l;
        for (int b = from; b < kBins; ++b) {
            const bool occupied = v[b * 4] > kEmpty * total;
            if (occupied && l.lo < 0) l.lo = b;
            if (occupied) l.hi = b;
            if (l.lo >= 0 && b - l.hi >= kGap) break;
        }
        for (int b = l.lo; l.lo >= 0 && b <= l.hi; ++b) { l.pixels += v[b * 4]; l.told += v[b * 4 + 1]; l.stays += v[b * 4 + 2]; l.goes += v[b * 4 + 3]; }
        return l;
    }
    bool use(Why why) { why_ = why; return why == kInUse; }
    Layer first_, proven_;
    int reach_ = -1, longest_ = -1, proofs_ = 0, against_ = 0, doubts_ = 0, beyond_ = 0;
    int near_lo_ = -1, grown_ = -1;  // (where the hands known begin; the bin they reach to just now, further than reach_)
    int turns_ = 0;  // frames of turning that proved all of it, since it was last contradicted (to kKeep)
    bool recalled_ = false, dropped_ = false;
    std::uint32_t ridden_ = 0;
    bool contradicted_ = false;
    float cut_ = 0, ready_ = 0;
    Why why_ = kLearning;
};

}  // namespace fw
