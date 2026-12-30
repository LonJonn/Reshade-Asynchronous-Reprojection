// The mouse lead (E140, shared/mouse_lead.hpp, addon/camera/mouse_lead.cpp): the game is lent forecast movement at its own reads, and the books
// must balance - after every rest, button, menu, lost presenter or switch the game's total is the hand's, to the count; switched off, a read
// is what it was, byte for byte. The rules on made-up mice, then the real hooks in this process: Windows' part of each kind of read is played by
// functions of the test's own, put under the hooks as another tool's would be. No input is sent to Windows, no pointer moved.
//
// --rules-only: without the real hooks - made-up time only, the same on every PC.
// --replay <mouse.bin> <reads.bin> <out.csv> <horizon ms> <auto mode> [seed]: recorded reports (qpc, dx, dy: 3 int64 each) and reads (qpc, radians per count
// x 1e12 yaw and pitch, button: 4 int64 each) through the same code, a read a line.
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <initguid.h>
#include <dinput.h>
#include <timeapi.h>

#include "addon/adapters/toolkit/mouse_observer.hpp"
#include "addon/camera/mouse_lead.hpp"
#include "addon/support/inline_hook.hpp"
#include "shared/foreground_mouse.hpp"
#include "presenter/input/mouse_lead.hpp"
#include "presenter/input/lead_strength.hpp"
#include "presenter/camera/camera_update.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <random>
#include <vector>

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

namespace ml = fw::mouselead;
namespace lead = fw::mouse_lead;

namespace {

LONG64 qpc() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q.QuadPart; }
LONG64 qpc_freq() { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return q.QuadPart; }

void report(fw::PredictFeed& f, std::int64_t q, long x, long y) {
    const LONG64 n = f.raw_count;
    f.raw[n % fw::PredictFeed::kRing] = {q, std::int32_t(x), std::int32_t(y)};
    InterlockedExchange64(&f.raw_count, n + 1);
}
void ready(fw::PredictFeed& f, float ahead = 13) { f.ok = f.pitch_ok = 1; f.reason = fw::kFeedOn; f.ahead_ms = f.horizon_ms = ahead; }

// ---- the rules, on made-up time (10 MHz) ----
struct World {
    static constexpr std::int64_t kFreq = 10000000;
    std::unique_ptr<fw::PredictFeed> f = std::make_unique<fw::PredictFeed>();
    std::unique_ptr<fw::Settings> s = std::make_unique<fw::Settings>();
    std::unique_ptr<ml::Channel> c = std::make_unique<ml::Channel>();
    ml::Books books;
    ml::Buttons buttons;
    std::int64_t now = kFreq;
    long hand[2] = {}, given[2] = {}, waiting[2] = {};
    bool published = true, overlay = false, front = true;
    LONG why = 0;
    World() {
        s->enabled = 1; s->auto_prediction = 6; ready(*f);
        c->wanted = 1; c->most_ms = 45; c->per_count[0] = 0.0005f; c->per_count[1] = -0.0005f;
    }
    void move(long x, long y) { report(*f, now, x, y); waiting[0] += x; waiting[1] += y; }
    void read(unsigned down = 0, unsigned up = 0, bool room = true) {
        if (published) c->published_qpc = f->published_qpc = now;
        const bool button = buttons.add(now, kFreq, down, up, -1);
        long target[2], put[2];
        why = ml::wanted(*c, *f, *s, overlay, {now, kFreq, ml::kOn, front, button}, target);
        books.plan(target, put);
        if (!room) put[0] = put[1] = 0;
        books.handed(*c, now, waiting[0], waiting[1], put[0], put[1]);
        for (int a = 0; a < 2; ++a) { hand[a] += waiting[a]; given[a] += waiting[a] + put[a]; waiting[a] = 0; }
    }
    void run(double ms, double speed, double read_every_ms = 16) {  // (counts a ms, both ways)
        double carry = 0, next = 0;
        for (double t = 0; t < ms; t += 1) {
            now += kFreq / 1000;
            carry += speed;
            const long x = long(carry);
            carry -= x;
            if (x) move(x, -x / 2);
            if (t >= next) { read(); next += read_every_ms; }
        }
    }
};

