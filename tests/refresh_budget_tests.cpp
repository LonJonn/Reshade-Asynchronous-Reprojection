// The warp's share of the GPU (src/presenter/refresh_budget.hpp, E025): the same picture is not drawn again, an expensive warp
// is drawn on only part of the refreshes, a new game frame always is - and the GAMMA freeze (E024, 2026-12-21) replayed.
#include "presenter/refresh_budget.hpp"
#include <cstdio>
#include <limits>

static int failures = 0;
#define EXPECT(cond, msg) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } } while (0)

namespace {
constexpr double kPeriod240 = 1000.0 / 240.0;

fw::PictureKey key(std::uint64_t shown, float yaw) {
    fw::PictureKey k;
    k.valid = true; k.shown = shown; k.taken = shown; k.w = 3440; k.h = 1440;
    for (int i = 0; i < 16; ++i) k.m[i] = (i % 5 == 0) ? 1.0f : 0.0f;
    k.m[8] = yaw;  // (a turn: the source's x moves)
    return k;
}

// One refresh of the main loop: refresh(), decide(), then presented() for a draw. Returns the decision.
fw::RefreshBudget::Decision step(fw::RefreshBudget& b, const fw::PictureKey& want, double period = kPeriod240, bool may_hold = true) {
    b.refresh(period);
    const auto d = b.decide(want, may_hold);
    if (d == fw::RefreshBudget::kDraw) b.presented(want);
    return d;
}

// Share of the GPU over n refreshes with a warp of cost ms whose camera moves every refresh (thinning only).
double moving_share(double cost, double share, int n = 2400) {
    fw::RefreshBudget b;
    b.share = share;
    b.measured(cost);
    step(b, key(1, 0.0f));
    int drawn = 0;
    for (int i = 1; i <= n; ++i)
        if (step(b, key(1, 0.001f * float(i))) == fw::RefreshBudget::kDraw) ++drawn;
    return drawn * cost / (n * kPeriod240);
}
}  // namespace

