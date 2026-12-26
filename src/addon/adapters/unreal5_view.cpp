// An Unreal 5 adapter's live side: see unreal5_view.hpp.
#include "addon/adapters/unreal5_view.hpp"
#include "addon/adapters/rtti.hpp"
#include "addon/adapters/toolkit/table_hook.hpp"
#include "addon/adapters/toolkit/aim.hpp"
#include "addon/adapters/toolkit/images.hpp"
#include "addon/adapters/toolkit/mouse_observer.hpp"
#include "addon/adapters/toolkit/play_check.hpp"
#include "addon/adapters/toolkit/scene_check.hpp"
#include "addon/adapters/unreal5_engine.hpp"
#include "addon/diag.hpp"
#include "addon/frame_points.hpp"
#include "addon/input_feed.hpp"
#include <reshade.hpp>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fw::adapters::unreal5_view {
namespace {
using namespace toolkit;
using namespace unreal5;

using CalcSceneViewFn = void* (*)(void* self, void* family, void* location, void* rotation, void* viewport, void* drawer, int stereo);
using ProjectionDataFn = bool (*)(const void* self, void* viewport, void* data, int stereo);

std::int64_t qpc() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q.QuadPart; }
std::int64_t qpc_frequency() {
    static const std::int64_t f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return q.QuadPart; }();
    return f;
}
double milliseconds(std::int64_t ticks) {
    return double(ticks) * 1e3 / double(qpc_frequency());
}
std::atomic<const Description*> g_game{nullptr};  // (start's)
void say(reshade::log::level level, const char* format, ...) {
    char text[900];
    const int n = std::snprintf(text, sizeof text, "FrameWarp: %s probe - ", g_game.load()->name);
    va_list args;
    va_start(args, format);
    std::vsnprintf(text + n, sizeof text - n, format, args);
    va_end(args);
    diag_log(level, text);
}

// What one image's view was, and what it came from. Plain: filled under a fault guard.
constexpr int kNodes = 128, kHands = 4, kMost = 64;
struct Node { const std::uint8_t *object, *type, *parent; std::uint32_t name; std::uint8_t first_person; bool primitive, skeletal, owner_only; float distance; };
struct Hand { std::uint32_t name = 0; int first_person = -1; Seen seen{}; };
struct Row {
    EngineView view;
    int stereo = 0;
    bool controller = false, camera = false, mouse = false;
    double control[3]{}, pov_location[3]{}, pov_rotation[3]{};
    float fov = 0, first_person_fov = 0, first_person_scale = 0;
    int first_person_used = -1;
    std::int64_t dx = 0, dy = 0, mouse_qpc = 0;  // all counts the game has taken so far, and when it took the last
    Hand hands[kHands];
    int hand_count = 0, node_count = 0;
    const std::uint8_t *pawn = nullptr, *target = nullptr;  // the player's, and the actor the camera manager looks from
    float unread[2]{};
    double pending = 0;
};

// One view while it is made (the game's thread): what it was, and the turn it gets.
struct Making {
    Row row;
    CameraUpdate update{};
    EngineView rendered;
    Rotation by;
    bool wanted = false, read = false, fault = false, turned = false, paired = false, trusted = false, same_player = false;
    double aim_change[2]{};  // radians, since the view before
    long counts[2]{};        // taken by the game since the view before
    double off_turned = 0, off_plain = 0;
    int looks = 0;
    std::int64_t cost = 0;
};
using SendFn = void (*)(void* component);
// Sending places to the renderer: the components, and what is put back.
struct Send {
    SendFn send = nullptr;
    int count = 0, saved = 0;
    std::uint8_t* object[kMost]{};
    Pose place[kMost]{};
    std::uint8_t bounds[kMost][kBoundsSize]{}, once[kMost]{};
};
constexpr int kReasons = kViewHands + 1;
struct TurnTotals {
    std::uint64_t views = 0, turned = 0, sent = 0, sent_back = 0, cost = 0, longest = 0, looks = 0;
    std::uint64_t reasons[kReasons]{};
    double yaw = 0, pitch = 0, largest = 0, off_turned = 0, off_plain = 0;
    int components = 0, other = 0;
};

struct Totals {
    std::uint64_t views = 0, unreadable = 0, no_controller = 0, camera_off = 0, faults = 0, cost = 0, longest = 0, presents = 0;
    double worst_camera = 0;
    std::uint64_t behind[6]{};
    double wait_ms = 0;
    std::uint64_t waits = 0;
};

struct Probe {
    explicit Probe(const Description& d) : game(d) {}
    const Description& game;
    Layout layout;
    const std::uint8_t* base = nullptr;
    void** table = nullptr;
    CalcSceneViewFn calc = nullptr;
    ProjectionDataFn projection = nullptr;
    bool calc_in = false, projection_in = false;  // (see toolkit/table_hook.hpp; under g_table)
    // (the game's thread only)
    std::uint64_t seq = 0;
    LONG64 mouse_read = 0;
    std::int64_t dx = 0, dy = 0, mouse_qpc = 0;
    std::uint32_t pose_offset = 0;
    DWORD view_thread = 0;
    Node nodes[kNodes];
    int node_count = 0;
    const std::uint8_t* controller = nullptr;  // (of the view before, with its aim, its time and its shape)
    EngineView before, plain_views[SceneCheck::kKept], rendered_views[SceneCheck::kKept];
    double aim[2]{};
    ZoomGain gain[2];
    Ledger ledger;
    AimTime aim_time;
    PlayCheck play;
    std::int64_t watched_qpc = 0;  // (the mouse, last)
    SceneCheck arms, weapon;
    std::uint32_t scene_matrix = 0, scene_from = 0x40;
    int scene_other = 0;
    Pose arms_sent[SceneCheck::kKept]{};
    Send hands;  // what turns with the view now
    const std::uint8_t *arms_object = nullptr, *weapon_object = nullptr;
    int other_senders = 0;
    const std::uint8_t* left_turned[kMost]{};  // ...and what the renderer still holds turned
    int left_turned_count = 0;
    std::atomic<bool> hands_turned{false}, turn_off{false};
    std::atomic<const char*> off_why{nullptr};
    // (under the mutex)
    Pairing pairing;
    TurnTotals turn;
    std::mutex mutex;
    ViewCheck check;
    Totals totals;
    std::string views, cameras;
    std::vector<Node> listed;  // the player's components, once a second
    std::int64_t listed_qpc = 0;
    Row last;
    bool listed_new = false;
    std::atomic<bool> stopping{false}, faulted{false};
};
std::atomic<Probe*> g_probe{nullptr};  // (never freed: a game thread may still be inside when it stops)
std::atomic<bool> g_started{false}, g_running{false}, g_stopping{false};
std::atomic<std::uint64_t> g_presents{0};
std::atomic<const char*> g_hook_error{nullptr};
std::atomic<bool> g_wanted{false}, g_probe_allowed{true};  // the predictive view was switched on; the game's switch (Description::probe_key)
bool probing() { return diag() && g_probe_allowed.load(std::memory_order_relaxed); }
constexpr std::size_t kBuffer = 8u << 20;

// (a view being made on this thread)
thread_local Making* tl_making = nullptr;

