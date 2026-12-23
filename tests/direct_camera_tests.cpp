// E030, the direct camera end to end without a game: the block the add-on sends (shared/direct_camera.hpp), the add-on's pairing of the
// engine's frames with presents and its decision to let the camera search sit out (addon/direct_camera.hpp Source), the presenter's gate
// that proves it against measured motion (presenter/direct_camera_gate.hpp), and what the presenter makes of it (CameraEstimator::follow):
// synthetic engine cameras - turns about every axis, moves, a zoom, jitter, standard and reversed depth - whose clip_to_prev_clip must
// carry each point of the picture to where the engine's own previous camera saw it. And every way it must fail closed.
#include "addon/direct_camera.hpp"
#include "presenter/camera_estimator.hpp"
#include "presenter/direct_camera_gate.hpp"
#include "presenter/pose.hpp"
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using namespace fw;
namespace dc = fw::direct_camera;
static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

namespace {

constexpr double kPi = 3.14159265358979, kW = 1920, kH = 1080;

struct V { double x, y, z; };
V add(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V mul(V a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// An engine camera: yaw about world up (+y), pitch, roll about its forward; X-Ray's conventions (left-handed, row vectors).
struct Pose {
    double yaw = 0, pitch = 0, roll = 0;
    V pos{0, 0, 0};
    V fwd() const { return {std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw)}; }
    V flat_right() const { const V f = fwd(); const V r{f.z, 0, -f.x}; return mul(r, 1 / std::sqrt(dot(r, r))); }  // (world up x forward)
    V flat_up() const { const V f = fwd(), r = flat_right(); return {f.y * r.z - f.z * r.y, f.z * r.x - f.x * r.z, f.x * r.y - f.y * r.x}; }  // (forward x right)
    V right() const { return add(mul(flat_right(), std::cos(roll)), mul(flat_up(), std::sin(roll))); }
    V up() const { return add(mul(flat_up(), std::cos(roll)), mul(flat_right(), -std::sin(roll))); }
};

dc::M4 view_of(const Pose& p) {
    const V axes[3] = {p.right(), p.up(), p.fwd()};
    dc::M4 v{};
    for (int c = 0; c < 3; ++c) {
        v.m[0 * 4 + c] = float(axes[c].x); v.m[1 * 4 + c] = float(axes[c].y); v.m[2 * 4 + c] = float(axes[c].z);
        v.m[3 * 4 + c] = float(-dot(axes[c], p.pos));
    }
    v.m[15] = 1;
    return v;
}
dc::M4 projection_of(double fov, bool standard, double jx = 0, double jy = 0, double n = 0.2, double f = 1000) {
    dc::M4 p{};
    const double sy = 1 / std::tan(fov / 2), sx = sy * kH / kW;
    p.m[0] = float(sx); p.m[5] = float(sy);
    p.m[8] = float(jx); p.m[9] = float(jy);
    p.m[11] = 1;
    if (standard) { p.m[10] = float(f / (f - n)); p.m[14] = float(-n * f / (f - n)); }
    else { p.m[10] = float(-n / (f - n)); p.m[14] = float(n * f / (f - n)); }
    return p;
}
void pos_of(const Pose& p, float out[3]) { out[0] = float(p.pos.x); out[1] = float(p.pos.y); out[2] = float(p.pos.z); }

dc::Capture capture(const Pose& p, double fov, bool standard = true, double jx = 0, double jy = 0) {
    dc::Capture c;
    c.reason = dc::kOk;
    c.view = c.game_view = view_of(p);
    c.projection = projection_of(fov, standard, jx, jy);
    pos_of(p, c.pos);
    return c;
}

// A world point through an engine camera: NDC x, y and the depth as stored; false behind it.
bool through(const dc::M4& view, const dc::M4& proj, V w, double& x, double& y, double& d) {
    double v[4] = {w.x, w.y, w.z, 1}, cv[4]{}, cc[4]{};
    for (int j = 0; j < 4; ++j) for (int k = 0; k < 4; ++k) cv[j] += v[k] * view.m[k * 4 + j];
    for (int j = 0; j < 4; ++j) for (int k = 0; k < 4; ++k) cc[j] += cv[k] * proj.m[k * 4 + j];
    if (cc[3] <= 1e-6) return false;
    x = cc[0] / cc[3]; y = cc[1] / cc[3]; d = cc[2] / cc[3];
    return true;
}
dc::M4 without_jitter(dc::M4 p) { p.m[8] = p.m[9] = 0; return p; }

// The frame's measured motion (what the game's vectors say, jitter-free) as the presenter samples it: pixels, motion to the previous frame,
// depth as near / distance (the presenter's p.depth). extra_yaw: a scene that moved otherwise than the camera says (a wrong camera).
std::vector<CameraSearch::Point> measured(const Pose& now, const Pose& before, double fov_now, double fov_before, bool standard, std::mt19937& rng,
                                         double extra_yaw = 0) {
    Pose truth_before = before;
    truth_before.yaw += extra_yaw;
    const dc::M4 vn = view_of(now), pn = projection_of(fov_now, standard), vb = view_of(truth_before), pb = projection_of(fov_before, standard);
    std::uniform_real_distribution<double> u(-0.95, 0.95), z(1.5, 80.0);
    std::vector<CameraSearch::Point> pts;
    const double sy = 1 / std::tan(fov_now / 2), sx = sy * kH / kW;
    while (pts.size() < 450) {
        const double nx = u(rng), ny = u(rng), dist = z(rng);
        const V world = add(now.pos, add(mul(now.right(), nx * dist / sx), add(mul(now.up(), ny * dist / sy), mul(now.fwd(), dist))));
        double x0, y0, d0, x1, y1, d1;
        if (!through(vn, pn, world, x0, y0, d0) || !through(vb, pb, world, x1, y1, d1)) continue;
        CameraSearch::Point p;
        p.x = float((x0 + 1) * 0.5 * kW); p.y = float((1 - y0) * 0.5 * kH);
        p.mx = float((x1 - x0) * 0.5 * kW); p.my = float(-(y1 - y0) * 0.5 * kH);
        p.depth = float(standard ? 1.0 - d0 : d0);
        pts.push_back(p);
    }
    return pts;
}

dc::Frame frame_from(const Pose& now, const Pose& before, double fov_now, double fov_before, bool standard = true, double jx = 0, double jy = 0) {
    dc::Frame f;
    f.seq = 8; f.prev_seq = 7;
    f.flags = dc::kHasPrevious;
    f.view = f.game_view = view_of(now);
    f.projection = projection_of(fov_now, standard, jx, jy);
    f.prev_view = view_of(before);
    f.prev_projection = projection_of(fov_before, standard, -jx, -jy);
    pos_of(now, f.pos);
    pos_of(before, f.prev_pos);
    return f;
}

std::vector<MatrixCandidate> block_of(const dc::Frame& f, int search_values = 3) {
    std::vector<MatrixCandidate> v(dc::kEntries);
    dc::encode(f, v.data());
    for (int i = 0; i < search_values; ++i) { MatrixCandidate c{}; c.key = 0x1234u + i; c.flags = 1; c.m[0] = float(i); v.push_back(c); }
    return v;
}

}  // namespace

// The block: whole, in order, exactly as sent; what the camera search sees after it untouched; anything else refused.
static void test_block() {
    const Pose now{0.3, -0.1, 0.02, {120.5, 3.25, -40.0}}, before{0.28, -0.11, 0.02, {120.4, 3.25, -40.1}};
    dc::Frame f = frame_from(now, before, 1.2, 1.2);
    f.seq = 0x1'0000'0002ull; f.prev_seq = 0x1'0000'0001ull; f.flags |= dc::kTurned | dc::kSearchSkipped;
    const auto v = block_of(f);
    EXPECT(dc::leading(v.data(), std::uint32_t(v.size())) == dc::kEntries, "the block leads the values");
    dc::Frame g;
    EXPECT(dc::decode(v.data(), std::uint32_t(v.size()), g), "decoded");
    EXPECT(g.seq == f.seq && g.prev_seq == f.prev_seq && g.flags == f.flags, "the header round-trips (64-bit counts)");
    EXPECT(std::memcmp(&g.view, &f.view, sizeof f.view) == 0 && std::memcmp(&g.prev_projection, &f.prev_projection, sizeof f.prev_projection) == 0 &&
           std::memcmp(&g.game_view, &f.game_view, sizeof f.game_view) == 0 && g.pos[0] == f.pos[0] && g.prev_pos[2] == f.prev_pos[2], "the matrices round-trip");
    EXPECT(v[dc::kEntries].key == 0x1234u && v[dc::kEntries].flags == 1, "the search's values follow, as they were");
    // (another game, or the add-on sending none: nothing leads, nothing is taken off)
    std::vector<MatrixCandidate> plain(v.begin() + dc::kEntries, v.end());
    EXPECT(dc::leading(plain.data(), std::uint32_t(plain.size())) == 0 && !dc::decode(plain.data(), std::uint32_t(plain.size()), g), "no block: nothing taken off");
    auto broken = v;
    broken[0].m[0] = 1.0f;  // (magic)
    EXPECT(!dc::decode(broken.data(), std::uint32_t(broken.size()), g), "a wrong magic refused");
    broken = v;
    broken[2].key ^= 1;
    EXPECT(!dc::decode(broken.data(), std::uint32_t(broken.size()), g), "entries out of order refused");
    EXPECT(!dc::decode(v.data(), dc::kEntries - 1, g), "a block cut short refused");
    broken = v;
    broken[dc::kEntries].flags |= dc::kEntryFlag;  // (a seventh entry: not this layout)
    EXPECT(!dc::decode(broken.data(), std::uint32_t(broken.size()), g), "a block of another length refused");
}

static void test_projection() {
    dc::Projection p;
    EXPECT(dc::projection_of(projection_of(1.2, true), p) == dc::kOk && p.standard && std::fabs(p.fov - 1.2) < 1e-6 &&
           std::fabs(p.plane - 0.2 * 1000 / 999.8) < 1e-5 && std::fabs(p.sx / p.sy - kH / kW) < 1e-6, "standard depth: fov, near plane, aspect");
    EXPECT(dc::projection_of(projection_of(0.9, false), p) == dc::kOk && !p.standard && std::fabs(p.fov - 0.9) < 1e-6, "reversed depth");
    EXPECT(dc::projection_of(projection_of(1.2, true, 1.0 / 1920, -1.0 / 1080), p) == dc::kOk, "a jittered projection");
    EXPECT(dc::projection_of(projection_of(1.2, true, 0.5, 0), p) == dc::kProjection, "an off-centre beyond any jitter refused");
    dc::M4 bad = projection_of(1.2, true);
    bad.m[1] = 0.1f;  // (skew)
    EXPECT(dc::projection_of(bad, p) == dc::kProjection, "skew refused");
    bad = projection_of(1.2, true);
    bad.m[15] = 1;  // (orthographic-ish: w not the distance alone)
    EXPECT(dc::projection_of(bad, p) == dc::kProjection, "w beyond the distance refused");
    bad = projection_of(1.2, true);
    bad.m[10] = 0.5f;
    EXPECT(dc::projection_of(bad, p) == dc::kDepth, "a depth that goes to neither 0 nor 1 refused");
    bad = projection_of(1.2, true);
    bad.m[5] = NAN;
    EXPECT(dc::projection_of(bad, p) == dc::kNotFinite, "not finite refused");
}

static void test_view_checks() {
    const Pose a{0.7, 0.2, 0.1, {10, 2, 30}};
    float pos[3];
    pos_of(a, pos);
    EXPECT(dc::check_view(view_of(a), pos) == dc::kOk, "a camera's view");
    float off[3] = {pos[0] + 0.5f, pos[1], pos[2]};
    EXPECT(dc::check_view(view_of(a), off) == dc::kPosition, "a position that is not the view's refused");
    dc::M4 mirrored = view_of(a);
    for (int k = 0; k < 3; ++k) mirrored.m[k * 4] = -mirrored.m[k * 4];  // (right flipped: a mirror)
    EXPECT(dc::check_view(mirrored, nullptr) == dc::kView, "a mirrored view refused");
    dc::M4 scaled = view_of(a);
    for (int k = 0; k < 3; ++k) scaled.m[k * 4 + 1] *= 1.01f;
    EXPECT(dc::check_view(scaled, nullptr) == dc::kView, "a view that is not a rotation refused");
}

// The motion against the camera search's own reading of the same two full transforms (CameraSearch::motion_of, the found camera's path),
// and against the truth: turns about every axis, a move, a zoom, jitter.
static void test_motion() {
    struct Case { const char* name; Pose now, before; double fov_now, fov_before; bool standard; double jx, jy; };
    const Case cases[] = {
        {"yaw", {0.31, 0, 0, {100, 2, 50}}, {0.30, 0, 0, {100, 2, 50}}, 1.2, 1.2, true, 0, 0},
        {"pitch and move", {-1.0, 0.25, 0, {100, 2, 50}}, {-1.0, 0.22, 0, {99.9, 2.0, 49.95}}, 1.1, 1.1, true, 0.0005, -0.0003},
        {"roll (a lean)", {2.0, 0.1, 0.12, {-300, 15, 800}}, {2.0, 0.1, 0.08, {-300.05, 15, 800}}, 1.2, 1.2, true, 0, 0},
        {"all, reversed depth", {0.5, -0.3, 0.05, {12, 1, -7}}, {0.48, -0.31, 0.04, {12.1, 1.02, -7.05}}, 1.0, 1.0, false, 0.0004, 0.0004},
        {"zoom (aiming down sights)", {0.5, 0.0, 0, {12, 1, -7}}, {0.5, 0.0, 0, {12, 1, -7}}, 0.6, 0.8, true, 0, 0},
    };
    for (const Case& c : cases) {
        const dc::Frame f = frame_from(c.now, c.before, c.fov_now, c.fov_before, c.standard, c.jx, c.jy);
        dc::Motion m;
        EXPECT(dc::motion(f, m) == dc::kOk, "%s: followed", c.name);
        EXPECT(std::fabs(m.fov - c.fov_now) < 1e-5 && std::fabs(m.prev_fov - c.fov_before) < 1e-5 && m.now.standard == c.standard, "%s: fields of view, depth", c.name);
        // (the truth: the previous camera's axes, by this one's; the move in the previous camera's axes, in near planes)
        const V bn[3] = {c.now.right(), c.now.up(), c.now.fwd()}, bp[3] = {c.before.right(), c.before.up(), c.before.fwd()};
        double worst = 0;
        for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) worst = std::fmax(worst, std::fabs(m.turn[i][j] - dot(bp[i], bn[j])));
        const V moved = add(c.now.pos, mul(c.before.pos, -1));
        for (int i = 0; i < 3; ++i) worst = std::fmax(worst, std::fabs(m.move[i] - dot(bp[i], moved) / m.now.plane) * m.now.plane);
        EXPECT(worst < 2e-4, "%s: turn and move as made (off by %g)", c.name, worst);
        // (the search's reading of the full transforms - stored as the engine stores them: in columns to it; standard depth "turned")
        const int form = 1 | (c.standard ? 2 : 0);
        const dc::M4 fn = dc::full(f.view, f.projection), fb = dc::full(f.prev_view, f.prev_projection);
        CameraSearch::Matrix a, b;
        std::copy(fn.m, fn.m + 16, a.begin());
        std::copy(fb.m, fb.m + 16, b.begin());
        CameraSearch::Motion s;
        EXPECT(CameraSearch::motion_of(form, a, b, s), "%s: the search reads it as a camera", c.name);
        double apart = std::fabs(s.fov - m.fov);
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) apart = std::fmax(apart, std::fabs(s.turn[i][j] - m.turn[i][j]));
            apart = std::fmax(apart, std::fabs(s.move[i] - m.move[i]) / std::fmax(1.0, std::fabs(m.move[i])));
        }
        EXPECT(apart < 5e-3, "%s: the same motion as the camera search finds in it (off by %g)", c.name, apart);
    }
}

