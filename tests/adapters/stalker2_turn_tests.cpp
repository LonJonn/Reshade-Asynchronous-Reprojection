// The S.T.A.L.K.E.R. 2 view turn (addon/adapters/unreal5/unreal5_view.cpp with stalker2_build.hpp): its real hooks on a made-up
// game - a player, a camera, hands and a weapon in memory laid out as the engine's, a renderer that takes places over late, and
// Streamline's cameras two views behind. With a recorded session's stalker2_view.csv as argument: the gain and the pending pitch on it.
#include "addon/adapters/unreal5/unreal5_view.cpp"
#include "addon/adapters/unreal5/stalker2_build.hpp"
#include "support/made_up_view.hpp"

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
using namespace fw::adapters::unreal5;
namespace live = fw::adapters::unreal5_view;

// (the mouse observer: made up)
static fgmouse::Channel g_channel;
namespace fw::adapters::mouse_observer {
const fgmouse::Channel* channel() { return &g_channel; }
}  // namespace fw::adapters::mouse_observer

namespace {

void matrix_of(const Pose& p, double m[4][4]) {
    std::memset(m, 0, 128);
    const Rotation q{p.q[0], p.q[1], p.q[2], p.q[3]};
    for (int i = 0; i < 3; ++i) { double a[3] = {}; a[i] = p.s[i]; rotate(q, a, m[i]); m[3][i] = p.t[i]; }
    m[3][3] = 1;
}

// --- the made-up game ---------------------------------------------------------------------------------------------------------------

constexpr const Description& kBuild = kStalker2Build;
constexpr std::uint32_t kRenderDirty = 0x91;  // bit 0: its place is to be sent (cleared by sending it; the same patterns hold it)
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
    live::Probe* probe = new live::Probe(kBuild);
    std::unique_ptr<Shared> shared = std::make_unique<Shared>();

    double aim_yaw = 20, aim_pitch = -5, camera_pitch = -5, x = 1000, gain = 0.000925, pitch_gain = -0.000694, sway = 0, p11 = 1.4;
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
        o[kBuild.render_state] = 3;
        if (parent) children[parent].push_back(o);
        put(o, kBuild.scene_proxy, proxies[o] = make(0x500));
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
        put(vtable, kBuild.slot_send_transform * 8, base + 0x700); put(odd_vtable, kBuild.slot_send_transform * 8, base + 0x710);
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
        table[kBuild.slot_calc_scene_view] = reinterpret_cast<void*>(&calc);
        table[kBuild.slot_projection_data] = reinterpret_cast<void*>(&projection);
        probe->table = table;
        live::g_probe = probe;
        EXPECT(live::put_hooks(*probe) == live::Put::kIn, "hooked");
        std::memset(&g_channel, 0, sizeof g_channel);  // (= {} crashes MSVC 14.52.37025)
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
    void put_place(std::uint8_t* o, const Pose& p) { put(o, kBuild.component_pose, p); std::memset(o + kBuild.bounds, 0x11, kBoundsSize); o[kRenderDirty] |= 1; }

