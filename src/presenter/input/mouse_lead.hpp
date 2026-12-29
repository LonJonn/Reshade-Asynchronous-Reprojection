#pragma once
// E140: which of the game's mouse reads an image was drawn from, and so what it was lent (shared/mouse_lead.hpp) - the drawn camera is the aim
// turned by that. Taken from the time the game usually reads its mouse before such an image, and from the camera itself: between two images it
// turned by what the game was given between their reads, hand and lent together, to the count.
#include "shared/mouse_lead.hpp"
#include <cmath>
#include <cstdint>

namespace fw {

class LentImages {
public:
    struct Found { bool any = false; long lent[2] = {}; std::int64_t read = 0; bool hand_moved = false; };
    static constexpr double kReach = 0.06, kUneven = 0.004;  // s: how far from the usual time a read is looked for, and how far it usually is

    // expected: when the image's read should have been. turned: the drawn camera's turn since the image before (yaw, pitch; radians), per: radians
    // per count (0: that axis says nothing). follows: the image before was the one given last, no cut between them.
    Found find(const mouselead::Channel& c, std::int64_t expected, std::int64_t freq, const double turned[2], const double per[2], bool follows) {
        using mouselead::kRing;
        const LONG64 n = InterlockedCompareExchange64(const_cast<volatile LONG64*>(&c.written), 0, 0);
        if (n <= 0 || freq <= 0) { have_ = false; return {}; }
        const auto seconds = [&](std::int64_t q) { return double(q) / double(freq); };
        double least = 1e300;
        mouselead::Entry best{};
        std::int64_t until = INT64_MAX;
        for (LONG64 i = n - 1; i >= 0 && i > n - kRing + 16; --i) {
            const mouselead::Entry e = c.ring[i % kRing];
            const double early = expected < e.qpc ? seconds(e.qpc - expected) : 0, late = until <= expected ? seconds(expected - until) : 0;
            if (late > kReach) break;
            until = e.qpc;
            if (early > kReach && i > 0) continue;
            double cost = (early + late) / kUneven;
            cost *= cost;
            if (follows && have_) {
                double off = 0;
                for (int k = 0; k < 2; ++k) {
                    if (per[k] == 0) continue;
                    const double given = double(e.hand[k] - last_.hand[k]) + double(e.lent[k] - last_.lent[k]), seen = turned[k] / per[k];
                    const double d = (given - seen) / (0.7 + 0.03 * std::fabs(seen));
                    off += d * d;
                }
                cost += off < 36 ? off : 36;  // (a camera that something else moves too, recoil: by the time alone)
            }
            if (cost < least) { least = cost; best = e; }
        }
        if (least > 1e299) { have_ = false; return {}; }
        Found f;
        f.any = true;
        f.lent[0] = best.lent[0]; f.lent[1] = best.lent[1];
        f.read = best.qpc;
        f.hand_moved = have_ && (best.hand[0] != last_.hand[0] || best.hand[1] != last_.hand[1]);
        last_ = best;
        have_ = true;
        return f;
    }
    void reset() { have_ = false; }

private:
    mouselead::Entry last_{};
    bool have_ = false;
};

}  // namespace fw