// What does not hold goes the generic way.
static void test_motion_refusals() {
    const Pose now{0.3, 0, 0, {100, 2, 50}}, before{0.29, 0, 0, {100, 2, 50}};
    dc::Motion m;
    dc::Frame f = frame_from(now, before, 1.2, 1.2);
    f.flags &= ~dc::kHasPrevious;
    EXPECT(dc::motion(f, m) == dc::kNoPrevious, "no previous frame");
    f = frame_from(now, before, 1.2, 1.2);
    f.prev_seq = 5;
    EXPECT(dc::motion(f, m) == dc::kNoPrevious, "a previous frame that is not the one before");
    f = frame_from(now, before, 1.2, 1.2);
    f.flags |= dc::kCut;
    EXPECT(dc::motion(f, m) == dc::kCutFrame && std::fabs(m.now.fov - 1.2) < 1e-6, "a cut (its own camera still known)");
    f = frame_from(now, Pose{0.3 + 2.0, 0, 0, {100, 2, 50}}, 1.2, 1.2);
    EXPECT(dc::motion(f, m) == dc::kCutFrame, "a turn no frame makes is a cut");
    f = frame_from(now, before, 1.2, 1.2);
    f.prev_projection = projection_of(1.2, false);
    EXPECT(dc::motion(f, m) == dc::kCutFrame, "the depth convention changed between the frames");
    f = frame_from(now, before, 1.2, 1.2);
    f.game_view = view_of(Pose{0.35, 0, 0, {100, 2, 50}});
    EXPECT(dc::motion(f, m) == dc::kView, "a game view that is not the rendered one, the view not turned");
    f.flags |= dc::kTurned;
    EXPECT(dc::motion(f, m) == dc::kOk, "...which a turned view has (the predictive view)");
    f.game_view = view_of(Pose{0.35, 0, 0, {101, 2, 50}});
    EXPECT(dc::motion(f, m) == dc::kPosition, "the game's pose stands where the rendered one does");
    f = frame_from(now, before, 1.2, 1.2);
    f.view.m[13] = NAN;
    EXPECT(dc::motion(f, m) == dc::kNotFinite, "not finite");
}

