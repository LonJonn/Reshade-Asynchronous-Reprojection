// The S.T.A.L.K.E.R. 2 view turn (addon/adapters/toolkit, unreal5_view.cpp): its rules alone, then its real hooks on a made-up
// game - a player, a camera, hands and a weapon in memory laid out as the engine's, a renderer that takes places over late, and
// Streamline's cameras two views behind. With a recorded session's stalker2_view.csv as argument: the gain and the pending pitch on it.
#include "addon/adapters/unreal5_view.cpp"

#include <cstdlib>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

using namespace fw;
using namespace fw::adapters;
using namespace fw::adapters::stalker2;
namespace live = fw::adapters::stalker2_view;

// (the mouse observer: made up)
static fgmouse::Channel g_channel;
namespace fw::adapters::mouse_observer {
const fgmouse::Channel* channel() { return &g_channel; }
}  // namespace fw::adapters::mouse_observer

namespace {

bool near_to(double a, double b, double by = 1e-9) { return std::fabs(a - b) <= by; }

EngineView looking(double yaw, double pitch, double roll = 0) {
    EngineView v;
    const double r[3] = {pitch, yaw, 0}, u[3] = {pitch + 90, yaw, 0}, s[3] = {0, yaw + 90, 0};
    double up[3], right[3];
    forward_of(r, v.forward); forward_of(u, up); forward_of(s, right);
    const double c = std::cos(roll * kDegree), n = std::sin(roll * kDegree);
    for (int i = 0; i < 3; ++i) { v.right[i] = right[i] * c - up[i] * n; v.up[i] = up[i] * c + right[i] * n; }
    v.p00 = 1; v.p11 = 1.4;
    return v;
}
Camera camera_of(const EngineView& v) {
    Camera c{};
    for (int i = 0; i < 3; ++i) { c.fwd[i] = float(v.forward[i]); c.up[i] = float(v.up[i]); c.right[i] = float(v.right[i]); }
    return c;
}
double apart(const EngineView& a, const EngineView& b) { return std::max(angle_between(a.forward, b.forward), angle_between(a.up, b.up)); }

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
    EXPECT(g.gain() == 0, "a scope on its way: none");
    g.add(9, 9 * 0.000579); g.add(4, 4 * 0.000579);
    EXPECT(near_to(g.gain(), 0.000579, 1e-12), "the scope's");
    g.add(40, 0);
    EXPECT(g.gain() == 0 && !g.listening(), "a menu: at once none");
    g.add(1, 0.3);
    EXPECT(g.gain() == 0, "a single count says nothing");
    g.add(12, 12 * 0.000579);
    EXPECT(near_to(g.gain(), 0.000579, 1e-12), "back in the game");
    EXPECT(near_to(pending_pitch(10, 12, 10), 2 * kDegree) && pending_pitch(12, 12, 10) == 0 && near_to(pending_pitch(10.1, 12, 10), 2 * kDegree) &&
           near_to(pending_pitch(-179.5, -178.5, -179.5), 1 * kDegree), "the pitch still to come");
}