void rules() {
    World w;
    w.run(200, 3);
    EXPECT(w.why == ml::kOn && w.books.lent(0) > 30 && w.books.lent(0) < 45, "a steady 3 counts a ms, 13 ms ahead: lent %ld (%s)", w.books.lent(0), ml::reason_text(w.why));
    EXPECT(w.books.lent(1) < 0, "the other axis too: %ld", w.books.lent(1));
    EXPECT(w.given[0] == w.hand[0] + w.books.lent(0), "the game holds the hand's %ld and what is lent: %ld", w.hand[0], w.given[0]);
    // a button: the read that brings it takes everything back, held and for a while after nothing is lent
    w.now += World::kFreq / 1000; w.move(3, 0);
    w.read(1);
    EXPECT(w.why == ml::kButton && w.books.settled() && w.given[0] == w.hand[0] && w.given[1] == w.hand[1], "a button: %ld given, %ld the hand's", w.given[0], w.hand[0]);
    w.run(100, 3);
    EXPECT(w.why == ml::kButton && w.books.settled(), "held: nothing lent");
    w.read(0, 1);
    w.run(200, 3);
    EXPECT(w.why == ml::kButton && w.books.settled(), "just let go: nothing lent");
    w.run(200, 3);
    EXPECT(w.why == ml::kOn && !w.books.settled(), "a while after: lent again");
    // every reason against it takes it back at the next read
    struct Against { const char* name; void (*set)(World&, bool); LONG why; };
    const Against against[] = {
        {"switched off", [](World& x, bool on) { x.c->wanted = !on; }, ml::kOff},
        {"the ReShade menu", [](World& x, bool on) { x.overlay = on; }, ml::kMenu},
        {"not in front", [](World& x, bool on) { x.front = !on; }, ml::kNotFront},
        {"a menu of the game's", [](World& x, bool on) { x.f->ok = !on; x.f->reason = on ? fw::kFeedNotFollowing : fw::kFeedOn; }, ml::kNotFollowing},
        {"the turn per count lost", [](World& x, bool on) { x.c->reason = on ? ml::kLearning : ml::kOn; }, ml::kLearning},
        {"no turn per count", [](World& x, bool on) { x.c->per_count[0] = on ? 0 : 0.0005f; }, ml::kLearning},
        {"LARR off", [](World& x, bool on) { x.s->enabled = !on; }, ml::kNoPresenter},
    };
    for (const auto& a : against) {
        w.run(300, 3);
        EXPECT(!w.books.settled(), "before %s: lent", a.name);
        a.set(w, true);
        w.move(3, 1); w.read();
        EXPECT(w.why == a.why && w.books.settled() && w.given[0] == w.hand[0] && w.given[1] == w.hand[1], "%s: %s, given %ld of %ld", a.name, ml::reason_text(w.why), w.given[0], w.hand[0]);
        a.set(w, false);
    }
    // the presenter gone without a word: within a tenth of a second
    w.run(300, 3);
    w.published = false;
    w.run(120, 3);
    EXPECT(w.why == ml::kNoPresenter && w.books.settled() && w.given[0] == w.hand[0], "the presenter gone: %s, %ld of %ld", ml::reason_text(w.why), w.given[0], w.hand[0]);
    w.published = true;
    // a flick: never more than the cap. A slow aim: nothing
    w.run(200, 60);
    EXPECT(std::abs(w.books.lent(0)) <= std::lround(ml::kMostRadians / 0.0005) && std::abs(w.books.lent(0)) > 170, "a flick: %ld lent, 5 degrees are 175", w.books.lent(0));
    w.run(300, 0.05);
    EXPECT(w.books.settled(), "a slow aim, 50 counts a second: %ld lent", w.books.lent(0));
    // no further ahead than asked for, however far the shown camera runs
    w.f->ahead_ms = 40; w.c->most_ms = ml::kMostAheadMs;
    w.run(300, 3);
    EXPECT(w.books.lent(0) > 30 && w.books.lent(0) < 45, "13 ms at most: %ld lent", w.books.lent(0));
    w.c->most_ms = 45;
    w.run(300, 3);
    EXPECT(w.books.lent(0) > 100, "40 ms: %ld lent", w.books.lent(0));
    // by itself: 13 ms until learned, then what was learned; set by hand, that wins
    w.c->most_ms = 0;
    w.run(300, 3);
    EXPECT(w.books.lent(0) > 30 && w.books.lent(0) < 45, "auto, nothing learned: %ld lent", w.books.lent(0));
    w.c->learned_ms = 30;
    w.run(300, 3);
    EXPECT(w.books.lent(0) > 80 && w.books.lent(0) < 100, "auto, 30 ms learned: %ld lent", w.books.lent(0));
    w.c->most_ms = 13;
    w.run(300, 3);
    EXPECT(w.books.lent(0) > 30 && w.books.lent(0) < 45, "13 ms by hand: %ld lent", w.books.lent(0));
    w.c->most_ms = 45;
    w.f->ahead_ms = 13;
    // a stop: everything back within 25 ms, without the hand moving again
    w.run(300, 3);
    w.run(26, 0, 4);
    EXPECT(w.books.settled() && w.given[0] == w.hand[0] && w.given[1] == w.hand[1], "after a stop: %ld lent", w.books.lent(0));
    EXPECT(w.c->given[0] == w.c->taken[0] && w.c->given[1] == w.c->taken[1], "given %lld, taken back %lld", w.c->given[0], w.c->taken[0]);
}

// Ten minutes of made-up play for each seed: whatever happens, at every rest the game's total is the hand's.
void balance() {
    long long rests = 0, reads = 0, lent_most = 0;
    for (unsigned seed = 1; seed <= 20; ++seed) {
        std::mt19937 dice(seed);
        const auto pick = [&](int n) { return int(dice() % unsigned(n)); };
        World w;
        unsigned held = 0;
        for (int part = 0; part < 1500; ++part) {
            const double speed = pick(5) == 0 ? 0 : (pick(2) ? 1 : -1) * std::exp((pick(1000) / 1000.0) * 7 - 3), every = 1 + pick(25);
            const int what = pick(12), ms = 20 + pick(760);
            double carry = 0;
            for (int t = 0; t < ms; ++t) {
                w.now += World::kFreq / 1000;
                carry += speed * (0.5 + pick(1000) / 1000.0);
                const long x = long(carry);
                carry -= x;
                if (x) w.move(x, pick(3) - 1);
                if (t % int(every)) continue;
                unsigned down = 0, up = 0;
                if (pick(40) == 0) { const unsigned b = 1u << (2 * pick(5)); (held & b ? up : down) = b; held ^= b; }
                if (what == 0 && pick(6) == 0) { w.c->per_count[0] = 0.0005f / float(1 + pick(8)); }                   // a zoom
                if (what == 1) w.published = pick(200) != 0 && w.published;                                             // the presenter dies
                if (what == 2 && pick(30) == 0) w.c->wanted = !w.c->wanted;
                if (what == 3 && pick(30) == 0) w.overlay = !w.overlay;
                if (what == 4 && pick(30) == 0) w.f->ok = !w.f->ok;
                w.read(down, up, what != 5 || pick(4));                                                                 // reads with no room
                ++reads;
                lent_most = std::max<long long>(lent_most, std::labs(w.books.lent(0)));
                EXPECT(w.given[0] == w.hand[0] + w.books.lent(0) && w.given[1] == w.hand[1] + w.books.lent(1), "seed %u: the books are off", seed);
                if (w.why == ml::kButton && what != 5) EXPECT(w.books.settled(), "seed %u: %ld lent with a button", seed, w.books.lent(0));
            }
            if (pick(3)) continue;
            for (int t = 0; t < 40; t += 4) { w.now += World::kFreq / 250; w.read(); }  // a rest
            ++rests;
            EXPECT(w.given[0] == w.hand[0] && w.given[1] == w.hand[1], "seed %u: at rest %ld given, %ld the hand's (%s)", seed, w.given[0], w.hand[0], ml::reason_text(w.why));
            w.published = true;
            if (failures > 20) return;
        }
        EXPECT(w.c->given[0] - w.c->taken[0] == std::labs(w.books.lent(0)), "seed %u: given %lld, taken %lld, still lent %ld", seed, w.c->given[0], w.c->taken[0], w.books.lent(0));
    }
    std::printf("made-up play: %lld reads, %lld rests, all even; at most %lld counts lent\n", reads, rests, lent_most);
}