// The add-on's pairing: one capture per engine frame, one present per capture, inside the frame.
static void test_source() {
    dc::Source src;
    MatrixCandidate out[dc::kEntries + 4];
    Pose p{0.1, 0, 0, {50, 1, 50}};
    auto take = [&](bool allowed = true, long verdict = kDirectChecking, bool searched = true) { return src.take(out, dc::kEntries + 4, allowed, verdict, searched); };
    EXPECT(take().reason == dc::kUnavailable && take().count == 0, "nothing captured yet");
    src.begin(capture(p, 1.2));
    auto t = take();
    EXPECT(t.reason == dc::kOk && t.count == dc::kEntries, "a capture, presented inside its frame");
    dc::Frame f;
    EXPECT(dc::decode(out, t.count, f) && !(f.flags & dc::kHasPrevious) && f.seq == 1, "the first frame has no previous one");
    src.end();
    p.yaw += 0.01;
    src.begin(capture(p, 1.2));
    t = take();
    EXPECT(t.reason == dc::kOk && dc::decode(out, t.count, f) && (f.flags & dc::kHasPrevious) && f.prev_seq == 1 && f.seq == 2, "the next frame carries the one before");
    dc::Motion m;
    EXPECT(dc::motion(f, m) == dc::kOk && std::fabs(m.angle - 0.01) < 1e-4, "...and its motion");
    EXPECT(take().reason == dc::kDuplicate, "a second present with no new frame sends nothing");
    src.end();
    src.begin(capture(p, 1.2));
    src.end();
    EXPECT(take().reason == dc::kOutsideFrame, "a present outside the engine's frame sends nothing");
    src.begin(capture(p, 1.2));
    src.end();
    src.begin(capture(p, 1.2));
    EXPECT(take().reason == dc::kUnpresented, "a frame rendered and never presented: which one this present shows is not known");
    src.end();
    src.begin(capture(p, 1.2));
    EXPECT(take(false).reason == dc::kOff, "switched off: nothing sent");
    src.end();
    dc::Capture bad;
    bad.reason = dc::kLayout;
    src.begin(bad);
    EXPECT(take().reason == dc::kLayout, "a capture that says why not");
    src.end();
    src.begin(capture(p, 1.2));
    t = take();
    EXPECT(t.reason == dc::kOk && dc::decode(out, t.count, f) && !(f.flags & dc::kHasPrevious), "after a frame without a camera, no previous one");
    src.end();
    // (a cut: sent, its previous left out)
    p.pos.x += 50;
    dc::Capture cut = capture(p, 1.2);
    cut.cut = true;
    src.begin(cut);
    t = take();
    EXPECT(t.reason == dc::kOk && dc::decode(out, t.count, f) && (f.flags & dc::kCut) && !(f.flags & dc::kHasPrevious), "a cut is sent as one");
    src.end();
    // (the search sits out the next frame only once proven, after kSteadyBeforePause frames in a row with a previous one)
    int paused_after = 0;
    for (int i = 1; i <= 6; ++i) {
        p.yaw += 0.01;
        src.begin(capture(p, 1.2));
        t = take(true, kDirectProven);
        src.end();
        if (t.pause_search && !paused_after) paused_after = i;
    }
    EXPECT(paused_after == dc::Source::kSteadyBeforePause, "the search paused after %d steady frames (got %d)", dc::Source::kSteadyBeforePause, paused_after);
    p.yaw += 0.01;
    src.begin(capture(p, 1.2));
    t = take(true, kDirectChecking);
    src.end();
    EXPECT(t.reason == dc::kOk && !t.pause_search, "not proven (or proven no more): the search runs");
    p.yaw += 0.01;
    src.begin(capture(p, 1.2));
    t = take(true, kDirectProven, false);
    src.end();
    EXPECT(dc::decode(out, t.count, f) && (f.flags & dc::kSearchSkipped), "a frame the search sat out says so");
    src.begin(bad);
    t = take(true, kDirectProven);
    src.end();
    EXPECT(t.reason == dc::kLayout && !t.pause_search, "a frame without a camera: the search comes back for the next");
    EXPECT(src.captured() + 2 == src.seq(), "every capture that held counted (%llu of %llu frames)", static_cast<unsigned long long>(src.captured()),
           static_cast<unsigned long long>(src.seq()));
    std::uint64_t total = 0;
    for (std::uint32_t r = 0; r < dc::kReasonCount; ++r) total += src.by_reason(r);
    EXPECT(total == src.fallback() && src.sent() == 12 && src.fallback() == 8, "every present counted once: %llu sent, %llu not",
           static_cast<unsigned long long>(src.sent()), static_cast<unsigned long long>(src.fallback()));
}

