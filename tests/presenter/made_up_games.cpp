// Games that do not exist (E145): each has its own frame rate, delay, way of reading the mouse and so on, drawn at random from what real games were
// found to do. A scripted hand plays them through the presenter's own camera code (FrameTimes, PoseModel, ShownCamera), and what is shown is
// judged by what must hold in every game. The same measures as the judge of recorded sessions (Research, automation/judge.py).
//
//   made_up_games                      the games of the suite: every one has to pass, and LARR has to see to it itself where one of its own parts fails
//   made_up_games --rules-only         the first few (fw.py check)
//   made_up_games --trace <game> [fault]  every refresh of one, as CSV
//   made_up_games --faults <from> <to>   games in which something LARR relies on goes wrong halfway: does it notice, and what is shown then
//   made_up_games --list <from> <to>   any others, a line of CSV each, nothing judged
//
// A fault that only a real game showed becomes a property here (struct Game), not a test of its own: it then meets all the others.
#include "presenter/camera/shown_camera.hpp"
#include "presenter/input/frame_times.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace fw;

namespace {
constexpr double kTicks = 1e7, kLength = 24, kSettled = 9, kFaulty = 45, kBreaks = 14;  // (s: judged from kSettled on, all learned by then)

struct Game {
    // the game
    double fps, unevenness;            // frame times vary by this share
    double delay, jitter;              // s: from a frame's simulation to its image reaching LARR
    double jump, jump_every;           // the delay goes up by `jump` and back (S.T.A.L.K.E.R. 2, E144)
    double read;                       // s: how long before its simulation's start a frame's mouse was read
    double pitch_early;                // ...and the pitch before the yaw (Unreal, E071)
    double smoothing;                  // s: a smoothed camera; 0: none
    double yaw_gain, pitch_gain;       // radians a count
    double hitch_every;                // s between hitches of 80 to 200 ms; 0: none
    int missing;                       // every so many images never reach LARR; 0: none
    bool marked;                       // the game marks its simulation's start; else an image is timed by when it comes
    // who tells what
    enum Tells { kNobody, kAdapter } tells;
    double turned;                     // s: the view is rendered turned this far ahead; 0: not
    // the player
    double refresh;                    // Hz
    double reports;                    // s between the mouse's reports
    int response;                      // 5 Fastest, 6 Balanced
    double share;                      // PoseSettings::auto_fraction
};

struct Random {
    std::mt19937 r;
    double in(double a, double b) { return a + (b - a) * (r() / 4294967296.0); }
    bool one_in(double n) { return in(0, n) < 1; }
};

Game drawn(int n) {
    Random r{std::mt19937(unsigned(n) * 7919u + 1u)};
    Game g{};
    g.fps = r.in(35, 115); g.unevenness = r.in(0, 0.08);
    g.delay = r.in(0.015, 0.050); g.jitter = r.in(0, 0.004);
    g.jump = r.one_in(2) ? r.in(0.4, 1.2) / g.fps : 0; g.jump_every = r.in(0.3, 2.0);
    g.read = r.one_in(3) ? 0 : r.in(0, 1.5) / g.fps;
    g.pitch_early = r.one_in(2) ? r.in(0.7, 1.3) / g.fps : 0;
    const double smoothing = r.one_in(4) ? r.in(0.005, 0.030) : 0;
    g.yaw_gain = r.in(0.0004, 0.0016); g.pitch_gain = g.yaw_gain * r.in(0.6, 1.0) * (r.one_in(2) ? -1 : 1);
    g.hitch_every = r.one_in(3) ? r.in(3, 8) : 0;
    g.missing = r.one_in(5) ? int(r.in(5, 60)) : 0;
    g.marked = !r.one_in(3);
    g.tells = r.one_in(3) ? Game::kAdapter : Game::kNobody;
    g.smoothing = g.tells == Game::kAdapter ? 0 : smoothing;  // (an adapter tells a turn per count: only of a camera that has one)
    g.turned = g.tells == Game::kAdapter && r.one_in(2) ? r.in(0.010, 0.035) : 0;
    const double hz[] = {120, 144, 165, 240};
    g.refresh = hz[int(r.in(0, 4))];
    const double gaps[] = {0.001, 0.001, 0.002, 0.008};
    g.reports = gaps[int(r.in(0, 4))];
    g.response = r.one_in(3) ? 5 : 6;
    g.share = r.one_in(4) ? 0.25 : 0.5;
    return g;
}

// What the hand and the feet do: turns with flicks and rests, a walk that starts and stops, forwards, sideways or both, by where the
// view looks (straight on over a turning view would be a camera circling something, which LARR looks for). Every ms.
struct Play {
    std::vector<double> x, y, way, east, north;
    explicit Play(int n, double gain, double length = kLength) {
        Random r{std::mt19937(unsigned(n) * 104729u + 7u)};
        const std::size_t size = std::size_t(length * 1000) + 500;
        x.resize(size); y.resize(size); way.resize(size); east.resize(size); north.resize(size);
        double fx = 0, fy = 0, vx = 0, vy = 0, wx = 0, wy = 0, pace = 0, want = 1, aside = 0, goes = 0, waver = 0;
        int turn = 0, step = 0;
        const double one = 0.001 / gain;  // (counts a ms for a radian a second)
        for (std::size_t i = 1; i < size; ++i) {
            if (turn-- <= 0) {
                if (r.one_in(4)) { wx = wy = 0; turn = 500; }
                else {
                    const bool flick = r.one_in(6);
                    turn = int(flick ? r.in(80, 200) : r.in(200, 1000));
                    wx = r.in(flick ? 4 : 0.7, flick ? 9 : 3) * (r.one_in(2) ? 1 : -1) * one;
                    wy = std::fabs(fy * gain) > 0.6 ? -std::copysign(0.6 * one, fy) : r.in(-0.8, 0.8) * one;
                }
            }
            if (step-- <= 0) { step = int(r.in(800, 3000)); want = r.one_in(4) ? 0 : r.in(0.5, 1.5); aside = r.one_in(2) ? 0 : r.in(-1.6, 1.6); }
            // (no hand turns evenly: its speed wavers by a quarter or so, some times a second)
            waver += (r.in(-1, 1) * 0.5 - waver * 0.02);
            vx += (wx * (1 + 0.12 * waver) - vx) * 0.03; vy += (wy - vy) * 0.03; pace += (want - pace) * 0.01; goes += (aside - goes) * 0.01;
            if (wx == 0 && std::fabs(vx) < 0.02) vx = 0;
            if (wy == 0 && std::fabs(vy) < 0.02) vy = 0;
            fx += vx; fy += vy;
            x[i] = std::round(fx); y[i] = std::round(fy); way[i] = way[i - 1] + 0.4 * pace;
            const double to = -fx * gain + goes;
            east[i] = east[i - 1] + 0.4 * pace * std::cos(to); north[i] = north[i - 1] + 0.4 * pace * std::sin(to);
        }
    }
    static double at(const std::vector<double>& v, double t) {
        const double k = std::clamp(t * 1000, 0.0, double(v.size() - 2));
        return v[std::size_t(k)] + (v[std::size_t(k) + 1] - v[std::size_t(k)]) * (k - std::floor(k));
    }
    static double count(const std::vector<double>& v, double t) { return v[std::size_t(std::clamp(t * 1000, 0.0, double(v.size() - 1)))]; }
};

struct Verdict {
    int turns = 0;           // game frames shown while turning, each over 3 refreshes or more
    int steps = 0;           // refreshes in a turn
    double jerky = 0;        // % of them that turn by less than 0.4 or more than 1.6 times what the refreshes around them do
    double uneven = 0;       // % of them that begin with a step of more than 1.5 times their own pace
    double back = 0;         // % of the refreshes in a turn that go back, against it
    double behind = 0;       // game frames the position is shown behind the newest, 90th percentile while walking
    double still = 0;        // % of the refreshes in a walk that hardly move
    double off = 0;          // ms the turn shown is behind the hand's, median
    bool finite = true, learned = false;
    double fell = -1;        // s: when LARR's watch over itself took the camera away from what it has learned; -1: never
    double left = 0;         // % of the judged refreshes shown by its own camera
    // What cannot be helped: the walk glides from the frame before the newest to the newest, so it is a frame behind as one comes; up to a refresh
    // more until it is seen; and where the delay jumps, a part of the jump until that is told from one late image. A delay that goes to and fro
    // within the images it is judged by (PoseModel::position_wait) is waited for in whole, and so is an image that is missing that often: else the
    // walk would stop for each.
    static double most_behind(const Game& g) {
        const bool often = g.jump_every * 0.5 * g.fps < 12;
        return 1.3 + 0.5 * g.fps / g.refresh + (often ? 1.0 : 0.4) * g.jump * g.fps + (g.missing && g.missing < 12 ? 1 : 0);
    }
    std::string wrong(const Game& g) const {
        std::string s;
        const auto say = [&](const char* what) { s += s.empty() ? what : std::string(", ") + what; };
        if (!finite) say("a camera that is no number");
        if (steps < 200) say("hardly a turn to judge");
        if (turns >= 60 && uneven > 10) say("uneven turning");
        if (jerky > 10) say("jerky turning");
        if (back > 2) say("turning back");
        if (behind > most_behind(g)) say("the walk shown late");
        if (still > 15) say("the walk in steps");
        if (fell >= 0) say("LARR distrusts itself");  // (and would hide what is wrong)
        return s;
    }
};

// What goes wrong at kBreaks. kTimes: every other image is taken for one drawn half a frame later. kMouse: for two of every five tenths of a second
// LARR hears nothing of the mouse.
enum Fault { kNone, kTimes, kMouse, kFaults };

Verdict play(int n, const Game& g, bool trace = false, Fault fault = kNone, bool longer = false) {
    const Vec3 up{0, 0, 1};
    const double length_s = longer ? kFaulty : kLength, judged = longer ? kBreaks + 16 : kSettled;
    const Play hand(n, g.yaw_gain, length_s);
    Random r{std::mt19937(unsigned(n) * 31337u + 3u)};
    struct Image { std::uint64_t id; double t, came, read, way; CameraBasis drawn; CameraUpdate told; bool taken; };
    const auto camera = [&](double yaw, double pitch, double t) {
        CameraBasis c;
        const double cp = std::cos(pitch);
        c.fwd = {cp * std::cos(yaw), cp * std::sin(yaw), std::sin(pitch)};
        c.right = {std::sin(yaw), -std::cos(yaw), 0};
        c.up = cross(c.right, c.fwd);
        c.pos = {Play::at(hand.east, t), Play::at(hand.north, t), 0};
        return c;
    };
    // the game plays
    std::vector<Image> images;
    {
        double yaw = 0, pitch = 0, before = 0, came = 0, hitch = g.hitch_every > 0 ? r.in(1, g.hitch_every) : 1e9;
        std::uint64_t id = 0;
        for (double t = 0.1; t < length_s - 0.3;) {
            const double read = t - g.read, e = g.smoothing > 0 ? 1 - std::exp(-(t - before) / g.smoothing) : 1;
            before = t;
            yaw += (-Play::count(hand.x, read) * g.yaw_gain - yaw) * e;
            pitch += (Play::count(hand.y, read - g.pitch_early) * g.pitch_gain - pitch) * e;
            came = std::max(came + 0.001, t + g.delay + r.in(0, g.jitter) + (std::fmod(t, g.jump_every) < g.jump_every / 2 ? g.jump : 0));
            Image i{};
            i.id = ++id; i.t = t; i.came = came; i.read = read; i.way = Play::at(hand.way, t);
            i.drawn = camera(yaw, pitch, t);
            i.taken = !(g.missing && id % g.missing == 0);
            i.told.requested = kCameraPredict;
            i.told.reason = kViewStationary;
            if (g.tells == Game::kAdapter) {
                i.told.aim_qpc = std::int64_t(read * kTicks);
                i.told.turn_per_count[0] = float(-g.yaw_gain); i.told.turn_per_count[1] = float(g.pitch_gain);
                if (g.pitch_early > 0) i.told.pending_pitch = float((Play::count(hand.y, read) - Play::count(hand.y, read - g.pitch_early)) * g.pitch_gain);
            }
            if (g.turned > 0) {
                // (turned by the hand's speed at the read, that far ahead: what the add-on forecasts)
                const double speed = (Play::count(hand.x, read) - Play::count(hand.x, read - 0.008)) / 0.008;
                const double ahead = -speed * g.turned * g.yaw_gain;
                if (std::fabs(ahead) > 1e-5) {
                    const CameraBasis drawn = apply_rotation(i.drawn, up, ahead, 0, i.drawn.pos);
                    i.told = turned_by_mouse(i.told, drawn, up, ahead, 0);
                    i.drawn = drawn;
                }
            }
            images.push_back(i);
            t += (1 + r.in(-g.unevenness, g.unevenness)) / g.fps;
            if (t > hitch) { t += r.in(0.08, 0.2); hitch = t + r.in(0.5, 1.5) * g.hitch_every; }
        }
    }
    // LARR watches
    PoseModel model;
    PoseSettings ps;
    ps.auto_fraction = g.share;
    model.configure(ps);
    model.set_mouse_gate(true);
    model.set_camera_trusted(true);
    FrameTimes reads;
    ShownCamera shown;
    struct Shown { double t; int image; Vec3 look, pos; double yaw; };
    std::vector<Shown> out;
    CameraBasis basis{};
    CameraUpdate update{};
    std::uint64_t number = 0;
    int image = -1;
    std::size_t next = 0, reported = 0;
    std::vector<int> order;  // (the images taken in)
    Verdict v;
    int refreshes = 0, by_own = 0;
    for (double t = 0.3; t < length_s - 0.5; t += 1 / g.refresh) {
        for (; double(reported + 1) * g.reports <= t; ++reported) {
            const double a = double(reported) * g.reports, b = a + g.reports;
            const long dx = std::lround(Play::count(hand.x, b + 1e-7) - Play::count(hand.x, a + 1e-7)), dy = std::lround(Play::count(hand.y, b + 1e-7) - Play::count(hand.y, a + 1e-7));
            const bool unheard = fault == kMouse && b > kBreaks && std::fmod(b, 0.5) < 0.2;
            if ((dx || dy) && !unheard) model.mouse.add(b, dx, dy);
        }
        // (the newest image alone, as the presenter: what came between two refreshes is passed over)
        int newest = -1;
        for (; next < images.size() && images[next].came <= t; ++next) if (images[next].taken) newest = int(next);
        if (newest >= 0) {
            const Image& i = images[std::size_t(newest)];
            FrameTimes::Image told_of;
            told_of.id = i.id; told_of.stamp = g.marked ? i.t : i.came; told_of.marked = g.marked; told_of.basis = i.drawn; told_of.fov = 1.2;
            const CameraUpdate u = reads.learn(told(i.told), told_of, g.tells == Game::kNobody, model, kTicks);
            double moved = 0;
            double time = reads.take(told_of.stamp, u, model, kTicks, moved);
            if (fault == kTimes && t > kBreaks && i.id % 2) time += 0.5 / g.fps;
            if (moved != 0) { ps.max_horizon = 0.1 + model.moved_back(); model.configure(ps); }
            model.add_source(i.id, time, t, aim_basis(i.drawn, u, model.world_up()), false, t);
            shown.image(basis, update, number, i.drawn, u, i.id, false, t);
            basis = i.drawn; update = u; number = i.id; image = newest;
            order.push_back(newest);
        }
        if (image < 0) continue;
        model.set_position_clock(t);
        const Prediction p = shown.at(t, g.response, reads.known(), model, basis, update);
        v.finite = v.finite && std::isfinite(p.yaw) && std::isfinite(length(p.camera.fwd)) && std::isfinite(length(p.camera.pos));
        if (v.fell < 0 && shown.check().fallen()) v.fell = t;
        if (t > judged) { ++refreshes; by_own += !shown.check().fallen(); }
        if (trace && t > kSettled) {
            const Image& i = images[std::size_t(image)];
            std::printf("%.4f,%llu,%.4f,%.4f,%.2f,%.2f,%.2f,%.2f,%.2f,%d,%.6f,%.6f\n", t, static_cast<unsigned long long>(i.id), i.t, i.came, length(i.drawn.pos - p.camera.pos), model.consistent_orbit(), (t - model.position_tau()) * 1e3,
                        model.latency() * 1e3, shown.ahead() * 1e3, int(reads.known()), std::atan2(p.camera.fwd.y, p.camera.fwd.x), -Play::count(hand.x, t) * g.yaw_gain);
        }
        if (t > judged) out.push_back({t, image, p.camera.fwd, p.camera.pos, out.empty() ? 0 : out.back().yaw + yaw_between(out.back().look, p.camera.fwd, up)});
    }
    v.learned = reads.learned();
    v.left = 100.0 * by_own / std::max(1, refreshes);
    if (!v.finite) return v;
    // the judge
    const auto angle = [](Vec3 a, Vec3 b) { return 2 * std::asin(std::min(1.0, length(a - b) / 2)) * 57.29578; };
    std::vector<double> moved(out.size());
    for (std::size_t k = 1; k < out.size(); ++k) moved[k] = angle(out[k].look, out[k - 1].look);
    int jerky = 0, one_way = 0, back = 0;
    for (std::size_t k = 4; k + 3 < out.size(); ++k) {
        double around = 0;
        for (std::size_t j = k - 3; j <= k + 3; ++j) if (j != k) around += moved[j] / 6;
        if (around * g.refresh < 40) continue;
        ++v.steps;
        jerky += moved[k] < 0.4 * around || moved[k] > 1.6 * around;
        const double net = out[k + 3].yaw - out[k - 4].yaw;
        if (std::fabs(net) * 57.29578 < 0.6 * (6 * around + moved[k])) continue;  // (no turn one way)
        ++one_way;
        back += (out[k].yaw - out[k - 1].yaw) * net < 0 && moved[k] > 0.1 * around;
    }
    if (v.steps) v.jerky = 100.0 * jerky / v.steps;
    int uneven = 0, walked = 0, still = 0;
    std::vector<double> behind;
    std::size_t first = 0;
    for (std::size_t k = 1; k < out.size(); ++k) {
        const Image& now = images[std::size_t(out[k].image)];
        const auto it = std::lower_bound(order.begin(), order.end(), out[k].image);
        if (it != order.begin()) {
            const Image& last = images[std::size_t(*std::prev(it))];
            const double stride = now.way - last.way, usual = 400.0 / g.fps;
            if (stride > 0.4 * usual && stride < 2.5 * usual) {
                const Vec3 along = (now.drawn.pos - last.drawn.pos) * (1 / stride);
                behind.push_back(dot(now.drawn.pos - out[k].pos, along) / stride);
                ++walked;
                still += dot(out[k].pos - out[k - 1].pos, along) * g.refresh < 0.1 * stride * g.fps;
            }
        }
        if (out[k].image == out[k - 1].image) continue;
        if (first && k - first >= 3) {
            double sum = 0;
            for (std::size_t j = first; j < k; ++j) sum += angle(out[j].look, out[j - 1].look);
            const double pace = sum / double(k - first);
            if (pace * g.refresh > 40) {
                ++v.turns;
                uneven += angle(out[first].look, out[first - 1].look) > 1.5 * pace;
            }
        }
        first = k;
    }
    if (v.turns) v.uneven = 100.0 * uneven / v.turns;
    if (one_way) v.back = 100.0 * back / one_way;
    if (walked) v.still = 100.0 * still / walked;
    if (!behind.empty()) { std::nth_element(behind.begin(), behind.begin() + behind.size() * 9 / 10, behind.end()); v.behind = behind[behind.size() * 9 / 10]; }
    {   // the lag at which what is shown is closest to the hand
        double least = 1e300;
        for (int lag = -20; lag <= 160; lag += 2) {
            double sum = 0, mean = 0;
            for (int pass = 0; pass < 2; ++pass) {
                double total = 0;
                for (std::size_t k = 0; k < out.size(); k += 3) {
                    const double d = out[k].yaw + Play::count(hand.x, out[k].t - lag * 0.001) * g.yaw_gain;
                    if (pass) sum += (d - mean) * (d - mean); else total += d;
                }
                if (!pass) mean = total / double((out.size() + 2) / 3);
            }
            if (sum < least) { least = sum; v.off = lag; }
        }
    }
    return v;
}

std::string said(const Game& g) {
    char s[400];
    std::snprintf(s, sizeof s, "%.0f fps, %.0f Hz, %.0f ms late%s, mouse read %.0f ms before%s, %s, %s%s%s%s, a report every %.0f ms, %s",
                  g.fps, g.refresh, g.delay * 1e3, g.jump > 0 ? " and jumping" : "", g.read * 1e3, g.pitch_early > 0 ? " and the pitch a frame earlier" : "",
                  g.marked ? "simulation marked" : "timed by its images", g.tells == Game::kAdapter ? "told by an adapter" : "nothing told", g.turned > 0 ? ", the view turned ahead" : "",
                  g.smoothing > 0 ? ", smoothed" : "", g.hitch_every > 0 ? ", hitches" : "", g.reports * 1e3, g.response == 5 ? "Fastest" : "Balanced");
    return s;
}

std::vector<Verdict> all(int from, int to, Fault fault = kNone, bool longer = false) {
    std::vector<Verdict> v(std::size_t(to - from));
    std::atomic<int> next{from};
    std::vector<std::thread> threads;
    for (unsigned k = 0; k < std::clamp(std::thread::hardware_concurrency(), 1u, 8u); ++k)
        threads.emplace_back([&] { for (int n; (n = next++) < to;) v[std::size_t(n - from)] = play(n, drawn(n), false, fault, longer); });
    for (auto& t : threads) t.join();
    return v;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 4 && !std::strcmp(argv[1], "--list")) {
        const int from = std::atoi(argv[2]), to = std::atoi(argv[3]);
        const auto v = all(from, to);
        std::printf("game,turns,steps,jerky,uneven,back,behind,still,off,learned,fps,refresh,delay,jump,read,early,smoothing,hitch,missing,marked,adapter,turned,reports,response,share,wrong\n");
        for (int n = from; n < to; ++n) {
            const Game g = drawn(n);
            const Verdict& x = v[std::size_t(n - from)];
            std::printf("%d,%d,%d,%.1f,%.1f,%.1f,%.2f,%.1f,%.0f,%d,%.0f,%.0f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%d,%d,%d,%.1f,%.0f,%d,%.2f,\"%s\"\n", n, x.turns, x.steps, x.jerky, x.uneven, x.back, x.behind, x.still, x.off, int(x.learned),
                        g.fps, g.refresh, g.delay * 1e3, g.jump * 1e3, g.read * 1e3, g.pitch_early * 1e3, g.smoothing * 1e3, g.hitch_every, g.missing, int(g.marked), int(g.tells == Game::kAdapter),
                        g.turned * 1e3, g.reports * 1e3, g.response, g.share, x.wrong(g).c_str());
        }
        return 0;
    }
    if (argc == 4 && !std::strcmp(argv[1], "--faults")) {
        const int from = std::atoi(argv[2]), to = std::atoi(argv[3]);
        std::printf("fault,game,fell,own_share,jerky,uneven,back,behind,still,steps,fps,refresh,response\n");
        for (int f = kNone; f < kFaults; ++f) {
            const auto v = all(from, to, Fault(f), true);
            for (int n = from; n < to; ++n) {
                const Verdict& x = v[std::size_t(n - from)];
                const Game g = drawn(n);
                std::printf("%d,%d,%.1f,%.0f,%.1f,%.1f,%.1f,%.2f,%.1f,%d,%.0f,%.0f,%d\n", f, n, x.fell, x.left, x.jerky, x.uneven, x.back, x.behind, x.still, x.steps, g.fps, g.refresh, g.response);
            }
        }
        return 0;
    }
    if ((argc == 3 || argc == 4) && !std::strcmp(argv[1], "--trace")) {
        const int n = std::atoi(argv[2]);
        std::printf("t,image,image_t,came,units_behind,circling,way_behind_ms,latency_ms,ahead_ms,known,yaw_shown,yaw_hand\n");
        const Verdict v = play(n, drawn(n), true, argc == 4 ? Fault(std::atoi(argv[3])) : kNone, argc == 4);
        std::fprintf(stderr, "%s\n%s\n", said(drawn(n)).c_str(), v.wrong(drawn(n)).c_str());
        return 0;
    }
    const bool few = argc == 2 && !std::strcmp(argv[1], "--rules-only");
    const int games = few ? 24 : 200;
    const auto v = all(0, games);
    int failures = 0;
    for (int n = 0; n < games; ++n) {
        const Verdict& x = v[std::size_t(n)];
        if (const std::string wrong = x.wrong(drawn(n)); !wrong.empty()) {
            ++failures;
            std::printf("FAIL game %d: %s (uneven %.1f %%, jerky %.1f %%, back %.1f %%, behind %.2f frames, still %.1f %%, %d refreshes)\n     %s\n", n, wrong.c_str(), x.uneven, x.jerky, x.back, x.behind, x.still, x.steps, said(drawn(n)).c_str());
        }
    }
    // Something LARR relies on goes wrong halfway: where that is seen and LARR's watch over itself (self_check.hpp) says so, what is shown must be even
    // again; and it has to say so often enough. What is broken and unsaid may only be little (up to 1.3 times what is allowed).
    int noticed = 0;
    for (int f = 1; !few && f < kFaults; ++f) {
        const auto w = all(0, 16, Fault(f), true);
        for (int n = 0; n < 16; ++n) {
            const Verdict& x = w[std::size_t(n)];
            noticed += x.fell >= kBreaks;
            const double most = x.fell >= 0 ? 1 : 1.3;
            const bool bad = x.jerky > 10 * most || (x.turns >= 60 && x.uneven > 10 * most) || x.back > 2 * most || x.still > 15 * most || (x.fell >= 0 && x.fell < kBreaks);
            if (bad) {
                ++failures;
                std::printf("FAIL game %d with fault %d, %s: jerky %.1f %%, uneven %.1f %%, back %.1f %%, still %.1f %%\n     %s\n", n, f, x.fell >= 0 ? "noticed" : "not noticed", x.jerky, x.uneven, x.back, x.still, said(drawn(n)).c_str());
            }
        }
    }
    if (!few && noticed < 8) { ++failures; std::printf("FAIL: only %d of 32 faults noticed\n", noticed); }
    if (few) std::printf("rules only: the first %d games\n", games);
    else std::printf("faults put in: %d of 32 noticed, the others too small to matter\n", noticed);
    std::printf("made_up_games: %d games, %d failures\n", games, failures);
    return failures ? 1 : 0;
}