template <class T> T at(const void* object, std::uint32_t offset) { return load<T>(static_cast<const std::uint8_t*>(object) + offset); }
using Object = const std::uint8_t*;

bool is_a(Object object, Object type) {
    if (!object || !type) return false;
    Object c = at<Object>(object, kObjectClass);
    for (int i = 0; c && i < 32; ++i, c = at<Object>(c, kSuper)) if (c == type) return true;
    return false;
}

void walk(Probe& p, Object root, const EngineView& view) {
    const Layout& l = p.layout;
    const Object primitive = at<Object>(p.base, l.primitive_class), skeletal = at<Object>(p.base, l.skeletal_class);
    int waiting = 0;
    p.node_count = 0;
    auto add = [&](Object o, Object parent) {
        Node& n = p.nodes[p.node_count++];
        n = {o, at<Object>(o, kObjectClass), parent, at<std::uint32_t>(o, kObjectName), 0, is_a(o, primitive), is_a(o, skeletal), false, -1.0f};
        if (n.primitive) {
            n.first_person = at<std::uint8_t>(o, l.first_person_type);
            n.owner_only = (at<std::uint8_t>(o, l.only_owner_see.offset) & l.only_owner_see.mask) != 0;
        }
        if (p.pose_offset) {
            const Pose pose = at<Pose>(o, p.pose_offset);
            if (plausible(pose)) {
                const double d[3] = {pose.t[0] - view.origin[0], pose.t[1] - view.origin[1], pose.t[2] - view.origin[2]};
                n.distance = float(std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
            }
        }
    };
    add(root, nullptr);
    while (waiting < p.node_count) {
        const Object o = p.nodes[waiting++].object;
        const Object* children = at<const Object*>(o, l.attach_children);
        const int count = at<std::int32_t>(o, l.attach_children + 8);
        if (!children || count <= 0 || count > 256) continue;
        for (int i = 0; i < count && p.node_count < kNodes; ++i)
            if (children[i] && at<Object>(children[i], l.attach_parent) == o) add(children[i], o);
    }
}

struct Collect { Probe* p; const void* player; Row* row; Making* making; };
void collect(void* arg) {
    auto& c = *static_cast<Collect*>(arg);
    Probe& p = *c.p;
    Row& r = *c.row;
    const Layout& l = p.layout;
    const Object controller = at<Object>(c.player, kPlayerController);
    if (!is_a(controller, at<Object>(p.base, l.player_controller_class))) return;
    r.controller = true;
    c.making->same_player = controller == p.controller;
    p.controller = controller;
    std::memcpy(r.control, controller + l.control_rotation, sizeof r.control);
    if (const Object manager = at<Object>(controller, l.camera_manager)) {
        r.target = at<Object>(manager, l.view_target);
        const Object pov = manager + l.camera_cache + kCachePov;
        std::memcpy(r.pov_location, pov + kPovLocation, sizeof r.pov_location);
        std::memcpy(r.pov_rotation, pov + kPovRotation, sizeof r.pov_rotation);
        r.fov = at<float>(pov, kPovFov);
        r.first_person_fov = at<float>(pov, l.first_person_fov);
        r.first_person_scale = at<float>(pov, l.first_person_scale);
        r.first_person_used = (at<std::uint8_t>(pov, l.use_first_person.offset) & l.use_first_person.mask) != 0;
        r.camera = true;
    }
    const Object pawn = r.pawn = at<Object>(controller, l.pawn);
    const Object root = pawn ? at<Object>(pawn, l.root) : nullptr;
    if (!is_a(root, at<Object>(p.base, l.scene_class))) return;
    if (!p.pose_offset && !at<Object>(root, l.attach_parent)) p.pose_offset = find_pose_offset(root, 0x300, l.relative_location);
    walk(p, root, r.view);
    r.node_count = p.node_count;
    if (!p.pose_offset) return;
    // (the hands and the weapon: skeletal meshes within an arm's reach of the camera)
    for (int i = 0; i < p.node_count && r.hand_count < kHands; ++i) {
        const Node& n = p.nodes[i];
        if (!n.skeletal || n.distance < 0 || n.distance > p.game.body_within) continue;
        r.hands[r.hand_count++] = {n.name, n.first_person, seen_from(r.view, at<Pose>(n.object, p.pose_offset))};
    }
}
// (no C++ objects in here: C2712)
bool guarded(void (*fn)(void*), void* arg) {
    __try {
        fn(arg);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void append(std::string& to, const char* format, ...) {
    char text[1600];
    va_list args;
    va_start(args, format);
    const int n = std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    if (n > 0 && to.size() + n < kBuffer) to.append(text, std::min<std::size_t>(n, sizeof text - 1));
}

// --- the predictive view --------------------------------------------------------------------------------------------------------------

// Off for the run, with the reason in the panel (and, from the worker, in the log).
void turn_off(Probe& p, FeedReason reason, const char* why) {
    if (p.turn_off.exchange(true)) return;
    p.off_why.store(why, std::memory_order_release);
    input_feed::set_view_status(reason);
    input_feed::set_install_error(why);
}

bool sends_known(const Probe& p, Object o) {
    return at<Object>(at<Object>(o, 0), p.game.slot_send_transform * 8) == p.base + p.layout.send_transform;
}
// (the renderer has it, and is not about to be given it anew: that would come after ours, and unturned)
bool in_scene(const Probe& p, Object o) { return (at<std::uint8_t>(o, p.game.render_state) & 3) == 3; }
bool to_be_made_again(const Probe& p, Object o) { return (at<std::uint8_t>(o, p.game.render_state) & 0x80) != 0; }

// The hands and the weapon, among the components just walked: the body only its owner sees, any other skeletal mesh right at the camera,
// and all that hangs on them. Empty when it is not clear that all of it can turn.
void gather(Probe& p) {
    p.hands.count = 0;
    p.arms_object = p.weapon_object = nullptr;
    p.other_senders = 0;
    if (p.pose_offset != p.game.component_pose || p.node_count >= kNodes) return;
    bool in[kNodes]{};
    int arms = 0;
    for (int i = 0; i < p.node_count; ++i) {
        const Node& n = p.nodes[i];
        const bool body = n.skeletal && n.owner_only && n.distance >= 0 && n.distance < p.game.body_within;
        const bool held = n.skeletal && !body && n.distance >= 0 && n.distance < p.game.held_within;
        in[i] = body || held;
        for (int k = 0; k < i && !in[i]; ++k) in[i] = in[k] && p.nodes[k].object == n.parent;
        if (!in[i] || !n.primitive || !in_scene(p, n.object)) continue;
        if (body) { ++arms; p.arms_object = n.object; }
        if (held && !p.weapon_object) p.weapon_object = n.object;
        const bool known = sends_known(p, n.object);
        if (!known && !n.skeletal) { ++p.other_senders; continue; }  // (an effect with a way of its own: left alone)
        if (!known || to_be_made_again(p, n.object) || p.hands.count == kMost || !plausible(at<Pose>(n.object, p.game.component_pose))) { p.hands.count = 0; return; }
        p.hands.object[p.hands.count++] = const_cast<std::uint8_t*>(n.object);
    }
    if (arms != 1) p.hands.count = 0;
}

// What the renderer holds of the body and the weapon now, against what they were at the last views.
void look(Probe& p, Making& m) {
    const std::uint64_t seq = m.row.view.seq;
    if (!p.scene_matrix && p.arms_object) {
        if (const Object proxy = at<Object>(p.arms_object, p.game.scene_proxy))
            for (std::uint64_t k = 1; k < 5 && k < seq && !p.scene_matrix; ++k) {
                const Pose& was = p.arms_sent[(seq - k) % SceneCheck::kKept];
                if (plausible(was) && was.t[0] != 0) p.scene_matrix = find_scene_matrix(proxy, p.scene_from, 0x400, was);
            }
    }
    if (!p.scene_matrix) return;
    for (const bool body : {true, false}) {
        const Object o = body ? p.arms_object : p.weapon_object;
        const Object proxy = o ? at<Object>(o, p.game.scene_proxy) : nullptr;
        if (!proxy) continue;
        double held[4][4];
        std::memcpy(held, proxy + p.scene_matrix, sizeof held);
        SceneCheck& check = body ? p.arms : p.weapon;
        const SceneCheck::Held is = check.look(o, seq, [&](const Pose& place) { return holds_place(held, place); });
        check.latch();
        if (body) {
            p.scene_other = is == SceneCheck::kOther && !check.good() ? p.scene_other + 1 : 0;
            if (p.scene_other > 120) { p.scene_from = p.scene_matrix + 8; p.scene_matrix = 0; p.scene_other = 0; return; }  // (another matrix)
        }
        const std::uint64_t h = check.held_seq();
        const EngineView &plain = p.plain_views[h % SceneCheck::kKept], &rendered = p.rendered_views[h % SceneCheck::kKept];
        if (!h || plain.seq != h) continue;
        // (how far it stands off where it stood before the camera, in the image that shows it)
        Pose at_scene{{0, 0, 0, 1}, {held[3][0], held[3][1], held[3][2]}, 0, {1, 1, 1}, 0};
        const Seen now = seen_from(rendered, at_scene), was = seen_from(plain, check.plain(h));
        double off = 0;
        for (int i = 0; i < 3; ++i) off = std::max(off, std::fabs(now.at[i] - was.at[i]));
        double& worst = angle_between(plain.forward, rendered.forward) > 1e-6 ? m.off_turned : m.off_plain;
        worst = std::max(worst, off);
        ++m.looks;
    }
}

// The turn this view gets, or why none (update.reason).
void decide(Probe& p, Making& m) {
    const Row& r = m.row;
    const EngineView& v = r.view;
    CameraUpdate& u = m.update;
    const bool next = m.same_player && p.before.seq + 1 == v.seq && milliseconds(v.qpc - p.before.qpc) < 100;
    const double before[2] = {p.aim[0], p.aim[1]};
    p.aim[0] = r.control[1];
    p.aim[1] = r.control[0];
    if (!r.controller) { p.gain[0].reset(); p.gain[1].reset(); return; }
    if (next) for (int a = 0; a < 2; ++a) p.gain[a].add(m.counts[a], wrapped_degrees(p.aim[a] - before[a]) * kDegree, v.p11);
    if (u.reason != kFeedOn) return;
    u.reason = kViewLayout;
    if (!m.trusted || p.pose_offset != p.game.component_pose) return;
    u.reason = kViewUnpaired;
    if (!m.paired) return;
    u.reason = kViewNoRead;
    if (!r.mouse) return;
    u.reason = kViewNotPlayer;
    double camera[3];
    forward_of(r.pov_rotation, camera);
    double moved = 0, apart = 0;
    for (int i = 0; i < 3; ++i) {
        moved = std::max(moved, std::fabs(v.origin[i] - p.before.origin[i]));
        apart = std::max(apart, std::fabs(v.origin[i] - r.pov_location[i]));
    }
    if (!next || !r.camera || !r.pawn || r.target != r.pawn || apart > 0.1 || angle_between(camera, v.forward) > 1e-4 ||
        std::fabs(wrapped_degrees(r.pov_rotation[1] - r.control[1])) > 3 || std::fabs(wrapped_degrees(r.pov_rotation[0] - r.control[0])) > 8 ||
        moved > 150 || angle_between(p.before.forward, v.forward) > 0.6) return;
    // (what the presenter times and turns the image by, turned here or not)
    u.aim_qpc = p.aim_time.of(v.qpc, p.before.qpc, p.mouse_qpc);
    for (int a = 0; a < 2; ++a) u.turn_per_count[a] = float(p.gain[a].gain());
    u.pending_pitch = float(pending_pitch(r.pov_rotation[0], r.control[0], before[1]));
    if (std::fabs(v.p11 / p.before.p11 - 1) > 0.002) return;  // (a zoom on its way: timed and measured as ever, not turned)
    u.reason = kViewHands;
    if (!p.hands.count || !p.arms.ready() || (p.weapon_object && !p.weapon.ready())) return;

    const std::int64_t freq = qpc_frequency();
    u.read_qpc = std::max(p.mouse_qpc, p.before.qpc);
    double unread[2];
    const Shared* s = input_feed::shared();
    if (!s) { u.reason = kFeedNoPresenter; return; }
    p.ledger.unread(s->feed, u.render_qpc, u.read_qpc, freq, unread);
    const double gain[2] = {p.gain[0].gain(), p.gain[1].gain()};
    if (gain[1] != 0) {
        m.row.pending = pending_pitch(r.pov_rotation[0], r.control[0], before[1]);
        unread[1] += m.row.pending / gain[1];
    }
    for (int a = 0; a < 2; ++a) u.unread[a] = m.row.unread[a] = float(unread[a]);
    u.reason = kFeedOn;
    double target[2]{};
    if (!input_feed::view_target(u, target)) return;
    const double pitch = std::asin(std::clamp(v.forward[2], -1.0, 1.0));
    bool predicted = false;
    for (int a = 0; a < 2; ++a) {
        if (gain[a] == 0.0) { u.forecast[a] = 0; continue; }
        const AxisTurn t = axis_turn(target[a], u.forecast[a], gain[a]);
        if (a && std::fabs(pitch + t.angle) > 89 * kDegree) { u.forecast[a] = 0; continue; }
        u.applied[a] = float(t.angle);
        u.forecast[a] = t.forecast;
        predicted |= t.forecast != 0;
    }
    if (u.applied[0] == 0 && u.applied[1] == 0) {
        u.reason = target[0] || target[1] ? kViewLearning : kViewStationary;
        return;
    }
    m.by = turn_of(v.forward, u.applied[0], u.applied[1], Up::kZ);
    m.rendered = turned(v, m.by);
    m.turned = true;
    u.game = axes_of(v);
    u.render = axes_of(m.rendered);
    u.active = predicted ? kCameraPredict : kCameraLate;
    u.reason = u.active == u.requested ? kFeedOn : kViewNoForecast;
}

void judge_play(Probe& p, const Making& m) {
    const Row& r = m.row;
    int bodies = 0;
    for (int i = 0; i < p.node_count; ++i) bodies += p.nodes[i].skeletal;
    if (!r.controller) p.play.reset();
    if (bodies && !p.pose_offset) { p.play.reset(); input_feed::set_game_play(kPlayUnknown); return; }  // (where they are is not known yet)
    if (r.mouse || !r.hand_count) p.watched_qpc = r.view.qpc;
    else if (milliseconds(r.view.qpc - p.watched_qpc) > 1000) { p.play.reset(); input_feed::set_game_play(kPlayUnknown); return; }  // (nor whether the mouse moves)
    input_feed::set_game_play(p.play.add(r.controller && r.hand_count > 0 ? PlayCheck::Body::kThere : PlayCheck::Body::kNone, r.control[1], m.counts[0], r.view.qpc, qpc_frequency()) ? kPlayOn : kPlayNot);
}

struct Prepare { Collect collect; bool live; };
void prepare(void* arg) {
    auto& a = *static_cast<Prepare*>(arg);
    collect(&a.collect);
    judge_play(*a.collect.p, *a.collect.making);
    if (!a.live) return;
    Probe& p = *a.collect.p;
    gather(p);
    look(p, *a.collect.making);
    decide(p, *a.collect.making);
}

// The hands' places turned with the view, sent to the renderer by the engine's own function, and put back before anything else runs: all
// of them turned first, for a part may be sent with its parent's place and bounds. Sending clears the mark that their place is to be
// sent, so the engine's own round at the end of the frame (as rendering starts, after this) does not send the unturned ones.
struct Turning { Probe* p; const Making* m; };
void send_turned(void* arg) {
    auto& t = *static_cast<Turning*>(arg);
    Send& s = t.p->hands;
    const Description& g = t.p->game;
    for (s.saved = 0; s.saved < s.count;) {
        const int i = s.saved;
        std::uint8_t* o = s.object[i];
        s.place[i] = at<Pose>(o, g.component_pose);
        std::memcpy(s.bounds[i], o + g.bounds, kBoundsSize);
        s.once[i] = o[g.bounds_once];
        ++s.saved;
        const Pose to = turned(s.place[i], t.m->row.view.origin, t.m->by);
        std::memcpy(o + g.component_pose, &to, sizeof to);
    }
    for (int i = 0; i < s.count; ++i) s.send(s.object[i]);
}
void put_back(void* arg) {
    Send& s = static_cast<Probe*>(arg)->hands;
    const Description& g = static_cast<Probe*>(arg)->game;
    while (s.saved > 0) {
        const int i = --s.saved;
        std::uint8_t* o = s.object[i];
        std::memcpy(o + g.component_pose, &s.place[i], sizeof(Pose));
        std::memcpy(o + g.bounds, s.bounds[i], kBoundsSize);
        o[g.bounds_once] = static_cast<std::uint8_t>((o[g.bounds_once] & ~1) | (s.once[i] & 1));
    }
}
// What the renderer still holds turned, sent as it is: of those only what is still on the player (anything else is gone, or was sent
// by the engine when it was taken off).
void send_back(void* arg) {
    Probe& p = *static_cast<Probe*>(arg);
    for (int i = 0; i < p.node_count; ++i) {
        const Object o = p.nodes[i].object;
        bool left = false;
        for (int k = 0; k < p.left_turned_count && !left; ++k) left = p.left_turned[k] == o;
        if (left && p.nodes[i].primitive && in_scene(p, o) && !to_be_made_again(p, o) && sends_known(p, o)) p.hands.send(const_cast<std::uint8_t*>(o));
    }
}

// The view as GetProjectionData gave it inside CalcSceneView: read, and turned in place.
void begin_view(Probe& p, const void* player, void* data, int stereo, Making& m) {
    const std::int64_t begin = qpc();
    Row& r = m.row;
    r.stereo = stereo;
    if (!read_view(static_cast<const std::uint8_t*>(data), r.view)) {
        std::lock_guard lock(p.mutex);
        ++p.totals.unreadable;
        return;
    }
    const DWORD thread = GetCurrentThreadId();
    if (!p.view_thread) p.view_thread = thread;
    if (p.view_thread != thread) return;  // (all below is one thread's)
    m.read = true;
    r.view.seq = ++p.seq;
    r.view.qpc = begin;
    m.rendered = r.view;
    if (const fgmouse::Channel* ch = mouse_observer::channel()) {
        const LONG64 written = ch->written;
        LONG64 i = std::max(p.mouse_read, written - fgmouse::kRing + 64);
        for (; i < written; ++i) {
            const fgmouse::Event e = ch->events[i % fgmouse::kRing];
            p.dx += e.dx; p.dy += e.dy; p.mouse_qpc = e.qpc;
            m.counts[0] += e.dx; m.counts[1] += e.dy;
            p.ledger.taken(e.qpc, e.dx, e.dy);
        }
        p.mouse_read = written;
        r.mouse = ch->state == fgmouse::kObserverWatching && static_cast<DWORD>(ch->thread_id) == thread;
    }
    r.dx = p.dx; r.dy = p.dy; r.mouse_qpc = p.mouse_qpc;
    {
        std::lock_guard lock(p.mutex);
        m.trusted = p.check.state() == Health::kHealthy;
        m.paired = p.pairing.ready();
        if (p.check.state() == Health::kDetached) m.trusted = false;
    }
    m.update.render_qpc = begin;
    p.node_count = 0;
    Prepare a{{&p, player, &r, &m}, m.wanted || p.hands_turned};
    m.fault = !guarded(&prepare, &a);
    if (m.fault) m.turned = false;
    if (m.turned) write_view(static_cast<std::uint8_t*>(data), m.rendered);
    m.cost = qpc() - begin;
}

void end_view(Probe& p, Making& m, bool made) {
    const std::int64_t begin = qpc();
    Row& r = m.row;
    CameraUpdate& u = m.update;
    bool sent = false, back = false;
    if (m.turned && made) {
        Turning t{&p, &m};
        sent = guarded(&send_turned, &t);
        const bool restored = guarded(&put_back, &p);
        std::copy(p.hands.object, p.hands.object + p.hands.count, p.left_turned);
        p.left_turned_count = p.hands.count;
        p.hands_turned = true;
        if (!sent || !restored) turn_off(p, kViewFault, "turning the hands faulted: off for this run");
    } else if (p.hands_turned) {  // (after a faulted read: what was walked before it; the rest goes with the engine's next send)
        back = guarded(&send_back, &p);
        p.hands_turned = false;
        if (!back) turn_off(p, kViewFault, "sending the hands back faulted: off for this run");
    }
    if (!m.turned || !made) {
        u.active = kCameraOff;
        u.applied[0] = u.applied[1] = u.forecast[0] = u.forecast[1] = 0;
        m.rendered = r.view;
        m.turned = false;
    }
    if (m.fault) turn_off(p, kViewFault, "a read of the engine faulted: off for this run");
    const std::uint64_t seq = r.view.seq;
    if (m.wanted && !m.fault) {
        // (as sent: the hook runs before the engine's own round, which sends what is there now)
        for (const bool body : {true, false}) {
            const Object o = body ? p.arms_object : p.weapon_object;
            if (!o) continue;
            Pose plain{};
            std::memcpy(&plain, o + p.game.component_pose, sizeof plain);
            const Pose as_sent = m.turned ? turned(plain, r.view.origin, m.by) : plain;
            (body ? p.arms : p.weapon).sent(o, seq, plain, as_sent, m.turned);
            if (body) p.arms_sent[seq % SceneCheck::kKept] = as_sent;
        }
        if (p.arms.failed() || p.weapon.failed()) turn_off(p, kViewHands, "the hands and weapon did not turn with the view: off for this run");
    }
    p.plain_views[seq % SceneCheck::kKept] = r.view;
    p.rendered_views[seq % SceneCheck::kKept] = m.rendered;
    p.before = r.view;
    double off = 0;
    if (r.camera) {
        double forward[3];
        forward_of(r.pov_rotation, forward);
        off = angle_between(forward, r.view.forward);
    }
    std::lock_guard lock(p.mutex);
    Totals& t = p.totals;
    ++t.views;
    p.check.add(m.rendered);
    p.pairing.add(m.rendered, u);
    if (m.fault) { ++t.faults; p.faulted = true; return; }
    if (!r.controller) ++t.no_controller;
    if (r.camera) { t.worst_camera = std::max(t.worst_camera, off); if (off > 1e-4) ++t.camera_off; }
    p.last = r;
    if (probing()) {
        if (milliseconds(r.view.qpc - p.listed_qpc) > 1000) {
            p.listed.assign(p.nodes, p.nodes + r.node_count);
            p.listed_qpc = r.view.qpc;
            p.listed_new = true;
        }
        const EngineView& v = r.view;
        append(p.views, "%llu,%lld,%d,%.9f,%.9f,%.9f,%.9f,%.9f,%.9f,%.3f,%.3f,%.3f,%.6f,%.6f,%d,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.3f,%.3f,%.3f,%.4f,%.4f,%.4f,%d,%d,%lld,%lld,%lld,%d",
               static_cast<unsigned long long>(v.seq), static_cast<long long>(v.qpc), r.stereo, v.forward[0], v.forward[1], v.forward[2], v.up[0], v.up[1], v.up[2],
               v.origin[0], v.origin[1], v.origin[2], v.p00, v.p11, r.controller, r.control[0], r.control[1], r.control[2], r.pov_rotation[0], r.pov_rotation[1],
               r.pov_rotation[2], r.pov_location[0], r.pov_location[1], r.pov_location[2], r.fov, r.first_person_fov, r.first_person_scale, r.first_person_used, r.mouse,
               static_cast<long long>(r.dx), static_cast<long long>(r.dy), static_cast<long long>(r.mouse_qpc), r.hand_count);
        for (const Hand& h : r.hands)
            append(p.views, ",%u,%d,%.4f,%.4f,%.4f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f", h.name, h.first_person, h.seen.at[0], h.seen.at[1], h.seen.at[2], h.seen.x[0],
                   h.seen.x[1], h.seen.x[2], h.seen.z[0], h.seen.z[1], h.seen.z[2]);
        append(p.views, ",%u,%ld,%.8f,%.8f,%.2f,%.2f,%.1f,%.1f,%.8f,%.7f,%.7f,%d,%d,%d,%.4f\n", u.active, u.reason, u.applied[0], u.applied[1], u.unread[0], u.unread[1],
               u.forecast[0], u.forecast[1], r.pending, p.gain[0].gain(), p.gain[1].gain(), m.turned ? p.hands.count : 0, p.arms.good(), int(p.arms.behind() + p.weapon.behind()),
               m.off_turned);
    }
    const auto took = static_cast<std::uint64_t>(m.cost + qpc() - begin);
    t.cost += took;
    t.longest = std::max(t.longest, took);
    if (!m.wanted) return;
    TurnTotals& c = p.turn;
    ++c.views;
    ++c.reasons[std::clamp<LONG>(u.reason, 0, kReasons - 1)];
    c.cost += took;
    c.longest = std::max(c.longest, took);
    c.looks += m.looks;
    c.off_turned = std::max(c.off_turned, m.off_turned);
    c.off_plain = std::max(c.off_plain, m.off_plain);
    c.other = p.other_senders;
    if (back) ++c.sent_back;
    if (!m.turned) return;
    ++c.turned;
    c.sent += sent;
    c.components = p.hands.count;
    c.yaw += std::fabs(u.applied[0]);
    c.pitch += std::fabs(u.applied[1]);
    c.largest = std::max(c.largest, std::hypot(double(u.applied[0]), double(u.applied[1])));
}

bool hook_projection(const void* self, void* viewport, void* data, int stereo) {
    Probe* p = g_probe.load(std::memory_order_acquire);
    const bool made = p->projection(self, viewport, data, stereo);
    Making* m = tl_making;
    if (!m || !made || !data) return made;
    if (!m->read) begin_view(*p, self, data, stereo, *m);
    else if (m->turned) {  // (asked again for the same view: the same answer)
        EngineView again;
        if (read_view(static_cast<const std::uint8_t*>(data), again) && !std::memcmp(again.forward, m->row.view.forward, sizeof again.forward) &&
            !std::memcmp(again.up, m->row.view.up, sizeof again.up)) write_view(static_cast<std::uint8_t*>(data), m->rendered);
    }
    return made;
}
void* hook_calc(void* self, void* family, void* location, void* rotation, void* viewport, void* drawer, int stereo) {
    Probe* p = g_probe.load(std::memory_order_acquire);
    Making m;
    if (!p->faulted.load(std::memory_order_relaxed)) {
        if (g_wanted.load(std::memory_order_relaxed) && !p->turn_off.load(std::memory_order_relaxed) && !p->stopping.load(std::memory_order_relaxed)) {
            m.update = input_feed::begin_in_flight();
            m.wanted = m.update.requested == kCameraPredict;
        } else m.update.reason = kFeedOff;
    }
    if (tl_making || p->faulted.load(std::memory_order_relaxed) ||
        (!m.wanted && !p->hands_turned && (p->stopping.load(std::memory_order_relaxed) || !probing()))) {
        if (!tl_making && g_wanted.load(std::memory_order_relaxed) && (!p->view_thread || p->view_thread == GetCurrentThreadId())) {
            std::lock_guard lock(p->mutex);
            p->pairing.skip(++p->seq);
        }
        if (!tl_making) input_feed::set_game_play(kPlayUnknown);  // (no view is looked at)
        return p->calc(self, family, location, rotation, viewport, drawer, stereo);
    }
    tl_making = &m;
    void* const view = p->calc(self, family, location, rotation, viewport, drawer, stereo);
    tl_making = nullptr;
    if (m.read) end_view(*p, m, view != nullptr);
    return view;
}

std::mutex g_table;  // (the probe's thread and the add-on's end can both write the entries: one would close the page the other writes)
void unhook(Probe& p) {
    std::lock_guard lock(g_table);
    p.stopping = true;  // (under the lock: put_hooks clears it there)
    if (!p.table) return;
    toolkit::put_back(&p.table[p.game.slot_calc_scene_view], &hook_calc, p.calc, p.calc_in);
    toolkit::put_back(&p.table[p.game.slot_projection_data], &hook_projection, p.projection, p.projection_in);
}
enum class Put { kIn, kStopping, kFailed };  // (all or nothing)
Put put_hooks(Probe& p) {
    {
        std::lock_guard lock(g_table);
        if (g_stopping) return Put::kStopping;  // (the add-on ended while the engine was looked for: nothing goes in after that)
        p.stopping = false;
        if (put_in(&p.table[p.game.slot_projection_data], &hook_projection, p.projection, p.projection_in) &&
            put_in(&p.table[p.game.slot_calc_scene_view], &hook_calc, p.calc, p.calc_in)) return Put::kIn;
    }
    unhook(p);
    return Put::kFailed;
}

// Through the kernel, for the probe's own thread: an object gone is an error, never a fault.
template <class T> bool peek(const void* address, T& out) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), address, &out, sizeof out, &got) && got == sizeof out;
}

