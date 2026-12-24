// Whether the player is in play, judged from the camera and the mouse alone (presenter/play_judge.hpp), driven with made-up games.
#include "presenter/play_judge.hpp"
#include <cstdio>
#include <functional>
#include <random>

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

namespace {
using Judge = fw::PlayJudge;
constexpr double kDeg = 3.14159265358979 / 180;

struct Game {
    Judge judge;
    double t = 0, yaw = 0, pitch = 0, x = 0;  // the camera
    double frame = 1 / 60.0, gain = 0.06 * kDeg, known_gain = 0;
    bool estimated = false, trusted = true, cut = false;
    std::uint32_t epoch = 0;
    int held = 0, images = 0, changes = 0;
    bool image(double counts) {
        t += frame;
        Judge::Image i;
        i.t = t;
        i.fwd[0] = std::cos(pitch) * std::cos(yaw); i.fwd[1] = std::cos(pitch) * std::sin(yaw); i.fwd[2] = std::sin(pitch);
        i.up[0] = -std::sin(pitch) * std::cos(yaw); i.up[1] = -std::sin(pitch) * std::sin(yaw); i.up[2] = std::cos(pitch);
        i.pos[0] = x;
        i.cut = cut; i.epoch = epoch; i.estimated = estimated; i.trusted = trusted; i.counts = counts; i.gain = known_gain;
        cut = false;
        const bool was = judge.held(), now = judge.add(i);
        ++images; held += now; changes += now != was;
        return now;
    }
    // Play: the camera takes the counts. Menu: it does not.
    void play(int n, const std::function<double(int)>& counts) { for (int k = 0; k < n; ++k) { const double c = counts(k); yaw += c * gain; image(c); } }
    void menu(int n, double counts) { for (int k = 0; k < n; ++k) image(counts); }
    void walk(int n, double speed) { for (int k = 0; k < n; ++k) { x += speed * frame; image(0); } }
};
}  // namespace