// The presenter's gate: proven on moving frames that agree, followed without samples once proven (checked on one frame in a few), rejected
// when it disagrees, checked again later; mismatches fail closed.
static void test_gate() {
    std::mt19937 rng(7);
    DirectCameraGate gate;
    Pose before{0.2, 0.05, 0, {200, 3, -100}};
    std::uint32_t reason = 0;
    int used_unjudged = 0;
    for (int i = 0; i < DirectCameraGate::kProveFrames + 5; ++i) {
        Pose now = before;
        now.yaw += 0.02; now.pitch += 0.004; now.pos = add(now.pos, {0.05, 0, 0.08});
        const auto v = block_of(frame_from(now, before, 1.2, 1.2, true, 0.0004, -0.0002));
        const auto d = DirectCameraGate::prepare(v.data(), std::uint32_t(v.size()), false, kW, kH);
        EXPECT(d.present && d.reason == dc::kOk, "frame %d prepared (%s)", i, dc::reason_text(d.reason));
        if (i < DirectCameraGate::kProveFrames) {
            EXPECT(gate.wants_samples(d), "being proven: samples read on every frame");
            const auto j = gate.judge(d, measured(now, before, 1.2, 1.2, true, rng), kW, kH);
            EXPECT(j == DirectCameraGate::kAgrees, "frame %d agrees with its motion (%.3f px of %.1f)", i, gate.last_error(), gate.last_size());
            EXPECT(gate.use(d, j, reason), "an agreeing frame is followed while being proven");
        } else {
            if (!gate.wants_samples(d)) { EXPECT(gate.use(d, DirectCameraGate::kNotJudged, reason), "proven: followed without samples"); ++used_unjudged; }
        }
        before = now;
    }
    EXPECT(gate.verdict() == kDirectProven, "proven after %d agreeing frames", DirectCameraGate::kProveFrames);
    EXPECT(used_unjudged >= 3, "most proven frames read no samples (%d of 5)", used_unjudged);
    // (a still frame: nothing to judge by - followed once proven, never while being proven)
    {
        const auto v = block_of(frame_from(before, before, 1.2, 1.2));
        const auto d = DirectCameraGate::prepare(v.data(), std::uint32_t(v.size()), false, kW, kH);
        EXPECT(gate.judge(d, measured(before, before, 1.2, 1.2, true, rng), kW, kH) == DirectCameraGate::kNotJudged, "a still frame is not judged");
        DirectCameraGate fresh;
        EXPECT(!fresh.use(d, DirectCameraGate::kNotJudged, reason) && reason == dc::kUnproven, "not proven: a frame not judged goes the generic way");
        EXPECT(gate.use(d, DirectCameraGate::kNotJudged, reason), "proven: followed");
    }
    // (a cut: followed as a reset once proven, the generic way before)
    {
        dc::Frame f = frame_from(before, before, 1.2, 1.2);
        f.flags = dc::kCut;
        const auto v = block_of(f);
        const auto d = DirectCameraGate::prepare(v.data(), std::uint32_t(v.size()), false, kW, kH);
        EXPECT(d.present && d.cut && gate.wants_samples(d), "a cut always reads its samples (nothing to judge, the fit's fallback ready): %s", dc::reason_text(d.reason));
        EXPECT(gate.use(d, DirectCameraGate::kNotJudged, reason) && gate.cuts() == 1, "proven: a cut followed as a reset");
        DirectCameraGate fresh;
        EXPECT(!fresh.use(d, DirectCameraGate::kNotJudged, reason), "not proven: a cut goes the generic way");
    }
    // (the frame's own depth convention, or its picture's aspect, is not the camera's: refused)
    {
        Pose now = before;
        now.yaw += 0.02;
        const auto v = block_of(frame_from(now, before, 1.2, 1.2));
        EXPECT(DirectCameraGate::prepare(v.data(), std::uint32_t(v.size()), true, kW, kH).reason == dc::kMismatch, "depth inverted in the frame, standard in the camera");
        EXPECT(DirectCameraGate::prepare(v.data(), std::uint32_t(v.size()), false, kW, kW * 3 / 4).reason == dc::kMismatch, "a 4:3 picture, a 16:9 camera");
        std::vector<MatrixCandidate> plain(v.begin() + dc::kEntries, v.end());
        const auto none = DirectCameraGate::prepare(plain.data(), std::uint32_t(plain.size()), false, kW, kH);
        EXPECT(!none.present && gate.wants_samples(none), "no block (another game): samples, the generic way");
    }
    // (a camera that does not predict the frames: disagreements, then rejected; checked again after kRetryFrames)
    int rejected_after = 0;
    for (int i = 0; i < 40 && !rejected_after; ++i) {
        Pose now = before;
        now.yaw += 0.02;
        const auto v = block_of(frame_from(now, before, 1.2, 1.2));
        const auto d = DirectCameraGate::prepare(v.data(), std::uint32_t(v.size()), false, kW, kH);
        const auto j = gate.judge(d, measured(now, before, 1.2, 1.2, true, rng, 0.03), kW, kH);
        EXPECT(j == DirectCameraGate::kDisagrees, "a wrong camera disagrees (%.2f px)", gate.last_error());
        EXPECT(!gate.use(d, j, reason) && (reason == dc::kDisagrees || reason == dc::kRejected), "a disagreeing frame is never followed");
        if (gate.verdict() == kDirectRejected) rejected_after = i + 1;
        before = now;
    }
    EXPECT(rejected_after == DirectCameraGate::kRejectDisagree, "rejected after %d disagreements (got %d)", DirectCameraGate::kRejectDisagree, rejected_after);
    {
        Pose now = before;
        now.yaw += 0.02;
        const auto v = block_of(frame_from(now, before, 1.2, 1.2));
        const auto d = DirectCameraGate::prepare(v.data(), std::uint32_t(v.size()), false, kW, kH);
        EXPECT(!gate.use(d, DirectCameraGate::kAgrees, reason) && reason == dc::kRejected, "rejected: not followed even where it agrees");
        for (int i = 0; i < DirectCameraGate::kRetryFrames; ++i) gate.use(d, DirectCameraGate::kNotJudged, reason);
        EXPECT(gate.verdict() == kDirectChecking, "checked again after %d frames", DirectCameraGate::kRetryFrames);
    }
    EXPECT(gate.used() > 0 && gate.verified() >= std::uint64_t(DirectCameraGate::kProveFrames) && gate.disagreed() >= std::uint64_t(DirectCameraGate::kRejectDisagree) &&
           gate.by_reason(dc::kRejected) > 0 && gate.by_reason(dc::kMismatch) == 0, "counts");
}