void modules() {
    for (const wchar_t* m : {L"EasyAntiCheat_x64.dll", L"BEClient_x64.dll", L"ACE-Base64.dll", L"x3.xem", L"NewAntiCheat.dll", L"pbcl.dll"}) EXPECT(ml::anti_cheat(m), "%ls is an anti-cheat", m);
    for (const wchar_t* m : {L"dxgi.dll", L"LARR.addon64", L"steam_api64.dll", L"xrGame.dll", L"faceanim.dll", L"beta.dll", L"d3d11.dll", L"EOSSDK-Win64-Shipping.dll"}) EXPECT(!ml::anti_cheat(m), "%ls is none", m);
}

// ---- which read an image was drawn from ----
void images() {
    std::mt19937 dice(7);
    for (const double jitter_ms : {0.0, 2.0, 4.0}) {
        auto c = std::make_unique<ml::Channel>();
        std::memset(c.get(), 0, sizeof(ml::Channel));
        ml::Books books;
        fw::LentImages found;
        const double per[2] = {0.0005, -0.0005};
        std::int64_t now = 10000000;
        double before[2] = {}, total[2] = {};
        int right = 0, images = 0, worst = 0;
        for (int frame = 0; frame < 4000; ++frame) {
            now += 160000 + dice() % 20000;
            const double speed = 60 * std::sin(frame * 0.05) + (frame % 97 < 20 ? 0 : 10);
            const long x = std::lround(speed), y = long(dice() % 5) - 2;
            long target[2] = {std::lround(speed * 0.8 + double(dice() % 7)), 0}, put[2];
            if (frame % 97 < 20) target[0] = 0;
            books.plan(target, put);
            books.handed(*c, now, x, y, put[0], put[1]);
            total[0] += (x + put[0]) * per[0]; total[1] += (y + put[1]) * per[1];
            const double turned[2] = {total[0] - before[0], total[1] - before[1]};
            before[0] = total[0]; before[1] = total[1];
            // (the image's time, unevenly: late by up to the jitter, early by half)
            const std::int64_t stamp = now + std::int64_t((double(dice() % 1000) / 1000 * 1.5 - 0.5) * jitter_ms * 10000);
            const auto f = found.find(*c, stamp, 10000000, turned, per, frame > 0);
            ++images;
            right += f.any && f.lent[0] == books.lent(0) && f.lent[1] == books.lent(1);
            worst = std::max(worst, int(std::labs(f.lent[0] - books.lent(0))));
        }
        EXPECT(right >= images * 98 / 100, "times off by up to %.0f ms: %d of %d images told right", jitter_ms, right, images);
        std::printf("images' reads, times off by up to %.0f ms: %d of %d right, the worst %d counts off\n", jitter_ms, right, images, worst);
    }
}

// ---- a fixed run of mouse reports, from the game's reads to the aim the presenter goes by ----
// A turn, faster, slower, back the other way and a stop; one image the presenter never took, and a cut. The drawn camera runs ahead of the hand;
// what was lent taken out of it again, the aim is the hand's at every image.
void images_to_aim() {
    struct Part { int ms; long x, y; };  // (a report a ms)
    constexpr Part kHand[] = {{128, 3, -1}, {96, 5, -2}, {64, 2, 0}, {128, -3, 1}, {128, 0, 0}};
    constexpr int kEvery = 16, kMissed = 9, kCut = 20;  // ms a frame; frames
    const fw::Vec3 up{0, 0, 1};
    const fw::CameraBasis start{{}, {0, 1, 0}, {0, 0, 1}, {1, 0, 0}};
    World w;
    const double per[2] = {w.c->per_count[0], w.c->per_count[1]};
    fw::LentImages reads;
    fw::RenderHistory history;
    fw::CameraBasis drawn_before = start;
    fw::CameraUpdate before{};
    std::uint64_t shown = 0;
    int ms = 0, frame = 0, turned_ahead = 0, handed_over = 0;
    double scene = 0;  // (rad: a cut looks another way)
    for (const Part& part : kHand) for (int i = 0; i < part.ms; ++i) {
        w.now += World::kFreq / 1000;
        if (part.x || part.y) w.move(part.x, part.y);
        if (++ms % kEvery) continue;
        ++frame;
        w.read();
        const bool cut = frame == kCut;
        if (cut) scene = 1;
        if (frame == kMissed) continue;
        const auto camera = [&](const long counts[2]) { return fw::apply_rotation(start, up, scene + double(counts[0]) * per[0], double(counts[1]) * per[1], start.pos); };
        const fw::CameraBasis hand = camera(w.hand), drawn = camera(w.given);
        const bool follows = shown && !cut;
        const double turned[2] = {follows ? fw::yaw_between(drawn_before.fwd, drawn.fwd, up) : 0, follows ? fw::elevation(drawn.fwd, up) - fw::elevation(drawn_before.fwd, up) : 0};
        // (stamped 1 ms after the read)
        const auto found = reads.find(*w.c, w.now + World::kFreq / 1000, World::kFreq, turned, per, follows);
        EXPECT(found.any && found.lent[0] == w.books.lent(0) && found.lent[1] == w.books.lent(1), "image %d: %ld, %ld told, %ld, %ld lent", frame, found.lent[0], found.lent[1], w.books.lent(0), w.books.lent(1));
        fw::CameraUpdate u{};
        u.requested = fw::kCameraPredict; u.reason = fw::kViewStationary;
        const bool lent = found.lent[0] || found.lent[1];
        if (lent) { u = fw::turned_by_mouse(u, drawn, up, double(found.lent[0]) * per[0], double(found.lent[1]) * per[1]); ++turned_ahead; }
        const fw::CameraBasis aim = fw::aim_basis(drawn, u, up);
        EXPECT(std::fabs(fw::yaw_between(hand.fwd, aim.fwd, up)) < 1e-5 && std::fabs(fw::elevation(aim.fwd, up) - fw::elevation(hand.fwd, up)) < 1e-5,
               "image %d: the aim is %.6f, %.6f rad off the hand", frame, fw::yaw_between(hand.fwd, aim.fwd, up), fw::elevation(aim.fwd, up) - fw::elevation(hand.fwd, up));
        // from the image before to this one: the turn as drawn, both as lent; none over a cut or an image not taken
        const bool lent_before = fw::view_mode(before.active), next = shown && frame == int(shown) + 1 && !cut;
        history.advance(drawn_before, before, shown, u, std::uint64_t(frame), cut);
        double back[2];
        history.delta(drawn, up, back);
        EXPECT(history.consecutive == next && history.corrected == (lent || lent_before), "image %d: follows %d, corrected %d", frame, int(history.consecutive), int(history.corrected));
        EXPECT(std::fabs(back[0] + (next ? turned[0] : 0)) < 1e-9 && std::fabs(back[1] + (next ? turned[1] : 0)) < 1e-9, "image %d: back by %.6f, %.6f, turned %.6f, %.6f", frame, back[0], back[1], turned[0], turned[1]);
        handed_over += lent != lent_before;
        drawn_before = drawn; before = u; shown = std::uint64_t(frame);
    }
    EXPECT(turned_ahead >= 10 && handed_over >= 2 && !fw::view_mode(before.active), "%d images turned ahead, %d changes between lent and not", turned_ahead, handed_over);
    EXPECT(w.books.settled() && w.given[0] == w.hand[0] && w.given[1] == w.hand[1], "at the end %ld, %ld lent", w.books.lent(0), w.books.lent(1));
    std::printf("a fixed run: %d images, %d turned ahead, the aim the hand's at each\n", frame - 1, turned_ahead);
}