// The engine's names: blocks of {2-byte header, text}, the first of which starts with "None" and "ByteProperty". Its table is found in the
// exe's data by that.
class Names {
public:
    bool find(HMODULE exe) {
        const rtti::Range data = rtti::section(exe, ".data");
        if (!data.begin) return false;
        std::vector<std::uint8_t> page(1u << 20);
        for (const std::uint8_t* from = data.begin; from < data.end; from += page.size() - 16) {
            SIZE_T got = 0;
            const std::size_t want = std::min<std::size_t>(page.size(), data.end - from);
            if (!ReadProcessMemory(GetCurrentProcess(), from, page.data(), want, &got)) continue;
            // (a lock, the newest block's number, the bytes used in it, the blocks)
            for (std::size_t i = (8 - reinterpret_cast<std::uintptr_t>(from) % 8) % 8; i + 16 <= got; i += 8) {
                const auto block = load<std::uint32_t>(&page[i]), used = load<std::uint32_t>(&page[i + 4]);
                const auto first = load<std::uint64_t>(&page[i + 8]);
                if (!block || block >= 8192 || !used || used > 0x20000 || first < 0x10000 || first >> 47) continue;
                char text[20];
                if (!peek(reinterpret_cast<const void*>(first), text)) continue;
                if (load<std::uint16_t>(reinterpret_cast<std::uint8_t*>(text)) >> 6 == 4 && !std::memcmp(text + 2, "None", 4) && !std::memcmp(text + 8, "ByteProperty", 12)) {
                    blocks_ = from + i + 8;
                    return true;
                }
            }
        }
        return false;
    }
    std::string text(std::uint32_t id) const {
        const std::uint8_t* block = nullptr;
        char raw[2 + 80]{};
        if (!blocks_ || !peek(blocks_ + (id >> 16) * 8, block) || !block) return "#" + std::to_string(id);
        SIZE_T got = 0;
        ReadProcessMemory(GetCurrentProcess(), block + (id & 0xFFFF) * 2, raw, sizeof raw, &got);
        const auto header = load<std::uint16_t>(reinterpret_cast<std::uint8_t*>(raw));
        if (got < 3 || header & 1) return "#" + std::to_string(id);
        return std::string(raw + 2, std::min<std::size_t>(header >> 6, 80));
    }
    std::string of(const void* object) const {
        std::uint32_t id = 0;
        return object && peek(static_cast<const std::uint8_t*>(object) + kObjectName, id) ? text(id) : "?";
    }
    explicit operator bool() const { return blocks_ != nullptr; }

private:
    const std::uint8_t* blocks_ = nullptr;
};