// The whole way: the engine's cameras through the gate into CameraEstimator::follow, and its clip_to_prev_clip must carry each point of the
// picture (its pixel and its depth as the frame stores it) to where the engine's previous camera saw it - the convention every part of the
// presenter that uses the motion relies on. With a turn about every axis, a move, a zoom, jitter, both depth conventions.
static void test_follow() {
    struct Case { const char* name; Pose now, before; double fov_now, fov_before; bool standard; double jx, jy; };
    const Case cases[] = {
        {"turn and walk", {0.42, -0.12, 0.03, {150.2, 4.1, 77.3}}, {0.40, -0.13, 0.02, {150.0, 4.1, 77.2}}, 1.15, 1.15, true, 0.0005, -0.0004},
        {"zoom while turning", {0.42, -0.12, 0, {150.2, 4.1, 77.3}}, {0.41, -0.12, 0, {150.2, 4.1, 77.3}}, 0.55, 0.75, true, 0, 0},
        {"reversed depth, strafe", {-2.2, 0.3, 0, {-20, 0.5, 9}}, {-2.21, 0.3, 0, {-20.12, 0.5, 9.04}}, 1.0, 1.0, false, 0.0003, 0.0003},
    };
    std::mt19937 rng(11);
    for (const Case& c : cases) {
        const auto v = block_of(frame_from(c.now, c.before, c.fov_now, c.fov_before, c.standard, c.jx, c.jy));
        const auto d = DirectCameraGate::prepare(v.data(), std::uint32_t(v.size()), !c.standard, kW, kH);
        EXPECT(d.present && d.reason == dc::kOk, "%s: prepared (%s)", c.name, dc::reason_text(d.reason));
        CameraEstimator est;
        Camera game{};
        game.depth_inverted = c.standard ? 0 : 1;
        game.estimated = 1;
        CameraEstimator::M3 turn{};
        for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) turn[i][j] = d.motion.turn[i][j];
        const Camera cam = est.follow(turn, {d.motion.move[0], d.motion.move[1], d.motion.move[2]}, d.motion.now.fov, kW, kH, game, d.motion.before.fov);
        // (each measured point: where clip_to_prev_clip sends it against where the engine's previous camera saw it)
        const auto pts = measured(c.now, c.before, c.fov_now, c.fov_before, c.standard, rng);
        double worst = 0;
        for (const auto& p : pts) {
            const double x = 2.0 * p.x / kW - 1.0, y = 1.0 - 2.0 * p.y / kH;
            const double stored = c.standard ? 1.0 - p.depth : p.depth;
            const double in[4] = {x, y, stored, 1};
            double o[4]{};
            for (int j = 0; j < 4; ++j) for (int k = 0; k < 4; ++k) o[j] += in[k] * cam.clip_to_prev_clip[k * 4 + j];
            const double px = (o[0] / o[3] - x) * 0.5 * kW, py = -(o[1] / o[3] - y) * 0.5 * kH;
            worst = std::fmax(worst, std::hypot(px - p.mx, py - p.my));
        }
        // (not exactly 0: the presenter's camera has its far plane at infinity, the engine's at 1000 m - a depth 0.0002 apart)
        EXPECT(worst < 0.5, "%s: clip_to_prev_clip carries every point where the engine's previous camera saw it (worst %.3f px)", c.name, worst);
        EXPECT(std::fabs(cam.fov - c.fov_now) < 1e-6, "%s: the engine's field of view", c.name);
    }
    // (a cut followed as a reset: no motion, the reset said)
    CameraEstimator est;
    Camera game{};
    game.reset = 1;
    CameraEstimator::M3 identity{};
    for (int i = 0; i < 3; ++i) identity[i][i] = 1;
    const Camera cam = est.follow(identity, {0, 0, 0}, 1.2, kW, kH, game, 0);
    EXPECT(cam.reset == 1 && std::fabs(cam.clip_to_prev_clip[0] - 1) < 1e-6 && std::fabs(cam.clip_to_prev_clip[12]) < 1e-6, "a cut: reset, nothing carried over");
}

