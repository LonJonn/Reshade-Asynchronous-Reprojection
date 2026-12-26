// The adapters' toolkit (addon/adapters/toolkit), rule by rule on made-up views, counts and images: no engine, no game. (Its first-person
// judging: adapter_tests.cpp; the mouse observer: foreground_mouse_tests.cpp; the renderer's check, in use: stalker2_turn_tests.cpp.)
#include <windows.h>

#include "addon/adapters/toolkit/aim.hpp"
#include "addon/adapters/toolkit/bytes.hpp"
#include "addon/adapters/toolkit/images.hpp"
#include "addon/adapters/toolkit/play_check.hpp"
#include "addon/adapters/xray/xray_view_math.hpp"
#include "support/made_up_view.hpp"
#include <cstdio>
#include <map>

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

using namespace fw::adapters;

namespace {

void test_turn() {
    for (const double roll : {0.0, 12.0}) {
        const EngineView v = looking(33, -21, roll), want = looking(33 + 4, -21 + 2.5, roll);
        const Rotation by = turn_of(v.forward, 4 * kDegree, 2.5 * kDegree, Up::kZ);
        const EngineView got = turned(v, by);
        EXPECT(apart(got, want) < 1e-9, "the view of an aim 4 degrees on and 2.5 up, roll %.0f kept: %.2e off", roll, apart(got, want));
    }
    // A point of the world 10 m ahead, and one of the hands, before the camera: the world moves by the turn, the hand not at all.
    EngineView v = looking(120, 10);
    v.origin[0] = -51234.5; v.origin[1] = 88123.25; v.origin[2] = 1500;
    const Rotation by = turn_of(v.forward, 0.05, -0.02, Up::kZ);
    const EngineView r = turned(v, by);
    Pose hand{{0.1, -0.2, 0.3, 0.9273618495495704}, {v.origin[0] + 12, v.origin[1] - 20, v.origin[2] - 13}, 0, {1, 1, 1}, 0};
    const Pose moved = turned(hand, v.origin, by);
    const Seen a = seen_from(v, hand), b = seen_from(r, moved);
    for (int i = 0; i < 3; ++i) EXPECT(near_to(a.at[i], b.at[i], 1e-7) && near_to(a.x[i], b.x[i]) && near_to(a.z[i], b.z[i]), "the hand stands where it stood (%d)", i);
    Pose world = hand;
    for (int i = 0; i < 3; ++i) world.t[i] = v.origin[i] + 1000 * v.forward[i];
    const Seen far_off = seen_from(r, world);
    EXPECT(far_off.at[0] < -45 && far_off.at[0] > -55 && far_off.at[1] > 15 && far_off.at[1] < 25, "the world goes left and up as the view turns right and down (%.1f, %.1f)", far_off.at[0], far_off.at[1]);
    const Rotation back = turn_of(r.forward, -0.05, 0.02, Up::kZ);
    EXPECT(apart(turned(r, back), v) < 1e-9, "and back");
}

void test_gain() {
    ExactGain g;
    g.add(10, 10 * 0.000925);
    EXPECT(g.gain() == 0, "one measurement is none");
    g.add(-7, -7 * 0.000925);
    EXPECT(near_to(g.gain(), 0.000925, 1e-12), "two that agree");
    g.add(5, 5 * 0.000925 + 0.01);
    EXPECT(near_to(g.gain(), 0.000925, 1e-12), "a kick of the weapon: kept");
    g.add(5, 5 * 0.000925 + 0.02);
    EXPECT(g.gain() == 0, "two views that do not fit: none");
    g.add(5, 5 * 0.000925);
    EXPECT(near_to(g.gain(), 0.000925, 1e-12), "it fits again");
    g.add(5, 5 * 0.0008); g.add(5, 5 * 0.0007); g.add(5, 5 * 0.0006);
    EXPECT(near_to(g.gain(), 0.0006, 1e-12), "a scope on its way: followed");
    g.add(9, 9 * 0.000579); g.add(4, 4 * 0.000579);
    EXPECT(near_to(g.gain(), 0.000579, 1e-12), "the scope's");
    g.add(6, 6 * 0.000925);
    EXPECT(near_to(g.gain(), 0.000925, 1e-12), "out of the scope: a gain it had, at the first view");
    g.add(6, 6 * 0.000579);
    EXPECT(near_to(g.gain(), 0.000579, 1e-12), "and into it again");
    g.add(40, 0);
    EXPECT(g.gain() == 0 && !g.listening(), "a menu: at once none");
    g.add(1, 0.3);
    EXPECT(g.gain() == 0, "a single count says nothing");
    g.add(12, 12 * 0.000579);
    EXPECT(near_to(g.gain(), 0.000579, 1e-12), "back in the game");
    EXPECT(near_to(pending_pitch(10, 12, 10), 2 * kDegree) && pending_pitch(12, 12, 10) == 0 && near_to(pending_pitch(10.1, 12, 10), 2 * kDegree) &&
           near_to(pending_pitch(-179.5, -178.5, -179.5), 1 * kDegree), "the pitch still to come");
}

// E102: a scope of 6 times the magnification that turns a tenth as far per count.
void test_zoom_gain() {
    ZoomGain g;
    const double plain = 0.00198, scoped = 0.000197;
    const auto turn = [&](double zoom, double gain, long counts) { g.add(counts, counts * gain, zoom); };
    for (int i = 0; i < 4; ++i) turn(0.89, plain, 15);
    EXPECT(near_to(g.gain(), plain, 1e-12), "learned as before");
    for (const double zoom : {1.2, 1.8, 2.6}) { turn(zoom, plain, 8); EXPECT(near_to(g.gain(), plain, 1e-12), "zooming in: the same until it rests"); }
    turn(5.32, 0, 0); turn(5.32, 0, 0);
    EXPECT(near_to(g.gain(), plain * 0.89 / 5.32, 1e-9), "a scope never seen: by its magnification, before any turn (%.6f)", g.gain());
    turn(5.32, scoped, 12); turn(5.32, scoped, 14);
    EXPECT(near_to(g.gain(), scoped, 1e-12), "then as measured");
    for (const double zoom : {4.2, 2.2, 1.2}) turn(zoom, 0, 0);
    turn(0.89, 0, 0); turn(0.89, 0, 0);
    EXPECT(near_to(g.gain(), plain, 1e-9), "out again, the mouse still: the one it had (%.6f)", g.gain());
    turn(3.0, 0, 0); turn(5.32, 0, 0); turn(5.32, 0, 0);
    EXPECT(near_to(g.gain(), scoped, 1e-9), "into it again: the scope's (%.6f)", g.gain());
    turn(0.89, 0, 0); turn(0.89, 0, 0); turn(0.75, 0, 0); turn(0.75, 0, 0);
    EXPECT(near_to(g.gain(), plain, 1e-9), "a little wider (sprinting), not seen before: left as it is");
    turn(0.75, plain / 2, 10); turn(0.75, plain / 2, 10);
    turn(0.89, 0, 0); turn(0.89, 0, 0);
    EXPECT(near_to(g.gain(), plain, 1e-9), "and back");
    g.add(40, 0, 0.89);
    EXPECT(g.gain() == 0 && !g.listening(), "a menu: none");
}

void test_aim_time() {
    AimTime a;
    EXPECT(a.of(600, 400, 0) == 0 && a.of(800, 600, 300) == 0, "no read seen yet: not told");
    EXPECT(a.of(1000, 800, 950) == 950 && a.of(1200, 1000, 1160) == 1160, "read since the view before: then");
    EXPECT(a.of(1400, 1200, 1160) == 1400 - 49, "the mouse still: as long before the view as usual (%lld)", static_cast<long long>(a.of(1400, 1200, 1160)));
    EXPECT(a.of(1420, 1400, 1160) == 1400, "and after the view before");
}

void test_bytes() {
    const Bytes b = parse("48 8D ?? FF");
    const std::uint8_t same[] = {0x48, 0x8D, 0x11, 0xFF}, other[] = {0x48, 0x8D, 0x11, 0xFE};
    EXPECT(b.value.size() == 4 && matches(b, same) && !matches(b, other), "a pattern: any byte at ??, the rest as written");
    const std::uint8_t image[] = "\0\0\0\0bPawn\0Pawns\0Pawn";
    const Image m{image, 0, 0, 0, 4, sizeof image - 4};
    EXPECT(strings(m, "Pawn", 5) == std::vector<std::uint32_t>({5, 16}), "a string by its end: the tail of a longer one too, not the start of one");
}

void test_ledger() {
    static PredictFeed f;
    const std::int64_t freq = 10000000, ms = freq / 1000;
    std::int64_t now = 100 * freq;
    double out[2];
    auto report = [&](std::int64_t at, int dx, int dy) { f.raw[f.raw_count % PredictFeed::kRing] = {at, dx, dy}; f.raw_count = f.raw_count + 1; };
    Ledger l;
    l.unread(f, now, now - 5 * ms, freq, out);
    EXPECT(out[0] == 0 && out[1] == 0, "rest");
    // 8 ms reports of 8 counts, the game's own come every ms and are read at `read`.
    l.taken(now + 20 * ms, 20, 0);
    report(now + 8 * ms, 8, 0); report(now + 16 * ms, 8, 0);
    l.unread(f, now + 22 * ms, now + 20 * ms, freq, out);
    EXPECT(out[0] == 0, "the presenter behind the game: nothing claimed (%.0f)", out[0]);
    report(now + 24 * ms, 8, -3); report(now + 32 * ms, 8, -3);
    l.unread(f, now + 32 * ms, now + 20 * ms, freq, out);
    EXPECT(out[0] == 12 && out[1] == -6, "32 made, 20 taken (%.0f, %.0f)", out[0], out[1]);
    l.taken(now + 33 * ms, -500, 0);
    l.unread(f, now + 34 * ms, now + 33 * ms, freq, out);
    EXPECT(out[0] <= 16 && out[0] >= 0, "never more than was reported lately (%.0f)", out[0]);
    l.unread(f, now + 200 * ms, now + 190 * ms, freq, out);
    EXPECT(out[0] == 0 && out[1] == 0, "rest: settled");
    for (int i = 0; i < 700; ++i) report(now + 300 * ms + i, 1, 0);
    l.unread(f, now + 301 * ms, now + 300 * ms + 690, freq, out);
    EXPECT(out[0] == 9, "after a hole: only what came since the read (%.0f)", out[0]);
}

EngineView numbered(std::uint64_t seq, double yaw) { EngineView v = looking(yaw, 0); v.seq = seq; return v; }
CameraUpdate by(double yaw) {
    CameraUpdate u{};
    u.active = yaw != 0 ? kCameraPredict : kCameraOff;
    u.applied[0] = float(yaw * kDegree);
    return u;
}
void test_pairing() {
    Pairing p;
    double yaw = 0;
    std::map<std::uint64_t, double> shown, extra;
    auto view = [&](std::uint64_t s, double turn, double add) { yaw += turn; shown[s] = yaw + add; extra[s] = add; p.add(numbered(s, yaw + add), by(add)); };
    auto image = [&](std::uint64_t s, std::uint64_t frame) { return p.image(frame, camera_of(looking(shown[s], 0))); };
    for (std::uint64_t s = 1; s <= 30; ++s) {
        view(s, 0.5, 0);
        if (s > 2) {
            const auto r = image(s - 2, 100 + s);
            EXPECT(r.kind == Pairing::kPaired && r.seq == s - 2, "two views behind (%llu)", static_cast<unsigned long long>(s));
        }
    }
    EXPECT(p.ready(), "told apart");
    // A forecast that comes true: two views that look the same, turned differently.
    view(31, 0.5, 1.0); view(32, 1.0, 0); view(33, 0, 0.3); view(34, 0.3, 0);
    auto r = image(29, 131); r = image(30, 132); r = image(31, 133);
    EXPECT(r.kind == Pairing::kPaired && r.seq == 31 && near_to(r.update.applied[0], float(1.0 * kDegree), 1e-7), "the number says which, and its exact turn");
    r = image(32, 134);
    EXPECT(r.kind == Pairing::kPaired && r.seq == 32 && !view_mode(r.update.active), "the other");
    EXPECT(p.image(134, camera_of(looking(77, 0))).seq == 32, "told again: the same image");
    // A frame number left out: 33 comes as 136, and looks like 34 too.
    view(35, 0.4, 0.2);
    r = image(33, 136);
    EXPECT(r.kind == Pairing::kPaired ? r.seq == 34 || r.seq == 33 : r.kind == Pairing::kLost, "a hole");
    {
        // The number says nothing yet and two agree, one of them turned: lost, not guessed.
        Pairing q;
        q.add(numbered(1, 10), by(0)); q.add(numbered(2, 11), by(1)); q.add(numbered(3, 11), by(0));
        EXPECT(q.image(50, camera_of(looking(11, 0))).kind == Pairing::kLost && !q.ready(), "either: lost");
        EXPECT(q.image(51, camera_of(looking(40, 0))).kind == Pairing::kLost, "none, with a turned view on its way: lost");
        Pairing n;
        n.add(numbered(1, 10), by(0)); n.add(numbered(2, 10), by(0));
        EXPECT(n.image(50, camera_of(looking(10, 0))).kind == Pairing::kPlain, "either, none turned: plain");
        for (std::uint64_t s = 3; s < 20; ++s) n.skip(s);
        EXPECT(n.image(51, camera_of(looking(10, 0))).kind == Pairing::kPlain, "views passed on unread are none");
        Pairing old;
        old.add(numbered(1, 10), by(1));
        for (std::uint64_t s = 2; s < 14; ++s) old.skip(s);
        EXPECT(old.image(51, camera_of(looking(3, 0))).kind == Pairing::kPlain, "an old turned view is not waited for for ever");
        // A jump of the numbers while turning: taken up by the camera alone, and trusted again only after a while.
        Pairing j;
        for (std::uint64_t s = 1; s < 40; ++s) {
            j.add(numbered(s, s * 0.5), by(0));
            if (s == 20) EXPECT(j.ready(), "before the jump");
            const auto got = j.image(s + (s > 20 ? 7 : 0), camera_of(looking(s * 0.5, 0)));
            EXPECT(got.kind == Pairing::kPaired && got.seq == s, "through the jump (%llu)", static_cast<unsigned long long>(s));
            if (s == 21) EXPECT(!j.ready(), "after the jump");
        }
        EXPECT(j.ready(), "again");
    }
}

// The other up: the same turn as X-Ray's own arithmetic (y up, yaw from z towards x) makes of its view matrix.
void test_y_up() {
    namespace x = xray_view;
    const x::Matrix from = x::turned(x::view_from({1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {3, 4, 5}), 1.1, -0.4);
    const x::Matrix want = x::turned(from, 0.07, 0.03);
    EngineView v;
    for (int i = 0; i < 3; ++i) { v.right[i] = from.m[i][0]; v.up[i] = from.m[i][1]; v.forward[i] = from.m[i][2]; }
    const EngineView got = turned(v, turn_of(v.forward, 0.07, 0.03, Up::kY));
    for (int i = 0; i < 3; ++i)
        EXPECT(near_to(got.right[i], want.m[i][0], 1e-6) && near_to(got.up[i], want.m[i][1], 1e-6) && near_to(got.forward[i], want.m[i][2], 1e-6), "axis %d as X-Ray's", i);
}

EngineView view(std::uint64_t seq, double yaw, double pitch = 0) { EngineView v = looking(yaw, pitch); v.seq = seq; v.qpc = static_cast<std::int64_t>(seq) * 100; return v; }
void test_check() {
    ViewCheck still;
    for (int i = 1; i < 200; ++i) { still.add(view(i, 10)); still.camera(camera_of(view(i, 10))); }
    EXPECT(still.state() == Health::kProbation && still.agreed() == 0, "a still camera proves nothing");

    ViewCheck behind;  // (Streamline two frames later, as the render thread is)
    ViewCheck::Match m;
    for (int i = 1; i < 60; ++i) { behind.add(view(i, i * 0.5, i * 0.1)); if (i > 2) m = behind.camera(camera_of(view(i - 2, (i - 2) * 0.5, (i - 2) * 0.1))); }
    EXPECT(behind.state() == Health::kHealthy && behind.disagreed() == 0, "the same views two frames later: trusted");
    EXPECT(m.seq == 57 && m.behind == 2 && m.made == 5700, "and which one it was");

    ViewCheck wrong;
    for (int i = 1; i < 60; ++i) { wrong.add(view(i, i * 0.5)); wrong.camera(camera_of(view(i, 180 + i * 0.5))); }
    EXPECT(wrong.state() == Health::kDetached && wrong.agreed() == 0, "another camera: let go");
    for (int i = 60; i < 200; ++i) { wrong.add(view(i, i * 0.5)); wrong.camera(camera_of(view(i, i * 0.5))); }
    EXPECT(wrong.state() == Health::kDetached, "for the run");

    ViewCheck rolled;
    for (int i = 1; i < 60; ++i) {
        EngineView v = view(i, i * 0.5);
        rolled.add(v);
        std::swap(v.up, v.right);
        rolled.camera(camera_of(v));
    }
    EXPECT(rolled.state() == Health::kDetached, "the same direction, rolled: not the same view");
}

void test_play() {
    constexpr std::int64_t kSecond = 1000000, kView = kSecond / 60;
    PlayCheck c;
    std::int64_t t = kSecond;
    double yaw = 0;
    const auto run = [&](int views, bool body, double turn, long counts) {
        int on = 0;
        for (int i = 0; i < views; ++i) on += c.add(body ? PlayCheck::Body::kThere : PlayCheck::Body::kNone, yaw += turn, counts, t += kView, kSecond);
        return on;
    };
    EXPECT(!run(200, false, 3, 30), "the main menu's hidden camera follows the mouse: not play");
    EXPECT(!run(200, true, 0, 30), "a loading screen, the mouse moving: not play");
    EXPECT(!run(5, true, 0, 0) && !run(1, true, 0.1, 0) && !run(60, true, 0, 0), "a cutscene sets the aim once: not play");
    EXPECT(run(10, true, 0.5, 9) == 10, "the aim follows the mouse: play at once");
    EXPECT(run(600, true, 0, 0) == 600, "standing still is play");
    EXPECT(run(1, true, 0, 90) == 1 && run(5, true, 6, 90) == 5, "a flick from rest is play, the aim a view late");
    EXPECT(run(8, true, 0, 30) == 8 && run(10, true, 0.5, 9) == 10, "a hitch in play is play");
    run(12, true, 0, 30);
    EXPECT(!run(100, true, 0, 30) && !run(100, true, 0, 0), "an inventory: not play until it closes");
    EXPECT(run(5, true, -0.5, -9) == 5, "closed");
    c.reset();
    EXPECT(!run(11, true, 0.4, 0) && run(50, true, 0.4, 0) >= 48, "a controller's stick: play after a moment");

    PlayCheck quick{20, 0.06};  // (E108: as S.T.A.L.K.E.R. 2 is judged)
    int told = 0;
    for (int i = 0; i < 20; ++i) quick.add(PlayCheck::Body::kThere, yaw += 0.5, 9, t += kView, kSecond);
    while (told < 60 && quick.add(PlayCheck::Body::kThere, yaw, 9, t += kView, kSecond)) ++told;
    EXPECT(told >= 3 && told <= 6, "an inventory told after %d views", told);
    quick.reset();
    EXPECT(quick.add(PlayCheck::Body::kThere, yaw += 0.5, 9, t += kView, kSecond) == false, "reset");

    // Without knowing of a body: by the aim alone.
    const auto unknown = [&](int views, double turn, long counts) {
        int on = 0;
        for (int i = 0; i < views; ++i) on += c.add(PlayCheck::Body::kUnknown, yaw += turn, counts, t += kView, kSecond);
        return on;
    };
    c.reset();
    EXPECT(!unknown(200, 0, 30) && !unknown(60, 0, 0), "no body known: a loading screen is not play");
    EXPECT(unknown(10, 0.5, 9) == 10 && unknown(100, 0, 0) == 100, "...the aim follows the mouse: play, and standing still");
    unknown(12, 0, 30);
    EXPECT(!unknown(100, 0, 30), "...an inventory: not play");
    c.reset();
    EXPECT(unknown(20, 3, 30) == 19, "...a menu over a world whose camera follows the mouse is taken for play");
}

}  // namespace

int main() {
    test_turn();
    test_y_up();
    test_gain();
    test_zoom_gain();
    test_aim_time();
    test_bytes();
    test_ledger();
    test_pairing();
    test_check();
    test_play();
    if (!failures) std::printf("toolkit_tests: all passed\n");
    return failures ? 1 : 0;
}