// The same with a view that sways by itself, also while the hand rests (Anomaly, 30 December 2026: 2 degrees a second): the sway is never
// taken for something lent, nothing stays lent at rest, and each turn after a rest is led again.
void sway_to_aim() {
    constexpr int kEvery = 16;  // ms a frame
    constexpr long kOff = 3;    // counts: the sway is one a frame, so a read that took back one or two may be told as the one before it
    const fw::Vec3 up{0, 0, 1};
    const fw::CameraBasis start{{}, {0, 1, 0}, {0, 0, 1}, {1, 0, 0}};
    World w;
    const double per[2] = {w.c->per_count[0], w.c->per_count[1]};
    fw::LentImages reads;
    fw::CameraBasis before = start;
    bool follows = false;
    double sway = 0;
    int ms = 0, images = 0;
    for (int part = 0; part < 8; ++part) {
        const bool turning = part % 2 == 0;
        const double speed = part % 4 < 2 ? 0.035 : -0.035;  // (rad/s: with the turn after it, and against it)
        int since = 0, led = 0;
        for (int i = 0; i < (turning ? 320 : 1600); ++i) {
            w.now += World::kFreq / 1000;
            sway += speed * 0.001;
            if (turning) w.move(3, part % 4 ? 1 : -1);
            if (++ms % kEvery) continue;
            ++images; ++since;
            w.read();
            const auto camera = [&](const long counts[2]) { return fw::apply_rotation(start, up, sway + double(counts[0]) * per[0], double(counts[1]) * per[1], start.pos); };
            const fw::CameraBasis hand = camera(w.hand), drawn = camera(w.given);
            const double turned[2] = {follows ? fw::yaw_between(before.fwd, drawn.fwd, up) : 0, follows ? fw::elevation(drawn.fwd, up) - fw::elevation(before.fwd, up) : 0};
            const auto found = reads.find(*w.c, w.now + World::kFreq / 1000, World::kFreq, turned, per, follows);
            EXPECT(found.any && std::labs(found.lent[0] - w.books.lent(0)) <= kOff && std::labs(found.lent[1] - w.books.lent(1)) <= kOff, "part %d, image %d: %ld, %ld told, %ld, %ld lent", part, since, found.lent[0], found.lent[1], w.books.lent(0), w.books.lent(1));
            fw::CameraUpdate u{};
            if (found.lent[0] || found.lent[1]) { u = fw::turned_by_mouse(u, drawn, up, double(found.lent[0]) * per[0], double(found.lent[1]) * per[1]); if (!led) led = since; }
            const fw::CameraBasis aim = fw::aim_basis(drawn, u, up);
            EXPECT(std::fabs(fw::yaw_between(hand.fwd, aim.fwd, up)) < kOff * std::fabs(per[0]) + 1e-5 && std::fabs(fw::elevation(aim.fwd, up) - fw::elevation(hand.fwd, up)) < kOff * std::fabs(per[1]) + 1e-5,
                   "part %d, image %d: the aim is %.6f rad off the hand and the sway", part, since, fw::yaw_between(hand.fwd, aim.fwd, up));
            if (!turning && since > 4) EXPECT(!found.lent[0] && !found.lent[1], "part %d, image %d of a rest: %ld, %ld told as lent", part, since, found.lent[0], found.lent[1]);
            before = drawn; follows = true;
        }
        if (turning) EXPECT(led && led <= 8, "part %d: led from image %d of the turn (0: never)", part, led);
        else EXPECT(w.books.settled() && w.given[0] == w.hand[0] && w.given[1] == w.hand[1], "part %d: at rest %ld, %ld lent", part, w.books.lent(0), w.books.lent(1));
    }
    std::printf("a view that sways: %d images, the aim the hand's and the sway's within %ld counts at each\n", images, kOff);
}