// The add-on's own take (addon/direct_camera.cpp, compiled in): the block in front of the search's values, the search's taken only when it ran,
// the Feature test's switch and the host's, the presenter's verdict read from the shared block and the counts written there.
static int g_search_calls = 0;
static std::uint32_t fake_search(MatrixCandidate* out, std::uint32_t capacity, void*) {
    ++g_search_calls;
    if (capacity < 2) return 0;
    out[0] = MatrixCandidate{}; out[0].key = 0x77; out[0].flags = 1;
    out[1] = MatrixCandidate{}; out[1].key = 0x78; out[1].flags = 1;
    return 2;
}
static void test_addon_take() {
    auto* sh = new Shared();
    static MatrixCandidate out[kMatrixCandidates];
    Pose p{0.4, 0, 0, {30, 2, 30}};
    auto frame = [&](bool searched) {
        p.yaw += 0.01;
        dc::begin(capture(p, 1.2));
        const std::uint32_t n = dc::take(out, kMatrixCandidates, sh, searched, &fake_search, nullptr);
        dc::end();
        return n;
    };
    EXPECT(frame(true) == 2 && sh->direct.addon_reason == dc::kOff && g_search_calls == 1, "not allowed yet (the host): the search's values alone");
    dc::set_allowed(true);
    std::uint32_t n = frame(true);
    EXPECT(n == dc::kEntries + 2 && dc::leading(out, n) == dc::kEntries && out[dc::kEntries].key == 0x77 && sh->direct.addon_reason == dc::kOk,
           "the block, then the search's values");
    EXPECT(sh->direct.sent == 1 && sh->direct.captured == 2 && sh->direct.addon_fallback == 1 && sh->direct.addon_by_reason[dc::kOff] == 1, "counts in the shared block");
    sh->settings.dev_features_off |= kDevDirectCamera;
    EXPECT(frame(true) == 2 && sh->direct.addon_reason == dc::kOff, "the Feature test's switch: the search's values alone");
    sh->settings.dev_features_off = 0;
    sh->direct.verdict = kDirectProven;
    bool paused = false;
    for (int i = 0; i < dc::Source::kSteadyBeforePause + 1; ++i) { frame(true); paused = paused || dc::search_paused(); }
    EXPECT(paused && dc::search_paused(), "proven and steady: the search sits out the next frame");
    const int calls = g_search_calls;
    n = frame(false);
    dc::Frame f;
    EXPECT(n == dc::kEntries && g_search_calls == calls && dc::decode(out, n, f) && (f.flags & dc::kSearchSkipped) && sh->direct.search_skipped == 1,
           "a frame the search sat out: the block alone, the search not asked");
    sh->direct.verdict = kDirectRejected;
    frame(true);
    EXPECT(!dc::search_paused(), "rejected by the presenter: the search runs");
    dc::set_allowed(false);
    EXPECT(frame(true) == 2 && !dc::search_paused(), "the host takes it back: the search's values alone, the search runs");
    EXPECT(dc::status().find("not this frame") != std::string::npos, "the panel says why");
    delete sh;
}

// E036D helpers: convert measured points to generic MotionSamples and Camera to CameraBasis (as main.cpp does).
static std::vector<MotionSample> to_motion_samples(const std::vector<CameraSearch::Point>& pts) {
    std::vector<MotionSample> out;
    out.reserve(pts.size());
    for (const auto& p : pts) {
        MotionSample s{};
        s.x = p.x;
        s.y = p.y;
        s.mx = p.mx;
        s.my = p.my;
        s.depth = p.depth;
        s.valid = 1.0f;
        out.push_back(s);
    }
    return out;
}

static CameraBasis basis_from_camera(const Camera& c) {
    auto v = [](const float* f) { return Vec3{f[0], f[1], f[2]}; };
    return {v(c.pos), normalize(v(c.right)), normalize(v(c.up)), normalize(v(c.fwd))};
}

static bool camera_finite(const Camera& c) {
    for (int i = 0; i < 16; ++i)
        if (!std::isfinite(c.clip_to_prev_clip[i]) || !std::isfinite(c.view_to_clip[i])) return false;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(c.right[i]) || !std::isfinite(c.up[i]) || !std::isfinite(c.fwd[i]) || !std::isfinite(c.pos[i])) return false;
    return std::isfinite(c.fov) && c.fov > 0.0f;
}

static double worst_reproj_error(const Camera& cam, const std::vector<CameraSearch::Point>& pts, bool standard) {
    double worst = 0.0;
    for (const auto& p : pts) {
        const double x = 2.0 * p.x / kW - 1.0, y = 1.0 - 2.0 * p.y / kH;
        const double stored = standard ? 1.0 - p.depth : p.depth;
        const double in[4] = {x, y, stored, 1.0};
        double o[4]{};
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k) o[j] += in[k] * cam.clip_to_prev_clip[k * 4 + j];
        const double px = (o[0] / o[3] - x) * 0.5 * kW, py = -(o[1] / o[3] - y) * 0.5 * kH;
        worst = std::fmax(worst, std::hypot(px - p.mx, py - p.my));
    }
    return worst;
}