int main() {
    {   // a menu in play, found soon after the mouse moves in it and gone with the first image that turns
        Game g;
        g.walk(60, 5);
        g.play(120, [](int k) { return 10 * std::sin(k * 0.1); });
        EXPECT(!g.held, "in play: %d images held", g.held);
        g.menu(60, 0);
        EXPECT(!g.held, "a menu the mouse has not moved in: nothing to tell it by");
        int n = 0;
        while (n < 60 && !g.image(10)) ++n;
        EXPECT(n * g.frame < 0.3, "found after %.2f s", n * g.frame);
        g.menu(600, 0);
        EXPECT(g.judge.held(), "still held with the mouse at rest");
        g.menu(600, 3);
        EXPECT(g.judge.held() && g.changes == 1, "held throughout, once (%d changes)", g.changes);
        g.yaw += 2 * g.gain;
        EXPECT(!g.image(2), "gone with the first image that turns");
        const int held = g.held;
        g.play(600, [](int k) { return k % 40 < 20 ? 15.0 : -15.0; });
        EXPECT(g.held == held, "and not held again in play");
    }
    {   // a loading screen: an image every 100 ms and more, hitches - what the pose model's own check cannot judge
        Game g;
        g.frame = 0.11;
        int n = 0;
        while (n < 30 && !g.image(80)) { ++n; g.frame = n % 2 ? 0.3 : 0.11; }
        EXPECT(n <= 6, "found after %d images", n);
        g.frame = 3;
        EXPECT(!g.image(500), "after a pause of seconds nothing is known");
    }
    // Play that turns oddly: never held.
    const auto never = [](const char* what, Game g, int n, const std::function<double(int)>& counts, const std::function<void(Game&, int)>& also = {}) {
        for (int k = 0; k < n; ++k) { const double c = counts(k); g.yaw += c * g.gain; if (also) also(g, k); g.image(c); }
        EXPECT(!g.held, "%s: %d of %d images held", what, g.held, n);
    };
    const auto pan = [](int k) { return 12 * std::sin(k * 0.05); };
    { Game g; g.gain = 0.001 * kDeg; never("a very low sensitivity", g, 6000, pan); }
    { Game g; g.gain = 0.001 * kDeg; g.frame = 1 / 500.0; never("...at 500 images a second", g, 20000, [](int k) { return k % 3 ? 0.0 : 1.0; }); }
    { Game g; g.gain = 0; never("a stick turns, the mouse lies still", g, 3000, [](int) { return 0.0; }, [](Game& c, int k) { c.yaw += 1e-3 * std::sin(k * 0.03); }); }
    { Game g; g.gain = 0; never("a stick turns and the mouse is knocked", g, 3000, pan, [](Game& c, int) { c.yaw += 2e-4; }); }
    { Game g; g.gain = 0; never("a car's view at its stop, the car moving", g, 3000, [](int) { return 20.0; }, [](Game& c, int) { c.x += 20 * c.frame; }); }
    { Game g; g.gain = 0; never("...or turning", g, 3000, [](int) { return 20.0; }, [](Game& c, int) { c.yaw += 1e-4; }); }
    { Game g; never("recoil against the hand", g, 600, [](int) { return 3.0; }, [](Game& c, int k) { c.yaw -= k % 6 ? 0 : 17 * c.gain; }); }
    { Game g; g.gain = 0; never("the view at its stop up or down", g, 3000, [](int) { return 0.0; }); }
    { Game g; g.gain = 0; never("a hand trembling on the mouse", g, 6000, [](int k) { return k % 2 ? 15.0 : -15.0; }); }
    {   // the camera answers 100 ms later, smoothed over 150 ms, with hitches of up to 0.4 s
        Game g;
        std::mt19937 random(65);
        std::uniform_real_distribution<double> u(0, 1);
        std::deque<std::pair<double, double>> late;
        double owed = 0, speed = 0;
        for (int k = 0; k < 30000; ++k) {
            if (u(random) < 0.02) speed = u(random) < 0.5 ? 0 : 3000 * (u(random) - 0.5);
            g.frame = u(random) < 0.01 ? 0.4 * u(random) + 0.001 : 1 / 60.0;
            const double counts = speed * g.frame;
            late.push_back({g.t + g.frame + 0.1, counts});
            while (!late.empty() && late.front().first <= g.t + g.frame) { owed += late.front().second * g.gain; late.pop_front(); }
            const double shown = owed * (1 - std::exp(-g.frame / 0.15));
            owed -= shown; g.yaw += shown;
            g.image(counts);
        }
        EXPECT(!g.held, "a slow, late camera with hitches: %d images held", g.held);
    }
    {   // an estimated camera: noise, a gain needed, its own doubts respected
        std::mt19937 random(66);
        std::normal_distribution<double> noise(0, 0.01 * kDeg);
        Game g;
        g.estimated = true;
        g.menu(300, 20);
        EXPECT(!g.held, "estimated and no gain known: not judged");
        g.known_gain = g.gain;
        const double at = g.yaw;
        for (int k = 0; k < 300; ++k) { g.yaw = at + noise(random); g.image(5); }
        EXPECT(g.judge.held(), "estimated: a menu found through its noise");
        g.trusted = false;
        EXPECT(!g.image(5), "an estimate that does not explain the picture: not held");
        g.trusted = true;
        g.menu(3, 100);
        EXPECT(!g.judge.held(), "...and nothing remembered from before it");
        Game slow;
        slow.estimated = true; slow.known_gain = slow.gain = 0.005 * kDeg;
        for (int k = 0; k < 6000; ++k) { const double c = k % 400 < 200 ? 4 : -4; slow.yaw += c * slow.gain; const double y = slow.yaw; slow.yaw += noise(random); slow.image(c); slow.yaw = y; }
        EXPECT(!slow.held, "a slow estimated camera: %d images held", slow.held);
    }
    {   // breathing does not hide a menu, walking ends it, a cut and another origin too
        Game g;
        g.walk(60, 5);
        for (int k = 0; k < 120; ++k) { g.x += 0.05 * g.frame; g.image(10); }
        EXPECT(g.judge.held(), "a menu over a breathing camera");
        g.x += 5 * g.frame;
        EXPECT(!g.image(0), "a step ends it");
        g.menu(60, 10);
        EXPECT(g.judge.held(), "held again");
        g.cut = true;
        EXPECT(!g.image(0), "a cut ends it");
        g.menu(60, 10);
        g.epoch = 1;
        EXPECT(!g.image(0), "so does another origin");
        g.menu(60, 10);
        g.judge.reset();
        EXPECT(!g.judge.held(), "and something else's word");
    }
    if (!failures) std::printf("play judge tests passed\n");
    return failures ? 1 : 0;
}
