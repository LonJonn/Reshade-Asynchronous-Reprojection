// The automatic present lead (presenter/pacing/present_lead.hpp) against a made-up display that shows, at each refresh, the newest picture finished
// 0.2 ms before it - as measured in 80 recorded sessions at 240 Hz (E074).
#include "presenter/pacing/present_lead.hpp"
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace {
int g_failed = 0;
#define EXPECT(x, what) do { if (!(x)) { ++g_failed; std::printf("FAILED %s:%d %s\n", __FILE__, __LINE__, what); } } while (0)

struct Result { int bad = 0, presents = 0, counted = 0, late = 0; double wait_ms = 0, longest = 0; };

struct Display {
    fw::presenter::PresentLead lead;
    double cutoff = 0.2;  // ms before a refresh a picture must be finished to be shown at it
    std::int64_t refresh = 0, last = 0, before_last = 0;
    double free = 0;  // when the loop is done with the refresh before, ms
    unsigned count = 0;
    std::uint32_t seed = 1;
    double random() { seed = seed * 1664525u + 1013904223u; return (seed >> 8) / double(1u << 24); }

    // time_of(random number): from the wake-up to the picture finished, ms
    template <class F> Result run(double seconds, double hz, F time_of) {
        Result out;
        const double period = 1000.0 / hz;
        const int matched = lead.matched_logged + lead.matched;
        const std::int64_t first = refresh;
        for (const std::int64_t end = refresh + std::int64_t(seconds * hz); refresh < end;) {
            lead.glide(period);
            // (wait_for_refresh: two presents under way at most, then the next refresh whose wake-up is still ahead)
            const double entered = std::max(free, double(before_last) * period + 0.15);
            refresh = std::max(refresh + 1, std::int64_t(std::ceil((entered + lead.lead_ms) / period - 1e-9)));
            const double wake = double(refresh) * period - lead.lead_ms, took = time_of(random());
            free = wake + 0.3;
            const auto at = std::max(last, std::int64_t(std::ceil((wake + took + cutoff) / period - 1e-9)));
            out.bad += last && at != last + 1;
            out.longest = std::max(out.longest, lead.lead_ms);
            out.late += at > refresh;
            out.wait_ms += double(at) * period - wake;
            ++out.presents; ++count;
            lead.finished(took);
            lead.statistics(count, unsigned(at));
            if (at > last) lead.shown(count, at - refresh);
            lead.settle();
            before_last = last; last = at;
        }
        out.wait_ms /= out.presents;
        out.counted = lead.matched_logged + lead.matched - matched;
        shown_of = double(out.presents) / double(refresh - first);
        return out;
    }
    double shown_of = 0;  // presents per refresh of the last run
};
double light(double r) { return 0.6 + 0.3 * r + (r > 0.99 ? 0.4 : 0); }   // (the recorded sessions: median 0.6-0.8 ms, p99 1.1-1.4)
double heavy(double r) { return r > 0.9 ? 5.0 : 1.0 + r; }                 // (a loading screen)
}  // namespace

