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
// Distances in near planes (1 / nearness, nearness as cs_analyze has it), 8 bins to a doubling, up to 64 near planes. For each bin the
// shader (cs_near_bins) counts pixels, those the camera's motion tells anything about, and of these the ones that stayed on the screen and
// the ones that went with the camera. A weapon being reloaded does neither: it proves nothing and contradicts nothing.
#include <algorithm>
#include <cmath>
#include <cstdint>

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
    static constexpr int kProve = 10, kDrop = 10, kDoubt = 3;
    enum Why : std::uint32_t { kLearning, kInUse, kNoneNear, kTouching, kContradicted };

    // One frame's bins, four values each. True where the frame's layer is to be held.
    bool add(const std::uint32_t* v) {
        double total = 0, far_told = 0, far_stays = 0;
        for (int b = 0; b <= kBins; ++b) total += v[b * 4];
        if (total <= 0) return use(kNoneNear);
        // from the camera outwards: layers parted by gaps, as long as they are carried
        int reach = -1;
        double share = 0, near_share = 0;
        bool against = false;
        for (Layer l = next(v, total, 0); l.lo >= 0; l = next(v, total, l.hi + 1)) {
            if (l.told < 0.5 * l.pixels) break;
            if (l.stays < kStays * l.told) { against = reach < 0 && reach_ >= 0 && l.lo <= reach_ + 2 && l.goes >= kGoes * l.told; break; }
            reach = l.hi; near_share += l.pixels / total;
        }
        for (int b = reach + 1; b <= kBins; ++b) { far_told += v[b * 4 + 1]; far_stays += v[b * 4 + 2]; }
        const bool proof = reach >= 0 && kBins - 1 - reach >= kGap && near_share >= kSmallest && far_told >= kTold * total && far_stays <= kScenery * far_told;
        if (proof) {
            if (doubts_ && !contradicted_) ++ridden_;
            contradicted_ = false;
            doubts_ = 0;
            if (reach_ >= 0 && reach <= reach_ + 2) against_ = std::max(0, against_ - 1);
            else {  // (none yet, or a longer weapon: proven like the first)
                longest_ = std::max(longest_, reach);
                if (++proofs_ >= kProve) { reach_ = longest_; proofs_ = 0; longest_ = -1; against_ = 0; }
            }
        } else if (against) {
            contradicted_ = ++doubts_ >= kDoubt;
            proofs_ = 0; longest_ = -1;
            if (++against_ >= kDrop) forget();
        }
        if (reach_ < 0) return use(kLearning);
        // this frame's layer: what ends within the reach, with a gap behind it
        int end = -1;
        for (Layer l = next(v, total, 0); l.lo >= 0 && l.lo <= reach_ + 2; l = next(v, total, l.hi + 1)) {
            if (l.hi > reach_ + 2) return use(kTouching);
            end = l.hi; share += l.pixels / total;
        }
        if (end < 0) return use(kNoneNear);
        if (contradicted_) return use(kContradicted);
        if (share > kLargest && !proof) return use(kTouching);
        cut_ = float(std::exp2(-(end + 1 + kGap / 2) / 8.0));  // (in the middle of the gap)
        return use(kInUse);
    }
    // Pixels nearer than this (their nearness above it) are the layer; 0: none this frame.
    float cut() const { return why_ == kInUse ? cut_ : 0.0f; }
    Why why() const { return why_; }
    bool proven() const { return reach_ >= 0; }
    // Doubts since the last proof, and how often some were ridden out.
    int doubts() const { return doubts_; }
    std::uint32_t ridden() const { return ridden_; }
    // How far the layer reaches, in near planes.
    double reach() const { return reach_ < 0 ? 0 : std::exp2((reach_ + 1) / 8.0); }
    void forget() { *this = NearLayer{}; }

private:
    struct Layer { int lo = -1, hi = -1; double pixels = 0, told = 0, stays = 0, goes = 0; };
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
    int reach_ = -1, longest_ = -1, proofs_ = 0, against_ = 0, doubts_ = 0;
    std::uint32_t ridden_ = 0;
    bool contradicted_ = false;
    float cut_ = 0;
    Why why_ = kLearning;
};

}  // namespace fw
