// E149: PictureJudge - what counts as a fault of LARR's in its own picture, from made-up sums (CPU only; the sums themselves: picture_watch_tests).
#include "presenter/detect/light_check.hpp"
#include "presenter/detect/picture_judge.hpp"
#include <cstdio>
#include <functional>

using namespace fw;
namespace {
int g_failed = 0;
#define EXPECT(x, what) do { if (!(x)) { ++g_failed; std::printf("FAILED %s:%d %s\n", __FILE__, __LINE__, what); } } while (0)
constexpr int W = 30, H = 17;
struct Tile { double shown = 0.01, turned = 0.01, still = 0.04, further = 0.03, less = 0.03; int samples = 256; double shift = 12; };
using Make = std::function<Tile(int x, int y, int n)>;

struct Play {
    PictureJudge judge;
    std::string said;
    int judged = 0;
    void images(int n, const Make& make) {
        std::vector<std::uint32_t> v(std::size_t(W) * H * PictureJudge::kValues);
        for (int k = 0; k < n; ++k) {
            for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
                const Tile t = make(x, y, at_);
                std::uint32_t* o = &v[(std::size_t(y) * W + x) * PictureJudge::kValues];
                const auto sum = [&](double e) { return std::uint32_t(e * PictureJudge::kScale * t.samples); };
                o[PictureJudge::kSamples] = std::uint32_t(t.samples);
                o[PictureJudge::kShown] = sum(t.shown); o[PictureJudge::kTurned] = sum(t.turned); o[PictureJudge::kStill] = sum(t.still);
                o[PictureJudge::kFurther] = sum(t.further); o[PictureJudge::kLess] = sum(t.less);
                o[PictureJudge::kHeld] = 0; o[PictureJudge::kLost] = std::uint32_t(256 - t.samples); o[PictureJudge::kShift] = std::uint32_t(t.shift * 16 * t.samples);
            }
            ++at_;
            judged += judge.image(v.data(), W, H);
            if (const auto s = judge.said(); !s.empty()) said += s + "\n";
        }
    }
    bool any() const { for (int k = 1; k < PictureJudge::kFaults; ++k) if (judge.standing(k) || judge.now(k).fault) return true; return false; }
private:
    int at_ = 0;
};
Tile sound(int, int, int) { return {}; }
bool weapon(int x, int y) { return x >= 18 && x < 26 && y >= 10; }
Tile let_go(int x, int y, int) { Tile t; if (weapon(x, y)) t = {0.06, 0.06, 0.009, 0.06, 0.06}; return t; }
// The light check over play of 60 images a second, as the presenter drives it: `make` at a second of play, or none (the view stands still).
struct Checked {
    LightCheck check;
    PictureJudge judge;
    double now = 1000;
    int ran = 0, looks = 0, pictures = 0, told = 0;  // (images it ran on; pictures wanted; times it was told anew)
    bool pictures_come = true;
    void play(double seconds, const std::function<const Make*(double)>& what) {
        std::vector<std::uint32_t> v(std::size_t(W) * H * PictureJudge::kValues);
        for (const double end = now + seconds; now < end; now += 1.0 / 60) {
            bool begins = false;
            if (!check.looks(now, begins)) continue;
            if (begins) { judge.reset(); ++looks; pictured_ = false; }
            const Make* make = what(now - 1000);
            if (!make) continue;
            ++ran;
            for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
                const Tile t = (*make)(x, y, ran);
                std::uint32_t* o = &v[(std::size_t(y) * W + x) * PictureJudge::kValues];
                const auto sum = [&](double e) { return std::uint32_t(e * PictureJudge::kScale * t.samples); };
                const std::uint32_t all[] = {std::uint32_t(t.samples), sum(t.shown), sum(t.turned), sum(t.still), sum(t.further), sum(t.less), 0, 0, std::uint32_t(t.shift * 16 * t.samples)};
                std::copy(std::begin(all), std::end(all), o);
            }
            judge.image(v.data(), W, H);
            if (check.wants(judge) && pictures_come && !pictured_) { pictured_ = true; ++pictures; }
            if (check.judged(judge, pictured_, now)) { told += check.fresh(); lines += check.said() + "\n"; }
        }
    }
    std::string lines;