void on_point(frame_points::Point point, std::uint32_t frame, const Camera* camera);

std::wstring logs_directory() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&on_point), &self);
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(self, path, MAX_PATH);
    const std::wstring dir = path;
    return dir.substr(0, dir.find_last_of(L"\\/")) + L"\\FrameWarp\\logs\\";
}

const char* find(Probe& p, std::string& why) {
    const HMODULE exe = GetModuleHandleW(nullptr);
    const rtti::Range text = rtti::section(exe, ".text"), rdata = rtti::section(exe, ".rdata");
    const auto base = reinterpret_cast<const std::uint8_t*>(exe);
    if (!text.begin || !rdata.begin) return "the exe's sections are not the ones known";
    const Image image{base, reinterpret_cast<std::uint64_t>(base), static_cast<std::uint32_t>(text.begin - base), static_cast<std::uint32_t>(text.end - text.begin),
                      static_cast<std::uint32_t>(rdata.begin - base), static_cast<std::uint32_t>(rdata.end - rdata.begin)};
    why = find_engine(image, p.game, p.layout);
    if (!why.empty()) return why.c_str();
    p.base = base;
    // (the class table is as assumed: a skeletal mesh component is a primitive component is a scene component)
    Object skeletal = nullptr, primitive = nullptr, scene = nullptr, up = nullptr;
    if (!peek(base + p.layout.skeletal_class, skeletal) || !peek(base + p.layout.primitive_class, primitive) || !peek(base + p.layout.scene_class, scene) ||
        !skeletal || !primitive || !scene || !peek(primitive + kSuper, up) || up != scene)
        return "the engine's classes are not laid out as known";
    int steps = 0;
    for (up = skeletal; up && up != primitive && steps < 16; ++steps) if (!peek(Object(up) + kSuper, up)) up = nullptr;
    if (up != primitive) return "the engine's classes are not laid out as known";
    p.hands.send = reinterpret_cast<SendFn>(const_cast<std::uint8_t*>(base + p.layout.send_transform));
    p.table = reinterpret_cast<void**>(const_cast<std::uint8_t*>(base + p.layout.vtable));
    g_probe = &p;  // (before the first call can come through; and stop() either finds it or has set g_stopping before put_hooks looks)
    return nullptr;
}