// ---- the real hooks ----
struct Report { LONG x, y; USHORT buttons, flags; };
std::vector<Report> g_told;                 // message by message: each report by its handle
std::deque<Report> g_buffered;              // for GetRawInputBuffer
std::deque<DIDEVICEOBJECTDATA> g_device;    // for GetDeviceData
DIMOUSESTATE2 g_state{};                    // for GetDeviceState
constexpr std::uint64_t kMark = 0x7E570000;
RAWINPUT raw_of(const Report& from) {
    RAWINPUT r;
    std::memset(&r, 0x5A, sizeof(r));  // (every byte is compared)
    r.header.dwType = RIM_TYPEMOUSE; r.header.dwSize = sizeof(r); r.header.hDevice = HANDLE(7); r.header.wParam = 0;
    r.data.mouse.usFlags = from.flags; r.data.mouse.usButtonFlags = from.buttons;
    r.data.mouse.lLastX = from.x; r.data.mouse.lLastY = from.y;
    return r;
}
UINT WINAPI windows_data(HRAWINPUT h, UINT command, LPVOID data, PUINT size, UINT header) {
    const auto id = reinterpret_cast<std::uint64_t>(h);
    if ((id >> 16) != (kMark >> 16) || (id & 0xFFFF) >= g_told.size() || header != sizeof(RAWINPUTHEADER)) { SetLastError(ERROR_INVALID_HANDLE); return UINT(-1); }
    const UINT need = command == RID_HEADER ? sizeof(RAWINPUTHEADER) : sizeof(RAWINPUT);
    if (!data) { *size = need; return 0; }
    if (*size < need) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return UINT(-1); }
    const RAWINPUT r = raw_of(g_told[id & 0xFFFF]);
    std::memcpy(data, &r, need);
    return need;
}
UINT WINAPI windows_buffer(PRAWINPUT data, PUINT size, UINT) {
    if (!data) { *size = g_buffered.empty() ? 0 : sizeof(RAWINPUT); return 0; }
    UINT n = 0;
    for (UINT room = *size / sizeof(RAWINPUT); n < room && !g_buffered.empty(); ++n) { data[n] = raw_of(g_buffered.front()); g_buffered.pop_front(); }
    return n;
}
HRESULT STDMETHODCALLTYPE windows_state(void*, DWORD cb, void* data) {
    std::memcpy(data, &g_state, std::min<std::size_t>(cb, sizeof(g_state)));
    g_state.lX = g_state.lY = 0;
    return DI_OK;
}
HRESULT STDMETHODCALLTYPE windows_device(void*, DWORD, DIDEVICEOBJECTDATA* od, DWORD* inout, DWORD flags) {
    DWORD n = 0;
    for (; n < *inout && n < g_device.size(); ++n) od[n] = g_device[n];
    if (!(flags & DIGDD_PEEK)) g_device.erase(g_device.begin(), g_device.begin() + n);
    *inout = n;
    return DI_OK;
}

struct Game {
    long given[2] = {}, hand[2] = {}, own = 0, bad = 0;
    long at_button = 0x7FFFFFFF;  // (what the game held beyond the hand once the read with the button was in)
    bool twice = false;           // reads each message twice
    HWND window = nullptr;
    void take(const RAWINPUT& r, const Report* from) {
        given[0] += r.data.mouse.lLastX; given[1] += r.data.mouse.lLastY;
        if (from) { hand[0] += from->x; hand[1] += from->y; } else ++own;
        if (r.data.mouse.usButtonFlags & RI_MOUSE_LEFT_BUTTON_DOWN) at_button = given[0] - hand[0];
    }
    void pump() {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_INPUT) {
                const auto h = reinterpret_cast<HRAWINPUT>(m.lParam);
                RAWINPUT r{}, again{};
                UINT need = 0, size = sizeof(r);
                if (GetRawInputData(h, RID_INPUT, nullptr, &need, sizeof(RAWINPUTHEADER)) != 0 || need > sizeof(r) ||
                    GetRawInputData(h, RID_INPUT, &r, &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) { ++bad; continue; }
                if (twice) { GetRawInputData(h, RID_INPUT, &again, &size, sizeof(RAWINPUTHEADER)); if (std::memcmp(&r, &again, sizeof(r))) ++bad; }
                const auto id = std::uint64_t(m.lParam);
                take(r, (id >> 16) == (kMark >> 16) ? &g_told[id & 0xFFFF] : nullptr);
            }
            DispatchMessageW(&m);
        }
    }
    void send(const Report& r) { g_told.push_back(r); PostMessageW(window, WM_INPUT, RIM_INPUT, LPARAM(kMark | (g_told.size() - 1))); }
    void buffer() {
        RAWINPUT r[16];
        for (int i = 0; i < 100; ++i) {  // (as games do: until there are none)
            UINT size = 0;
            GetRawInputBuffer(nullptr, &size, sizeof(RAWINPUTHEADER));
            if (!size) return;
            size = sizeof(r);
            std::vector<Report> from(g_buffered.begin(), g_buffered.end());
            const UINT n = GetRawInputBuffer(r, &size, sizeof(RAWINPUTHEADER));
            if (!n) return;
            for (UINT k = 0; k < n; ++k) take(r[k], k < from.size() ? &from[k] : nullptr);
        }
        ++bad;  // (it never came to an end)
    }
    void device(IDirectInputDevice8W* d, bool state) {
        if (state) {
            const long x = g_state.lX, y = g_state.lY;
            DIMOUSESTATE2 s;
            if (d->GetDeviceState(sizeof(s), &s) != DI_OK) { ++bad; return; }
            given[0] += s.lX; given[1] += s.lY; hand[0] += x; hand[1] += y;
            if (s.rgbButtons[0] & 0x80) at_button = given[0] - hand[0];
            return;
        }
        long before = 0;  // (the hand's movement up to the button)
        bool pressed = false;
        const long at = hand[0];
        for (std::size_t i = 0; i < g_device.size() && i < 64; ++i) {  // (what one read takes)
            const DIDEVICEOBJECTDATA& e = g_device[i];
            if (e.dwOfs == DWORD(DIMOFS_X)) { hand[0] += LONG(e.dwData); if (!pressed) before += LONG(e.dwData); }
            if (e.dwOfs == DWORD(DIMOFS_Y)) hand[1] += LONG(e.dwData);
            pressed |= e.dwOfs == DWORD(DIMOFS_BUTTON0) && (e.dwData & 0x80);
        }
        DIDEVICEOBJECTDATA od[64];
        DWORD n = 64;
        if (d->GetDeviceData(sizeof(od[0]), od, &n, 0) != DI_OK) { ++bad; return; }
        for (DWORD i = 0; i < n; ++i) {
            if (od[i].dwOfs == DWORD(DIMOFS_X)) given[0] += LONG(od[i].dwData);
            if (od[i].dwOfs == DWORD(DIMOFS_Y)) given[1] += LONG(od[i].dwData);
            if (od[i].dwOfs == DWORD(DIMOFS_BUTTON0) && (od[i].dwData & 0x80)) at_button = given[0] - at - before;
        }
    }
};

