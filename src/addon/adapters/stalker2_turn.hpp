#pragma once
// The S.T.A.L.K.E.R. 2 view turn's rules, as plain values so the tests can run them (tests/stalker2_turn_tests.cpp); its live side is
// stalker2_view.cpp.
//
// Unreal's axes: x forward, y right, z up, centimetres; yaw grows from x towards y, pitch from the horizon up.
#include "addon/adapters/stalker2_engine.hpp"
#include "shared/input_feed.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace fw::adapters::stalker2 {

constexpr double kDegree = 3.14159265358979323846 / 180;
inline double wrapped_degrees(double a) { return a - 360 * std::floor((a + 180) / 360); }

// --- the turn: one rotation, of the view and of all that hangs on it, about the view's origin -----------------------------------------

struct Rotation { double x = 0, y = 0, z = 0, w = 1; };
inline Rotation operator*(const Rotation& a, const Rotation& b) {  // (b first, then a)
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline void rotate(const Rotation& q, const double v[3], double out[3]) {
    const double t[3] = {2 * (q.y * v[2] - q.z * v[1]), 2 * (q.z * v[0] - q.x * v[2]), 2 * (q.x * v[1] - q.y * v[0])};
    const double r[3] = {v[0] + q.w * t[0] + q.y * t[2] - q.z * t[1], v[1] + q.w * t[1] + q.z * t[0] - q.x * t[2],
                         v[2] + q.w * t[2] + q.x * t[1] - q.y * t[0]};
    std::copy(r, r + 3, out);
}
// The turn that adds yaw and pitch (radians) to a view looking along `forward`, whatever its roll: pitch about the level axis to its
// right, then yaw about the world's up.
inline Rotation turn_of(const double forward[3], double yaw, double pitch) {
    const double level = std::hypot(forward[0], forward[1]);
    Rotation p;
    if (level > 1e-6) p = {forward[1] / level * std::sin(pitch / 2), -forward[0] / level * std::sin(pitch / 2), 0, std::cos(pitch / 2)};
    return Rotation{0, 0, std::sin(yaw / 2), std::cos(yaw / 2)} * p;
}
inline EngineView turned(const EngineView& v, const Rotation& by) {
    EngineView r = v;
    rotate(by, v.right, r.right);
    rotate(by, v.up, r.up);
    rotate(by, v.forward, r.forward);
    return r;
}
// The same into FSceneViewProjectionData's rotation (its columns are the view's axes; nothing else of it changes).
inline void write_view(std::uint8_t* data, const EngineView& v) {
    double r[4][4];
    std::memcpy(r, data + kDataRotation, sizeof r);
    for (int i = 0; i < 3; ++i) { r[i][0] = v.right[i]; r[i][1] = v.up[i]; r[i][2] = v.forward[i]; }
    std::memcpy(data + kDataRotation, r, sizeof r);
}
// A component's place turned with the view.
inline Pose turned(const Pose& p, const double origin[3], const Rotation& by) {
    Pose r = p;
    const double d[3] = {p.t[0] - origin[0], p.t[1] - origin[1], p.t[2] - origin[2]};
    rotate(by, d, r.t);
    for (int i = 0; i < 3; ++i) r.t[i] += origin[i];
    const Rotation q = by * Rotation{p.q[0], p.q[1], p.q[2], p.q[3]};
    const double n = 1 / std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    r.q[0] = q.x * n; r.q[1] = q.y * n; r.q[2] = q.z * n; r.q[3] = q.w * n;
    return r;
}
inline ViewAxes axes_of(const EngineView& v) {
    ViewAxes a{};
    for (int i = 0; i < 3; ++i) { a.right[i] = float(v.right[i]); a.up[i] = float(v.up[i]); a.fwd[i] = float(v.forward[i]); }
    return a;
}

// --- the prediction ------------------------------------------------------------------------------------------------------------------

// Radians of aim per count, one axis, from the engine itself: the change of the aim over the counts it took in the same view. The game
// turns by an exact number per count (no smoothing), so two measurements that agree are the gain, and one that does not is either
// something else moving the aim (recoil) or a new gain on its way (a scope): the old one is kept for that one view, then none until two
// agree again. Counts that move nothing: the game is not listening (a menu) - none, until one moves it as measured.
class ExactGain {
public:
    static constexpr double kSame = 0.03;   // of the gain
    static constexpr long kCounts = 2;
    static constexpr double kStill = 1e-7;  // rad
    void add(long counts, double angle) {
        if (std::labs(counts) < kCounts) return;
        if (std::fabs(angle) < kStill) { listening_ = false; last_ = 0; return; }
        const double now = angle / double(counts), before = last_;
        last_ = now;
        if (same(now, gain_)) { odd_ = 0; listening_ = true; gain_ = now; return; }
        if (same(now, before)) { odd_ = 0; listening_ = true; gain_ = now; return; }
        ++odd_;
    }
    double gain() const { return listening_ && odd_ < 2 ? gain_ : 0.0; }  // 0: none now
    bool listening() const { return listening_; }
    void reset() { *this = {}; }

private:
    static bool same(double a, double b) { return b != 0 && std::fabs(a - b) <= kSame * std::fabs(b); }
    double gain_ = 0, last_ = 0;
    int odd_ = 0;
    bool listening_ = false;
};

// The pitch the aim has and the camera not yet: the camera shows the aim's pitch of the view before (nearly always), or this one's.
// Whatever else holds them apart - sway, recoil - is left as it is. Degrees in, radians out.
inline double pending_pitch(double camera, double aim, double aim_before) {
    const double change = wrapped_degrees(aim - aim_before);
    return std::fabs(wrapped_degrees(camera - aim_before)) < std::fabs(wrapped_degrees(camera - aim)) ? change * kDegree : 0.0;
}

// When the mouse was last read into a view's aim (qpc). The game reads all there is a few milliseconds before each view. With the mouse
// still nothing says when: then as long before the view as it usually was. (The view before, all that is certain, is a whole frame off:
// walking without turning was shown twice as unevenly - E056.)
class AimTime {
public:
    std::int64_t of(std::int64_t view, std::int64_t view_before, std::int64_t mouse) {
        if (mouse > view_before && mouse <= view) {
            const double wait = double(view - mouse);
            wait_ = wait_ ? wait_ + 0.1 * (wait - wait_) : wait;
            return mouse;
        }
        return std::max(view_before, view - std::int64_t(wait_));
    }

private:
    double wait_ = 0;
};

// The counts made and not yet taken by the game: all the presenter knows of (PredictFeed::raw) less all the game took, since both last
// rested. The presenter's are often Windows' merged reports, some milliseconds behind: then it knows of fewer than were taken, and
// nothing is claimed. Never more than was reported since shortly before the game's read.
class Ledger {
public:
    static constexpr double kRest = 0.05, kMerged = 0.012;  // s
    void taken(std::int64_t qpc, long dx, long dy) { sum_[0] -= dx; sum_[1] -= dy; taken_qpc_ = qpc; }
    void unread(const PredictFeed& f, std::int64_t now, std::int64_t read, std::int64_t freq, double out[2]) {
        const LONG64 n = f.raw_count;
        if (n < seen_ || n - seen_ > PredictFeed::kRing / 2) { seen_ = n; settled_ = false; }
        for (; seen_ < n; ++seen_) {
            const MouseEvent& e = f.raw[seen_ % PredictFeed::kRing];
            sum_[0] += e.dx; sum_[1] += e.dy;
        }
        const std::int64_t made = n > 0 ? f.raw[(n - 1) % PredictFeed::kRing].qpc : 0;
        if (now - std::max(made, taken_qpc_) > std::int64_t(kRest * double(freq))) { sum_[0] = sum_[1] = 0; settled_ = true; }
        double most[2] = {}, least[2] = {}, after[2] = {};
        const std::int64_t from = read - std::int64_t(kMerged * double(freq));
        for (LONG64 i = n - 1; i >= std::max<LONG64>(0, n - PredictFeed::kRing); --i) {
            const MouseEvent& e = f.raw[i % PredictFeed::kRing];
            if (e.qpc <= from) break;
            const double d[2] = {double(e.dx), double(e.dy)};
            for (int a = 0; a < 2; ++a) {
                (d[a] > 0 ? most : least)[a] += d[a];
                if (e.qpc > read) after[a] += d[a];
            }
        }
        for (int a = 0; a < 2; ++a) out[a] = settled_ ? std::clamp(sum_[a], least[a], most[a]) : after[a];
    }

private:
    double sum_[2] = {};
    std::int64_t taken_qpc_ = 0;
    LONG64 seen_ = 0;
    bool settled_ = false;
};

// --- which image shows which view ----------------------------------------------------------------------------------------------------

// The game makes a view, and Streamline hears of the image some views later, with a number of its own. Both count on by one, so the
// difference is fixed until something is left out: it says which view the image must be, and the image's camera must agree. After a jump
// the camera alone may say it, where only one view agrees. Never the likeliest: an image that could be a turned view and is not surely
// one is lost (not to be shown as if the camera were known), and nothing is turned until the images have been told apart again.
class Pairing {
public:
    static constexpr int kKept = 32, kNeed = 10, kBehind = 8;  // (an image is at most this many views late)
    enum Kind { kPaired, kPlain, kLost };  // kPlain: not told which, but none it can be was turned
    struct Result { Kind kind = kPlain; std::uint64_t seq = 0; CameraUpdate update{}; };

    // rendered: as handed to the renderer (turned); seq counts on by one.
    void add(const EngineView& rendered, const CameraUpdate& update) {
        views_[rendered.seq % kKept] = {rendered, update};
        newest_ = rendered.seq;
        if (!first_) first_ = newest_;
    }
    // A view passed on unread: no image can be told to be it, and the count stays in step.
    void skip(std::uint64_t seq) {
        views_[seq % kKept] = {};
        newest_ = seq;
        if (!first_) first_ = seq;
    }
    Result image(std::uint64_t frame, const Camera& c) {
        if (have_ && frame == frame_) return result_;  // (told again: the same image)
        have_ = true;
        frame_ = frame;
        result_ = find(frame, c);
        return result_;
    }
    bool ready() const { return streak_ >= kNeed; }
    void restart() { streak_ = 0; }
    std::uint64_t paired() const { return paired_; }
    std::uint64_t plain() const { return plain_; }
    std::uint64_t lost() const { return lost_; }

private:
    struct Entry { EngineView view; CameraUpdate update{}; };
    static bool was_turned(const Entry& e) { return view_mode(e.update.active); }
    static bool agrees(const Entry& e, const Camera& c) {
        return e.view.seq && std::max(angle_between(e.view.forward, c.fwd), angle_between(e.view.up, c.up)) <= ViewCheck::kAgree;
    }
    Result find(std::uint64_t frame, const Camera& c) {
        const std::uint64_t oldest = std::max({first_, newest_ > kBehind ? newest_ - kBehind : 1, last_ + 1});
        int agreeing = 0;
        std::uint64_t only = 0;
        bool turned_agrees = false, turned_any = false;
        if (newest_)
            for (std::uint64_t s = oldest; s <= newest_; ++s) {
                const Entry& e = views_[s % kKept];
                turned_any |= was_turned(e);
                if (!agrees(e, c)) continue;
                ++agreeing;
                only = s;
                turned_agrees |= was_turned(e);
            }
        const std::uint64_t expected = frame - offset_;
        if (known_ && newest_ && expected >= oldest && expected <= newest_ && agrees(views_[expected % kKept], c)) {
            ++streak_;
            return pair(expected);
        }
        streak_ = 0;
        if (agreeing == 1) {
            offset_ = frame - only;
            known_ = true;
            return pair(only);
        }
        known_ = false;
        if (agreeing ? turned_agrees : turned_any) { ++lost_; return {kLost}; }
        ++plain_;
        return {kPlain};
    }
    Result pair(std::uint64_t s) {
        last_ = s;
        ++paired_;
        return {kPaired, s, views_[s % kKept].update};
    }
    std::array<Entry, kKept> views_{};
    std::uint64_t newest_ = 0, first_ = 0, last_ = 0, offset_ = 0, frame_ = 0, paired_ = 0, plain_ = 0, lost_ = 0;
    int streak_ = 0;
    bool known_ = false, have_ = false;
    Result result_;
};

// --- whether the hands' turn reaches the renderer ------------------------------------------------------------------------------------

// The renderer's own copy of a component's place (a matrix, kept somewhere in its scene proxy) against the places the engine had at the
// last views, as sent. It must hold one of those: untouched first, over kNeed views in which the place changed, before anything is
// turned; then the turned one. Holding the untouched place of a view that was turned means the hands stayed behind.
class SceneCheck {
public:
    static constexpr int kKept = 8, kBack = 5, kNeed = 30, kBad = 8;
    enum Held { kNothing, kSent, kBehind, kOther };
    static bool holds(const double m[4][4], const Pose& p) {
        const Rotation q{p.q[0], p.q[1], p.q[2], p.q[3]};
        for (int i = 0; i < 3; ++i) {
            if (!(std::fabs(m[3][i] - p.t[i]) <= 1e-4)) return false;
            double axis[3] = {};
            axis[i] = p.s[i];
            rotate(q, axis, axis);
            for (int k = 0; k < 3; ++k) if (!(std::fabs(m[i][k] - axis[k]) <= 1e-6 * std::max(1.0, std::fabs(p.s[i])))) return false;
        }
        return std::fabs(m[3][3] - 1) < 1e-9;
    }
    void sent(const void* component, std::uint64_t seq, const Pose& plain, const Pose& as_sent, bool was_turned) {
        rows_[seq % kKept] = {component, seq, plain, as_sent, was_turned};
    }
    // At view `seq`, before sent(): what the renderer holds now.
    Held look(const void* component, std::uint64_t seq, const double m[4][4]) {
        Held held = kNothing;
        held_seq_ = 0;
        bool any = false, moved = false, turned_lately = false;
        const Row* last = nullptr;
        for (int k = 1; k <= kBack && std::uint64_t(k) < seq; ++k) {
            const Row& r = rows_[(seq - k) % kKept];
            if (r.component != component || r.seq != seq - k) break;
            any = true;
            turned_lately |= r.turned;
            if (last && std::memcmp(&last->sent, &r.sent, sizeof(Pose))) moved = true;
            last = &r;
            if (held == kNothing && holds(m, r.sent)) { held = kSent; held_seq_ = r.seq; }
        }
        if (!any) return kNothing;
        if (held == kNothing) {
            held = kOther;
            for (int k = 1; k <= kBack && std::uint64_t(k) < seq; ++k) {
                const Row& r = rows_[(seq - k) % kKept];
                if (r.component != component || r.seq != seq - k) break;
                if (r.turned && holds(m, r.plain)) { held = kBehind; held_seq_ = r.seq; }
            }
        }
        if (!moved) return held;  // (all the same place: says nothing)
        if (held == kSent) { ++good_; bad_ = std::max(0, bad_ - 1); }
        else if (turned_lately) bad_ += 1;
        else if (!failed()) good_ /= 2;
        if (held == kBehind) ++behind_;
        if (held == kSent && turned_lately) ++followed_;
        return held;
    }
    bool ready() const { return good_ >= kNeed && !failed(); }
    bool failed() const { return bad_ >= kBad || failed_; }
    void latch() { failed_ |= bad_ >= kBad; }
    std::uint64_t followed() const { return followed_; }
    std::uint64_t behind() const { return behind_; }
    const Pose& plain(std::uint64_t seq) const { return rows_[seq % kKept].plain; }
    std::uint64_t held_seq() const { return held_seq_; }  // (look's: the view whose place it is, 0: none)
    int good() const { return good_; }

private:
    struct Row { const void* component = nullptr; std::uint64_t seq = 0; Pose plain{}, sent{}; bool turned = false; };
    Row rows_[kKept];
    int good_ = 0, bad_ = 0;
    bool failed_ = false;
    std::uint64_t followed_ = 0, behind_ = 0, held_seq_ = 0;
};
// Where a scene proxy keeps that matrix (0: not in there now).
inline std::uint32_t find_scene_matrix(const std::uint8_t* proxy, std::uint32_t from, std::uint32_t size, const Pose& p) {
    for (std::uint32_t o = from; o + 128 <= size; o += 8) {
        double m[4][4];
        std::memcpy(m, proxy + o, sizeof m);
        if (SceneCheck::holds(m, p)) return o;
    }
    return 0;
}

// Whether the player is in play (E062, Shared::game_play). The main menu and the first loading screen lie over a hidden world whose camera
// follows the mouse, with a player that has no body; the next loading screen, the menus in play and cutscenes have one, and an aim that
// stays where it is while the mouse moves. A controller's stick turns the aim without counts: in play once it has done so for a while. (9 recorded sessions: every menu told, no view that was turned taken for one)
class PlayCheck {
public:
    // One view: whether the player has a body near the camera, its aim's yaw (degrees), the sideways counts the game took since the view before.
    bool add(bool body, double yaw, long counts, std::int64_t now, std::int64_t freq) {
        const bool turned = seen_ && std::fabs(wrapped_degrees(yaw - yaw_)) > 1e-4;
        yaw_ = yaw;
        seen_ = true;
        if (!body) { play_ = false; ignored_ = 0; alone_ = 0; return play_; }
        const long moved = std::labs(counts), lately = moved + before_[0] + before_[1];  // (the aim may follow a view or two later)
        before_[1] = before_[0];
        before_[0] = moved;
        if (!ignored_) since_ = now;
        ignored_ += moved;
        if (turned) {
            alone_ = lately ? 0 : alone_ + 1;
            if (lately >= 3 || alone_ >= 12) play_ = true;
            ignored_ = 0;
            still_ = 0;
        } else if (++still_ > 3) alone_ = 0;
        if (!turned && ignored_ > 40 && double(now - since_) > 0.15 * double(freq)) play_ = false;
        return play_;
    }
    void reset() { *this = PlayCheck(); }

private:
    bool play_ = false, seen_ = false;
    double yaw_ = 0;
    long ignored_ = 0, before_[2]{};  // counts the aim has not followed; those of the two views before
    int alone_ = 0, still_ = 0;  // views it turned in without any; and stood still in
    std::int64_t since_ = 0;
};

}  // namespace fw::adapters::stalker2