const char* smoothing_text(const Probe& p) {
    Object type = nullptr, defaults = nullptr, of = nullptr;
    std::uint8_t byte = 0;
    if (!peek(p.base + p.layout.input_settings_class, type) || !type || !peek(type + kDefaultObject, defaults) || !defaults ||
        !peek(defaults + kObjectClass, of) || of != type || !peek(defaults + p.layout.mouse_smoothing.offset, byte))
        return "unknown";
    return byte & p.layout.mouse_smoothing.mask ? "ON" : "off";
}

void run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const std::int64_t began = qpc();
    // (ReShade took the add-on out and in again: the engine is found already, and what this run has ruled out stays so)
    Probe* const found = g_probe.load();
    Probe& p = found ? *found : *new Probe(*g_game.load());
    std::string why;
    const char* error = found ? nullptr : find(p, why);
    if (!error) {
        const Put put = put_hooks(p);
        if (put == Put::kStopping) return;
        if (put == Put::kFailed) error = "the engine's function table could not be written";
    }
    if (error) {
        say(reshade::log::level::warning, "not used, nothing hooked: %s", error);
        g_hook_error = (new std::string(error))->c_str();  // (kept for the run: the panel shows it)
        input_feed::set_view_status(kViewLayoutFailed);
        input_feed::set_install_error(g_hook_error);
        return;
    }
    const Layout& l = p.layout;
    say(reshade::log::level::info, "engine found by name in %.0f ms, the view functions observed (table exe+0x%x, CalcSceneView +0x%x, GetProjectionData +0x%x; aim +0x%x, "
        "pawn +0x%x, camera manager +0x%x, cache +0x%x, first-person type +0x%x). Unreal's own mouse smoothing setting: %s", milliseconds(qpc() - began), l.vtable,
        l.calc_scene_view, l.projection_data, l.control_rotation, l.pawn, l.camera_manager, l.camera_cache, l.first_person_type, smoothing_text(p));
    if (!p.off_why.load()) input_feed::set_view_status(kFeedOn);  // (the rest is asked of each view)
    const bool recording = probing();
    const std::wstring dir = logs_directory();
    if (recording) CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring file_names[] = {p.game.files + std::wstring(L"_view.csv"), p.game.files + std::wstring(L"_cameras.csv"), p.game.files + std::wstring(L"_components.txt")};
    FILE *views = nullptr, *cameras = nullptr, *components = nullptr;
    if (recording) for (const std::wstring& name : file_names) {
        CreateDirectoryW((dir + L"previous").c_str(), nullptr);
        MoveFileExW((dir + name).c_str(), (dir + L"previous\\" + name).c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    if (recording) {
        _wfopen_s(&views, (dir + file_names[0]).c_str(), L"wb");
        _wfopen_s(&cameras, (dir + file_names[1]).c_str(), L"wb");
        _wfopen_s(&components, (dir + file_names[2]).c_str(), L"wb");
    }
    if (views) {
        std::fprintf(views, "seq,qpc,stereo,fx,fy,fz,ux,uy,uz,x,y,z,p00,p11,controller,aim_pitch,aim_yaw,aim_roll,cam_pitch,cam_yaw,cam_roll,cam_x,cam_y,cam_z,fov,fp_fov,"
                            "fp_scale,fp_used,mouse,dx,dy,mouse_qpc,hands");
        for (int i = 0; i < kHands; ++i) std::fprintf(views, ",h%d_name,h%d_fp,h%d_right,h%d_up,h%d_fwd,h%d_xr,h%d_xu,h%d_xf,h%d_zr,h%d_zu,h%d_zf", i, i, i, i, i, i, i, i, i, i, i);
        std::fprintf(views, ",active,reason,turn_yaw,turn_pitch,unread_x,unread_y,forecast_x,forecast_y,pending_pitch,gain_yaw,gain_pitch,hands_turned,scene_good,"
                            "scene_behind,stand_off\n");
    }
    if (cameras) std::fprintf(cameras, "frame,qpc,seq,behind,off_rad,made_qpc,verdict,fx,fy,fz,ux,uy,uz,image,image_seq\n");
    Names names;
    const bool named = recording && names.find(GetModuleHandleW(nullptr));
    if (recording && !named) say(reshade::log::level::warning, "the engine's name table was not found: components are listed by number");

    std::string said_list, buffer;
    std::vector<Node> listed;
    Health::State said = Health::kProbation;
    std::int64_t said_at = qpc();
    std::uint64_t said_presents = g_presents.load();
    bool said_fault = false, said_off = false;
    while (!g_stopping.load() && !p.stopping.load()) {
        Sleep(200);
        bool fresh = false;
        Row last;
        Totals t;
        Health::State state;
        std::uint64_t agreed, disagreed;
        auto write = [&](std::string& from, FILE* to) {
            { std::lock_guard lock(p.mutex); buffer.clear(); buffer.swap(from); }
            if (to && !buffer.empty()) std::fwrite(buffer.data(), 1, buffer.size(), to);
        };
        write(p.views, views);
        write(p.cameras, cameras);
        {
            std::lock_guard lock(p.mutex);
            t = p.totals;
            state = p.check.state();
            agreed = p.check.agreed();
            disagreed = p.check.disagreed();
            last = p.last;
            if (p.listed_new) { listed = p.listed; p.listed_new = false; fresh = true; }
        }
        if (p.faulted && !said_fault) {
            said_fault = true;
            say(reshade::log::level::warning, "a read of the engine faulted: observing ended for this run, the game carries on untouched");
        }
        if (const char* off = p.off_why.load(std::memory_order_acquire); off && !said_off) {
            said_off = true;
            say(reshade::log::level::warning, "predictive view: %s", off);
        }
        if (state == Health::kDetached) turn_off(p, kViewLayoutFailed, "Streamline shows another camera than the engine's view: off for this run");
        if (state != said) {
            said = state;
            say(state == Health::kHealthy ? reshade::log::level::info : reshade::log::level::warning, "the engine's view %s Streamline's camera (%llu turning frames agreed, %llu did not)",
                state == Health::kHealthy ? "is confirmed by" : "is NOT", static_cast<unsigned long long>(agreed), static_cast<unsigned long long>(disagreed));
        }
        if (fresh && !listed.empty()) {
            std::string list, brief;
            for (const Node& n : listed) {
                int depth = 0;
                for (const std::uint8_t* up = n.parent; up && depth < 16; ++depth) {
                    const auto it = std::find_if(listed.begin(), listed.end(), [&](const Node& o) { return o.object == up; });
                    up = it != listed.end() ? it->parent : nullptr;
                }
                const std::string name = names.text(n.name), type = names.of(n.type);
                char line[256];
                std::snprintf(line, sizeof line, "%*s%s (%s) #%u%s%s\n", depth * 2, "", name.c_str(), type.c_str(), n.name,
                              n.primitive ? n.first_person == 0 ? "" : n.first_person == 1 ? " FIRST-PERSON" : " first-person type 2+" : "", n.owner_only ? " only-owner-sees" : "");
                list += line;
                if (n.skeletal && n.distance >= 0 && n.distance < p.game.body_within) {
                    std::snprintf(line, sizeof line, "%s%s%s %.0f cm", brief.empty() ? "" : ", ", name.c_str(), n.first_person == 1 ? " [first-person]" : "", n.distance);
                    brief += line;
                }
            }
            if (list != said_list) {
                said_list = list;
                if (components) { std::fprintf(components, "== view %llu, qpc %lld\n%s", static_cast<unsigned long long>(last.view.seq), static_cast<long long>(last.view.qpc), list.c_str()); std::fflush(components); }
                say(reshade::log::level::info, "%zu components on the player; meshes near the camera: %.500s", listed.size(), brief.empty() ? "none" : brief.c_str());
            }
        }
        const std::int64_t now = qpc();
        if (milliseconds(now - said_at) < 10000 || !diag()) continue;
        const std::uint64_t presents = g_presents.load();
        const fgmouse::Channel* ch = mouse_observer::channel();
        const double n = std::max<double>(1, double(t.views));
        say(reshade::log::level::info, "%llu views for %llu presents in %.0f s; view %s; Streamline agreed %llu, not %llu; it comes %.1f ms later (views behind 0-5+: %llu %llu %llu "
            "%llu %llu %llu); no controller %llu, unreadable %llu; the engine's camera cache off on %llu (worst %.5f rad); first-person fov %.1f scale %.2f used %d; mouse %s "
            "the view's thread; pose +0x%x; %.1f us each, longest %.0f", static_cast<unsigned long long>(t.views), static_cast<unsigned long long>(presents - said_presents),
            milliseconds(now - said_at) / 1000, health_name(state), static_cast<unsigned long long>(agreed), static_cast<unsigned long long>(disagreed),
            t.waits ? t.wait_ms / double(t.waits) : 0.0, static_cast<unsigned long long>(t.behind[0]), static_cast<unsigned long long>(t.behind[1]),
            static_cast<unsigned long long>(t.behind[2]), static_cast<unsigned long long>(t.behind[3]), static_cast<unsigned long long>(t.behind[4]),
            static_cast<unsigned long long>(t.behind[5]), static_cast<unsigned long long>(t.no_controller), static_cast<unsigned long long>(t.unreadable),
            static_cast<unsigned long long>(t.camera_off), t.worst_camera, last.first_person_fov, last.first_person_scale, last.first_person_used,
            !ch || !ch->thread_id ? "not observed on" : static_cast<DWORD>(ch->thread_id) == p.view_thread ? "taken on" : "taken off", p.pose_offset,
            milliseconds(static_cast<std::int64_t>(t.cost)) * 1000 / n, milliseconds(static_cast<std::int64_t>(t.longest)) * 1000);
        TurnTotals c;
        std::uint64_t paired, plain, lost;
        {
            // (each line's own ten seconds; the trust's and the images' counts are the run's)
            std::lock_guard lock(p.mutex);
            p.totals = {};
            c = p.turn;
            p.turn = {};
            paired = p.pairing.paired(); plain = p.pairing.plain(); lost = p.pairing.lost();
        }
        if (c.views) {
            std::string reasons;
            for (int i = 0; i < kReasons; ++i)
                if (c.reasons[i]) reasons += (reasons.empty() ? "" : ", ") + std::to_string(c.reasons[i]) + " " + feed_reason_text(i);
            const double turned_views = std::max<double>(1, double(c.turned)), v = double(c.views);
            say(reshade::log::level::info, "predictive view: %llu of %llu views turned, by yaw %.2f pitch %.2f degrees on average, %.2f at most; images matched to their view %llu, "
                "plain %llu, lost %llu; hands: %d parts sent turned %llu times, back %llu, %d left to themselves, the renderer had them turned %llu times and behind %llu (untouched "
                "first: %d), standing off at most %.3f cm turned, %.3f cm untouched; %.0f us each, longest %.0f", static_cast<unsigned long long>(c.turned),
                static_cast<unsigned long long>(c.views), c.yaw / turned_views / kDegree, c.pitch / turned_views / kDegree, c.largest / kDegree, static_cast<unsigned long long>(paired),
                static_cast<unsigned long long>(plain), static_cast<unsigned long long>(lost), c.components, static_cast<unsigned long long>(c.sent),
                static_cast<unsigned long long>(c.sent_back), c.other, static_cast<unsigned long long>(p.arms.followed() + p.weapon.followed()),
                static_cast<unsigned long long>(p.arms.behind() + p.weapon.behind()), p.arms.good(), c.off_turned, c.off_plain,
                milliseconds(static_cast<std::int64_t>(c.cost)) * 1000 / v, milliseconds(static_cast<std::int64_t>(c.longest)) * 1000);
            say(reshade::log::level::info, "predictive view, why (views): %.700s", reasons.c_str());
        }
        said_at = now;
        said_presents = presents;
        for (FILE* f : {views, cameras}) if (f) std::fflush(f);
    }
    p.stopping = true;
    unhook(p);
    for (FILE* f : {views, cameras, components}) if (f) std::fclose(f);
}

void on_point(frame_points::Point point, std::uint32_t frame, const Camera* camera) {
    if (point == frame_points::kReShadePresent) {
        // (not before the game shows frames: its classes are registered by then)
        if (g_presents.fetch_add(1, std::memory_order_relaxed) < 300 || (!probing() && !g_wanted) || g_hook_error.load() || g_running.load() ||
            g_started.exchange(true)) return;
        g_running = true;
        std::thread([] { run(); g_running = false; }).detach();
        return;
    }
    if (point != frame_points::kConstants || !camera || (!probing() && !g_wanted)) return;
    Probe* p = g_probe.load(std::memory_order_acquire);
    if (!p) return;
    const std::int64_t now = qpc();
    std::lock_guard lock(p->mutex);
    const Pairing::Result image = p->pairing.image(frame, *camera);
    if (g_wanted) input_feed::bind_image(frame, static_cast<input_feed::Image>(image.kind), image.update);
    if (p->stopping || p->faulted) return;
    const ViewCheck::Match m = p->check.camera(*camera);
    if (m.seq && m.verdict == Verdict::kConfirmed) {
        ++p->totals.behind[std::min(m.behind, 5)];
        p->totals.wait_ms += milliseconds(now - m.made);
        ++p->totals.waits;
    }
    if (probing()) append(p->cameras, "%u,%lld,%llu,%d,%.7f,%lld,%d,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%d,%llu\n", frame, static_cast<long long>(now), static_cast<unsigned long long>(m.seq), m.behind,
           m.off, static_cast<long long>(m.made), static_cast<int>(m.verdict), camera->fwd[0], camera->fwd[1], camera->fwd[2], camera->up[0], camera->up[1], camera->up[2],
           int(image.kind), static_cast<unsigned long long>(image.seq));
}

}  // namespace

