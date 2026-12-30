// presenter/latewarp/latewarp_state.hpp: what is shown when NVIDIA Latewarp cannot be used, when it is tried again, what is logged.
#include "presenter/latewarp/latewarp_state.hpp"
#include <cstdio>
#include <string>

namespace {
int g_failures = 0;
#define EXPECT(cond, ...)                                        \
    do {                                                         \
        if (!(cond)) {                                           \
            ++g_failures;                                        \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);     \
            std::printf(__VA_ARGS__);                            \
            std::printf("\n");                                   \
        }                                                        \
    } while (0)
using fw::LatewarpState;
bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

// Fails until it gives up; returns the line logged then.
std::string fail_out(LatewarpState& s, double now) {
    std::string line;
    for (int i = 0; i < LatewarpState::kFailuresInARow && !s.aside(); ++i) line = s.evaluated(false, "evaluate failed: 0xbad00005", now);
    return line;
}
}  // namespace

int main() {
    {   // Working: nothing logged, everything shown.
        LatewarpState s;
        EXPECT(s.ready() && !s.aside() && s.may_show(false) && s.may_show(true), "starts ready");
        for (int i = 0; i < 1000; ++i) EXPECT(s.evaluated(true, "ok", i * 0.004).empty(), "a working refresh logs nothing");
        EXPECT(s.panel_text(5).empty() && s.pending_release() == LatewarpState::kKeep, "ready: no panel text, nothing released");
        EXPECT(!s.begin_try(100), "ready: nothing to try");
    }
    {   // Unavailable from the start: aside for good, never tried, one line.
        LatewarpState s;
        const auto line = s.unavailable("nvngx_latewarp.dll not found", false);
        EXPECT(line == "latewarp unavailable: nvngx_latewarp.dll not found; showing the game's own picture", "log: %s", line.c_str());
        EXPECT(s.aside() && !s.may_show(true) && !s.ready(), "unavailable: aside");
        EXPECT(s.pending_release() == LatewarpState::kKeep, "never loaded: nothing to release");
        EXPECT(s.unavailable("again", true).empty() && s.reason() == "nvngx_latewarp.dll not found", "the first reason stays, logged once");
        s.retry_now(1e6);
        EXPECT(!s.begin_try(1e6), "unavailable: never tried again");
        EXPECT(s.evaluated(true, "ok", 1e6).empty() && s.aside(), "unavailable: a late result changes nothing");
        EXPECT(has(s.panel_text(0), "not available") && has(s.panel_text(0), "game's own picture") && has(s.panel_text(0), "not found"),
               "panel: %s", s.panel_text(0).c_str());
    }
    {   // Rejected while its command list is open: marked now, released later.
        LatewarpState s;
        EXPECT(!s.unavailable("wrong version", true).empty() && s.aside(), "rejected: aside at once");
        EXPECT(s.pending_release() == LatewarpState::kShutdown, "rejected: shut down once the GPU is idle");
        s.released();
        EXPECT(s.pending_release() == LatewarpState::kKeep && s.aside(), "released: still unavailable");
    }
    {   // One or two failures: those refreshes unwarped, no state change, logged at most every 10 s.
        LatewarpState s;
        int lines = 0;
        for (int i = 0; i < 2400; ++i) {  // (10 s at 240 Hz, every third refresh working)
            const auto l = s.evaluated(i % 3 == 2, "evaluate failed", i / 240.0);
            lines += !l.empty();
            if (!l.empty()) EXPECT(has(l, "this refresh shown without the warp"), "log: %s", l.c_str());
        }
        EXPECT(lines == 1 && s.ready(), "passing failures: %d lines", lines);
    }
    {   // Three in a row: aside, the feature released before any try, then 1, 2, 5, 10, 30, 30 s.
        LatewarpState s;
        double t = 100;
        s.evaluated(true, "ok", t);
        const double waits[] = {1, 2, 5, 10, 30, 30, 30};
        for (int i = 0; i < 7; ++i) {
            const auto line = i ? s.evaluated(false, "evaluate failed", t) : fail_out(s, t);
            char want[64];
            std::snprintf(want, sizeof(want), "next try in %.0f s", waits[i]);
            EXPECT(has(line, want) && has(line, "game's own picture"), "try %d: %s", i, line.c_str());
            EXPECT(s.aside() && s.state() == LatewarpState::kFailed && !s.trying(), "aside after failure %d", i);
            EXPECT(s.pending_release() == LatewarpState::kReleaseFeature, "the feature let go of");
            EXPECT(!s.begin_try(t + waits[i] + 1), "not tried before the release");
            s.released();
            EXPECT(!s.begin_try(t + waits[i] - 0.01), "not tried early (%d)", i);
            char left[32];
            std::snprintf(left, sizeof(left), "in %.0f s", waits[i]);
            EXPECT(has(s.panel_text(t), left), "panel: %s", s.panel_text(t).c_str());
            t += waits[i];
            EXPECT(s.begin_try(t) && !s.begin_try(t), "tried once (%d)", i);
            EXPECT(!s.aside() && !s.may_show(false) && s.may_show(true), "trying: frames taken in, shown only once warped");
            EXPECT(has(s.panel_text(t), "trying again"), "panel while trying: %s", s.panel_text(t).c_str());
        }
        const auto line = s.evaluated(true, "ok", t);
        EXPECT(line == "latewarp working again after 7 tries", "log: %s", line.c_str());
        EXPECT(s.ready() && s.may_show(false) && s.panel_text(t).empty(), "recovered");
        EXPECT(s.evaluated(true, "ok", t + 0.004).empty(), "recovery logged once");
        // Failing again soon: the long wait stays, so it does not flicker. After 30 s of work: from 1 s again.
        EXPECT(has(fail_out(s, t + 5), "in 30 s"), "soon after a recovery the wait stays long");
        s.released();
        EXPECT(s.begin_try(t + 35), "tried");
        EXPECT(s.evaluated(true, "ok", t + 35) == "latewarp working again after 1 try", "one try");
        EXPECT(has(fail_out(s, t + 65), "in 1 s"), "after steady work the wait is short again");
    }
    {   // A new size, or reprojection off and on: at once, but still not before the release.
        LatewarpState s;
        fail_out(s, 0);
        s.retry_now(0.1);
        EXPECT(!s.begin_try(0.1), "not before the release");
        s.released();
        EXPECT(s.begin_try(0.1), "tried at once");
    }
    {   // A window dragged to another size while it fails, a new size every 10 ms: one try at a time, each after its release, nothing unwarped
        // shown meanwhile. Then the wait as before, and back with the first try that works.
        LatewarpState s;
        fail_out(s, 0);
        double t = 0;
        int tries = 0;
        for (int i = 0; i < 200; ++i) {
            t += 0.01;
            s.retry_now(t);
            EXPECT(!s.begin_try(t), "size %d: not before the release", i);
            s.released();
            if (!s.begin_try(t)) continue;
            ++tries;
            s.retry_now(t);
            EXPECT(!s.begin_try(t) && !s.may_show(false), "size %d: tried once, the game's own picture meanwhile", i);
            s.evaluated(false, "evaluate failed", t);
            EXPECT(s.aside() && s.pending_release() == LatewarpState::kReleaseFeature, "size %d: aside again", i);
        }
        EXPECT(tries == 200, "each new size is tried (%d)", tries);
        s.released();
        EXPECT(!s.begin_try(t + 1), "the size stays: not tried all the time");
        EXPECT(s.begin_try(t + 31) && !s.evaluated(true, "ok", t + 31).empty() && s.ready() && s.may_show(false), "then it works again");
    }
    {   // The panel's message holds 255 bytes: what is shown must survive a long reason.
        LatewarpState s;
        s.unavailable(std::string(600, 'x'), false);
        EXPECT(has(s.panel_text(0).substr(0, 255), "the game's own picture is shown"), "a long reason is cut, not the message");
    }
    if (g_failures) { std::printf("latewarp_state_tests FAILED (%d failure(s))\n", g_failures); return 1; }
    std::printf("latewarp_state_tests passed\n");
    return 0;
}