// E036D: Adapter-free startup with generic CameraEstimator and controller-only (zero mouse) PoseModel.
static void test_adapter_free_generic_and_controller() {
    // 1. No adapter: direct camera is disallowed and never emits a block; generic search stays unpaused.
    auto* sh = new Shared();
    static MatrixCandidate out[kMatrixCandidates];
    dc::set_allowed(false);
    const int calls_before = g_search_calls;
    const std::uint32_t n = dc::take(out, kMatrixCandidates, sh, true, &fake_search, nullptr);
    EXPECT(n == 2 && dc::leading(out, n) == 0 && g_search_calls == calls_before + 1 && !dc::search_paused(),
           "adapter-free take emits only generic search candidates and never pauses search");
    DirectCameraGate gate;
    const auto prep = DirectCameraGate::prepare(out, n, false, kW, kH);
    std::uint32_t reason = 0;
    EXPECT(!prep.present && gate.wants_samples(prep) && !gate.use(prep, DirectCameraGate::kNotJudged, reason) &&
               reason == dc::kUnavailable,
           "adapter-free gate requests generic motion samples and falls back cleanly");
    delete sh;

    // 2. Generic CameraEstimator + controller-only PoseModel (zero mouse events, right stick only).
    std::mt19937 rng(41);
    CameraEstimator est;
    PoseModel model;
    PoseSettings ps;
    ps.use_mouse = false;
    ps.use_stick = true;
    ps.auto_fraction = 0.25;
    model.configure(ps);

    const double fov = 1.15;
    const double stick_gain_x = 1.8, stick_gain_y = -0.9, stick_power = 2.0;
    const double fps = 30.0, latency = 0.02;
    Pose prev_pose{0.0, 0.0, 0.0, {10.0, 2.0, -5.0}};
    Pose cur_pose = prev_pose;
    double t = 0.0, next_frame = 1.0 / fps;
    std::uint64_t frame_id = 0;
    int rejected = 0;
    double worst_generic_err = 0.0;
    double pred_sse = 0.0, hold_sse = 0.0;
    int pred_n = 0;
    std::vector<std::pair<double, double>> yaw_truth;

    for (int step = 0; step < 22000; ++step) {
        t += 0.001;
        const double sx = 0.85 * std::sin(t * 0.9) + 0.25 * std::sin(t * 2.7);
        const double sy = 0.45 * std::sin(t * 0.6 + 0.8);
        cur_pose.yaw += stick_gain_x * StickHistory::curve(sx, stick_power) * 0.001;
        cur_pose.pitch += stick_gain_y * StickHistory::curve(sy, stick_power) * 0.001;
        cur_pose.pitch = std::clamp(cur_pose.pitch, -0.7, 0.7);
        if ((step % 4) == 0) model.stick.add(t, std::round(sx * 1000.0) / 1000.0, std::round(sy * 1000.0) / 1000.0);
        yaw_truth.push_back({t, cur_pose.yaw});

        if (t >= next_frame) {
            next_frame += 1.0 / fps;
            const auto pts = measured(cur_pose, prev_pose, fov, fov, true, rng);
            const auto samples = to_motion_samples(pts);
            Camera game{};
            game.depth_inverted = 0;
            game.fov = float(fov);
            game.estimated = 1;
            const Camera cam = est.update(samples, kW, kH, game);
            if (est.last_rejected()) ++rejected;
            EXPECT(camera_finite(cam), "adapter-free generic CameraEstimator output is finite");
            if (frame_id >= 5 && !est.last_rejected())
                worst_generic_err = std::fmax(worst_generic_err, worst_reproj_error(cam, pts, true));
            model.add_source(++frame_id, t, t + latency, basis_from_camera(cam), false, t + latency);
            prev_pose = cur_pose;
        }
        if (step >= 18000 && (step % 8) == 0 && frame_id > 10) {
            const Prediction p = model.predict(t + latency);
            const double src_t = model.source_time();
            const double target_t = src_t + p.horizon;
            auto yaw_at = [&](double when) {
                for (auto it = yaw_truth.rbegin(); it != yaw_truth.rend(); ++it) {
                    if (it->first <= when) return it->second;
                }
                return 0.0;
            };
            const double delta_truth = yaw_at(target_t) - yaw_at(src_t);
            const double err = p.yaw - delta_truth;
            pred_sse += err * err;
            hold_sse += delta_truth * delta_truth;
            ++pred_n;
        }
    }
    model.fit();
    const auto& px = model.params(0);
    const auto& py = model.params(1);
    EXPECT(rejected == 0, "adapter-free generic CameraEstimator accepted all %llu frames (rejected %d)",
           static_cast<unsigned long long>(frame_id), rejected);
    EXPECT(worst_generic_err < 1.5, "adapter-free generic clip_to_prev_clip stays accurate (worst %.3f px)", worst_generic_err);
    EXPECT(px.gain == 0.0 && py.gain == 0.0, "controller-only session learns zero mouse gain");
    EXPECT(px.quality >= kMinFitQuality && py.quality >= kMinFitQuality,
           "controller-only generic session reaches warp fit quality (yaw %.2f, pitch %.2f)", px.quality, py.quality);
    EXPECT(std::fabs(px.stick_gain / stick_gain_x - 1.0) < 0.25 && px.stick_power == stick_power,
           "controller-only yaw stick gain %.2f and curve %.0f learned from generic estimator", px.stick_gain, px.stick_power);
    const double pred_rms = std::sqrt(pred_sse / std::max(1, pred_n));
    const double hold_rms = std::sqrt(hold_sse / std::max(1, pred_n));
    EXPECT(pred_n > 100 && pred_rms < hold_rms * 0.6,
           "controller-only prediction beats holding the frame (%.2f vs %.2f mrad)", pred_rms * 1000.0, hold_rms * 1000.0);
}

// E036D: Direct camera capability loss and return within one session, with seamless generic estimator handover.
static void test_direct_camera_loss_and_return_session() {
    std::mt19937 rng(73);
    dc::Source src;
    DirectCameraGate gate;
    CameraEstimator est;
    MatrixCandidate buf[dc::kEntries + 4]{};
    const double fov = 1.15;
    Pose before{0.2, 0.05, 0.0, {100.0, 3.0, -40.0}};

    auto step_frame = [&](bool direct_allowed, bool& used_direct, bool& paused_search, std::uint32_t& reason_out) {
        Pose now = before;
        now.yaw += 0.018;
        now.pitch += 0.003;
        now.pos = add(now.pos, {0.04, 0.0, 0.06});
        const auto pts = measured(now, before, fov, fov, true, rng);
        const auto samples = to_motion_samples(pts);

        dc::Capture cap{};
        if (direct_allowed) cap = capture(now, fov, true);
        else cap.reason = dc::kLayout;
        src.begin(cap);
        const auto taken = src.take(buf, dc::kEntries + 4, direct_allowed, gate.verdict(), true);
        src.end();
        paused_search = taken.pause_search;

        const auto prep = DirectCameraGate::prepare(buf, taken.count, false, kW, kH);
        const bool want_samples = gate.wants_samples(prep);
        const auto judged = (prep.present && want_samples) ? gate.judge(prep, pts, kW, kH) : DirectCameraGate::kNotJudged;
        used_direct = gate.use(prep, judged, reason_out);

        Camera game{};
        game.depth_inverted = 0;
        game.fov = float(fov);
        game.estimated = 1;
        Camera cam{};
        if (used_direct) {
            CameraEstimator::M3 turn{};
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) turn[i][j] = prep.motion.turn[i][j];
            cam = est.follow(turn, {prep.motion.move[0], prep.motion.move[1], prep.motion.move[2]},
                             prep.motion.now.fov, kW, kH, game, prep.motion.before.fov);
        } else {
            cam = est.update(samples, kW, kH, game);
            EXPECT(!est.last_rejected(), "generic fallback frame accepted cleanly");
        }
        EXPECT(camera_finite(cam), "session camera stays finite");
        EXPECT(worst_reproj_error(cam, pts, true) < 1.5, "session clip_to_prev_clip stays accurate");
        before = now;
    };

    // 1. Prime and prove direct camera until search pauses.
    bool used = false, paused = false;
    std::uint32_t reason = 0;
    for (int i = 0; i < DirectCameraGate::kProveFrames + dc::Source::kSteadyBeforePause + 3; ++i)
        step_frame(true, used, paused, reason);
    EXPECT(gate.verdict() == kDirectProven && used && paused,
           "session phase 1: direct camera proven and camera search paused");

    // 2. Capability loss mid-session: search unpauses immediately, generic estimator takes over smoothly.
    for (int i = 0; i < 8; ++i) {
        step_frame(false, used, paused, reason);
        EXPECT(!used && !paused && reason == dc::kUnavailable,
               "session phase 2 frame %d: direct camera absent -> generic estimator active and search unpaused", i);
    }

    // 3. Capability return within the same session: resumes cleanly and re-pauses search once steady.
    bool re_paused = false;
    for (int i = 0; i < dc::Source::kSteadyBeforePause + 2; ++i) {
        step_frame(true, used, paused, reason);
        if (i == 0) EXPECT(!used && reason == dc::kNoPrevious, "first returned frame without previous uses generic estimator");
        else EXPECT(used && gate.verdict() == kDirectProven, "returned frame %d resumes direct camera", i);
        if (paused) re_paused = true;
    }
    EXPECT(re_paused, "session phase 3: camera search re-pauses after steady direct camera return");
}