const char* install_input_feed() { return g_hook_error.load(); }  // (the mouse: toolkit/mouse_observer.hpp, nothing more to hook)

// The engine is looked for on a thread of its own, once the game shows frames (on_point): until then, and until each check has passed,
// the view stays as it is and the panel says why.
const char* install_view_turn() {
    if (g_hook_error.load()) return g_hook_error.load();
    static_assert(int(Pairing::kPaired) == int(input_feed::Image::kPaired) && int(Pairing::kPlain) == int(input_feed::Image::kPlain) &&
                  int(Pairing::kLost) == int(input_feed::Image::kLost));
    input_feed::set_in_flight(true);
    Probe* p = g_probe.load();
    input_feed::set_view_status(p && !p->off_why.load() ? kFeedOn : kViewUnavailable);
    g_wanted = true;
    return nullptr;
}
void remove_view_turn() {
    g_wanted = false;
    input_feed::set_view_status(kViewUnavailable);
    input_feed::set_in_flight(false);
}

void start(const Description& game) {
    g_game = &game;
    char value[8]{};
    size_t size = sizeof value;
    g_probe_allowed = !(reshade::get_config_value(nullptr, "FrameWarp", game.probe_key, value, &size) && value[0] == '0');
    g_stopping = false;
    g_started = false;  // (after a stop: looked at again, once the last run has ended)
    frame_points::g_observer.store(&on_point);
}

void stop() {
    frame_points::g_observer.store(nullptr);
    g_wanted = false;
    g_stopping = true;
    if (Probe* p = g_probe.load()) {
        p->stopping = true;
        for (int i = 0; i < 6 && p->hands_turned; ++i) Sleep(10);  // (the next view sends them back)
        unhook(*p);
    }
    input_feed::set_game_play(kPlayUnknown);
    // (never joined: this can run while the process ends, when the thread cannot)
    for (int i = 0; i < 50 && g_running; ++i) Sleep(10);
}

}  // namespace fw::adapters::unreal5_view