void hooks() {
    fw::InlineHook under_data, under_buffer;
    void* const buffer = reinterpret_cast<void*>(&GetRawInputBuffer);
    if (!under_data.install(reinterpret_cast<void*>(&GetRawInputData), reinterpret_cast<void*>(&windows_data)) || !under_buffer.install(buffer, reinterpret_cast<void*>(&windows_buffer))) {
        EXPECT(false, "the test's own part of Windows could not be put in: %s %s", under_data.error().c_str(), under_buffer.error().c_str());
        return;
    }
    IDirectInput8W* di = nullptr;
    IDirectInputDevice8W* mouse = nullptr;
    const HMODULE dinput = LoadLibraryW(L"dinput8.dll");
    using CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    if (const auto create = dinput ? reinterpret_cast<CreateFn>(GetProcAddress(dinput, "DirectInput8Create")) : nullptr)
        if (SUCCEEDED(create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W, reinterpret_cast<void**>(&di), nullptr))) di->CreateDevice(GUID_SysMouse, &mouse, nullptr);
    if (mouse) {
        mouse->SetDataFormat(&c_dfDIMouse2);
        void** const table = *reinterpret_cast<void***>(mouse);
        DWORD protect = 0;
        VirtualProtect(&table[9], 2 * sizeof(void*), PAGE_EXECUTE_READWRITE, &protect);
        table[9] = reinterpret_cast<void*>(&windows_state); table[10] = reinterpret_cast<void*>(&windows_device);
    } else std::printf("no DirectInput mouse here: that part not tested\n");

    Game g;
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"LeadTest";
    RegisterClassW(&wc);
    g.window = CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, wc.hInstance, nullptr);
    RAWINPUTDEVICE device{1, 2, 0, g.window};
    EXPECT(RegisterRawInputDevices(&device, 1, sizeof(device)), "raw input registered");

    auto sh = std::make_unique<fw::Shared>();
    std::memset(sh.get(), 0, sizeof(fw::Shared));
    sh->qpc_frequency = qpc_freq();
    sh->settings.enabled = 1; sh->settings.auto_prediction = 6;
    ready(sh->feed);
    lead::set_bench(true);
    ml::Channel* const c = lead::channel();
    EXPECT(c && !c->wanted, "the channel, off");
    if (!c) return;

    // Every kind of read as it is, for comparing: before anything is put in, and once it was on and is off again.
    const auto plain = [&](const char* when) {
        const Report samples[] = {{5, -3, 0, 0}, {0, 0, RI_MOUSE_LEFT_BUTTON_DOWN, 0}, {-7, 2, RI_MOUSE_LEFT_BUTTON_UP, 0}, {1000, 2000, 0, MOUSE_MOVE_ABSOLUTE}};
        for (const Report& s : samples) {
            g_told.push_back(s);
            const auto h = reinterpret_cast<HRAWINPUT>(kMark | (g_told.size() - 1));
            RAWINPUT r{}; UINT size = sizeof(r);
            const RAWINPUT should = raw_of(s);
            EXPECT(GetRawInputData(h, RID_INPUT, &r, &size, sizeof(RAWINPUTHEADER)) == sizeof(r) && !std::memcmp(&r, &should, sizeof(r)) && size == sizeof(r), "%s: GetRawInputData as it was", when);
            g_buffered.push_back(s);
            size = 0;
            EXPECT(GetRawInputBuffer(nullptr, &size, sizeof(RAWINPUTHEADER)) == 0 && size == sizeof(RAWINPUT), "%s: GetRawInputBuffer's size as it was", when);
            size = sizeof(r); r = {};
            EXPECT(GetRawInputBuffer(&r, &size, sizeof(RAWINPUTHEADER)) == 1 && !std::memcmp(&r, &should, sizeof(r)), "%s: GetRawInputBuffer as it was", when);
            size = 5;
            EXPECT(GetRawInputBuffer(nullptr, &size, sizeof(RAWINPUTHEADER)) == 0 && size == 0, "%s: empty as it was", when);
            if (!mouse) continue;
            DIDEVICEOBJECTDATA in[2] = {{DIMOFS_X, DWORD(s.x), 11, 12, 13}, {DIMOFS_BUTTON0, 0x80, 14, 15, 16}}, out[4]{};
            g_device.assign(in, in + 2);
            DWORD n = 4;
            EXPECT(mouse->GetDeviceData(sizeof(out[0]), out, &n, 0) == DI_OK && n == 2 && !std::memcmp(in, out, sizeof(in)), "%s: GetDeviceData as it was", when);
            g_state = {s.x, s.y, 120, {0x80}};
            const DIMOUSESTATE2 state = g_state;
            DIMOUSESTATE2 got;
            EXPECT(mouse->GetDeviceState(sizeof(got), &got) == DI_OK && !std::memcmp(&got, &state, sizeof(got)), "%s: GetDeviceState as it was", when);
        }
        g_state = {};
        g_device.clear();
    };
    std::uint8_t code[16];
    std::memcpy(code, reinterpret_cast<const void*>(&windows_data), 16);
    lead::present({sh.get()});
    plain("never on");
    EXPECT(!std::memcmp(code, reinterpret_cast<const void*>(&windows_data), 16) && (!mouse || (*reinterpret_cast<void***>(mouse))[10] == reinterpret_cast<void*>(&windows_device)),
           "never on: no hook is in place");

    // The hand at 1000 reports a second, the game's frames every 8 ms; what drives it: by messages, buffered, DirectInput's two.
    const double per = 0.0005;
    c->per_count[0] = c->per_count[1] = float(per);
    timeBeginPeriod(1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    enum Way { kMessages, kBuffered, kDeviceData, kDeviceState };
    bool alive = true;
    // (returns whether the PC let it run evenly: with others at work it may stand still for longer than the presenter may be silent)
    const auto play = [&](Way way, double seconds, double speed, bool press = false) {
        const LONG64 from = qpc();
        LONG64 last = from, longest = 0;
        LONG64 reported = from, frame = from;
        double carry = 0;
        bool pressed = false;
        while (double(qpc() - from) / double(qpc_freq()) < seconds) {
            const LONG64 now = qpc();
            longest = std::max(longest, now - last);
            last = now;
            if (alive) { InterlockedExchange64(&sh->feed.published_qpc, now); c->reason = ml::kOn; InterlockedExchange64(&c->published_qpc, now); }
            while (now - reported >= qpc_freq() / 1000) {
                reported += qpc_freq() / 1000;
                carry += speed;
                const long x = long(carry);
                carry -= x;
                const bool now_press = press && !pressed && double(now - from) / double(qpc_freq()) > seconds * 0.7;
                if (!x && !now_press) continue;
                pressed |= now_press;
                if (x) report(sh->feed, reported, x, -x);
                const Report r{x, -x, USHORT(now_press ? RI_MOUSE_LEFT_BUTTON_DOWN : 0), 0};
                if (way == kMessages) g.send(r);
                else if (way == kBuffered) g_buffered.push_back(r);
                else if (way == kDeviceState) { g_state.lX += x; g_state.lY -= x; if (now_press) g_state.rgbButtons[0] = 0x80; }
                else {
                    if (now_press) g_device.push_back({DIMOFS_BUTTON0, 0x80, 1, 1, 1});  // (the button first: what is taken back has to come before it)
                    g_device.push_back({DIMOFS_X, DWORD(x), 1, 1, 1}); g_device.push_back({DIMOFS_Y, DWORD(-x), 1, 1, 1});
                }
            }
            if (now - frame >= qpc_freq() / 125) {
                frame = now;
                g.pump();
                if (way == kBuffered) g.buffer();
                if (way >= kDeviceData) g.device(mouse, way == kDeviceState);
                lead::present({sh.get()});
            }
            Sleep(1);
        }
        // (all that is waiting is read: the hand's total is of what the game has read)
        for (int i = 0; way == kDeviceData && !g_device.empty() && i < 100; ++i) g.device(mouse, false);
        return double(longest) / double(qpc_freq()) < 0.012;
    };
    // A turn of which the end counts: again where the PC stood still.
    int uneven = 0;
    const auto turn = [&](Way way, double seconds) { for (int i = 0; i < 20; ++i) { if (play(way, seconds, 3)) return; ++uneven; } EXPECT(false, "this PC is too busy for this test"); };
    const auto even = [&](const char* when) { EXPECT(g.given[0] == g.hand[0] && g.given[1] == g.hand[1], "%s: the game has %ld, %ld, the hand moved %ld, %ld", when, g.given[0], g.given[1], g.hand[0], g.hand[1]); };
    const auto release = [&](Way way) {
        if (way == kMessages) g.send({0, 0, RI_MOUSE_LEFT_BUTTON_UP, 0});
        if (way == kBuffered) g_buffered.push_back({0, 0, RI_MOUSE_LEFT_BUTTON_UP, 0});
        if (way == kDeviceData) g_device.push_back({DIMOFS_BUTTON0, 0, 1, 1, 1});
        g_state.rgbButtons[0] = 0;
    };
    const char* const names[] = {"message by message", "buffered", "DirectInput, buffered", "DirectInput, state"};
    lead::set(true, 13);
    // (the observer's thread, of low priority, finds this one: within 100 ms on a PC with nothing else to do)
    const LONG64 waited = qpc();
    while (g.given[0] == g.hand[0] && double(qpc() - waited) / double(qpc_freq()) < 15) play(kMessages, 0.1, 3);
    if (const HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, fw::fgmouse::map_name(GetCurrentProcessId()).c_str()))
        if (const auto* const o = static_cast<const fw::fgmouse::Channel*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, sizeof(fw::fgmouse::Channel))))
            std::printf("the observer: state %ld, thread %ld (this one %lu), hooks %lld, reports %lld\n", o->state, o->thread_id, GetCurrentThreadId(), o->hooks, o->written);
    std::printf("messages told apart after %.1f s\n", double(qpc() - waited) / double(qpc_freq()));
    play(kMessages, 0.1, 0);
    for (const Way way : {kMessages, kBuffered, kDeviceData, kDeviceState}) {
        if (way >= kDeviceData && !mouse) continue;
        play(way, 1.1, 0);  // (another way of reading: not two at once)
        g.twice = way == kMessages;
        turn(way, 0.4);
        const long lent = g.given[0] - g.hand[0];
        EXPECT(lent > 20 && lent < 60, "%s: %ld lent while turning (%s)", names[way], lent, ml::reason_text(c->state));
        EXPECT(std::labs((g.given[1] - g.hand[1]) + lent) <= 2, "%s: the other axis %ld", names[way], g.given[1] - g.hand[1]);
        const long own = g.own;
        play(way, 0.1, 0);
        even(names[way]);
        std::printf("%s: %ld counts lent while turning, even after a stop (%ld reports of our own)\n", names[way], lent, g.own - own);
        g.at_button = 0x7FFFFFFF;
        play(way, 0.5, 3, true);
        EXPECT(g.at_button == 0, "%s: %ld counts lent once the button is read", names[way], g.at_button);
        even("held");
        release(way);
        play(way, 0.2, 3);
        even("just let go");
        turn(way, 0.3);
        EXPECT(g.given[0] != g.hand[0], "%s: lent again after the button", names[way]);
        // switched off in the middle of a turn, the hand at rest from then on
        lead::set(false, 13);
        play(way, 0.1, 0);
        even("switched off");
        lead::set(true, 13);
        turn(way, 0.4);
        EXPECT(g.given[0] != g.hand[0], "%s: on again", names[way]);
        // the presenter gone in the middle of a turn
        alive = false;
        play(way, 0.25, 0);
        even("the presenter gone");
        alive = true;
    }
    // nothing of the game's own reads failed, and Windows' default handling took our own messages without harm
    EXPECT(g.bad == 0, "%ld reads went wrong", g.bad);
    // two ways at once
    for (int i = 0; i < 20; ++i) { play(kMessages, 0.02, 3); play(kBuffered, 0.02, 3); }
    play(kMessages, 0.05, 0);
    EXPECT(c->state == ml::kTwoWays, "two ways at once: %s", ml::reason_text(c->state));
    g.buffer();
    even("two ways at once");
    // off again: as it was
    lead::set(false, 13);
    play(kMessages, 0.15, 0);
    EXPECT(c->state == ml::kOff, "off: %s", ml::reason_text(c->state));
    g_told.clear();
    plain("off again");
    EXPECT(c->given[0] == c->taken[0] && c->given[1] == c->taken[1] && c->given[0] > 0, "given %lld, taken back %lld", c->given[0], c->taken[0]);
    std::printf("given and taken back: %lld and %lld counts, %lld times for a button, %lld reports of our own\n", c->given[0], c->taken[0], c->at_buttons, c->own_reports);
    if (uneven) std::printf("(the PC stood still in %d of the turns: those were done again)\n", uneven);
    lead::shutdown();
    timeEndPeriod(1);
}