    static void send(void* component) {
        Game& g = *g_game;
        auto* o = static_cast<std::uint8_t*>(component);
        if (g.crash_in_send && o == g.weapon) RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
        ++g.sends;
        std::memset(o + kBuild.bounds, 0x22, kBoundsSize);
        o[kBuild.bounds_once] |= 1;
        o[kRenderDirty] &= ~1;
        g.now.push_back({o, load<Pose>(o + kBuild.component_pose)});
    }
    static bool projection(const void*, void*, void* data, int) {
        Game& g = *g_game;
        auto* d = static_cast<std::uint8_t*>(data);
        std::memset(d, 0, kDataSize);
        double p[4][4]{}, r[4][4]{};
        r[3][3] = 1; p[0][0] = 1; p[1][1] = g.p11; p[2][3] = 1;
        std::memcpy(d + kDataOrigin, g.made.origin, 24); std::memcpy(d + kDataRotation, r, 128); std::memcpy(d + kDataProjection, p, 128);
        write_view(d, g.made);
        return true;
    }
    static void* calc(void* self, void*, void* location, void* rotation, void* viewport, void*, int stereo) {
        Game& g = *g_game;
        alignas(16) std::uint8_t data[kDataSize];
        if (!reinterpret_cast<live::ProjectionDataFn>(g.table[kBuild.slot_projection_data])(self, viewport, data, stereo) || g.no_view) return nullptr;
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
        const Pose untouched[2] = {load<Pose>(weapon + kBuild.component_pose), load<Pose>(body + kBuild.component_pose)};

        double location[3]{}, rotation[3]{};
        now.clear();
        rendered = made;
        reinterpret_cast<live::CalcSceneViewFn>(table[kBuild.slot_calc_scene_view])(player, nullptr, location, rotation, nullptr, nullptr, -1);
        EXPECT(!std::memcmp(&untouched[0], weapon + kBuild.component_pose, sizeof(Pose)) && !std::memcmp(&untouched[1], body + kBuild.component_pose, sizeof(Pose)) &&
               (weapon[kBuild.bounds] == 0x11 || turn_now() == 0), "gameplay finds the hands as they were");  // (sent back: the bounds of the true place)
        EXPECT(no_view || (location[0] == x && rotation[1] == aim_yaw + sway && rotation[0] == camera_pitch), "and the caller the camera's own place");
        if (engine_resends) for (std::uint8_t* o : {body, weapon, part}) o[kRenderDirty] |= 1;
        for (std::uint8_t* o : {root, body, shadow, weapon, part, effect})
            if (o[kRenderDirty] & 1) { o[kRenderDirty] &= ~1; now.push_back({o, load<Pose>(o + kBuild.component_pose)}); }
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
        // Aiming: the gain changes at once, the view narrows over ten views - not turned, but timed and measured all the while (E097).
        g.gain *= 0.575;
        for (int i = 0; i < 10; ++i) {
            g.p11 *= 1.012;
            g.step(8, 0);
            const CameraUpdate& u = g.shown.back().update;
            if (i > 5) EXPECT(std::fabs(u.turn_per_count[0] - g.gain) < 1e-6, "zooming, view %d: gain %.6f told, %.6f real", i, u.turn_per_count[0], g.gain);
        }
        EXPECT(g.turn_now() == 0, "not turned while it zooms");
        g.gain /= 0.575;
        EXPECT(g.warm() < 100 && g.turn_now() > 0, "and on once it stands");
        // Into a scope and out, and in again with the mouse still: told the scope's gain before the first count there (E103).
        auto scope = [&](double zoom, double gain, int dx) { g.p11 *= zoom; g.gain *= gain; for (int i = 0; i < 6; ++i) g.step(dx, 0); return double(g.shown.back().update.turn_per_count[0]); };
        scope(1.12, 0.57, 8);
        scope(1 / 1.12, 1 / 0.57, 8);
        const double told = scope(1.12, 0.57, 0);
        EXPECT(std::fabs(told - g.gain) < 1e-6, "a scope used before: %.6f told, %.6f real", told, g.gain);
        scope(1 / 1.12, 1 / 0.57, 8);
        EXPECT(g.warm() < 100 && g.turn_now() > 0, "and turned out of it");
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
    refuses("a part about to be made again", [](Game& g) { g.part[kBuild.render_state] = 0x83; }, kViewHands);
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
    ZoomGain g[2];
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
                g[a].add(counts[a], turn[a], of(v, "p11"));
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

// ReShade takes its add-ons out and loads them again (its own reload, or the game making its device anew): the module stays, and so does all
// it remembers.
void* g_other_calc = nullptr;
void* other_tool(void* self, void* family, void* location, void* rotation, void* viewport, void* drawer, int stereo) {
    return reinterpret_cast<live::CalcSceneViewFn>(g_other_calc)(self, family, location, rotation, viewport, drawer, stereo);
}
void test_reload() {
    Game g;
    live::g_game = &kBuild;
    live::g_started = true;  // (the probe's thread has run)
    live::g_presents = 1000;
    void*& entry = g.table[kBuild.slot_calc_scene_view];
    auto unload = [&] { live::stop(); live::remove_view_turn(); };
    auto load = [&] {
        live::start(kBuild);
        EXPECT(live::install_view_turn() == nullptr, "installed again");
        live::on_point(frame_points::kReShadePresent, 0, nullptr);
        for (int i = 0; i < 100 && g.probe->stopping; ++i) Sleep(5);
        Sleep(20);
    };
    for (int round = 0; round < 3; ++round) {
        EXPECT(g.warm() < 200 && g.turn_now() > 0, "round %d: turning", round);
        unload();
        EXPECT(entry == reinterpret_cast<void*>(&Game::calc), "round %d: the engine's own function put back", round);
        for (int i = 0; i < 20; ++i) { g.step(6, 2); EXPECT(g.turn_now() == 0, "unloaded: nothing turned"); }
        g.shown.clear();  // (nobody is told of an image while unloaded)
        load();
        EXPECT(entry == reinterpret_cast<void*>(&live::hook_calc), "round %d: hooked again", round);
    }
    EXPECT(g.warm() < 200 && g.turn_now() > 0, "turning after the last");
    g.check_shown(0, "reloaded");
    // Another tool hooked after ours: ours stays in its chain, and is not put in a second time (it would call itself without end).
    g_other_calc = entry;
    entry = reinterpret_cast<void*>(&other_tool);
    unload();
    EXPECT(entry == reinterpret_cast<void*>(&other_tool), "the other tool's hook left alone");
    load();
    EXPECT(entry == reinterpret_cast<void*>(&other_tool) && g.probe->calc == &Game::calc, "ours not put in twice");
    EXPECT(g.warm() < 200 && g.turn_now() > 0, "and turning through it");
    // What this run ruled out stays ruled out.
    live::turn_off(*g.probe, kViewHands, "test");
    unload();
    load();
    for (int i = 0; i < 100; ++i) { g.step(6, 2); EXPECT(g.turn_now() == 0, "off for the run stays off"); }
    unload();
}

// The add-on's end while its thread still looks for the engine, and a table of which only one entry can be written.
void test_put_hooks() {
    void* table[128]{};
    void*&calc = table[kBuild.slot_calc_scene_view], *&projection = table[kBuild.slot_projection_data];
    calc = reinterpret_cast<void*>(&Game::calc);
    projection = reinterpret_cast<void*>(&Game::projection);
    live::Probe p(kBuild);
    p.table = table;
    live::g_stopping = true;
    EXPECT(live::put_hooks(p) == live::Put::kStopping && calc == reinterpret_cast<void*>(&Game::calc) && projection == reinterpret_cast<void*>(&Game::projection),
           "nothing goes in after the add-on's end");
    live::g_stopping = false;
    EXPECT(live::put_hooks(p) == live::Put::kIn && calc == reinterpret_cast<void*>(&live::hook_calc) && projection == reinterpret_cast<void*>(&live::hook_projection), "loaded again meanwhile: in");
    live::unhook(p);
    EXPECT(p.stopping && calc == reinterpret_cast<void*>(&Game::calc) && projection == reinterpret_cast<void*>(&Game::projection), "and out");

    // (a read-only view of a file mapping cannot be made writable: the calc entry at its very end, the projection entry in the page after it)
    constexpr std::size_t k64 = 65536;
    auto* at = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 2 * k64, MEM_RESERVE, PAGE_NOACCESS));
    VirtualFree(at, 0, MEM_RELEASE);
    const HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, k64, nullptr);
    void* const view = MapViewOfFileEx(section, FILE_MAP_READ, 0, 0, k64, at);
    void* const page = VirtualAlloc(at + k64, k64, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    EXPECT(view && page, "the two halves mapped side by side");
    if (view && page) {
        live::Probe half(kBuild);
        half.table = reinterpret_cast<void**>(at + k64) - kBuild.slot_calc_scene_view - 1;
        half.table[kBuild.slot_projection_data] = reinterpret_cast<void*>(&Game::projection);
        EXPECT(live::put_hooks(half) == live::Put::kFailed, "the calc entry cannot be written");
        EXPECT(half.table[kBuild.slot_projection_data] == reinterpret_cast<void*>(&Game::projection) && !half.projection_in && !half.calc_in, "neither hook left in");
    }
    if (view) UnmapViewOfFile(view);
    if (page) VirtualFree(page, 0, MEM_RELEASE);
    CloseHandle(section);
}

}  // namespace
// (what start() asks of ReShade)
extern "C" __declspec(dllexport) bool ReShadeRegisterAddon(void*, std::uint32_t) { return true; }
extern "C" __declspec(dllexport) void ReShadeUnregisterAddon(void*) {}
extern "C" __declspec(dllexport) bool ReShadeGetConfigValue(void*, void*, const char*, const char*, char*, size_t*) { return false; }

int main(int argc, char** argv) {
    test_game();
    test_put_hooks();
    test_reload();
    if (argc > 1) failures += recorded(argv[1]);
    if (!failures) std::printf("stalker2_turn_tests: all passed\n");
    return failures ? 1 : 0;
}