int main() {
    using B = fw::RefreshBudget;
    {  // the key: equal only when everything that changes the picture is equal
        const auto a = key(5, 0.3f);
        EXPECT(a.same_as(key(5, 0.3f)), "the same frame and transform: the same picture");
        EXPECT(!a.same_as(key(5, 0.31f)), "another transform: another picture");
        EXPECT(!a.same_as(key(6, 0.3f)), "another frame shown: another picture");
        auto t = a; t.taken = 6;
        EXPECT(!a.same_as(t), "a newer frame taken in (the background memory): another picture");
        auto h = a; h.held_back = 0.5f;
        EXPECT(!a.same_as(h), "moving things at another moment: another picture");
        auto i1 = a; i1.input = true; i1.m_input[0] = 1; auto i2 = i1; i2.m_input[0] = 2;
        EXPECT(!i1.same_as(i2), "another input share: another picture");
        auto s = a; s.w = 1920;
        EXPECT(!a.same_as(s), "another size: another picture");
        fw::PictureKey none;
        EXPECT(!none.same_as(none), "nothing known: never the same");
    }
    {  // repeat: an unchanged warp is drawn once, then held, at any cost
        B b;
        b.measured(0.5);
        EXPECT(step(b, key(1, 0.3f)) == B::kDraw, "the first refresh of a turn is drawn");
        int drawn = 0;
        for (int i = 0; i < 240; ++i) drawn += step(b, key(1, 0.3f)) == B::kDraw;
        EXPECT(drawn == 0, "the same warp again: not drawn");
        EXPECT(b.repeated == 240, "counted as repeats");
        EXPECT(step(b, key(1, 0.3f), kPeriod240, false) == B::kDraw, "something else to draw (may_hold false): drawn");
        b.presented_other();
        EXPECT(step(b, key(1, 0.3f)) == B::kDraw, "something else presented since: drawn again");
    }
    {  // cheap warps are never thinned
        B b;
        b.measured(1.2);  // (E024 GAMMA healthy median at 10-14 degrees ~1.6; Lab ~1.0)
        int drawn = 0;
        for (int i = 1; i <= 2400; ++i) drawn += step(b, key(1, 0.001f * float(i))) == B::kDraw;
        EXPECT(drawn == 2400, "under budget: every refresh drawn");
        EXPECT(b.thinned == 0, "nothing thinned");
    }
    {  // expensive warps: the warp's share held near the budget
        const double s41 = moving_share(4.1, 0.5), s25 = moving_share(2.5, 0.5), s30 = moving_share(3.0, 0.5);
        std::printf("share of the GPU at 240 Hz, budget 50%%: 2.5 ms %.1f%%, 3.0 ms %.1f%%, 4.1 ms %.1f%% (unthrottled 60%%, 72%%, 98%%)\n",
                    s25 * 100, s30 * 100, s41 * 100);
        EXPECT(s41 <= 0.52 && s41 >= 0.45, "4.1 ms warps at 240 Hz: about half the GPU");
        EXPECT(s25 <= 0.52 && s25 >= 0.45, "2.5 ms warps: about half the GPU");
        EXPECT(s30 <= 0.52 && s30 >= 0.45, "3.0 ms warps: about half the GPU");
        EXPECT(moving_share(4.1, 0.0) > 0.95, "share 0: no thinning");
    }
    {  // a new game frame is always drawn, even out of credit
        B b;
        b.measured(4.1);
        step(b, key(1, 0.1f));
        step(b, key(1, 0.2f));  // (credit spent)
        b.credit_ms = 0;
        EXPECT(b.decide(key(2, 0.0f), true) == B::kDraw, "a new frame: drawn out of credit");
        EXPECT(b.credit_ms < 0 && b.credit_ms >= -4.1, "...owing it, at most one warp");
    }
    {  // the refresh rate unknown: no thinning
        B b;
        b.measured(4.1);
        step(b, key(1, 0.1f), 0.0);
        int drawn = 0;
        for (int i = 2; i < 100; ++i) drawn += step(b, key(1, 0.01f * float(i)), 0.0) == B::kDraw;
        EXPECT(drawn == 98, "no period: every refresh drawn");
    }
    {  // measurements: smoothed, nonsense ignored
        B b;
        b.measured(4.0);
        EXPECT(b.cost_ms == 4.0, "the first measurement taken as it is");
        b.measured(0.0); b.measured(-1.0); b.measured(std::numeric_limits<double>::infinity());
        EXPECT(b.cost_ms == 4.0, "zero, negative and infinite measurements ignored");
        b.measured(0.0 + 2.0);
        EXPECT(b.cost_ms > 2.0 && b.cost_ms < 4.0, "smoothed toward the new one");
    }
    {  // the GAMMA freeze, E024 2026-12-21 (run 20261221-gamma-148369064906, t = 96-118 s): frame 2337 shown for 10 s, turned
       // 17.6 degrees, the mouse still; each warp 4.1 ms at 240 Hz. Before: 2400 refreshes drawn, 98% of the GPU. Now: one drawn.
        B b;
        double gpu_ms = 0;
        b.measured(2.9);
        for (int i = 0; i < 30; ++i) {  // (the turn into it: the camera moving, the cost rising)
            if (step(b, key(2337, 0.01f * float(i))) == B::kDraw) { gpu_ms += 2.9 + 0.04 * i; b.measured(2.9 + 0.04 * i); }
        }
        const double turn_share = gpu_ms / (30 * kPeriod240);
        gpu_ms = 0;
        int drawn = 0;
        for (int i = 0; i < 2400; ++i)  // (10 s still)
            if (step(b, key(2337, -0.307f)) == B::kDraw) { ++drawn; gpu_ms += 4.1; b.measured(4.1); }
        std::printf("GAMMA freeze replay: turning in %.0f%% of the GPU, then 10 s still: %d of 2400 refreshes drawn, %.1f%% of the GPU\n",
                    turn_share * 100, drawn, gpu_ms / (2400 * kPeriod240) * 100);
        EXPECT(turn_share < 0.6, "turning in: the warp held to about half the GPU");
        EXPECT(drawn == 1, "the still spell: the warp drawn once, then held");
    }
    std::printf(failures ? "refresh_budget: %d FAILED\n" : "refresh_budget: all passed\n", failures);
    return failures ? 1 : 0;
}