// E036D: Invalid camera recovery (non-finite, mismatch, sustained disagreement -> rejection -> retry -> re-proven).
static void test_invalid_camera_recovery() {
    std::mt19937 rng(99);
    DirectCameraGate gate;
    CameraEstimator est;
    const double fov = 1.2;
    Pose before{0.1, -0.05, 0.0, {50.0, 2.0, 20.0}};

    auto step_generic = [&](const Pose& now, const std::vector<CameraSearch::Point>& pts) {
        Camera game{};
        game.depth_inverted = 0;
        game.fov = float(fov);
        game.estimated = 1;
        const Camera cam = est.update(to_motion_samples(pts), kW, kH, game);
        EXPECT(camera_finite(cam) && !est.last_rejected(), "generic estimator handles invalid-camera frame cleanly");
        EXPECT(worst_reproj_error(cam, pts, true) < 1.5, "generic fallback reprojection accurate during invalid camera");
        before = now;
    };

    // 1. Prove direct camera first.
    std::uint32_t reason = 0;
    for (int i = 0; i < DirectCameraGate::kProveFrames; ++i) {
        Pose now = before;
        now.yaw += 0.02;
        const auto pts = measured(now, before, fov, fov, true, rng);
        const auto v = block_of(frame_from(now, before, fov, fov, true));
        const auto d = DirectCameraGate::prepare(v.data(), std::uint32_t(v.size()), false, kW, kH);
        const auto j = gate.judge(d, pts, kW, kH);
        EXPECT(gate.use(d, j, reason), "initial proving frame %d followed", i);
        Camera game{};
        game.depth_inverted = 0;
        game.estimated = 1;
        CameraEstimator::M3 turn{};
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) turn[r][c] = d.motion.turn[r][c];
        est.follow(turn, {d.motion.move[0], d.motion.move[1], d.motion.move[2]}, d.motion.now.fov, kW, kH, game, d.motion.before.fov);
        before = now;
    }
    EXPECT(gate.verdict() == kDirectProven, "proven before invalid-camera injection");

    // 2. Inject non-finite camera matrix -> rejected for this frame, generic estimator takes over cleanly.
    {
        Pose now = before;
        now.yaw += 0.02;
        const auto pts = measured(now, before, fov, fov, true, rng);
        dc::Frame bad = frame_from(now, before, fov, fov, true);
        bad.view.m[13] = NAN;
        const auto v = block_of(bad);
        const auto d = DirectCameraGate::prepare(v.data(), std::uint32_t(v.size()), false, kW, kH);
        EXPECT(d.present && d.reason == dc::kNotFinite && gate.wants_samples(d) &&
                   !gate.use(d, DirectCameraGate::kNotJudged, reason) && reason == dc::kNotFinite,
               "non-finite direct camera refused and samples requested");
        step_generic(now, pts);
    }

    // 3. Inject depth-convention mismatch -> refused, generic estimator takes over cleanly.
    {
        Pose now = before;
        now.yaw += 0.02;
        const auto pts = measured(now, before, fov, fov, true, rng);
        const auto v = block_of(frame_from(now, before, fov, fov, true));
        const auto d = DirectCameraGate::prepare(v.data(), std::uint32_t(v.size()), true, kW, kH);
        EXPECT(d.present && d.reason == dc::kMismatch && gate.wants_samples(d) &&
                   !gate.use(d, DirectCameraGate::kNotJudged, reason) && reason == dc::kMismatch,
               "mismatched depth convention refused and samples requested");
        step_generic(now, pts);
    }

    // 4. Sustained disagreeing camera -> transitions to kDirectRejected; generic estimator handles every frame.
    for (int i = 0; i < DirectCameraGate::kRejectDisagree; ++i) {
        Pose now = before;
        now.yaw += 0.02;
        const auto pts = measured(now, before, fov, fov, true, rng, 0.04);
        const auto v = block_of(frame_from(now, before, fov, fov, true));
        const auto d = DirectCameraGate::prepare(v.data(), std::uint32_t(v.size()), false, kW, kH);
        const auto j = gate.judge(d, pts, kW, kH);
        EXPECT(j == DirectCameraGate::kDisagrees && !gate.use(d, j, reason),
               "disagreeing frame %d rejected", i);
        step_generic(now, measured(now, before, fov, fov, true, rng));
    }
    EXPECT(gate.verdict() == kDirectRejected, "sustained invalid camera transitions gate to kDirectRejected");

    // 5. Wait out kRetryFrames while rejected (generic path remains active), then re-prove with valid frames.
    {
        Pose now = before;
        now.yaw += 0.02;
        const auto v = block_of(frame_from(now, before, fov, fov, true));
        const auto d = DirectCameraGate::prepare(v.data(), std::uint32_t(v.size()), false, kW, kH);
        for (int i = 0; i < DirectCameraGate::kRetryFrames; ++i) {
            EXPECT(!gate.use(d, DirectCameraGate::kNotJudged, reason), "frame %d during retry cooldown not followed", i);
        }
        EXPECT(gate.verdict() == kDirectChecking, "gate returns to kDirectChecking after retry cooldown");
    }

    for (int i = 0; i < DirectCameraGate::kProveFrames; ++i) {
        Pose now = before;
        now.yaw += 0.02;
        const auto pts = measured(now, before, fov, fov, true, rng);
        const auto v = block_of(frame_from(now, before, fov, fov, true));
        const auto d = DirectCameraGate::prepare(v.data(), std::uint32_t(v.size()), false, kW, kH);
        const auto j = gate.judge(d, pts, kW, kH);
        EXPECT(j == DirectCameraGate::kAgrees && gate.use(d, j, reason), "recovery frame %d agrees and is followed", i);
        Camera game{};
        game.depth_inverted = 0;
        game.estimated = 1;
        CameraEstimator::M3 turn{};
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) turn[r][c] = d.motion.turn[r][c];
        const Camera cam = est.follow(turn, {d.motion.move[0], d.motion.move[1], d.motion.move[2]},
                                      d.motion.now.fov, kW, kH, game, d.motion.before.fov);
        EXPECT(camera_finite(cam) && worst_reproj_error(cam, pts, true) < 0.5,
               "recovered direct camera reprojection accurate on frame %d", i);
        before = now;
    }
    EXPECT(gate.verdict() == kDirectProven, "gate re-proven after invalid camera recovery");
}

int main() {
    test_addon_take();
    test_block();
    test_projection();
    test_view_checks();
    test_motion();
    test_motion_refusals();
    test_source();
    test_gate();
    test_follow();
    test_adapter_free_generic_and_controller();
    test_direct_camera_loss_and_return_session();
    test_invalid_camera_recovery();
    if (failures) std::printf("%d failure(s)\n", failures);
    else std::printf("direct camera: all passed\n");
    return failures ? 1 : 0;
}