int replay(int argc, char** argv) {
    if (argc < 7) return 2;
    const auto load = [](const char* path) { std::vector<long long> v; FILE* f = nullptr; fopen_s(&f, path, "rb"); if (!f) return v; long long x; while (fread(&x, 8, 1, f) == 1) v.push_back(x); fclose(f); return v; };
    const auto mouse = load(argv[2]), reads = load(argv[3]);
    FILE* out = nullptr;
    fopen_s(&out, argv[4], "w");
    if (!out || mouse.empty() || reads.empty()) return 2;
    std::fprintf(out, "qpc,hand_x,hand_y,lent_x,lent_y,why\n");
    World w;
    w.f->ahead_ms = w.f->horizon_ms = float(std::atof(argv[5]));
    w.s->auto_prediction = std::uint32_t(std::atoi(argv[6]));
    std::size_t i = 0;
    unsigned held = 0;
    long long rests = 0, uneven = 0, still = 0;
    for (std::size_t r = 0; r + 3 < reads.size(); r += 4) {
        long moved = 0;
        for (; i + 2 < mouse.size() && mouse[i] <= reads[r]; i += 3) { w.now = mouse[i]; w.move(long(mouse[i + 1]), long(mouse[i + 2])); still = mouse[i]; ++moved; }
        w.now = reads[r];
        w.c->per_count[0] = float(double(reads[r + 1]) * 1e-12); w.c->per_count[1] = float(double(reads[r + 2]) * 1e-12);
        const unsigned button = unsigned(reads[r + 3]);
        w.read(button & ~held, held & ~button);
        held = button;
        if (w.now - still > 250000) { ++rests; uneven += w.given[0] != w.hand[0] || w.given[1] != w.hand[1]; }
        std::fprintf(out, "%lld,%ld,%ld,%ld,%ld,%ld\n", reads[r], w.hand[0], w.hand[1], w.books.lent(0), w.books.lent(1), w.why);
    }
    std::fclose(out);
    std::printf("%zu reads over %.0f s, %lld at rest, %lld of them uneven; given %lld %lld, taken back %lld %lld, still lent %ld %ld\n", reads.size() / 4, double(reads[reads.size() - 4] - reads[0]) / 1e7,
                rests, uneven, w.c->given[0], w.c->given[1], w.c->taken[0], w.c->taken[1], w.books.lent(0), w.books.lent(1));
    return uneven ? 1 : 0;
}

}  // namespace