int main() {
    for (const double hz : {60.0, 120.0, 144.0, 240.0, 360.0}) {
        Display d;
        d.run(10, hz, light);
        d.run(5, hz, heavy);
        d.run(20, hz, light);
        const Result r = d.run(30, hz, light);
        std::printf("%3.0f Hz: lead %.2f ms, %d of %d refreshes missed or doubled, picture started %.2f ms before it is shown, %d counted\n", hz, d.lead.lead_ms,
                    r.bad, r.presents, r.wait_ms, r.counted);
        EXPECT(r.counted > r.presents * 9 / 10, "still counting refreshes after a heavy stretch");
        EXPECT(r.bad * 200 < r.presents, "under 0.5% of refreshes missed or doubled");
        EXPECT(r.wait_ms < 2.6, "and no older than that needs");
    }
    // The display's rate raised while the lead is long.
    Display d;
    d.run(20, 60, heavy);
    d.last = d.before_last = d.refresh = 0; d.free = 0;
    d.run(20, 240, light);
    const Result r = d.run(20, 240, light);
    std::printf("60 to 240 Hz: lead %.2f ms, %d of %d missed or doubled, %d counted\n", d.lead.lead_ms, r.bad, r.presents, r.counted);
    EXPECT(r.counted > r.presents * 9 / 10 && r.bad * 200 < r.presents, "the rate raised under a long lead");
    // A display that needs its pictures earlier than 0.2 ms before the refresh (not seen on a real one yet: only 240 Hz was recorded).
    for (const double hz : {60.0, 120.0, 144.0})
        for (const double cutoff : {1.0, 1.5, 2.5, 4.0}) {
            Display c;
            c.cutoff = cutoff;
            c.run(90, hz, light);
            const Result s = c.run(120, hz, light);
            std::printf("%3.0f Hz, needed %.1f ms before: lead %.2f ms, %d of %d a refresh late, started %.2f ms before shown\n", hz, cutoff,
                        c.lead.lead_ms, s.late, s.presents, s.wait_ms);
            EXPECT(s.late * 100 < s.presents, "a picture is not left a whole refresh late");
            EXPECT(s.wait_ms < cutoff + 3.0, "and is started no earlier than that needs");
        }
    // One where no lead gets a picture there at its refresh (a compositor a refresh behind): tried, given up, not tried again.
    for (const double hz : {60.0, 120.0, 144.0, 240.0})
        for (const double cutoff : {1000.0 / hz, 1000.0 / hz + 1.0}) {
            Display c;
            c.cutoff = cutoff;
            c.run(120, hz, light);
            const Result s = c.run(300, hz, light);
            std::printf("%3.0f Hz, needed %.1f ms before: lead %.2f ms, started %.2f ms before shown, %d missed or doubled\n", hz, cutoff, c.lead.lead_ms,
                        s.wait_ms, s.bad);
            EXPECT(s.wait_ms < cutoff + 3.0, "a lead that does not help is given up");
            EXPECT(s.longest < c.lead.most_ms - 0.3, "and not tried again");
            EXPECT(s.bad * 100 < s.presents, "with few missed refreshes (a late one counts twice: missed and doubled)");
        }
    // The GPU too slow for one refresh, for a while: every refresh still gets a picture, and the lead comes back.
    for (const double hz : {120.0, 144.0, 240.0}) {
        Display c;
        const double period = 1000.0 / hz;
        c.run(10, hz, light);
        c.run(10, hz, [&](double r) { return period * (1.05 + 0.1 * r); });
        c.run(10, hz, [&](double r) { return period * (1.05 + 0.1 * r); });
        const double kept = c.shown_of;
        c.run(20, hz, light);
        const Result s = c.run(20, hz, light);
        std::printf("%3.0f Hz, GPU over one refresh: pictures for %.0f%% of the refreshes; after it lead %.2f ms, %d late\n", hz, kept * 100, c.lead.lead_ms, s.late);
        EXPECT(kept > 0.98, "no refresh skipped under a heavy GPU");
        EXPECT(s.wait_ms < 2.6 && s.late * 100 < s.presents, "back to normal after it");
    }
    // The lead set by hand, and pictures that no frame statistics match: nothing learned, nothing piled up.
    {
        Display c;
        c.run(20, 240, light);
        const double margin = c.lead.margin_ms, target = c.lead.target_ms;
        for (unsigned i = 1; i <= 5000; ++i) {
            c.lead.finished(6.0);
            c.lead.shown(100000 + i, i % 2);  // (every other one late)
            c.lead.settle(false);
        }
        EXPECT(c.lead.margin_ms == margin && c.lead.target_ms == target, "nothing learned from a lead set by hand");
        for (int i = 0; i < 100000; ++i) { c.lead.finished(6.0); c.lead.settle(); }
        EXPECT(c.lead.ready.size() <= 480, "times without matched presents do not pile up");
    }
    // Frames that never fit before a refresh are taken in all the same after waiting one - also when the game is faster than the display and
    // the newest is always a new one (looked at every ms, 240 Hz).
    {
        fw::presenter::FrameWait wait;
        const double period = 4167;
        int taken = 0;
        for (std::int64_t t = 1; t <= 1000000; t += 1000)
            if (wait.overdue(t, period)) { ++taken; wait.taken(); }
        EXPECT(taken >= 150, "a game faster than the display is taken in all the time");
        fw::presenter::FrameWait one;
        EXPECT(!one.overdue(1000, period) && !one.overdue(5000, period) && one.overdue(5200, period), "due after one refresh, not before");
    }
    std::printf(g_failed ? "%d FAILED\n" : "all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