private:
    bool pictured_ = false;
};
const Make kSound = sound, kLetGo = let_go;
}  // namespace

int main() {
    {   // ten minutes of sound play: a look after one minute and at six, on under 1 % of the images, and not a word
        Checked c;
        c.play(600, [](double) { return &kSound; });
        EXPECT(c.looks == 2 && c.ran == 2 * LightCheck::kImages && c.ran < 0.01 * 600 * 60, "two looks in ten minutes");
        EXPECT(!c.check.told() && !c.told && !c.pictures, "nothing told of a sound picture");
    }
    {   // the weapon let go: looked at again soon, told once with a picture, and asked after every five minutes from then on
        Checked c;
        c.play(59, [](double) { return &kLetGo; });
        EXPECT(!c.looks, "not in the first minute");
        c.play(10, [](double) { return &kLetGo; });
        EXPECT(c.looks == 1 && !c.check.told(), "one look is no word yet");
        c.play(50, [](double) { return &kLetGo; });
        EXPECT(c.looks == 2 && c.check.told() == PictureJudge::kCarried && c.told == 1 && c.pictures == 1, "the second is, with a picture");
        EXPECT(std::abs(c.check.where().x - 22.0 / W) < 0.05 && std::abs(c.check.where().y - 13.5 / H) < 0.05, "and where");
        c.play(700, [](double) { return &kLetGo; });
        EXPECT(c.looks == 4 && c.told == 1 && c.pictures == 1 && c.check.told() == PictureJudge::kCarried, "told once, and still so");
        // (mended: two sound looks, 45 s apart, take it back)
        c.play(210, [](double) { return &kSound; });
        EXPECT(c.check.told() == PictureJudge::kCarried, "one sound look is no word either");
        c.play(60, [](double) { return &kSound; });
        EXPECT(!c.check.told(), "over");
        std::printf("%s", c.lines.c_str());
    }
    {   // a fault in one look only (someone followed with the view): never told
        Checked c;
        c.play(1500, [](double t) { return t < 70 || (t > 400 && t < 420) ? &kLetGo : &kSound; });
        EXPECT(c.looks >= 5 && !c.told && !c.check.told(), "what is seen once is not told");
    }
    {   // the view stands still most of the time: the look waits, and runs on no image meanwhile
        Checked c;
        c.play(200, [](double t) { return std::fmod(t, 20) < 1 ? &kSound : nullptr; });
        EXPECT(c.looks == 1 && c.ran == LightCheck::kImages, "a look waits for turning");
    }
    {   // no picture comes: told all the same
        Checked c;
        c.pictures_come = false;
        c.play(130, [](double) { return &kLetGo; });
        EXPECT(c.told == 1 && c.ran == 2 * LightCheck::kImages + LightCheck::kMore, "told without a picture");
    }
    {   // how far the view turned: 5 degrees to the side in a picture 1000 across that sees 90
        const float a = 5 * 3.14159265f / 180, m[16] = {std::cos(a), 0, 0, -std::sin(a), 0, 1, 0, 0, 0, 0, 1, 0, std::sin(a), 0, 0, std::cos(a)};
        EXPECT(std::abs(turned_px(m, true, 1000, 500) - 500 * std::tan(a)) < 0.1, "a turn in pixels");
        const float still[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        EXPECT(turned_px(still, true, 1000, 500) == 0 && turned_px(still, false, 1000, 500) == 0, "none");
    }
    {
        Play p;
        p.images(600, sound);
        EXPECT(p.judged == 600 && !p.any() && p.said.empty(), "a sound picture: nothing");
    }
    {
        Play p;
        p.images(600, [](int, int, int) { Tile t; t.shift = 1; t.shown = 0.09; return t; });
        EXPECT(!p.judged && !p.any(), "a view standing still says nothing");
    }
    {   // the weapon let go: named within three seconds of turning at 60, where it is, and over once it is held again
        Play p;
        p.images(180, let_go);
        const auto& f = p.judge.now(PictureJudge::kCarried);
        EXPECT(p.judge.standing(PictureJudge::kCarried), "a weapon turned with the scenery");
        EXPECT(std::abs(f.x - 22.0 / W) < 0.05 && std::abs(f.y - 13.5 / H) < 0.05 && std::abs(f.share - 56.0 / (W * H)) < 0.01, "where it is");
        EXPECT(!p.judge.standing(PictureJudge::kStuck) && !p.judge.standing(PictureJudge::kTooLittle) && !p.judge.standing(PictureJudge::kTooFar), "and nothing else");
        p.images(400, [](int x, int y, int) { Tile t; if (weapon(x, y)) t = {0.009, 0.06, 0.009, 0.06, 0.06}; return t; });
        EXPECT(!p.any(), "held again: over");
        std::printf("%s", p.said.c_str());
        EXPECT(p.said.find("picture watch: something that stays") == 0 && p.said.find("over - something that stays") != std::string::npos, "both said");
    }
    {   // for a moment only: a stretch and a half
        Play p;
        p.images(60, sound); p.images(90, let_go); p.images(400, sound);
        EXPECT(p.said.empty() && !p.any(), "a moment is not worth a word");
    }
    {
        Play p;
        p.images(240, [](int x, int y, int) { Tile t; if (x < 6 && y < 6) t = {0.05, 0.01, 0.05, 0.03, 0.03}; return t; });
        EXPECT(p.judge.standing(PictureJudge::kStuck) && !p.judge.standing(PictureJudge::kCarried), "scenery held still");
    }
    for (const bool far : {false, true}) {
        Play p;
        p.images(240, [&](int, int, int) { return far ? Tile{0.03, 0.03, 0.05, 0.05, 0.01} : Tile{0.03, 0.03, 0.05, 0.01, 0.05}; });
        EXPECT(p.judge.standing(far ? PictureJudge::kTooFar : PictureJudge::kTooLittle) && !p.judge.standing(far ? PictureJudge::kTooLittle : PictureJudge::kTooFar), "the turn itself");
        EXPECT(!p.judge.standing(PictureJudge::kCarried) && !p.judge.standing(PictureJudge::kStuck), "and no one place");
    }
    {   // what no way explains: a flash, smoke, someone walking
        Play p;
        p.images(600, [](int x, int, int) { Tile t; if (x < 12) t = {0.2, 0.2, 0.21, 0.2, 0.2}; return t; });
        EXPECT(!p.any() && p.said.empty(), "the game's own changes are no fault");
    }
    {   // something that passes: each tile only for a while
        Play p;
        p.images(600, [](int x, int y, int n) { Tile t; if (y < 6 && std::abs(x - n / 4 % W) < 2) t = {0.06, 0.06, 0.01, 0.06, 0.06}; return t; });
        EXPECT(!p.any() && p.said.empty(), "what passes is no fault");
    }
    {   // too few of its samples are in both images: such a tile says nothing, whatever its error
        Play p;
        p.images(600, [](int x, int, int) { Tile t; if (x > 26) t = {0.2, 0.2, 0.01, 0.2, 0.2, 40}; return t; });
        EXPECT(!p.any(), "the edge a turn uncovers");
    }
    {   // another size of picture: from the beginning
        Play p;
        p.images(180, let_go);
        std::vector<std::uint32_t> v(std::size_t(10) * 10 * PictureJudge::kValues);
        p.judge.image(v.data(), 10, 10);
        EXPECT(!p.any(), "another size starts again");
    }
    std::printf(g_failed ? "%d FAILED\n" : "picture_judge_tests: all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