// How far ahead suits a hand (presenter/input/lead_strength.hpp): turns of a given evenness, refreshes every 4 ms, a 1 kHz mouse.
struct Player {
    std::unique_ptr<fw::PredictFeed> f = std::make_unique<fw::PredictFeed>();
    fw::Settings s{};
    fw::LeadStrength learn;
    std::int64_t now = World::kFreq;
    float per[2] = {0.0024f, -0.0024f};
    double carry = 0, t = 0;
    Player() { s.enabled = 1; s.auto_prediction = 6; ready(*f, 35); }
    // seconds of it; period: how long until the hand turns round (s; 0: never)
    void play(double seconds, double period, double speed = 1.5, bool usable = true) {
        for (int i = 0; i < int(seconds * 1000); ++i) {
            now += World::kFreq / 1000; t += 0.001;
            carry += period > 0 ? speed * std::sin(t * 3.14159265358979 / period) : speed;
            const long x = long(carry);
            carry -= x;
            if (x) report(*f, now, x, 0);
            f->published_qpc = now;
            if (i % 4 == 0) learn.add(*f, s, now, World::kFreq, per, usable);
        }
    }
};
void strength() {
    Player even, quick, still;
    even.play(1, 0);
    EXPECT(even.learn.ms() == 0 && !even.learn.sure(), "a second of turning says nothing yet: %.1f", even.learn.ms());
    even.play(40, 0);
    EXPECT(even.learn.sure() && even.learn.ms() > 32 && even.learn.ms() <= 35.1f, "an even turn: as far as the shown camera runs ahead, 35 ms: %.1f", even.learn.ms());
    quick.play(40, 0.12);
    EXPECT(quick.learn.sure() && quick.learn.ms() < 0.75f * even.learn.ms(), "a hand that keeps turning back: less far, %.1f against %.1f", quick.learn.ms(), even.learn.ms());
    // the same player calms down: it follows, and never past what the camera needs
    const float was = quick.learn.ms();
    quick.play(200, 0);
    EXPECT(quick.learn.ms() > was + 5 && quick.learn.ms() <= 35.1f, "calmer: further again, %.1f from %.1f", quick.learn.ms(), was);
    // nothing learned while the camera does not follow or a button is held, nor from a resting hand
    still.play(20, 0, 1.5, false);
    EXPECT(!still.learn.sure() && still.learn.ms() == 0, "not in play: nothing learned");
    still.play(20, 0, 0);
    EXPECT(!still.learn.sure() && still.learn.ms() == 0, "a resting hand: nothing learned");
    // remembered: there at once; another latency mode: kept until learned anew, then no further than that one runs ahead
    Player back;
    back.learn.recall(24);
    EXPECT(back.learn.ms() == 24 && !back.learn.sure(), "remembered: %.1f", back.learn.ms());
    back.learn.recall(500);
    EXPECT(back.learn.ms() == 24, "nonsense is not remembered: %.1f", back.learn.ms());
    even.f->ahead_ms = 15;
    even.play(1, 0);
    EXPECT(!even.learn.sure() && even.learn.ms() > 30, "another mode: looked at anew, %.1f until then", even.learn.ms());
    even.play(40, 0);
    EXPECT(even.learn.sure() && even.learn.ms() > 12 && even.learn.ms() < 15.5f, "15 ms ahead: %.1f", even.learn.ms());
    // no turn per count: nothing
    Player unknown;
    unknown.per[0] = unknown.per[1] = 0;
    unknown.play(20, 0);
    EXPECT(!unknown.learn.sure(), "no turn per count: nothing learned");
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 1 && !std::strcmp(argv[1], "--replay")) return replay(argc, argv);
    rules();
    strength();
    balance();
    modules();
    images();
    images_to_aim();
    sway_to_aim();
    if (argc > 1 && !std::strcmp(argv[1], "--rules-only")) std::printf("rules only: the real hooks were not tested\n");
    else hooks();
    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