void test_aim_time() {
    AimTime a;
    EXPECT(a.of(1000, 800, 950) == 950 && a.of(1200, 1000, 1160) == 1160, "read since the view before: then");
    EXPECT(a.of(1400, 1200, 1160) == 1400 - 49, "the mouse still: as long before the view as usual (%lld)", static_cast<long long>(a.of(1400, 1200, 1160)));
    EXPECT(a.of(1420, 1400, 1160) == 1400, "and after the view before");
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

void matrix_of(const Pose& p, double m[4][4]) {
    std::memset(m, 0, 128);
    const Rotation q{p.q[0], p.q[1], p.q[2], p.q[3]};
    for (int i = 0; i < 3; ++i) { double a[3] = {}; a[i] = p.s[i]; rotate(q, a, m[i]); m[3][i] = p.t[i]; }
    m[3][3] = 1;
}

// --- the made-up game ---------------------------------------------------------------------------------------------------------------

struct Game;
Game* g_game = nullptr;

struct Game {
    using Bytes = std::vector<std::uint8_t>;
    std::deque<std::unique_ptr<Bytes>> memory;
    std::uint8_t* make(std::size_t n) { memory.push_back(std::make_unique<Bytes>(n + 16, std::uint8_t(0))); return memory.back()->data() + (16 - reinterpret_cast<std::uintptr_t>(memory.back()->data()) % 16) % 16; }
    template <class T> static void put(std::uint8_t* o, std::uint32_t at, T v) { std::memcpy(o + at, &v, sizeof v); }

    std::uint8_t *base = make(0x1000), *vtable = make(0x1000), *odd_vtable = make(0x1000), *player = make(0x100), *controller = make(0x1000), *pawn = make(0x400), *manager = make(0x3000);
    std::uint8_t *class_controller = make(0x200), *class_scene = make(0x200), *class_primitive = make(0x200), *class_skeletal = make(0x200);
    std::uint8_t *root, *body, *shadow, *weapon, *part, *effect;
    std::map<std::uint8_t*, std::uint8_t*> proxies;
    std::map<std::uint8_t*, std::vector<std::uint8_t*>> children;
    void* table[128]{};
    live::Probe* probe = new live::Probe;
    std::unique_ptr<Shared> shared = std::make_unique<Shared>();

    double aim_yaw = 20, aim_pitch = -5, camera_pitch = -5, x = 1000, gain = 0.000925, pitch_gain = -0.000694, sway = 0;
    bool listens = true, engine_resends = false, renderer_deaf = false, crash_in_send = false, no_view = false;
    std::uint64_t frame = 500;
    int sends = 0;
    struct Command { std::uint8_t* component; Pose place; };
    std::deque<std::vector<Command>> render_queue;  // one entry a view: what the renderer takes over, late
    std::vector<Command> now;
    EngineView made, rendered;
    std::deque<std::pair<EngineView, std::uint64_t>> images;
    struct Shown { std::uint64_t frame; EngineView plain, rendered; bool lost; CameraUpdate update; };
    std::vector<Shown> shown;
    std::deque<EngineView> plains;

    std::uint8_t* component(std::uint8_t* type, std::uint8_t* parent, std::uint32_t name) {
        std::uint8_t* o = make(0x800);
        put(o, 0, vtable); put(o, kObjectClass, type); put(o, kObjectName, name);
        put(o, 0xb8, parent);
        o[kRenderState] = 3;
        if (parent) children[parent].push_back(o);
        put(o, kSceneProxy, proxies[o] = make(0x500));
        return o;
    }
    Game() {
        g_game = this;
        Layout& l = probe->layout;
        l.player_controller_class = 0x100; l.scene_class = 0x108; l.primitive_class = 0x110; l.skeletal_class = 0x118;
        l.send_transform = 0x700;
        l.control_rotation = 0x328; l.pawn = 0x2f0; l.camera_manager = 0x368; l.camera_cache = 0x17b0; l.view_target = 0x340; l.root = 0x1c0;
        l.attach_parent = 0xb8; l.attach_children = 0xd0; l.relative_location = 0x130; l.first_person_type = 0x265; l.first_person_fov = 0x38; l.first_person_scale = 0x3c;
        l.use_first_person = {0x68, 4}; l.only_owner_see = {0x25d, 0x10};
        put(base, 0x100, class_controller); put(base, 0x108, class_scene); put(base, 0x110, class_primitive); put(base, 0x118, class_skeletal);
        put(class_primitive, kSuper, class_scene); put(class_skeletal, kSuper, class_primitive);
        put(vtable, kSlotSendTransform * 8, base + 0x700); put(odd_vtable, kSlotSendTransform * 8, base + 0x710);
        put(player, kPlayerController, controller); put(controller, kObjectClass, class_controller);
        put(controller, l.pawn, pawn); put(controller, l.camera_manager, manager); put(manager, l.view_target, pawn);
        root = component(class_primitive, nullptr, 1);
        body = component(class_skeletal, root, 2); body[0x25d] = 0x10;
        shadow = component(class_skeletal, root, 3);
        weapon = component(class_skeletal, body, 4);
        part = component(class_primitive, weapon, 5);
        effect = component(class_primitive, weapon, 6); put(effect, 0, odd_vtable);
        put(pawn, l.root, root);
        for (auto& [o, list] : children) { put(o, l.attach_children, list.data()); put(o, l.attach_children + 8, std::int32_t(list.size())); }
        probe->base = base;
        probe->hands.send = &send;
        probe->calc = &calc;
        probe->projection = &projection;
        live::g_probe = probe;
        g_channel = {};
        g_channel.state = fgmouse::kObserverWatching;
        g_channel.thread_id = static_cast<LONG>(GetCurrentThreadId());
        Shared& s = *shared;
        s.qpc_frequency = live::qpc_frequency();
        s.settings.enabled = 1; s.settings.predict_camera = kCameraPredict; s.settings.predict_strength = 1;
        s.feed.ok = 1; s.feed.pitch_ok = 1; s.feed.ahead_ms = 40; s.feed.horizon_ms = 0;  // (the engine view's own; the other is not for it)
        input_feed::set_shared(&s);
        input_feed::set_allowed(true);
        input_feed::set_view_allowed(true);
        live::g_hook_error = nullptr;
        EXPECT(live::install_input_feed() == nullptr && live::install_view_turn() == nullptr, "installed");
    }
    ~Game() { live::remove_view_turn(); live::g_probe = nullptr; input_feed::set_shared(nullptr); }

    Pose place(double right, double up, double forward) const {  // rigid with the camera
        Pose p{};
        const EngineView v = looking(aim_yaw + sway, camera_pitch);
        const double at[3] = {x, 2000, 170};
        for (int i = 0; i < 3; ++i) p.t[i] = at[i] + right * v.right[i] + up * v.up[i] + forward * v.forward[i];
        const Rotation q = turn_of(looking(0, 0).forward, (aim_yaw + sway) * kDegree, camera_pitch * kDegree, Up::kZ);
        p.q[0] = q.x; p.q[1] = q.y; p.q[2] = q.z; p.q[3] = q.w;
        p.s[0] = p.s[1] = p.s[2] = 1;
        return p;
    }
    void put_place(std::uint8_t* o, const Pose& p) { put(o, kComponentPose, p); std::memset(o + kBounds, 0x11, kBoundsSize); o[kRenderDirty] |= 1; }

    static void send(void* component) {
        Game& g = *g_game;
        auto* o = static_cast<std::uint8_t*>(component);
        if (g.crash_in_send && o == g.weapon) RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
        ++g.sends;
        std::memset(o + kBounds, 0x22, kBoundsSize);
        o[kBoundsOnce] |= 1;
        o[kRenderDirty] &= ~1;
        g.now.push_back({o, load<Pose>(o + kComponentPose)});
    }
    static bool projection(const void*, void*, void* data, int) {
        Game& g = *g_game;
        auto* d = static_cast<std::uint8_t*>(data);
        std::memset(d, 0, kDataSize);
        double p[4][4]{}, r[4][4]{};
        r[3][3] = 1; p[0][0] = 1; p[1][1] = 1.4; p[2][3] = 1;
        std::memcpy(d + kDataOrigin, g.made.origin, 24); std::memcpy(d + kDataRotation, r, 128); std::memcpy(d + kDataProjection, p, 128);
        write_view(d, g.made);
        return true;
    }
    static void* calc(void* self, void*, void* location, void* rotation, void* viewport, void*, int stereo) {
        Game& g = *g_game;
        alignas(16) std::uint8_t data[kDataSize];
        if (!live::hook_projection(self, viewport, data, stereo) || g.no_view) return nullptr;
        read_view(data, g.rendered);
        std::memcpy(location, g.made.origin, 24);
        const double r[3] = {g.camera_pitch, g.aim_yaw + g.sway, 0};
        std::memcpy(rotation, r, 24);
        return self;
    }

    // One frame: dx, dy counts are made; the game takes them; the camera takes over the aim (its pitch a view late); the view; the engine's
    // own sends; the renderer; Streamline's camera of the view two before.
    void step(int dx, int dy) {
        const std::int64_t t = live::qpc();
        PredictFeed& f = shared->feed;
        f.published_qpc = t;
        for (int i = 0; i < 4 && (dx || dy); ++i) {  // (made over the last 16 ms of the made-up clock; the last is not taken yet)
            f.raw[f.raw_count % PredictFeed::kRing] = {t - (3 - i) * live::qpc_frequency() / 250, dx, dy};
            f.raw_count = f.raw_count + 1;
        }
        camera_pitch = aim_pitch;
        if (dx || dy) {
            g_channel.events[g_channel.written % fgmouse::kRing] = {t - live::qpc_frequency() / 300, dx * 4, dy * 4};
            g_channel.written = g_channel.written + 1;
            if (listens) { aim_yaw += dx * 4 * gain / kDegree; aim_pitch = std::clamp(aim_pitch + dy * 4 * pitch_gain / kDegree, -80.0, 80.0); }
        }
        x += 3;
        const double aim[3] = {aim_pitch, aim_yaw, 0}, pov[3] = {camera_pitch, aim_yaw + sway, 0};
        std::memcpy(controller + 0x328, aim, 24);
        made = looking(aim_yaw + sway, camera_pitch);
        made.origin[0] = x; made.origin[1] = 2000; made.origin[2] = 170;
        std::memcpy(manager + 0x17b0 + kCachePov, made.origin, 24);
        std::memcpy(manager + 0x17b0 + kCachePov + kPovRotation, pov, 24);
        Pose at_root = place(0, -158, 8);
        at_root.q[0] = at_root.q[1] = at_root.q[2] = 0; at_root.q[3] = 1;
        put_place(root, at_root); put(root, 0x130, x); std::memcpy(root + 0x130, at_root.t, 24);
        put_place(body, place(0, -158, 8)); put_place(shadow, place(0, -158, 8)); put_place(weapon, place(6, -13, 18)); put_place(part, place(7, -12, 40)); put_place(effect, place(7, -12, 60));
        const Pose untouched[2] = {load<Pose>(weapon + kComponentPose), load<Pose>(body + kComponentPose)};

        double location[3]{}, rotation[3]{};
        now.clear();
        rendered = made;
        live::hook_calc(player, nullptr, location, rotation, nullptr, nullptr, -1);
        EXPECT(!std::memcmp(&untouched[0], weapon + kComponentPose, sizeof(Pose)) && !std::memcmp(&untouched[1], body + kComponentPose, sizeof(Pose)) &&
               (weapon[kBounds] == 0x11 || turn_now() == 0), "gameplay finds the hands as they were");  // (sent back: the bounds of the true place)
        EXPECT(no_view || (location[0] == x && rotation[1] == aim_yaw + sway && rotation[0] == camera_pitch), "and the caller the camera's own place");
        if (engine_resends) for (std::uint8_t* o : {body, weapon, part}) o[kRenderDirty] |= 1;
        for (std::uint8_t* o : {root, body, shadow, weapon, part, effect})
            if (o[kRenderDirty] & 1) { o[kRenderDirty] &= ~1; now.push_back({o, load<Pose>(o + kComponentPose)}); }
        render_queue.push_back(now);
        if (render_queue.size() > 1) {  // (the renderer is a view behind)
            if (!renderer_deaf) for (const Command& c : render_queue.front()) { double m[4][4]; matrix_of(c.place, m); std::memcpy(proxies[c.component] + 0x90, m, 128); }
            render_queue.pop_front();
        }
        ++frame;
        images.push_back({rendered, frame});
        plains.push_back(made);
        if (images.size() > 2) {
            const auto [v, n] = images.front();
            const Camera c = camera_of(v);
            live::on_point(frame_points::kConstants, std::uint32_t(n), &c);
            shown.push_back({n, plains.front(), v, input_feed::lost_image(n), input_feed::capture(n, *shared)});
            images.pop_front();
            plains.pop_front();
        }
    }
    // How the images shown since `from` were told: exactly the turn each was rendered with.
    void check_shown(std::size_t from, const char* what) const {
        for (std::size_t i = from; i < shown.size(); ++i) {
            const Shown& s = shown[i];
            const double turn = angle_between(s.plain.forward, s.rendered.forward);
            if (s.lost) continue;
            if (view_mode(s.update.active)) {
                const EngineView want = turned(s.plain, turn_of(s.plain.forward, s.update.applied[0], s.update.applied[1], Up::kZ));
                EXPECT(apart(want, s.rendered) < 2e-7, "%s: image %zu told %.4f, %.4f rad: %.2e off", what, i, s.update.applied[0], s.update.applied[1], apart(want, s.rendered));
                EXPECT(angle_between(s.update.game.fwd, s.plain.forward) < 1e-6 && angle_between(s.update.render.fwd, s.rendered.forward) < 1e-6, "%s: its two cameras", what);
            } else EXPECT(turn < 1e-9, "%s: image %zu was turned by %.4f and nobody told (%ld)", what, i, turn, long(s.update.reason));
        }
    }
    void channel_off() { g_channel.state = fgmouse::kObserverNoThread; }
    double turn_now() const { return angle_between(made.forward, rendered.forward); }
    // Where the renderer has the weapon, in the camera of the view it is of.
    double weapon_off(const EngineView& v) const {
        double m[4][4];
        std::memcpy(m, proxies.at(weapon) + 0x90, 128);
        Pose p{{0, 0, 0, 1}, {m[3][0], m[3][1], m[3][2]}, 0, {1, 1, 1}, 0};
        const Seen s = seen_from(v, p);
        return std::max({std::fabs(s.at[0] - 6), std::fabs(s.at[1] + 13), std::fabs(s.at[2] - 18)});
    }
    int warm() { int n = 0; while (turn_now() == 0 && n < 300) { step(6, 2); ++n; } return n; }
};

void refuses(const char* what, void (*change)(Game&), LONG reason, bool for_good = false) {
    Game g;
    g.warm();
    EXPECT(g.turn_now() > 0, "%s: turning first", what);
    const std::size_t from = g.shown.size();
    change(g);
    int still = 0;
    for (int i = 0; i < 40; ++i) { g.step(6, 1); still += g.turn_now() > 0; }
    EXPECT(g.turn_now() == 0 && still <= 12, "%s: no turn (%d of 40 views still)", what, still);
    EXPECT(g.probe->last.view.seq == 0 || reason < 0 || g.shown.back().update.reason == reason || input_feed::stats().view_status == reason, "%s: said why (%ld, status %ld)",
           what, long(g.shown.back().update.reason), long(input_feed::stats().view_status));
    EXPECT(!g.probe->hands_turned, "%s: the hands sent back", what);
    EXPECT(bool(g.probe->turn_off) == for_good, "%s: %s", what, for_good ? "off for the run" : "only while it lasts");
    g.check_shown(from, what);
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
}

void test_game() {
    {
        Game g;
        const int n = g.warm();
        EXPECT(g.shared->game_play == kPlayOn, "in play (%ld)", g.shared->game_play);
        EXPECT(n > 30 && n < 200, "nothing turned before all is proven, then turned (%d views)", n);
        EngineView before = g.rendered;
        int turned_views = 0;
        for (int i = 0; i < 100; ++i) {
            g.step(i % 40 < 20 ? 8 : -5, i % 30 < 15 ? 3 : -4);
            turned_views += g.turn_now() > 0;
            EXPECT(g.weapon_off(before) < 1e-6, "the weapon stands still before the turned camera (%.4f cm, view %d)", g.weapon_off(before), i);
            before = g.rendered;
        }
        EXPECT(turned_views > 80, "turned on %d of 100", turned_views);
        // At rest: the last turn goes, the hands are sent back.
        for (int i = 0; i < 12; ++i) { Sleep(8); g.step(0, 0); }
        EXPECT(g.turn_now() == 0 && !g.probe->hands_turned && g.weapon_off(g.rendered) < 4, "at rest nothing is turned");
        g.check_shown(0, "a session");
        std::size_t lost = 0;
        for (const auto& s : g.shown) lost += s.lost;
        EXPECT(!lost && !g.probe->turn_off && g.probe->arms.behind() == 0 && g.probe->weapon.followed() > 60, "no image lost, the renderer followed (%zu, %llu)", lost,
               static_cast<unsigned long long>(g.probe->weapon.followed()));
        EXPECT(input_feed::stats().predicted_frames > 60, "predicted frames counted (%u)", input_feed::stats().predicted_frames);
        // Switched off in the middle of a turn.
        g.warm();
        EXPECT(g.turn_now() > 0, "turning again");
        g.shared->settings.predict_camera = kCameraOff;
        std::size_t from = g.shown.size();
        const int sent = g.sends;
        g.step(8, 0);
        EXPECT(g.turn_now() == 0 && g.sends == sent + 3 && !g.probe->hands_turned, "off at once, the three parts sent back (%d)", g.sends - sent);
        for (int i = 0; i < 5; ++i) g.step(8, 0);
        EXPECT(g.sends == sent + 3, "and left alone after");
        g.check_shown(from, "switched off");
        g.shared->settings.predict_camera = kCameraPredict;
        EXPECT(g.warm() < 100 && g.turn_now() > 0, "and on again");
        g.listens = false;
        for (int i = 0; i < 30; ++i) { Sleep(8); g.step(9, 0); }
        EXPECT(g.shared->game_play == kPlayNot && g.turn_now() == 0, "a menu told (%ld)", g.shared->game_play);
        g.listens = true;
        for (int i = 0; i < 3; ++i) g.step(9, 0);
        EXPECT(g.shared->game_play == kPlayOn, "and closed (%ld)", g.shared->game_play);
        Game::put(g.controller, 0x2f0, static_cast<std::uint8_t*>(nullptr));
        g.step(9, 0);
        EXPECT(g.shared->game_play == kPlayNot, "no body: not play (%ld)", g.shared->game_play);
    }
    refuses("a menu", [](Game& g) { g.listens = false; }, -1);
    refuses("a cutscene's camera", [](Game& g) { Game::put(g.manager, 0x340, g.root); }, kViewNotPlayer);
    refuses("a camera away from the aim", [](Game& g) { g.sway = 9; }, kViewNotPlayer);
    refuses("no player", [](Game& g) { Game::put(g.controller, 0x2f0, static_cast<std::uint8_t*>(nullptr)); }, kViewNotPlayer);
    refuses("third person", [](Game& g) { g.body[0x25d] = 0; }, kViewHands);
    refuses("a part about to be made again", [](Game& g) { g.part[kRenderState] = 0x83; }, kViewHands);
    refuses("a weapon sent another way", [](Game& g) { Game::put(g.weapon, 0, g.odd_vtable); }, kViewHands);
    refuses("the mouse unwatched", [](Game& g) { g.channel_off(); }, kViewNoRead);
    refuses("the engine sends them again, unturned", [](Game& g) { g.engine_resends = true; }, kViewHands, true);
    refuses("the renderer takes nothing over", [](Game& g) { g.renderer_deaf = true; }, kViewHands, true);
    refuses("a fault while sending", [](Game& g) { g.crash_in_send = true; }, kViewFault, true);
    refuses("a fault while reading", [](Game& g) { Game::put(g.controller, 0x368, reinterpret_cast<std::uint8_t*>(std::uintptr_t{0x10})); }, kViewFault, true);
    {
        Game g;  // (the hands resent by the engine from the start: never proven, never turned)
        g.renderer_deaf = true;
        for (int i = 0; i < 150; ++i) { g.step(6, 1); EXPECT(g.turn_now() == 0, "the hands never seen in the scene: never turned"); }
    }
    {
        Game g;  // (frame numbers jump while turned: exact or lost, never wrong)
        g.warm();
        const std::size_t from = g.shown.size();
        for (int i = 0; i < 60; ++i) { if (i == 20) g.frame += 5; if (i == 40) { g.images.pop_front(); g.plains.pop_front(); } g.step(i % 14 < 7 ? 9 : -9, 0); }
        g.check_shown(from, "numbers that jump");
        std::size_t lost = 0;
        for (std::size_t i = from; i < g.shown.size(); ++i) lost += g.shown[i].lost;
        EXPECT(lost <= 6, "few lost (%zu)", lost);
        EXPECT(g.warm() < 100 && g.turn_now() > 0, "turning again after");
        g.no_view = true;
        g.step(5, 0);
        EXPECT(!g.probe->hands_turned, "no view made: the hands not left turned");
    }
}

// A recorded session: how often the gain is known while the mouse moves, and how well it foretells the next measurement.
int recorded(const char* path) {
    std::ifstream in(path);
    std::string line, cell;
    if (!std::getline(in, line)) { std::printf("FAIL no %s\n", path); return 1; }
    std::map<std::string, std::size_t> at;
    { std::stringstream s(line); while (std::getline(s, cell, ',')) at.emplace(cell, at.size()); }
    ExactGain g[2];
    std::vector<double> v, was;
    std::size_t moving[2]{}, known[2]{}, right[2]{}, still[2]{}, still_known[2]{};
    std::vector<double> error[2], pend;
    while (std::getline(in, line)) {
        std::stringstream s(line);
        v.clear();
        while (std::getline(s, cell, ',')) v.push_back(std::atof(cell.c_str()));
        if (v.size() < at.size()) continue;
        auto of = [&](const std::vector<double>& r, const char* n) { return r[at[n]]; };
        if (!was.empty() && of(v, "seq") == of(was, "seq") + 1 && of(v, "controller") > 0 && of(v, "hands") > 2 && of(v, "mouse") > 0) {
            const long counts[2] = {long(of(v, "dx") - of(was, "dx")), long(of(v, "dy") - of(was, "dy"))};
            const double turn[2] = {wrapped_degrees(of(v, "aim_yaw") - of(was, "aim_yaw")) * kDegree, wrapped_degrees(of(v, "aim_pitch") - of(was, "aim_pitch")) * kDegree};
            for (int a = 0; a < 2; ++a) {
                if (std::labs(counts[a]) >= 2) {
                    const double before = g[a].gain();
                    if (turn[a] == 0) { ++still[a]; still_known[a] += before != 0; }
                    else { ++moving[a]; if (before) { ++known[a]; error[a].push_back(std::fabs(before * counts[a] - turn[a]) * 1e3); right[a] += std::fabs(before * counts[a] - turn[a]) <= 0.03 * std::fabs(turn[a]) + 1e-5; } }
                }
                g[a].add(counts[a], turn[a]);
            }
            if (std::fabs(turn[1]) > 1e-4) {
                const double after = wrapped_degrees(of(v, "cam_pitch")) * kDegree + pending_pitch(of(v, "cam_pitch"), of(v, "aim_pitch"), of(was, "aim_pitch"));
                pend.push_back(std::fabs(after - wrapped_degrees(of(v, "aim_pitch")) * kDegree) / kDegree);
            }
        }
        was = v;
    }
    for (int a = 0; a < 2; ++a) {
        std::sort(error[a].begin(), error[a].end());
        auto q = [&](double f) { return error[a].empty() ? 0 : error[a][std::size_t(f * double(error[a].size() - 1))]; };
        std::printf("recorded %s: views moving the aim %zu, gain known before %zu, within 3%% %zu; error mrad median %.4f p95 %.4f p99 %.3f; counts that moved nothing %zu, gain still believed %zu\n",
                    a ? "pitch" : "yaw", moving[a], known[a], right[a], q(.5), q(.95), q(.99), still[a], still_known[a]);
    }
    std::sort(pend.begin(), pend.end());
    if (!pend.empty()) std::printf("recorded pitch: camera plus pending stands off the aim by %.4f degrees median, %.3f p95 (%zu views)\n", pend[pend.size() / 2], pend[pend.size() * 95 / 100], pend.size());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    test_turn();
    test_gain();
    test_aim_time();
    test_ledger();
    test_pairing();
    test_play();
    test_game();
    if (argc > 1) failures += recorded(argv[1]);
    if (!failures) std::printf("stalker2_turn_tests: all passed\n");
    return failures ? 1 : 0;
}
