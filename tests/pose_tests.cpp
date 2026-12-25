#include "clip_matrices.hpp"
#include "presenter/camera_update.hpp"
#include "presenter/frame_clock.hpp"
#include "presenter/mouse_clock.hpp"
#include "shared/input_feed.hpp"
#include <deque>
#include <memory>
#include <random>
#include <tuple>
#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace fw;

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static const Vec3 kUp{0, 0, 1};  // Unreal: Z up
static CameraBasis camera_at(double yaw, double pitch) {
    CameraBasis c{{}, {0, 1, 0}, {0, 0, 1}, {1, 0, 0}};  // UE: fwd +X, right +Y, up +Z
    return apply_rotation(c, kUp, yaw, pitch, c.pos);
}

// An over-the-shoulder camera: it turns round a pivot beside and below the view axis (RE Requiem: ~4.3 units to the side at 16.9).
// The measured pivot must land on it - the side and lift too, not only the distance.
static void orbit_pivot_off_axis() {
    PoseModel model;
    PoseSettings ps;
    ps.use_measured_orbit = true;
    model.configure(ps);
    const Vec3 pivot{500.0, -200.0, 150.0};
    const double dist = 16.9, side = -4.3, lift = -1.5;
    for (int i = 0; i < 400; ++i) {
        const double t = i / 60.0;
        const double yaw = 0.8 * std::sin(t * 2.1), pitch = 0.15 * std::sin(t * 1.3);
        CameraBasis c = camera_at(yaw, pitch);
        c.pos = pivot - c.fwd * dist - c.right * side - c.up * lift;
        model.add_source(i + 1, t, t + 0.02, c, false, t + 0.02);
    }
    const double off = length(model.orbit_pivot() - pivot);
    EXPECT(model.orbit() > 0 && off < 0.05 * dist, "off-axis pivot: distance %.2f side %.2f lift %.2f, %.2f from the true pivot", model.orbit(),
           model.orbit_side(), model.orbit_lift(), off);
}

static void rotation_conventions() {
    const CameraBasis base = camera_at(0, 0);
    const CameraBasis turned = apply_rotation(base, kUp, 0.3, 0.0, base.pos);
    EXPECT(std::fabs(yaw_between(base.fwd, turned.fwd, kUp) - 0.3) < 1e-9, "yaw measured %f", yaw_between(base.fwd, turned.fwd, kUp));
    const CameraBasis raised = apply_rotation(base, kUp, 0.0, 0.2, base.pos);
    EXPECT(std::fabs(elevation(raised.fwd, kUp) - 0.2) < 1e-9, "pitch measured %f", elevation(raised.fwd, kUp));
    EXPECT(std::fabs(dot(raised.right, raised.fwd)) < 1e-9 && std::fabs(dot(raised.up, raised.fwd)) < 1e-9, "basis orthogonal");
    EXPECT(elevation(apply_rotation(base, kUp, 0.0, 3.0, base.pos).fwd, kUp) < 1.54, "pitch clamps below 88 deg");
    const Vec3 pivot = base.pos + base.fwd * 300.0;
    const CameraBasis orbit = apply_rotation(base, kUp, 0.5, 0.0, pivot);
    EXPECT(length(orbit.pos + orbit.fwd * 300.0 - pivot) < 1e-6, "orbit keeps pivot");
    const Mat4 v = view_matrix(turned, {});
    const double z = turned.fwd.x * v[2] + turned.fwd.y * v[6] + turned.fwd.z * v[10];
    EXPECT(std::fabs(z - 1.0) < 1e-6, "forward maps to +z (%f)", z);
    // An unmoved camera gives the identity in float for
    // reversed and standard depth, small and large near planes, cameras far from the world origin.
    double worst = 0;
    for (double znear : {0.01, 0.1, 10.0})
        for (double fov : {0.6, 1.2, 1.9})
            for (int standard = 0; standard < 2; ++standard) {
                const float sy = float(1.0 / std::tan(fov * 0.5)), sx = sy / (16.0f / 9.0f), n = float(znear);
                const Mat4 proj = standard ? Mat4{sx, 0, 0, 0, 0, sy, 0, 0, 0, 0, 1, 1, 0, 0, -n, 0}
                                           : Mat4{sx, 0, 0, 0, 0, sy, 0, 0, 0, 0, 0, 1, 0, 0, n, 0};
                CameraBasis cam = apply_rotation(base, kUp, 2.1, -0.4, base.pos);
                cam.pos = {123456.0, -98765.0, 4321.0};
                const Mat4 m = clip_source_to_target(proj, view_matrix(cam, cam.pos), view_matrix(cam, cam.pos));
                for (int i = 0; i < 16; ++i) worst = std::max(worst, std::fabs(double(m[i]) - (i % 5 == 0 ? 1.0 : 0.0)));
            }
    EXPECT(worst < 2e-6, "unmoved camera: identity within 2e-6 (worst %.2e)", worst);
}

// Right-handed engines (RE Engine): Y up, the camera looks down view -z and the projection has
// clip.w = -z. A point ahead and to the right must land in front of the camera, on the right.
static void right_handed_projection() {
    const float near_plane = 0.01f;
    const float rh[16] = {1.18f, 0, 0, 0, 0, 2.1f, 0, 0, 0, 0, 0, -1, 0, 0, near_plane, 0};  // row-vector, reversed-Z infinite
    const float ue[16] = {0.98f, 0, 0, 0, 0, 1.73f, 0, 0, 0, 0, 0, 1, 0, 0, 10.0f, 0};
    EXPECT(view_z_sign(rh) == -1.0 && view_z_sign(ue) == 1.0, "z sign from the projection's w column");
    const CameraBasis cam{{3, 1, 2}, {1, 0, 0}, {0, 1, 0}, {0, 0, -1}};  // right x up = -fwd
    const Vec3 point = cam.pos + cam.fwd * 10.0 + cam.right * 0.5;
    auto project = [&](double z_sign, double& x_ndc, double& w) {
        const Mat4 v = view_matrix(cam, {}, z_sign);
        const double p[4] = {point.x, point.y, point.z, 1.0};
        double view[4]{}, clip[4]{};
        for (int c = 0; c < 4; ++c) for (int r = 0; r < 4; ++r) view[c] += p[r] * v[r * 4 + c];
        for (int c = 0; c < 4; ++c) for (int r = 0; r < 4; ++r) clip[c] += view[r] * rh[r * 4 + c];
        w = clip[3]; x_ndc = clip[0] / clip[3];
    };
    double x = 0, w = 0;
    project(view_z_sign(rh), x, w);
    EXPECT(w > 0 && x > 0, "right-handed: point ahead-right projects in front (w %.3f) and right (x %.3f)", w, x);
    project(1.0, x, w);
    EXPECT(w < 0, "the Unreal-style view with a right-handed projection puts the scene behind the camera (w %.3f)", w);
}

// A game whose camera follows target = gain * counts through a first-order lag (like E33),
// rendering at `fps` and consuming input `delay` after each simulation start.
struct Game {
    double gain_x = -0.0023, gain_y = 0.0015, tau = 0.15, delay = 0.01, fps = 30.0, latency = 0.02;
    // Controller: the right stick (sx, sy) turns the camera at stick_gain * |s|^stick_power rad/s; the
    // presenter reads it every 4 ms.
    double stick_gain_x = 0, stick_gain_y = 0, stick_power = 2.0, sx = 0, sy = 0;
    double self_turn = 0;  // the camera turning by itself, rad/s (a car's steering): no input
    double cam[2] = {0, 0}, target[2] = {0, 0};
    double t = 0, next_frame = 0.0, last_sim = 0;
    std::uint64_t frame = 0;
    std::vector<std::pair<double, long>> pending_x, pending_y;
    struct Out { double t, yaw, pitch; };
    std::vector<Out> truth;  // camera at every 1 ms step
    PoseModel* model = nullptr;
    bool feed_model = true;
    bool menu = false;  // the mouse moves a cursor the game draws itself: the camera stays put
    bool stall = false;  // no frames rendered (a hitch, a load): the mouse still taken
    // Advances 1 ms: mouse event, camera integration, maybe a rendered frame.
    void step(long dx, long dy) {
        t += 0.001;
        mouse_out(dx, dy);
        if (!menu) { target[0] += gain_x * dx; target[1] += gain_y * dy; }
        target[0] += stick_gain_x * StickHistory::curve(sx, stick_power) * 0.001;
        target[0] += self_turn * 0.001;
        target[1] += stick_gain_y * StickHistory::curve(sy, stick_power) * 0.001;
        if ((stick_gain_x != 0 || stick_gain_y != 0) && (static_cast<long>(std::lround(t * 1000.0)) % 4) == 0)
            model->stick.add(t, std::round(sx * 1000.0) / 1000.0, std::round(sy * 1000.0) / 1000.0);
        // The game applies input with `delay`, smoothing continuously.
        const double a = 1.0 - std::exp(-0.001 / tau);
        cam[0] += (target_at_delay(0) - cam[0]) * a;
        cam[1] += (target_at_delay(1) - cam[1]) * a;
        history_target.push_back({t, target[0], target[1]});
        truth.push_back({t, cam[0], cam[1]});
        if (t >= next_frame) {
            next_frame += 1.0 / fps;
            // Rendered now, reaches the presenter `latency` later (like the real pipeline).
            if (!stall) in_flight.push_back({t, cam[0], cam[1]});
        }
        while (!in_flight.empty() && t >= in_flight.front().t + latency) {
            const auto f = in_flight.front();
            in_flight.erase(in_flight.begin());
            last_sim = f.t;
            if (feed_model) { model->add_source(++frame, f.t, t, camera_at(f.yaw, f.pitch), false, t); fed.push_back(f); }
        }
    }
    // How the mouse reaches the model: every ms (default); reports_per_ms reports inside each ms (an 8 kHz mouse: 8);
    // batch: merged the way Windows hands the mouse to a raw-input listener not in front - one event every 7-9 ms, the sum
    // of the moves since the last, stamped at the newest.
    int reports_per_ms = 1;
    bool batch = false;
    long batch_dx = 0, batch_dy = 0;
    double batch_newest = 0, batch_due = 0;
    int batch_i = 0;
    void mouse_out(long dx, long dy) {
        for (int j = 0; j < reports_per_ms; ++j) {
            const long px = dx / reports_per_ms + (j < std::labs(dx) % reports_per_ms ? (dx > 0 ? 1 : -1) : 0);
            const long py = dy / reports_per_ms + (j < std::labs(dy) % reports_per_ms ? (dy > 0 ? 1 : -1) : 0);
            const double tj = t - 0.001 * double(reports_per_ms - 1 - j) / reports_per_ms;
            if (!px && !py) continue;
            if (!batch) { model->mouse.add(tj, px, py); continue; }
            batch_dx += px; batch_dy += py; batch_newest = tj;
        }
        if (batch && t >= batch_due) {
            if (batch_dx || batch_dy) model->mouse.add(batch_newest + 0.00004, batch_dx, batch_dy);
            batch_dx = batch_dy = 0;
            static constexpr double kGaps[] = {0.008, 0.007, 0.009, 0.008, 0.008, 0.0075, 0.0085};
            batch_due = t + kGaps[batch_i++ % 7] - 1e-9;
        }
    }
    std::vector<Out> in_flight;
    std::vector<Out> fed;  // the frames handed to the model (their simulation time and camera)
    struct T3 { double t, x, y; };
    std::vector<T3> history_target;
    double target_at_delay(int axis) const {
        const double when = t - delay;
        for (auto it = history_target.rbegin(); it != history_target.rend(); ++it)
            if (it->t <= when) return axis ? it->y : it->x;
        return 0;
    }
    double truth_at(double when, int axis) const {
        for (auto it = truth.rbegin(); it != truth.rend(); ++it)
            if (it->t <= when) return axis ? it->pitch : it->yaw;
        return 0;
    }
};

// 125 Hz mouse reports of a few counts (like the recorded session): < 1 rad/s camera motion.
static bool report(double t) { return (static_cast<long>(std::lround(t * 1000.0)) % 8) == 0; }
static long pattern_x(double t) { return report(t) ? long(std::lround(3.0 * std::sin(t * 2.3) + 1.5 * std::sin(t * 7.1) + 1.0 * std::sin(t * 0.7))) : 0; }
static long pattern_y(double t) { return report(t) ? long(std::lround(1.5 * std::cos(t * 1.9) + 1.0 * std::sin(t * 5.3))) : 0; }

static void fit_recovers_smoothed_camera() {
    PoseModel model;
    Game g; g.model = &model;
    for (int i = 0; i < 20000; ++i) g.step(pattern_x(g.t), pattern_y(g.t));
    model.fit();
    const auto& x = model.params(0);
    const auto& y = model.params(1);
    EXPECT(x.fitted && y.fitted, "fitted");
    // tau, gain and delay partly trade off on short windows; what matters is that smoothing is found.
    EXPECT(x.tau >= 0.05, "yaw smoothing detected: tau %.3f (true %.3f)", x.tau, g.tau);
    EXPECT(std::fabs(x.gain / g.gain_x - 1.0) < 0.2, "yaw gain %g (true %g)", x.gain, g.gain_x);
    EXPECT(std::fabs(y.gain / g.gain_y - 1.0) < 0.2, "pitch gain %g (true %g)", y.gain, g.gain_y);
    EXPECT(x.quality > 0.7, "yaw quality %.2f", x.quality);
}

// Displayed camera vs the true camera at the displayed time, and smoothness at 120 Hz.
static void prediction_is_accurate_and_continuous() {
    PoseModel model;
    Game g; g.model = &model;
    for (int i = 0; i < 20000; ++i) g.step(pattern_x(g.t), pattern_y(g.t));  // learn
    double sse = 0, hold_sse = 0, worst_step = 0, worst_true_step = 0;
    int n = 0;
    double prev_shown = 0, prev_true = 0;
    bool have_prev = false;
    for (int i = 0; i < 3000; ++i) {
        g.step(pattern_x(g.t), pattern_y(g.t));
        if (i % 8 != 0) continue;  // 125 Hz output
        const double now = g.t;
        const Prediction p = model.predict(now);
        const double shown = model.source_theta(0) + p.yaw;
        const double truth = g.truth_at(g.last_sim + p.horizon, 0);
        const double hold = model.source_theta(0);
        sse += (shown - truth) * (shown - truth);
        hold_sse += (hold - truth) * (hold - truth);
        if (have_prev) {
            worst_step = std::max(worst_step, std::fabs(shown - prev_shown));
            worst_true_step = std::max(worst_true_step, std::fabs(truth - prev_true));
        }
        prev_shown = shown; prev_true = truth; have_prev = true;
        ++n;
    }
    const double rms = std::sqrt(sse / n), hold_rms = std::sqrt(hold_sse / n);
    std::printf("  tracking rms %.2f mrad vs hold %.2f mrad; worst 8 ms step %.2f mrad (true %.2f)\n", rms * 1000, hold_rms * 1000,
                worst_step * 1000, worst_true_step * 1000);
    EXPECT(rms < hold_rms * 0.3, "prediction must beat holding the frame by a wide margin");
    EXPECT(worst_step < worst_true_step * 2.0 + 0.002, "no snaps at frame handoffs");
}

// The turn the input explains between two frames (the follow share's reference, Settings::share_from_input) is the camera's
// turn between them when only the mouse turns it; and the camera turned back by it gives the same clip-space turn as the true
// previous camera (signs and axes as main.cpp builds it).
static void input_turn_matches_camera() {
    PoseModel model;
    Game g; g.model = &model;
    for (int i = 0; i < 20000; ++i) g.step(pattern_x(g.t), pattern_y(g.t));
    model.fit();
    g.fed.clear();
    for (int i = 0; i < 3000; ++i) g.step(pattern_x(g.t), pattern_y(g.t));
    double err = 0, ref = 0, along = 0;
    int n = 0;
    for (std::size_t i = 1; i < g.fed.size(); ++i) {
        double turn[2];
        if (!model.input_turn(g.fed[i - 1].t, g.fed[i].t, turn)) continue;
        const double d[2] = {g.fed[i].yaw - g.fed[i - 1].yaw, g.fed[i].pitch - g.fed[i - 1].pitch};
        for (int k = 0; k < 2; ++k) { err += (turn[k] - d[k]) * (turn[k] - d[k]); ref += d[k] * d[k]; along += turn[k] * d[k]; }
        ++n;
    }
    // (the share is a least-squares fit against it: what matters most is its scale - the slope - not the scatter)
    const double slope = along / std::max(ref, 1e-30);
    std::printf("  input turn vs the camera's, per frame: rms %.0f%% of it, slope %.2f, over %d frames\n",
                100.0 * std::sqrt(err / std::max(ref, 1e-30)), slope, n);
    EXPECT(std::fabs(slope - 1.0) < 0.1, "the input turn has the camera's scale (slope %.2f)", slope);
    EXPECT(n > 50 && err < 0.1 * ref, "the input turn follows the camera's turn (rms %.2f of it)", std::sqrt(err / std::max(ref, 1e-30)));
    const float ue[16] = {0.98f, 0, 0, 0, 0, 1.73f, 0, 0, 0, 0, 0, 1, 0, 0, 10.0f, 0};
    Mat4 proj;
    for (int i = 0; i < 16; ++i) proj[i] = ue[i];
    const double z_sign = view_z_sign(ue);
    const CameraBasis cur = camera_at(0.4, 0.1), prev = camera_at(0.37, 0.12);
    const CameraBasis back = apply_rotation(cur, kUp, -(0.4 - 0.37), -(0.1 - 0.12), cur.pos);
    const Mat4 truth = clip_to_source_rotation(proj, view_matrix(cur, cur.pos, z_sign), view_matrix(prev, cur.pos, z_sign));
    const Mat4 built = clip_to_source_rotation(proj, view_matrix(cur, cur.pos, z_sign), view_matrix(back, cur.pos, z_sign));
    double worst = 0;
    for (int i = 0; i < 16; ++i) worst = std::max(worst, std::fabs(double(truth[i]) - double(built[i])));
    EXPECT(worst < 1e-4, "the camera turned back by the input turn matches the previous camera (worst %.2e)", worst);
}

// Driving: stretches where the camera turns by itself (steering, no input) between ones turned by the mouse. The fit keeps
// the mouse's gain (the steering frames are left out of it), and the prediction counts the camera's own turn going on as
// the rest - not the input's - once the input is a while past.
static void driving_keeps_gain() {
    PoseModel model;
    Game g; g.model = &model;
    for (int i = 0; i < 30000; ++i) {
        const bool steering = std::fmod(g.t, 4.0) > 2.0;
        g.self_turn = steering ? 0.8 * std::sin(g.t * 1.3) : 0.0;
        g.step(steering ? 0 : pattern_x(g.t), steering ? 0 : pattern_y(g.t));
    }
    model.fit();
    const auto& x = model.params(0);
    std::printf("  driving: yaw gain %g (true %g), quality %.2f\n", x.gain, g.gain_x, x.quality);
    EXPECT(std::fabs(x.gain / g.gain_x - 1.0) < 0.2, "yaw gain kept while driving: %g (true %g)", x.gain, g.gain_x);
}

static void cursor_gate_blocks_mouse() {
    PoseModel model;
    Game g; g.model = &model;
    for (int i = 0; i < 20000; ++i) g.step(pattern_x(g.t), pattern_y(g.t));
    g.feed_model = false;
    for (int i = 0; i < 5; ++i) g.step(0, 0);
    model.mouse.add(g.t + 0.0005, 400, 0);
    // Manual latency 0 (prediction mode): at the auto setting (-1 frame) the camera is interpolated
    // between two known frames and the mouse is intentionally not used.
    PoseSettings ps; ps.rotation_extrapolation = 0.0; ps.max_horizon = 0.2; ps.auto_fraction = 0.0;
    model.configure(ps);
    model.set_mouse_gate(true);
    const double open = model.predict(g.t + 0.05).yaw;
    model.set_mouse_gate(false);
    const double closed = model.predict(g.t + 0.05).yaw;
    EXPECT(std::fabs(open) > 0.05, "open gate uses the mouse (%f)", open);
    EXPECT(std::fabs(closed) < std::fabs(open) * 0.05, "closed gate ignores the mouse (%f)", closed);
}

static void auto_latency_tracks_frame_interval() {
    PoseModel model;
    Game g; g.model = &model;
    g.fps = 40.0;
    for (int i = 0; i < 6000; ++i) g.step(pattern_x(g.t), pattern_y(g.t));
    EXPECT(std::fabs(model.frame_interval() - 0.025) < 0.0015, "frame interval %.4f (40 fps)", model.frame_interval());
    EXPECT(std::fabs(model.effective_prediction() + model.frame_interval()) < 1e-9, "auto = -1 frame");
    for (double fraction : {0.5, 0.25}) {
        PoseSettings ps; ps.auto_fraction = fraction;
        model.configure(ps);
        EXPECT(std::fabs(model.effective_prediction() + fraction * model.frame_interval()) < 1e-9, "auto = -%.2f frame", fraction);
    }
    model.configure(PoseSettings{});
    double worst = 0, prev = 0; bool have = false;
    for (int i = 0; i < 2000; ++i) {
        g.step(pattern_x(g.t), pattern_y(g.t));
        if (i % 8) continue;
        const Prediction p = model.predict(g.t);
        const double shown = model.source_theta(0) + p.yaw;
        EXPECT(p.horizon <= 0.001, "auto mode never extrapolates beyond the newest frame (h %.4f)", p.horizon);
        if (have) worst = std::max(worst, std::fabs(shown - prev));
        prev = shown; have = true;
    }
    EXPECT(worst < 0.02, "auto mode output continuous (worst step %.4f rad)", worst);
}

// Auto latency 7 (XPAR adds no latency): predict_camera_time(c) shows the camera as of c exactly - whatever the latency
// percentile in use, the prediction setting, the frame time swinging or the game's latency wandering - so main.cpp can aim
// the shown camera at the present less the game's median latency.
static void camera_time_exact() {
    PoseModel model;
    Game g; g.model = &model;
    for (const double setting : {0.0, -0.016}) {
        PoseSettings ps; ps.prediction = setting;
        model.configure(ps);
        double worst = 0;
        int checked = 0;
        for (int i = 0; i < 6000; ++i) {
            g.fps = (i / 1500) % 2 ? 45.0 : 70.0;  // (frame-time swings)
            g.latency = 0.03 + 0.008 * std::sin(i * 0.0013);
            g.step(pattern_x(g.t), pattern_y(g.t));
            if (i < 600 || i % 7) continue;
            for (const double ahead : {-0.01, 0.0, 0.012, 0.03}) {
                const double c = model.source_time() + ahead;
                const Prediction p = model.predict_camera_time(c);
                worst = std::max(worst, std::fabs(model.source_time() + p.horizon - c));
                ++checked;
            }
        }
        EXPECT(checked > 1000 && worst < 1e-6, "camera time exact (prediction %.3f): worst %.2e s over %d", setting, worst, checked);
        EXPECT(model.latency_median() > 0.02 && model.latency_median() <= model.latency() + 1e-9, "median %.4f, latency in use %.4f",
               model.latency_median(), model.latency());
    }
}

// A menu with a cursor the game draws itself: the mouse moves, the camera does not. The mouse must stop
// being applied within a fraction of a second, and apply again once the camera follows it.
static void mouse_ignored_in_menus() {
    PoseModel model;
    Game g; g.model = &model;
    for (int i = 0; i < 20000; ++i) g.step(pattern_x(g.t), pattern_y(g.t));  // learn
    const bool before = model.camera_follows_mouse();
    g.menu = true;
    for (int i = 0; i < 1500; ++i) g.step(pattern_x(g.t), pattern_y(g.t));
    const bool in_menu = model.camera_follows_mouse();
    const double yaw_in_menu = std::fabs(model.predict(g.t).yaw);
    g.menu = false;
    for (int i = 0; i < 1500; ++i) g.step(pattern_x(g.t), pattern_y(g.t));
    const bool after = model.camera_follows_mouse();
    std::printf("mouse in a menu: follows before %d, in the menu %d (predicted turn %.4f rad), after %d\n", before, in_menu,
                yaw_in_menu, after);
    EXPECT(before && !in_menu && after, "mouse ignored only while the camera does not follow it");
    EXPECT(yaw_in_menu < 1e-3, "no predicted turn in the menu (%.4f rad)", yaw_in_menu);
}

// A long stretch where the mouse moves slowly and the camera does not (an inventory with a cursor the game draws,
// movements too small for the "camera follows the mouse" check to judge): the learned gain survives it.
static void gain_survives_menus() {
    PoseModel model;
    Game g; g.model = &model;
    for (int i = 0; i < 20000; ++i) g.step(pattern_x(g.t), pattern_y(g.t));  // learn
    const double before_x = model.params(0).gain, before_y = model.params(1).gain;
    g.menu = true;
    for (int i = 0; i < 45000; ++i) {  // 45 s: the whole fit window
        const bool tick = (static_cast<long>(std::lround(g.t * 1000.0)) % 40) == 0;  // 25 small moves a second
        g.step(tick ? (std::sin(g.t) > 0 ? 1 : -1) : 0, tick ? 1 : 0);
    }
    const double after_x = model.params(0).gain, after_y = model.params(1).gain;
    std::printf("gain through a long menu: yaw %.6g -> %.6g, pitch %.6g -> %.6g\n", before_x, after_x, before_y, after_y);
    EXPECT(std::fabs(after_x / before_x - 1.0) < 0.05 && std::fabs(after_y / before_y - 1.0) < 0.05, "the learned gains survive a long menu");
}

static void world_up_detection() {
    WorldUp up;
    for (int i = 0; i < 20; ++i) up.add(camera_at(i * 0.3, 0.1 * std::sin(i)));
    const Vec3 u = up.get();
    EXPECT(u.z == 1.0 && u.x == 0.0 && u.y == 0.0, "world up %f %f %f", u.x, u.y, u.z);
    // An estimated camera whose up has drifted 30 degrees off the coordinate axes (turning around it,
    // looking up and down): followed, not snapped back to z.
    const double tilt = 30.0 * 3.14159265358979 / 180.0;
    const Vec3 true_up{std::sin(tilt), 0, std::cos(tilt)}, a{std::cos(tilt), 0, -std::sin(tilt)}, b{0, 1, 0};  // a, b span the horizontal
    WorldUp drifted;
    for (int i = 0; i < 400; ++i) {
        const double heading = 0.02 * i, pitch = 0.4 * std::sin(0.05 * i);
        CameraBasis c{};
        const Vec3 level = a * std::cos(heading) + b * std::sin(heading);  // horizontal forward
        c.right = a * std::sin(heading) - b * std::cos(heading);           // horizontal, perpendicular to it
        c.fwd = level * std::cos(pitch) + true_up * std::sin(pitch);
        c.up = true_up * std::cos(pitch) - level * std::sin(pitch);
        drifted.add(c);
    }
    const Vec3 d = drifted.get();
    const double err = std::acos(std::min(1.0, dot(d, true_up))) * 180.0 / 3.14159265358979;
    std::printf("world up of a drifted estimated camera: %.3f %.3f %.3f (true %.3f %.3f %.3f), error %.2f deg\n", d.x, d.y, d.z,
                true_up.x, true_up.y, true_up.z, err);
    EXPECT(err < 0.5, "a drifted up axis is followed (error %.2f deg)", err);
}

// FrameClock: a game simulating at a steady 60 Hz whose presents come late now and then (one in five 6 ms
// late) is timed at its steady pace, never after a frame was presented; a skipped frame starts it again.
static void frame_clock_tests() {
    fw::FrameClock clock;
    double worst = 0, later = 0;
    std::uint64_t frame = 100;
    for (int i = 0; i < 300; ++i, ++frame) {
        const double sim = i / 60.0, presented = sim + 0.002 + (i % 5 == 4 ? 0.006 : 0.0);
        const double t = clock.next(frame, presented);
        if (i > 20) worst = std::max(worst, std::fabs((t - sim) - 0.002 - 0.0012));  // (a steady offset is fine: about the mean delay)
        later = std::max(later, t - presented);
    }
    std::printf("frame clock: off the steady pace by at most %.2f ms, after the present by %.2f ms\n", worst * 1000, later * 1000);
    EXPECT(worst < 0.0015, "late presents do not move the frame times (%.2f ms)", worst * 1000);
    EXPECT(later <= 0.0, "never after the present");
    const double gap = clock.next(frame + 5, 10.0);
    EXPECT(gap == 10.0, "a skipped frame starts again from the presented time");
}

static double tick_rand(std::uint32_t& s) { s = s * 1664525u + 1013904223u; return double(s >> 8) / double(1u << 24); }

// Even pacing (PoseSettings::input_paced): a game simulating in 60 Hz ticks, drawn at ~47 fps, its frames coming evenly with
// one tick or two of turn (EDF6), the right stick held throughout, the learned stick gain 60% off (as EDF6's was) - the turn
// shown at 120 Hz in the steady part, one frame back (Auto). Off: its steps follow the frames' ticks; on: even.
static double paced_turn_spread(bool paced, double* mean_step = nullptr) {
    PoseModel m;
    PoseSettings ps; ps.auto_fraction = 0.5; ps.use_stick = true; ps.use_mouse = false; ps.freeze_fit = true; ps.input_paced = paced;
    m.configure(ps);
    AxisParams yaw{}, pitch{};
    yaw.stick_gain = 0.8; yaw.stick_power = 1; yaw.tau = 0; yaw.delay = 0;
    m.seed(yaw, pitch);
    m.set_mouse_gate(true);
    const double rate = 0.5, tick = 1.0 / 60.0, frame = 1.0 / 47.0;
    std::uint32_t seed = 3;
    double theta = 0, next_tick = tick, next_frame = frame, next_refresh = 0;
    std::uint64_t id = 1;
    struct Pending { double at, content; std::uint64_t id; };
    std::vector<Pending> pending;
    std::vector<double> shown;
    for (double t = 0; t < 4.0; t += 0.0005) {
        const bool held = t >= 0.2;
        m.stick.add(t, held ? 1.0 : 0.0, 0.0);
        while (t >= next_tick) { if (held) theta += rate * tick; next_tick += tick; }
        if (t >= next_frame) { pending.push_back({next_frame + 0.006 + 0.004 * tick_rand(seed), theta, id++}); next_frame += frame; }
        for (std::size_t i = 0; i < pending.size();)
            if (t >= pending[i].at) {
                m.add_source(pending[i].id, pending[i].at, t, camera_at(pending[i].content, 0), false, t);
                pending.erase(pending.begin() + std::ptrdiff_t(i));
            } else ++i;
        if (t >= next_refresh) {
            m.set_position_clock(t);
            const Prediction p = m.predict(t);
            if (t > 2.0) shown.push_back(m.source_theta(0) + p.yaw);
            next_refresh += 1.0 / 120.0;
        }
    }
    double sum = 0, sq = 0;
    for (std::size_t i = 1; i < shown.size(); ++i) { const double d = shown[i] - shown[i - 1]; sum += d; sq += d * d; }
    const double n = double(shown.size() - 1), mean = sum / n;
    if (mean_step) *mean_step = mean;
    return std::sqrt(std::max(sq / n - mean * mean, 0.0));
}
static void input_paced_tests() {
    double mean_off = 0, mean_on = 0;
    const double off = paced_turn_spread(false, &mean_off), on = paced_turn_spread(true, &mean_on);
    std::printf("input-paced turn: a refresh's step %.3f / %.3f mrad (true %.3f), spread off %.3f mrad, on %.3f mrad\n",
                mean_off * 1000, mean_on * 1000, 0.5 / 120 * 1000, off * 1000, on * 1000);
    EXPECT(on < off * 0.3, "the turn shown is even with input pacing (spread %.3f against %.3f mrad)", on * 1000, off * 1000);
    EXPECT(std::fabs(mean_on / (0.5 / 120) - 1.0) < 0.05, "...at the game's own rate (%.3f against %.3f mrad)", mean_on * 1000, 0.5 / 120 * 1000);
}

// A game played with a controller: the camera turns at a rate the right stick sets, through a squared
// response curve. The model learns gain and curve; predicting with the held stick beats both holding the
// frame and the same model with the controller option off.
static double stick_x(double t) { return 0.9 * std::sin(t * 0.9) + 0.3 * std::sin(t * 3.1); }
static double stick_y(double t) { return 0.5 * std::sin(t * 0.6 + 1.0); }
static void controller_stick() {
    PoseModel model;
    Game g; g.model = &model;
    g.gain_x = g.gain_y = 0;  // no mouse
    g.stick_gain_x = 2.5; g.stick_gain_y = -1.2;
    for (int i = 0; i < 20000; ++i) { g.sx = stick_x(g.t); g.sy = stick_y(g.t); g.step(0, 0); }
    model.fit();
    const auto& x = model.params(0);
    const auto& y = model.params(1);
    std::printf("  stick fit: yaw %.2f rad/s curve %.0f, pitch %.2f rad/s curve %.0f (true %.2f, %.2f, curve %.0f)\n", x.stick_gain,
                x.stick_power, y.stick_gain, y.stick_power, g.stick_gain_x, g.stick_gain_y, g.stick_power);
    EXPECT(std::fabs(x.stick_gain / g.stick_gain_x - 1.0) < 0.2 && x.stick_power == g.stick_power, "yaw stick gain and curve learned");
    EXPECT(std::fabs(y.stick_gain / g.stick_gain_y - 1.0) < 0.25, "pitch stick gain learned (sign included)");
    EXPECT(x.gain == 0, "no mouse gain from stick-only play (%g)", x.gain);
    // (the presenter warps once both axes reach kMinFitQuality - Settings::wait_for_model: controller play alone must get there)
    EXPECT(x.quality >= kMinFitQuality && y.quality >= kMinFitQuality, "stick-only play trusted for warping (quality yaw %.2f, pitch %.2f)", x.quality, y.quality);
    // Tracking with the latency the presenter uses in games without HUD layers (1/4 frame behind): two
    // identical sessions (the patterns are deterministic), with the controller option on and off.
    auto track = [&](bool use_stick) {
        PoseModel m;
        Game h; h.model = &m;
        h.gain_x = h.gain_y = 0; h.stick_gain_x = g.stick_gain_x; h.stick_gain_y = g.stick_gain_y;
        PoseSettings ps; ps.auto_fraction = 0.25; ps.use_stick = use_stick;
        m.configure(ps);
        double sse = 0, hold_sse = 0;
        int n = 0;
        for (int i = 0; i < 23000; ++i) {
            h.sx = stick_x(h.t); h.sy = stick_y(h.t); h.step(0, 0);
            if (i < 20000 || i % 8) continue;  // learn, then measure at 125 Hz
            const Prediction p = m.predict(h.t);
            const double shown = m.source_theta(0) + p.yaw, truth = h.truth_at(h.last_sim + p.horizon, 0);
            sse += (shown - truth) * (shown - truth);
            hold_sse += (m.source_theta(0) - truth) * (m.source_theta(0) - truth);
            ++n;
        }
        return std::make_pair(std::sqrt(sse / n), std::sqrt(hold_sse / n));
    };
    const auto with_stick = track(true), without = track(false);
    std::printf("  stick tracking rms %.2f mrad, option off %.2f mrad, holding the frame %.2f mrad\n",
                with_stick.first * 1000, without.first * 1000, with_stick.second * 1000);
    EXPECT(with_stick.first < without.first * 0.5, "the held stick predicts the camera clearly better than without it");
}

// Mouse and controller in one session (3 s of each in turn), with scripted camera swings now and then (a grab: the game turns
// the camera 2 rad/s for half a second while the mouse barely moves). Both gains are learned, and the swings do not pull the
// mouse gain up: stick stretches have no mouse counts and must not be taken for the game's own camera.
static void mixed_input_and_swings() {
    PoseModel model;
    Game g; g.model = &model;
    g.stick_gain_x = 2.5; g.stick_gain_y = -1.2;
    for (int i = 0; i < 40000; ++i) {
        const double phase = std::fmod(g.t, 6.0);
        const bool stick = phase >= 3.0, swing = std::fmod(g.t, 13.0) < 0.5 && !stick;
        g.sx = stick ? stick_x(g.t) : 0.0; g.sy = stick ? stick_y(g.t) : 0.0;
        g.self_turn = swing ? 2.0 : 0.0;
        const long dx = stick ? 0 : swing ? (report(g.t) ? 1 : 0) : pattern_x(g.t), dy = stick || swing ? 0 : pattern_y(g.t);
        g.step(dx, dy);
        if (i == 20000) model.fit();
    }
    model.fit();
    const auto& x = model.params(0);
    const auto& y = model.params(1);
    std::printf("  mixed input: mouse gain yaw %g pitch %g (true %g %g), stick yaw %.2f curve %.0f, pitch %.2f curve %.0f rad/s (true %.2f %.2f, "
                "curve %.0f)\n", x.gain, y.gain, g.gain_x, g.gain_y, x.stick_gain, x.stick_power, y.stick_gain, y.stick_power, g.stick_gain_x,
                g.stick_gain_y, g.stick_power);
    EXPECT(std::fabs(x.gain / g.gain_x - 1.0) < 0.2, "mouse yaw gain with stick play and swings (%g, true %g)", x.gain, g.gain_x);
    EXPECT(std::fabs(x.stick_gain / g.stick_gain_x - 1.0) < 0.25, "stick yaw gain with mouse play (%.2f, true %.2f)", x.stick_gain, g.stick_gain_x);
    // (the pitch stick held about half way: judged through the curve tried, its movement fell short for the squared curve and the
    // straight one won - gain 0.52 of 1.20)
    EXPECT(std::fabs(y.stick_gain / g.stick_gain_y - 1.0) < 0.25 && y.stick_power == g.stick_power, "stick pitch gain and curve with mouse play "
           "(%.2f curve %.0f, true %.2f curve %.0f)", y.stick_gain, y.stick_power, g.stick_gain_y, g.stick_power);
}

// The presenter fits on a worker thread: same parameters as the fit done right away, mouse and stick.
static void worker_fit_matches() {
    auto run = [](bool async_fit, bool stick) {
        PoseModel m;
        Game g; g.model = &m;
        if (stick) { g.stick_gain_x = 2.0; g.stick_gain_y = -1.0; }
        PoseSettings ps; ps.async_fit = async_fit;
        m.configure(ps);
        for (int i = 0; i < 12000; ++i) {
            g.sx = stick_x(g.t); g.sy = stick_y(g.t);
            g.step(pattern_x(g.t), pattern_y(g.t));
            if (async_fit) m.finish_fit();  // (each fit is applied before the next frame, as with the fit done right away)
        }
        return std::make_pair(m.params(0), m.params(1));
    };
    for (bool stick : {false, true}) {
        const auto now = run(false, stick), worker = run(true, stick);
        const bool same = now.first.gain == worker.first.gain && now.first.tau == worker.first.tau && now.first.delay == worker.first.delay &&
                          now.second.gain == worker.second.gain && now.first.stick_gain == worker.first.stick_gain &&
                          now.first.stick_power == worker.first.stick_power && now.second.stick_gain == worker.second.stick_gain;
        EXPECT(same, "worker-thread fit gives the same parameters (%s): yaw gain %.6g vs %.6g, stick %.4g vs %.4g", stick ? "mouse + stick" : "mouse",
               now.first.gain, worker.first.gain, now.first.stick_gain, worker.first.stick_gain);
    }
}

// Walking backwards at 60 fps, the presenter taking two frames in three (frame numbers skip: DOOM Eternal while recording a clip,
// 2026-11-15). The position shown is the walk's a game frame and the latency back: over a skipped number it was put at the
// newer frame's position a whole step early - ahead of that, while the older picture was still shown. Behind it (waiting
// for the next frame over the gap) is allowed: a frame the presenter never took cannot be shown.
static void position_across_skipped_frames() {
    for (const int drop_every : {0, 3, 2}) {  // (2: every other frame missing - no two frames in a row)
        PoseModel model;
        const double fps = 60.0, speed = 120.0, latency = 0.030;  // (units a second, backwards along the view)
        auto camera_then = [&](double t) { CameraBasis c = camera_at(0, 0); c.pos = c.fwd * (-speed * t); return c; };
        std::uint64_t frame = 0;
        double next_frame_t = 0, worst_back = 0, worst_ahead = 0, prev = 0;
        bool have = false;
        for (int r = 0; r < 600; ++r) {
            const double now = r / 120.0;
            while (next_frame_t + latency <= now) {
                ++frame;
                if (!drop_every || frame % drop_every)
                    model.add_source(frame, next_frame_t, next_frame_t + latency, camera_then(next_frame_t), false, next_frame_t + latency);
                next_frame_t += 1.0 / fps;
            }
            if (now < 1.0) continue;  // (the frame interval and the latency learnt)
            model.set_position_clock(now);
            const Prediction p = model.predict(now);
            const double along = -dot(p.camera.pos, camera_at(0, 0).fwd);  // (how far back it has walked)
            if (have) worst_back = std::max(worst_back, prev - along);
            worst_ahead = std::max(worst_ahead, along - speed * (now - latency - 1.0 / fps));
            prev = along; have = true;
        }
        const double per_refresh = speed / 120.0;
        EXPECT(worst_back < 0.05 * per_refresh && worst_ahead < 0.05 * per_refresh,
               "every %d-th frame missing: the position shown went back the walk %.2f, ahead of it %.2f (walk %.2f a refresh)",
               drop_every, worst_back, worst_ahead, per_refresh);
    }
}

// A camera with no smoothing and no delay (the XPAR test game): fitted as one (kNoSmoothing). Without that entry the grid's
// tau 0 is the previous turn carried on with the mouse on top, and this fitted 30 ms of smoothing and 30 ms of delay, gain
// 3-9% high. With the glide (PoseModel::glide) a short
// smoothing with the delay as much later is the same camera - the input it has not shown yet glides in - and the gain comes out
// right: taken too (Anomaly is learned as 5 ms of smoothing and 10 ms of delay).
// case: 0 every ms (in front), 1 merged into ~8 ms batches (Windows, a listener not in front - XPAR's), 2 an 8 kHz mouse
// in front, 3 an 8 kHz mouse merged, 4 every ms with the game reading its input 20 ms before it stamps the frame (DOOM
// Eternal: fits a -20 ms delay); spread false: every event counted at its stamp (before the spread - printed, not checked)
static void fit_unsmoothed_camera(int input_case = 0, bool spread = true) {
    const double kPi = 3.14159265358979;
    auto sn = [&](double t, double period) { return std::sin(2 * kPi * t / period); };
    static const char* kCase[] = {"every ms", "8 ms batches", "8 kHz", "8 kHz in 8 ms batches", "input read 20 ms before the frame"};
    for (int path = 0; path < 3; ++path) {
        PoseModel model;
        model.mouse.set_spread(spread);
        // (batched: the spread is checked here, not the no-smoothing gate - with the batches the no-smoothing fit does not get
        // under the gate's 0.5x of the best smoothed one's error; the gate stays as the installed games' replays judged it)
        const double gate = PoseModel::no_smoothing_gate;
        if (input_case == 1 || input_case == 3) PoseModel::no_smoothing_gate = 1.0;
        Game g; g.model = &model;
        g.batch = input_case == 1 || input_case == 3;
        g.reports_per_ms = input_case >= 2 ? 8 : 1;
        g.tau = 1e-6; g.delay = input_case == 4 ? 0.02 : 0.0; g.fps = 41.1; g.latency = 0.02; g.gain_x = 0.0005; g.gain_y = 0.0005;
        double sent[2] = {0, 0};
        for (int i = 0; i < 20000; ++i) {
            const double t = g.t + 0.001;
            // (the test game's turn, aim and strafe paths - the mouse sent every ms as it does)
            const double yaw = path == 0 ? 0.9 * sn(t, 2.0) + 0.21 * sn(t, 0.9) : path == 1 ? 0.45 * sn(t, 1.8) + 0.12 * sn(t, 0.6) : 0.6 * sn(t, 2.2);
            const double pitch = path == 0 ? 0.05 * sn(t, 1.3) : path == 1 ? 0.04 * sn(t, 1.2) : 0.04 * sn(t, 1.1);
            const long dx = std::lround((yaw - sent[0]) / g.gain_x), dy = std::lround((pitch - sent[1]) / g.gain_y);
            sent[0] += dx * g.gain_x; sent[1] += dy * g.gain_y;
            g.step(dx, dy);
        }
        model.fit();
        PoseModel::no_smoothing_gate = gate;
        const auto& x = model.params(0);
        if (!spread) {
            std::printf("  (without the spread, %s, path %d: tau %.0f ms, delay %.0f ms, gain %+.1f%%, quality %.3f)\n", kCase[input_case],
                        path, x.tau * 1000, x.delay * 1000, (x.gain / g.gain_x - 1.0) * 100, x.quality);
            continue;
        }
        const double gain_margin = input_case == 0 || input_case == 2 ? 0.01 : 0.02;
        const double want_delay = input_case == 4 ? -0.02 : 0.0;
        const bool same = x.tau == kNoSmoothing ? std::fabs(x.delay - want_delay) < 1e-9
                                                : x.tau <= 0.03 + 1e-9 && std::fabs(x.delay - want_delay - x.tau) < 1e-9;
        EXPECT(x.fitted && same, "%s, path %d: no smoothing (or as much smoothing as delay), the delay fitted (tau %.0f ms, delay %.0f ms)",
               kCase[input_case], path, x.tau * 1000, x.delay * 1000);
        EXPECT(std::fabs(x.gain / g.gain_x - 1.0) < gain_margin, "%s, path %d: yaw gain %g (true %g)", kCase[input_case], path, x.gain, g.gain_x);
        // (batched: the moves inside each batch are spread evenly, not where they were - the rest of the error)
        EXPECT(x.quality > (gain_margin > 0.01 ? 0.97 : 0.98), "%s, path %d: yaw quality %.3f", kCase[input_case], path, x.quality);
    }
}

// Movement interpolation limit (PoseSettings::movement_refreshes): walking at 60 fps, shown at 120 Hz. With 0 the position
// shown is the newest frame's at every refresh; with 1 (half the frame interval) it has glided there by the half and no
// farther behind than without a limit before it; with a limit above the interval, the same as without. The turn the input
// gives is the same throughout.
static void movement_limit_windows() {
    const double fps = 60.0, speed = 120.0, latency = 0.030, refresh = 1.0 / 120.0;
    auto camera_then = [&](double t) { CameraBasis c = camera_at(0.3 * t, 0.0); c.pos = c.fwd * (-speed * t); return c; };
    const int limits[4] = {-1, 0, 1, 8};
    PoseModel models[4];
    for (int i = 0; i < 4; ++i) { PoseSettings ps; ps.movement_refreshes = limits[i]; models[i].configure(ps); models[i].set_refresh_interval(refresh); }
    std::uint64_t frame = 0;
    double next_frame_t = 0, newest_t = 0;
    double worst_zero = 0, worst_one_late = 0, worst_one_vs_free = 0, worst_big = 0, free_late = 0;
    for (int r = 0; r < 600; ++r) {
        const double now = r / 120.0;
        while (next_frame_t + latency <= now) {
            ++frame;
            for (auto& m : models) m.add_source(frame, next_frame_t, next_frame_t + latency, camera_then(next_frame_t), false, next_frame_t + latency);
            newest_t = next_frame_t;
            next_frame_t += 1.0 / fps;
        }
        if (now < 1.0) continue;
        double behind[4];
        for (int i = 0; i < 4; ++i) {
            models[i].set_position_clock(now);
            behind[i] = length(models[i].predict(now).camera.pos - camera_then(newest_t).pos);
        }
        const double since = now - (newest_t + latency);  // (the newest frame has been shown this long)
        worst_zero = std::max(worst_zero, behind[1]);
        worst_one_vs_free = std::max(worst_one_vs_free, behind[2] - behind[0]);
        worst_big = std::max(worst_big, std::fabs(behind[3] - behind[0]));
        if (since >= 0.5 / fps) {
            worst_one_late = std::max(worst_one_late, behind[2]); free_late = std::max(free_late, behind[0]);
        }
    }
    EXPECT(worst_zero < 1e-3, "no interpolation: the position shown is the newest frame's (off by %.4f)", worst_zero);
    EXPECT(worst_one_vs_free < 1e-3, "one refresh: never farther behind the newest frame than without a limit (%.4f)", worst_one_vs_free);
    EXPECT(free_late > 0.1 && worst_one_late < 0.5 * free_late, "one refresh: the glide has ended by half the interval (%.3f against %.3f)", worst_one_late, free_late);
    EXPECT(worst_big < 1e-3, "a limit past the frame interval is no limit (%.4f)", worst_big);
}


// report_speed: with Windows' 8 ms merged reports (their arrival jittered) the speed stays close to the true one, where the counts
// in the last 16 ms swing; it stops soon after the mouse does, and a move after a rest is not spread back over the rest.
static void report_speed_rules() {
    const std::int64_t freq = 10000000, ms = freq / 1000;
    static PredictFeed f{};
    auto add = [&](std::int64_t q, int dx) {
        f.raw[f.raw_count % PredictFeed::kRing] = {q, dx, 0};
        f.raw_count = f.raw_count + 1;
    };
    std::mt19937 rng(5);
    std::uniform_int_distribution<int> jitter(-5000, 5000);  // (+-0.5 ms, in ticks)
    const std::int64_t start = 100 * freq;
    double counted = 0, worst_new = 0, worst_old = 0;
    std::int64_t last = start, last_exact = start;
    for (int i = 1; i <= 250; ++i) {  // (2 s at 5000 counts a second)
        const std::int64_t exact = start + i * 8 * ms, q = exact + jitter(rng);
        counted += 5000.0 * double(q - last) / double(freq);
        add(q, int(std::lround(counted)));  // (each report: the move since the one before it)
        counted -= std::lround(counted);
        last = q; last_exact = exact;
        if (i < 10) continue;
        for (std::int64_t t = q; t < exact + 7 * ms; t += ms) {
            double v[2], c[2];
            report_speed(f, t, freq, v);
            recent_counts(f, t, std::int64_t(kFeedWindow * double(freq)), c);
            worst_new = std::max(worst_new, std::fabs(v[0] / 5000.0 - 1.0));
            worst_old = std::max(worst_old, std::fabs(c[0] / kFeedWindow / 5000.0 - 1.0));
        }
    }
    EXPECT(worst_new < 0.02 && worst_old > 0.2, "8 ms reports: the speed %.3f off at worst (the last 16 ms: %.3f)", worst_new, worst_old);
    double v[2];
    report_speed(f, last_exact + 12 * ms, freq, v);
    EXPECT(v[0] > 4000.0, "held until a report is well overdue (%.0f)", v[0]);
    report_speed(f, last + 17 * ms, freq, v);
    EXPECT(v[0] == 0.0, "stopped: nothing 17 ms after the last report (%.0f)", v[0]);
    add(last + 500 * ms, 80);
    report_speed(f, last + 501 * ms, freq, v);
    EXPECT(std::fabs(v[0] - 5000.0) < 1.0, "the first report after a rest over the window (%.0f)", v[0]);
    add(last + 508 * ms, 80);
    report_speed(f, last + 509 * ms, freq, v);
    EXPECT(std::fabs(v[0] - 10000.0) < 1.0, "...two of them too, not spread back over the rest (%.0f)", v[0]);
    // The product's speed is always from report times (E020); report times out of order are the one case taken over the fixed
    // 16 ms window instead.
    EXPECT(report_speed(f, last + 509 * ms, freq, v), "ordered reports: report times used");
    add(last + 506 * ms, 40);  // (stamped before the report ahead of it)
    double w[2], c[2];
    EXPECT(!report_speed(f, last + 507 * ms, freq, v), "reports out of order: report times refused");
    mouse_speed(f, last + 507 * ms, freq, w);
    recent_counts(f, last + 507 * ms, std::int64_t(kFeedWindow * double(freq)), c);
    EXPECT(std::fabs(w[0] - c[0] / kFeedWindow) < 1e-9 && w[0] > 0, "...and the speed falls back to the last 16 ms (%.0f)", w[0]);
}

// view_target (the view turn): what waits at the game's device counts in full, the speed only over the rest of the horizon past
// now; only the predictive view selected turns (a saved Late view or legacy value reads as Off - camera_selection).
static void view_target_rules() {
    static PredictFeed f{};
    const std::int64_t freq = 10000000, ms = freq / 1000, now = 50 * freq;
    for (int i = 0; i < 200; ++i) f.raw[i] = {now - (199 - i) * ms, 10, 5};  // (10000, 5000 counts a second)
    f.raw_count = 200;
    f.ok = 1; f.pitch_ok = 1; f.reason = kFeedOn; f.horizon_ms = 30.0f; f.published_qpc = now - ms;
    Settings s{};
    s.enabled = 1; s.predict_camera = kCameraPredict; s.predict_strength = 1.0f;
    const double unread[2] = {120.0, 60.0};
    double t[2];
    LONG reason;
    EXPECT(view_target(f, s, false, true, now, now - 12 * ms, freq, unread, t, reason) && reason == kFeedOn, "turning (reason %ld)", long(reason));
    EXPECT(std::fabs(t[0] - 300.0) < 5.0 && std::fabs(t[1] - 150.0) < 3.0, "unread + speed x (horizon - age): %.1f, %.1f (300, 150)", t[0], t[1]);
    f.ahead_ms = 14.0f;  // (E048: a view read from the engine goes by how far the shown camera runs ahead of it)
    view_target(f, s, false, true, now, now - 4 * ms, freq, unread, t, reason, nullptr, false, true);
    EXPECT(std::fabs(t[0] - 220.0) < 5.0, "an engine view: unread + speed x (ahead - age): %.1f (220)", t[0]);
    f.ahead_ms = 100;  // (a picture that stood still once made it so)
    view_target(f, s, false, true, now, now - 4 * ms, freq, unread, t, reason, nullptr, false, true);
    EXPECT(std::fabs(t[0] - 680.0) < 5.0, "never more than 60 ms by itself: %.1f (680)", t[0]);
    {   // Balanced's covered time (camera_update.hpp): cameras a line of 1 rad/s, the rendered ones at `from`..`to` seconds
        auto found = [](double from, double to) { return latest_covered(-0.05, 0.05, [&](double x) { return std::max({0.0, x - to, from - x}); }); };
        EXPECT(found(-1, 1) == 0.05, "all covered: the newest");
        EXPECT(std::fabs(found(-0.06, 0.012) - 0.012) < 3e-4, "covered up to a time: that time (%.4f)", found(-0.06, 0.012));
        EXPECT(std::fabs(found(0.02, 0.03) - 0.03) < 3e-4, "covered in the middle only: its newest end, not the oldest time (%.4f)", found(0.02, 0.03));
        EXPECT(found(0.06, 0.08) == 0.05, "both rendered ahead of all of it: the newest, the nearest to them (%.4f)", found(0.06, 0.08));
        EXPECT(std::fabs(found(-0.09, -0.07) + 0.05) < 1e-9, "both behind: the oldest");
    }
    // The pitch while only the yaw's turn per count is learned (E075: the fit said -0.00259, the game turned -0.00079)
    EXPECT(pitch_until_learned(0.00106, -0.00259) == -0.00106, "a fit far too large: its direction, the yaw's amount");
    EXPECT(pitch_until_learned(-0.00106, 0.0008) == 0.0008, "a fit within the yaw's: as it is");
    EXPECT(pitch_until_learned(0.00106, 0) == 0, "no fit: not known");
    EXPECT(std::fabs(read_in_use(1.0, 1.04) - 1.002) < 1e-9 && std::fabs(read_in_use(1.0, 1.001) - 1.0009) < 1e-9 && read_in_use(1.0, 0.99) == 1.0,
           "a learned read: 2 ms late, before the image's stamp, never earlier than learned");
    {   // Balanced where the images come turned ahead (Settings::steady_balanced)
        TurnedImages turned;
        CameraUpdate u{};
        u.active = kCameraOff; u.reason = kViewStationary;
        turned.image(u);
        EXPECT(!turned.on, "a resting view says nothing: not turned yet");
        u.active = kCameraPredict; u.reason = kFeedOn;
        turned.image(u);
        EXPECT(turned.on, "a turned image");
        u.active = kCameraOff; u.reason = kViewStationary;
        turned.image(u);
        EXPECT(turned.on, "the mouse rests: still a game whose images come turned");
        u.reason = kFeedOff;
        turned.image(u);
        EXPECT(!turned.on, "switched off: not turned any more");
        EXPECT(std::fabs(steady_ahead(0.06, 0, 0.001) - 0.020) < 1e-9, "35%% of the way to now, one report back (%.4f)", steady_ahead(0.06, 0, 0.001));
        EXPECT(steady_ahead(0.01, 0.005, 0.008) == 0, "never behind the camera of no look-ahead (%.4f)", steady_ahead(0.01, 0.005, 0.008));
    }
    f.ahead_ms = 0;
    view_target(f, s, false, true, now, now - 4 * ms, freq, unread, t, reason, nullptr, false, true);
    EXPECT(std::fabs(t[0] - 120.0) < 1e-6, "shown at or behind its image: the unread counts alone (%.1f)", t[0]);
    view_target(f, s, false, true, now, now - 40 * ms, freq, unread, t, reason);
    EXPECT(std::fabs(t[0] - 120.0) < 1e-6, "a read older than the horizon: what is known, no more (%.1f)", t[0]);
    s.predict_strength = 0;
    f.horizon_ms = 0;
    view_target(f, s, false, true, now, now - 12 * ms, freq, unread, t, reason);
    EXPECT(reason == kFeedOn && t[0] == 120 && t[1] == 60, "no forecast: the unread input alone needs no horizon (the late fallback)");
    for (const std::uint32_t retired : {1u, 3u}) {
        s.predict_camera = retired;
        view_target(f, s, false, true, now, now - 12 * ms, freq, unread, t, reason);
        EXPECT(reason == kFeedOff && t[0] == 0 && t[1] == 0, "selection %u (Late view, legacy input): no turn", retired);
    }
    s.predict_camera = kCameraPredict;
    s.predict_strength = 0.5f;
    f.horizon_ms = 30;
    view_target(f, s, false, true, now, now - 12 * ms, freq, unread, t, reason);
    EXPECT(std::fabs(t[0] - 210) < 3, "strength only scales forecast");
    f.raw[199].dx = -10;
    view_target(f, s, false, true, now, now - 12 * ms, freq, unread, t, reason);
    EXPECT(t[0] == 120 && t[1] > 60, "reversal cancels speculation on its own axis");
    view_target(f, s, false, true, now + 14 * ms, now, freq, unread, t, reason);
    EXPECT(t[0] == 120 && t[1] == 60, "stale report keeps only measured input");
    view_target(f, s, false, true, now, now + ms, freq, unread, t, reason);
    EXPECT(reason == kViewStale && !t[0] && !t[1], "future read rejected");
    f.pitch_ok = 0;
    view_target(f, s, false, true, now, now - 12 * ms, freq, unread, t, reason);
    EXPECT(t[1] == 0.0, "past the pitch limit: yaw only (%.1f)", t[1]);
    EXPECT(!view_target(f, s, true, true, now, now - 12 * ms, freq, unread, t, reason) && t[0] == 0.0, "the menu open: no turn");
    view_target(f, s, false, false, now, now - 12 * ms, freq, unread, t, reason);
    EXPECT(t[0] == 0.0 && reason == kFeedNotTrusted, "not trusted: no turn");
}

// forecast_ease (the predictive view only): a slowing or stopping axis eases its own forecast, from the reports present at render;
// steady or faster motion, rests and thin evidence keep it.
static void forecast_ease_rules() {
    const std::int64_t freq = 10000000, ms = freq / 1000, start = 100 * freq;
    static PredictFeed f{};
    auto add = [&](std::int64_t q, int dx, int dy) {
        f.raw[f.raw_count % PredictFeed::kRing] = {q, dx, dy};
        f.raw_count = f.raw_count + 1;
    };
    double e[2];
    auto ease_at = [&](std::int64_t t, double rest = 0.028) {
        double speed[2];
        report_speed(f, t, freq, speed);
        forecast_ease(f, t, freq, speed, rest, e);
    };
    // Sustained motion: 8 ms and 1 ms reports, their arrival jittered, counts as the time between them gave.
    std::mt19937 rng(9);
    for (const int every : {8, 1}) {
        f.raw_count = 0;
        std::uniform_int_distribution<int> jitter(-every * 625, every * 625);  // (+-1/16 of the interval, in ticks)
        double counted[2] = {}, least = 1.0;
        std::int64_t last = start;
        for (int i = 1; i <= 200; ++i) {
            const std::int64_t exact = start + i * every * ms, q = exact + jitter(rng);
            const double speed[2] = {5000.0, 1500.0};
            int m[2];
            for (int a = 0; a < 2; ++a) {
                counted[a] += speed[a] * double(q - last) / double(freq);
                m[a] = int(std::lround(counted[a]));
                counted[a] -= m[a];
            }
            if (m[0] || m[1]) add(q, m[0], m[1]);
            last = q;
            if (i < 40 / every + 4) continue;
            for (std::int64_t t = q; t < exact + every * ms; t += ms / 4) {
                ease_at(t);
                least = std::min({least, e[0], e[1]});
            }
        }
        EXPECT(least == 1.0, "steady %d ms reports: the forecast kept (%.3f at worst)", every, least);
    }
    // The capture near 17969: 8 ms reports of 28, 23, 21 and 14 counts, then none for 30 ms.
    f.raw_count = 0;
    for (int i = 0; i < 12; ++i) add(start + i * 8 * ms, 30, 0);
    const int slowing[] = {28, 23, 21, 14};
    for (int j = 0; j < 4; ++j) add(start + (12 + j) * 8 * ms, slowing[j], 0);
    const std::int64_t last = start + 15 * 8 * ms;
    ease_at(last - 4 * ms);
    EXPECT(e[0] == 1.0, "21 after 23: within the deadband (%.3f)", e[0]);
    // A short horizon keeps the projection inside the stopping distance.
    ease_at(last + 67 * ms / 10, 0.0005);
    EXPECT(e[0] > 0.55 && e[0] < 0.67 && e[1] == 1.0, "14 after 21, 6.7 ms on: yaw eased (%.3f), pitch untouched (%.3f)", e[0], e[1]);
    ease_at(last + 11 * ms, 0.0005);
    EXPECT(std::fabs(e[0] - 0.6122 * 2 / 3) < 0.01 && std::fabs(e[1] - 2.0 / 3) < 0.01, "overdue at 11 ms (%.3f, %.3f)", e[0], e[1]);
    ease_at(last + 12 * ms);
    EXPECT(e[0] == 0.0 && e[1] == 0.0, "none by the 12 ms cutoff");
    // A longer horizon reaches the stopping distance, with the product's speed and the fixed window the historical replay compares.
    f.ok = 1; f.pitch_ok = 1; f.reason = kFeedOn; f.horizon_ms = 30.0f; f.published_qpc = last;
    Settings s{};
    s.enabled = 1; s.predict_strength = 1.0f;
    const std::int64_t now = last + 67 * ms / 10, read = now - 2 * ms;
    const double unread[2] = {14.0, 0.0};
    s.predict_camera = kCameraPredict;
    for (const std::uint32_t times : {0u, 1u}) {
        double v[2], t[2];
        LONG reason;
        mouse_speed(f, now, freq, v, !times);
        view_target(f, s, false, true, now, read, freq, unread, t, reason, nullptr, !times);
        const double full = v[0] * 0.028;
        // 15 counts per 8 ms after the allowance, losing 6 per interval. The midpoint was 10.7 ms ago.
        const double remaining = 15.0 - 6.0 * 10.7 / 8.0;
        EXPECT(reason == kFeedOn && full > 30 && std::fabs(t[0] - 14.0 - remaining * remaining / 12.0) < 1e-6,
               "report times %u: forecast %.2f of %.2f, measured kept", times, t[0] - 14.0, full);
    }
    // 1 ms reports, then none: full to 3 ms, half at 3.5, none at 4.
    f.raw_count = 0;
    for (int i = 0; i < 40; ++i) add(start + i * ms, 5, 0);
    const double stop_at[3][2] = {{2.5, 1.0}, {3.5, 0.5}, {4.0, 0.0}};
    for (const auto& c : stop_at) {
        ease_at(start + 39 * ms + std::int64_t(c[0] * double(ms)));
        EXPECT(std::fabs(e[0] - c[1]) < 1e-6 && e[0] == e[1], "1 ms reports stopped %.1f ms: %.3f (%.1f)", c[0], e[0], c[1]);
    }
    // Each axis by itself: one stops while the other carries on, either way round.
    f.raw_count = 0;
    for (int i = 0; i < 40; ++i) add(start + i * ms, 5, i < 34 ? 3 : 0);
    ease_at(start + 39 * ms);
    EXPECT(e[0] == 1.0 && e[1] == 0.0, "pitch stopped, yaw steady: %.3f, %.3f", e[0], e[1]);
    f.raw_count = 0;
    for (int i = 0; i < 40; ++i) add(start + i * ms, i < 34 ? 5 : 2, -3);
    ease_at(start + 39 * ms);
    EXPECT(e[0] == 0.0 && e[1] == 1.0, "yaw slowed to 40%%, pitch steady: %.3f, %.3f", e[0], e[1]);
    // Too little to judge by: kept.
    f.raw_count = 0;
    add(start, 10, 0); add(start + 8 * ms, 2, 0);
    ease_at(start + 9 * ms);
    EXPECT(e[0] == 1.0, "two reports: no older span (%.3f)", e[0]);
    f.raw_count = 0;
    for (int i = 0; i < 10; ++i) add(start + i * 8 * ms, 30, 0);
    add(start + 102 * ms, 40, 0); add(start + 110 * ms, 10, 0);
    ease_at(start + 111 * ms);
    EXPECT(e[0] == 1.0, "a rest inside the spans (%.3f)", e[0]);
    f.raw_count = 0;
    for (int i = 0; i < 5; ++i) add(start + i * 8 * ms, 2, 0);
    add(start + 40 * ms, 0, 1);
    ease_at(start + 41 * ms);
    EXPECT(e[0] == 1.0, "two counts are no evidence of a stop (%.3f)", e[0]);
    f.raw_count = 0;
    for (int i = 0; i < 40; ++i) add(start + i * ms, i % 2 ? 6 : -4, 0);
    ease_at(start + 39 * ms);
    EXPECT(e[0] == 1.0, "a span of both directions (%.3f)", e[0]);
    f.raw_count = 0;
    const int faster[] = {5, 10, 20, 40};
    for (int i = 0; i < 4; ++i) add(start + i * 8 * ms, faster[i], 0);
    ease_at(start + 25 * ms);
    EXPECT(e[0] == 1.0, "speeding up: kept (%.3f)", e[0]);
    f.raw_count = 0;
    add(start + 1000 * freq, 9, 0);  // (a report after `now`: not seen)
    ease_at(start);
    EXPECT(e[0] == 1.0, "only reports present at render (%.3f)", e[0]);
}

static void forecast_braking() {
    constexpr std::int64_t freq = 10000000, ms = freq / 1000, start = 10 * freq;
    static PredictFeed f{};
    f.ok = f.pitch_ok = 1;
    f.horizon_ms = 30;
    Settings s{};
    s.enabled = 1;
    s.predict_camera = kCameraPredict;
    s.predict_strength = 1;
    auto add = [&](int at_ms, int x, int y) {
        const auto n = f.raw_count;
        f.raw[n % PredictFeed::kRing] = {start + at_ms * ms, x, y};
        f.raw_count = n + 1;
    };
    auto check = [&](int at_ms, double unread_x, double expected_x, double expected_y) {
        const auto now = start + at_ms * ms;
        f.published_qpc = now;
        double target[2], unread[2] = {unread_x, 3};
        CameraUpdate u{};
        LONG reason;
        EXPECT(view_target(f, s, false, true, now, now - 2 * ms, freq, unread, target, reason, &u) &&
               reason == kFeedOn && std::fabs(target[0] - unread_x - expected_x) < 1e-6 &&
               std::fabs(target[1] - 3 - expected_y) < 1e-6 && std::fabs(u.forecast[0] - expected_x) < 1e-5,
               "at %d ms: measured + forecast (%.3f, %.3f), got (%.3f, %.3f)",
               at_ms, unread_x + expected_x, 3 + expected_y, target[0], target[1]);
    };
    for (int sign : {-1, 1}) {
        f.raw_count = 0;
        // A progressive stop like frame 4665. Synthetic times, steady vertical motion.
        for (int i = 0; i < 4; ++i) add(8 * i, sign * (25 - 5 * i), 8);
        check(28, sign * 7, sign * 6.125, 28);
        s.predict_strength = 0.5f;
        check(28, sign * 7, sign * 3.0625, 14);
        s.predict_strength = 1;
        // One abrupt drop after a steady turn, spanning the ring boundary.
        f.raw_count = 0;
        for (int i = -PredictFeed::kRing; i <= 0; ++i) add(i * 8, sign * 15, 8);
        add(8, sign * 10, 8);
        check(12, sign * 7, sign * 6.125, 28);
        // Mixed older direction, recent reversal, then zero on x. The longer window still points forward.
        f.raw_count = 0;
        for (int i = 0; i <= 16; ++i)
            add(i, sign * (i >= 15 ? 0 : i > 10 || i == 6 ? -1 : 5), 1);
        check(16, sign * 2, 0, 28);
        for (int i = 17; i <= 32; ++i) add(i, -2 * sign, 1);
        check(32, -sign * 2, -sign * 56, 28);
    }
}

// E034 adaptive flick refinement (Newest mode, auto_prediction == 5, !fixed_window, rest >= 16 ms, k > 0):
// braking cap across time, onset boost (with 1.3x cap and no increase on eased leads), constant pans unchanged,
// history/gap/order/future guards, opposing/latest/measured vetoes, strength zero, and other modes unchanged.
static void flick_forecast_rules() {
    constexpr std::int64_t freq = 10000000, ms = freq / 1000, start = 20 * freq;
    static PredictFeed f{};
    f.ok = f.pitch_ok = 1;
    f.horizon_ms = 30.0f;
    Settings s{};
    s.enabled = 1;
    s.predict_camera = kCameraPredict;
    s.predict_strength = 1.0f;
    s.auto_prediction = 5;

    auto add = [&](int at_ms, int x, int y) {
        const auto n = f.raw_count;
        f.raw[n % PredictFeed::kRing] = {start + at_ms * ms, x, y};
        f.raw_count = n + 1;
    };
    auto eval = [&](std::int64_t now, std::int64_t read, const double unread[2], Settings st,
                    double out[2], CameraUpdate* u = nullptr, bool fixed = false) {
        f.published_qpc = now;
        LONG reason = kFeedOff;
        EXPECT(view_target(f, st, false, true, now, read, freq, unread, out, reason, u, fixed) && reason == kFeedOn,
               "view_target active (reason %ld)", long(reason));
    };

    for (const int sign : {-1, 1}) {
        // 1) Braking across time: D=24, C=24, B=16, A=8 (1 ms cadence, report at t=0 covers 32 ms).
        //    O=20, decel=11/96 counts/ms^2.
        f.raw_count = 0;
        add(0, sign * 3, 0);
        for (int t = 1; t <= 16; ++t) add(t, sign * 3, 0);
        for (int t = 17; t <= 24; ++t) add(t, sign * 2, 0);
        for (int t = 25; t <= 32; ++t) add(t, sign * 1, 0);
        const double unread_b[2] = {sign * 2.0, 0.0};
        const double decel = 11.0 / 96.0;
        double prev_lead = 1e9;
        for (const double age : {0.0, 2.0, 3.0}) {
            const auto now = start + std::int64_t((32.0 + age) * double(ms));
            double t5[2], t0[2];
            CameraUpdate u{};
            eval(now, now - 2 * ms, unread_b, s, t5, &u);
            Settings s0 = s; s0.auto_prediction = 0;
            eval(now, now - 2 * ms, unread_b, s0, t0);
            const double sp = std::max(0.0, 9.0 / 8.0 - decel * (4.0 + age));
            const double expected = (sp * sp) / (2.0 * decel);
            const double lead5 = sign * (t5[0] - unread_b[0]);
            const double lead0 = sign * (t0[0] - unread_b[0]);
            EXPECT(std::fabs(lead5 - expected) < 1e-6 && lead5 < lead0 && lead5 <= prev_lead &&
                   std::fabs(u.forecast[0] - sign * expected) < 1e-5,
                   "braking sign %d age %.1f: got %.4f want %.4f (E033 %.4f)", sign, age, lead5, expected, lead0);
            prev_lead = lead5;
        }
        // Strength scaling and zero strength on braking.
        {
            const auto now = start + 32 * ms;
            double t_half[2], t_zero[2], t_full[2];
            Settings sh = s; sh.predict_strength = 0.5f;
            Settings sz = s; sz.predict_strength = 0.0f;
            eval(now, now - 2 * ms, unread_b, s, t_full);
            eval(now, now - 2 * ms, unread_b, sh, t_half);
            eval(now, now - 2 * ms, unread_b, sz, t_zero);
            EXPECT(std::fabs((t_half[0] - unread_b[0]) - 0.5 * (t_full[0] - unread_b[0])) < 1e-6,
                   "braking half strength scales refined forecast");
            EXPECT(t_zero[0] == unread_b[0] && t_zero[1] == unread_b[1], "strength zero keeps measured only");
        }
        // Age > 3 ms, other auto_prediction, fixed_window, and rest < 16 ms leave E033 unchanged.
        {
            const auto now_old = start + 35 * ms + ms / 2;  // age 3.5 ms
            double t5[2], t0[2];
            Settings s0 = s; s0.auto_prediction = 3;
            eval(now_old, now_old - 2 * ms, unread_b, s, t5);
            eval(now_old, now_old - 2 * ms, unread_b, s0, t0);
            EXPECT(std::fabs(t5[0] - t0[0]) < 1e-9, "age > 3 ms leaves E033");

            const auto now = start + 32 * ms;
            eval(now, now - 2 * ms, unread_b, s, t5, nullptr, true);
            eval(now, now - 2 * ms, unread_b, s0, t0, nullptr, true);
            EXPECT(std::fabs(t5[0] - t0[0]) < 1e-9, "fixed_window leaves E033");

            // rest = 30 - 15 = 15 ms < 16 ms
            eval(now, now - 15 * ms, unread_b, s, t5);
            eval(now, now - 15 * ms, unread_b, s0, t0);
            EXPECT(std::fabs(t5[0] - t0[0]) < 1e-9, "rest < 16 ms leaves E033");
        }

        // 2) Flick-end rebound case where E033 has ease == 1 (A=12, B=16, C=32 -> O=24).
        f.raw_count = 0;
        add(0, sign * 4, 0);
        for (int t = 1; t <= 16; ++t) add(t, sign * 4, 0);
        for (int t = 17; t <= 24; ++t) add(t, sign * 2, 0);
        for (int t = 25; t <= 32; ++t) add(t, sign * ((t % 2) ? 1 : 2), 0);
        {
            const auto now = start + 32 * ms;
            double t5[2], t0[2];
            Settings s0 = s; s0.auto_prediction = 0;
            eval(now, now - 2 * ms, unread_b, s, t5);
            eval(now, now - 2 * ms, unread_b, s0, t0);
            const double decel_r = (24.0 - 12.0 - 1.0) / 96.0;
            const double sp_r = 13.0 / 8.0 - decel_r * 4.0;
            const double cap_r = (sp_r * sp_r) / (2.0 * decel_r);
            EXPECT(std::fabs(sign * (t5[0] - unread_b[0]) - cap_r) < 1e-6 &&
                   std::fabs(t5[0] - unread_b[0]) < std::fabs(t0[0] - unread_b[0]) * 0.2,
                   "rebound capped at %.4f vs E033 %.4f", sign * (t5[0] - unread_b[0]), sign * (t0[0] - unread_b[0]));
        }

        // 3) Onset capped at 1.3x: D=0, C=2, B=8, A=24 -> base=56, A*28/8=84 -> 1.3*56=72.8.
        f.raw_count = 0;
        add(0, 0, 0);
        for (int t = 1; t <= 14; ++t) add(t, 0, 0);
        add(15, sign * 1, 0); add(16, sign * 1, 0);
        for (int t = 17; t <= 24; ++t) add(t, sign * 1, 0);
        for (int t = 25; t <= 32; ++t) add(t, sign * 3, 0);
        {
            const auto now = start + 32 * ms;
            const double unread_o[2] = {sign * 5.0, 0.0};
            double t5[2], t0[2];
            Settings s0 = s; s0.auto_prediction = 0;
            eval(now, now - 2 * ms, unread_o, s, t5);
            eval(now, now - 2 * ms, unread_o, s0, t0);
            const double base0 = sign * (t0[0] - unread_o[0]);
            const double lead5 = sign * (t5[0] - unread_o[0]);
            EXPECT(std::fabs(base0 - 56.0) < 1e-6 && std::fabs(lead5 - 1.3 * 56.0) < 1e-6,
                   "onset 1.3x cap sign %d: got %.4f (base %.4f)", sign, lead5, base0);
        }

        // 4) Onset uncapped (< 1.3x): D=0, C=2, B=8, A=12 -> base=35, A*28/8=42 < 45.5.
        f.raw_count = 0;
        add(0, 0, 0);
        for (int t = 1; t <= 14; ++t) add(t, 0, 0);
        add(15, sign * 1, 0); add(16, sign * 1, 0);
        for (int t = 17; t <= 24; ++t) add(t, sign * 1, 0);
        for (int t = 25; t <= 32; ++t) add(t, sign * ((t % 2) ? 1 : 2), 0);
        {
            const auto now = start + 32 * ms;
            const double unread_o[2] = {sign * 3.0, 0.0};
            double t5[2], t0[2];
            Settings s0 = s; s0.auto_prediction = 0;
            eval(now, now - 2 * ms, unread_o, s, t5);
            eval(now, now - 2 * ms, unread_o, s0, t0);
            EXPECT(std::fabs(sign * (t5[0] - unread_o[0]) - 42.0) < 1e-6 &&
                   std::fabs(sign * (t0[0] - unread_o[0]) - 35.0) < 1e-6,
                   "onset uncapped sign %d: got %.4f (base %.4f)", sign,
                   sign * (t5[0] - unread_o[0]), sign * (t0[0] - unread_o[0]));
        }

        // 5) Constant pan: unchanged.
        f.raw_count = 0;
        for (int t = 0; t <= 32; ++t) add(t, sign * 2, sign * 1);
        {
            const auto now = start + 32 * ms;
            const double unread_c[2] = {sign * 4.0, sign * 2.0};
            double t5[2], t0[2];
            Settings s0 = s; s0.auto_prediction = 0;
            eval(now, now - 2 * ms, unread_c, s, t5);
            eval(now, now - 2 * ms, unread_c, s0, t0);
            EXPECT(std::fabs(t5[0] - t0[0]) < 1e-9 && std::fabs(t5[1] - t0[1]) < 1e-9,
                   "constant pan sign %d unchanged", sign);
        }
    }

    // 6) Never increase an eased lead: A=24, B=8, C=0, D=0, but A spikes early then drops so 0 < forecast_ease < 1.
    f.raw_count = 0;
    add(0, 0, 0);
    for (int t = 1; t <= 16; ++t) add(t, 0, 0);
    for (int t = 17; t <= 24; ++t) add(t, 1, 0);
    add(25, 6, 0); add(26, 6, 0);
    for (int t = 27; t <= 32; ++t) add(t, 2, 0);
    {
        const auto now = start + 32 * ms;
        const double unread[2] = {2.0, 0.0};
        double t5[2], t0[2];
        Settings s0 = s; s0.auto_prediction = 0;
        eval(now, now - 2 * ms, unread, s, t5);
        eval(now, now - 2 * ms, unread, s0, t0);
        EXPECT(t0[0] > unread[0] && t5[0] <= t0[0] + 1e-9, "eased lead never increased (%.4f vs %.4f)", t5[0], t0[0]);
    }

    // 7) History guards: <32 ms coverage, <2 reports in a bin, >4 ms gap in latest 24 ms, out-of-order, future report.
    const double unread1[2] = {2.0, 0.0};
    Settings s0 = s; s0.auto_prediction = 0;
    // Missing 32 ms coverage (starts at t=1 instead of t=0):
    f.raw_count = 0;
    for (int t = 1; t <= 16; ++t) add(t, 3, 0);
    for (int t = 17; t <= 24; ++t) add(t, 2, 0);
    for (int t = 25; t <= 32; ++t) add(t, 1, 0);
    {
        const auto now = start + 32 * ms;
        double t5[2], t0[2];
        eval(now, now - 2 * ms, unread1, s, t5);
        eval(now, now - 2 * ms, unread1, s0, t0);
        EXPECT(std::fabs(t5[0] - t0[0]) < 1e-9, "short history (<32 ms) leaves E033");
    }
    // Gap > 4 ms in latest 24 ms (missing t=18..21 -> 5 ms gap between 17 and 22):
    f.raw_count = 0;
    for (int t = 0; t <= 17; ++t) add(t, 3, 0);
    for (int t = 22; t <= 24; ++t) add(t, 4, 0);
    for (int t = 25; t <= 32; ++t) add(t, 1, 0);
    {
        const auto now = start + 32 * ms;
        double t5[2], t0[2];
        eval(now, now - 2 * ms, unread1, s, t5);
        eval(now, now - 2 * ms, unread1, s0, t0);
        EXPECT(std::fabs(t5[0] - t0[0]) < 1e-9, "gap > 4 ms in latest 24 ms leaves E033");
    }
    // Out-of-order timestamps:
    f.raw_count = 0;
    for (int t = 0; t <= 16; ++t) add(t, 3, 0);
    for (int t = 17; t <= 24; ++t) add(t, 2, 0);
    for (int t = 25; t <= 32; ++t) add(t, 1, 0);
    f.raw[20].qpc = f.raw[22].qpc;  // break monotonicity inside B
    {
        const auto now = start + 32 * ms;
        double t5[2], t0[2];
        eval(now, now - 2 * ms, unread1, s, t5);
        eval(now, now - 2 * ms, unread1, s0, t0);
        EXPECT(std::fabs(t5[0] - t0[0]) < 1e-9, "out-of-order history leaves E033");
    }
    // Future report must never be read by flick_forecast:
    f.raw_count = 0;
    for (int t = 0; t <= 16; ++t) add(t, 3, 0);
    for (int t = 17; t <= 24; ++t) add(t, 2, 0);
    for (int t = 25; t <= 32; ++t) add(t, 1, 0);
    add(40, -50, 0);  // future relative to t=32
    {
        const double ease[2] = {1.0, 1.0};
        double base[2] = {42.0, 0.0};
        flick_forecast(f, start + 32 * ms, freq, 0.028, ease, base);
        const double sp = 9.0 / 8.0 - (11.0 / 96.0) * 4.0;
        const double expected = (sp * sp) / (2.0 * 11.0 / 96.0);
        EXPECT(std::fabs(base[0] - expected) < 1e-6, "future report ignored by flick_forecast");
    }

    // 8) Vetoes: opposing motion in A/B/C, latest report veto, measured unread veto.
    // Opposing report in B (dx=-1 among positive reports):
    f.raw_count = 0;
    for (int t = 0; t <= 16; ++t) add(t, 3, 0);
    for (int t = 17; t <= 24; ++t) add(t, t == 20 ? -1 : 3, 0);
    for (int t = 25; t <= 32; ++t) add(t, 1, 0);
    {
        const auto now = start + 32 * ms;
        double t5[2], t0[2];
        eval(now, now - 2 * ms, unread1, s, t5);
        eval(now, now - 2 * ms, unread1, s0, t0);
        EXPECT(std::fabs(t5[0] - t0[0]) < 1e-9, "opposing motion in A/B/C vetoes refinement");
    }
    // Latest report and measured unread vetoes:
    f.raw_count = 0;
    add(0, 0, 0);
    for (int t = 1; t <= 14; ++t) add(t, 0, 0);
    add(15, 1, 0); add(16, 1, 0);
    for (int t = 17; t <= 24; ++t) add(t, 1, 0);
    for (int t = 25; t <= 32; ++t) add(t, 3, 0);
    {
        const auto now = start + 32 * ms;
        const double opp_unread[2] = {-5.0, 0.0};
        double t5[2];
        eval(now, now - 2 * ms, opp_unread, s, t5);
        EXPECT(t5[0] == -5.0, "measured unread veto zeroes forecast");

        f.raw[32].dx = -1;  // latest opposes v[0] > 0
        eval(now, now - 2 * ms, unread1, s, t5);
        EXPECT(t5[0] == unread1[0], "latest report veto zeroes forecast");
    }

    // 9) Pitch limit and kCameraOff preserved.
    f.raw_count = 0;
    add(0, 0, 0);
    for (int t = 1; t <= 14; ++t) add(t, 0, 0);
    add(15, 1, 1); add(16, 1, 1);
    for (int t = 17; t <= 24; ++t) add(t, 1, 1);
    for (int t = 25; t <= 32; ++t) add(t, 3, 3);
    {
        const auto now = start + 32 * ms;
        const double unread_p[2] = {5.0, 5.0};
        double t5[2];
        f.pitch_ok = 0;
        eval(now, now - 2 * ms, unread_p, s, t5);
        EXPECT(t5[1] == 0.0 && std::fabs(t5[0] - 5.0 - 1.3 * 56.0) < 1e-6, "pitch_ok=0 keeps pitch zero while yaw refines");
        f.pitch_ok = 1;

        Settings soff = s; soff.predict_camera = kCameraOff;
        LONG reason = kFeedOn;
        EXPECT(view_target(f, soff, false, true, now, now - 2 * ms, freq, unread_p, t5, reason) &&
               reason == kFeedOff && t5[0] == 0.0 && t5[1] == 0.0, "kCameraOff unchanged");
    }
}

static void feed_horizon_rules() {
    FeedHorizon h;
    EXPECT(!h.known() && h.horizon() == 0.0, "nothing known: no horizon");
    for (int i = 0; i < 59; ++i) h.add(0.03);
    EXPECT(!h.known(), "not before 60 refreshes");
    h.add(0.03);
    EXPECT(h.known() && std::fabs(h.horizon() - 0.03) < 1e-9, "the median: %.4f", h.horizon());
    for (int i = 0; i < 120; ++i) h.add(i % 10 == 0 ? 0.5 : 0.02);
    EXPECT(std::fabs(h.horizon() - 0.02) < 1e-9, "a spike now and then leaves it (%.4f)", h.horizon());
    for (int i = 0; i < 480; ++i) h.add(0.2);
    EXPECT(std::fabs(h.horizon() - kFeedMaxHorizon) < 1e-9, "capped at 100 ms (%.4f)", h.horizon());
    for (int i = 0; i < 480; ++i) h.add(-0.01);
    EXPECT(h.horizon() == 0.0, "a camera between past frames: nothing (%.4f)", h.horizon());

    // A loading screen of a second between frames 15 ms apart that come 30 ms after their time: the picture stands, and its refreshes, each
    // at the horizon's limit, leave what is fed as it was. Unknown frame interval: as if it moved.
    EXPECT(!picture_stands(0.059, 0.030, 0.015) && picture_stands(0.061, 0.030, 0.015) && !picture_stands(9.0, 0.030, 0), "when the picture stands");
    for (bool rule : {false, true}) {
        h.reset();
        for (int i = 0; i < 240; ++i) h.add(0.020);
        for (int i = 0; i < 240; ++i) {
            const double age = 0.030 + i / 240.0;
            if (!rule || !picture_stands(age, 0.030, 0.015)) h.add(std::min(age, 0.1));
        }
        EXPECT(rule ? std::fabs(h.horizon() - 0.020) < 1e-9 : h.horizon() > 0.099, "after a loading screen (rule %d): %.4f", rule, h.horizon());
    }

    // E064: an engine view's look-ahead is the measured age of the pictures up to 60 ms. A limit that follows the age further was replayed
    // over seven S.T.A.L.K.E.R. 2 sessions and rejected: closer in turns only where frames are slow, and further past every stop there.
    {
        PredictFeed f{};
        Settings s{};
        const auto ahead = [&] { f.ahead_ms = float(h.horizon() * 1000.0); return feed_horizon_seconds(f, s, true); };
        h.reset();
        for (int i = 0; i < 240; ++i) h.add(0.045);
        EXPECT(std::fabs(ahead() - 0.045) < 1e-6, "as old as the pictures are (%.4f)", ahead());
        for (int i = 0; i < 240; ++i) {  // (a stall)
            const double age = 0.050 + i / 240.0;
            if (!picture_stands(age, 0.050, 0.020)) h.add(std::min(age, 0.1));
        }
        EXPECT(std::fabs(ahead() - 0.045) < 1e-6, "a stall leaves it (%.4f)", ahead());
        for (int i = 0; i < 480; ++i) h.add(0.090);
        EXPECT(std::fabs(ahead() - 0.060) < 1e-6 && h.horizon() > 0.089, "older pictures: 60 ms (%.4f)", ahead());
    }

    // Sustained +20 ms step shift snaps within 60 refreshes (2 blocks of 30) instead of waiting 240.
    h.reset();
    for (int i = 0; i < 240; ++i) h.add(0.020);
    EXPECT(std::fabs(h.horizon() - 0.020) < 1e-9, "baseline 20 ms (%.4f)", h.horizon());
    for (int i = 0; i < 30; ++i) h.add(0.040);
    EXPECT(std::fabs(h.horizon() - 0.020) < 1e-9, "single shifted block does not snap yet (%.4f)", h.horizon());
    for (int i = 0; i < 30; ++i) h.add(0.040);
    EXPECT(std::fabs(h.horizon() - 0.040) < 1e-9, "sustained +20 ms shift snaps within 60 refreshes (%.4f)", h.horizon());

    // Single-block (30 refresh) transient +30 ms spike followed by return to baseline does NOT snap.
    h.reset();
    for (int i = 0; i < 240; ++i) h.add(0.020);
    for (int i = 0; i < 30; ++i) h.add(0.050);
    EXPECT(std::fabs(h.horizon() - 0.020) < 1e-9, "transient +30 ms block does not snap (%.4f)", h.horizon());
    for (int i = 0; i < 30; ++i) h.add(0.020);
    EXPECT(std::fabs(h.horizon() - 0.020) < 1e-9, "return to baseline stays at 20 ms (%.4f)", h.horizon());

    // Opposite-sign alternating shifts (+15 ms then -15 ms) reset shift_streak and do NOT snap.
    h.reset();
    for (int i = 0; i < 240; ++i) h.add(0.030);
    for (int i = 0; i < 30; ++i) h.add(0.045);
    EXPECT(std::fabs(h.horizon() - 0.030) < 1e-9, "+15 ms block alone does not snap (%.4f)", h.horizon());
    for (int i = 0; i < 30; ++i) h.add(0.015);
    EXPECT(std::fabs(h.horizon() - 0.030) < 1e-9, "opposite -15 ms block resets streak and does not snap (%.4f)", h.horizon());
    for (int i = 0; i < 30; ++i) h.add(0.045);
    EXPECT(std::fabs(h.horizon() - 0.030) < 1e-9, "alternating +15 ms block resets streak and does not snap (%.4f)", h.horizon());
}

// Compare the two glide terms on identical poses, smoothing, gain and
// reports, independently of the render update and parameter search.
static void glide_after_stop() {
    constexpr double tau = 0.005, gain = 0.0005, dt = 0.024, horizon = 0.020;
    double pending_error = 0, velocity_error = 0;
    for (int age = 0; age < 24; ++age) {
        PoseModel model;
        PoseSettings ps;
        ps.freeze_fit = true;
        model.configure(ps);
        model.seed({gain, tau, 0, 1, true}, {});
        model.mouse.set_spread(false);
        double old = 0, current = 0, target = 0;
        for (int ms = 1; ms <= 240; ++ms) {
            if (ms <= 240 - age) {
                model.mouse.add(ms * 0.001, 4, 0);
                target += 4 * gain;
            }
            if (ms % 24) continue;
            const double t = ms * 0.001;
            old = current;
            current = gain * model.mouse.filtered(0, 0, t, t, tau);
            model.add_source(ms / 24, t, t + 0.02, camera_at(current, 0), false, t + 0.02);
        }
        const double truth = (target - current) * (1 - std::exp(-horizon / tau));
        pending_error += std::fabs(model.glide(0, horizon) - truth);
        velocity_error += std::fabs(velocity_term(tau, (current - old) / dt, horizon) - truth);
    }
    std::printf("24 stop phases, mean error (mrad) pending %.6f velocity %.6f\n",
                pending_error * 1000 / 24, velocity_error * 1000 / 24);
    EXPECT(pending_error < velocity_error && pending_error / 24 < 1e-5, "known camera smoothing after a stop");
}

// E056: a frame timed by its engine's own mouse read.
static void engine_clock_rules() {
    EngineClock c;
    double back = 0, moved = 0, last = 0;
    std::mt19937 rng(5);
    std::uniform_real_distribution<double> wait(0.038, 0.052);
    for (int i = 0; i < 200; ++i) {
        const double read = 10 + i / 60.0, presented = read + wait(rng);
        const bool menu = i >= 100 && i < 120;
        const double t = c.next(presented, menu ? 0.0 : read, back);
        if (back != 0) { EXPECT(moved == 0 && i == 7, "taken up once, at the 8th told (%d)", i); moved = back; }
        if (i < 7) EXPECT(t == presented, "not before");
        else if (!menu) EXPECT(t == read, "told: exactly the read (%d: %.4f, %.4f)", i, t, read);
        else EXPECT(std::fabs(t - read) < 0.0101 && t > last, "not told: the usual wait before it came (%.4f off)", t - read);
        last = t;
    }
    EXPECT(moved > 0.038 && moved < 0.052, "by the usual wait (%.4f)", moved);
    EngineClock none;
    for (int i = 0; i < 50; ++i) EXPECT(none.next(1 + i * 0.016, i % 3 ? 0.0 : 5 + i, back) == 1 + i * 0.016 && back == 0 && !none.known(), "never told, or told nonsense: as it came");
    EXPECT(none.gain(0, 0.0, 1.0) == 0.0, "and nothing about the gain");
    EXPECT(c.gain(0, 0.001, 20) == 0.001 && c.gain(0, 0, 22) == 0.001 && c.gain(0, 0, 23.5) == 0, "the gain is kept a while");
}

// E066: the same learned for a game that tells nothing. A made-up game reads the mouse every 16.7 ms and its images come 36 to 44 ms later.
// E071: so many frames later, whatever its frame rate.
struct MadeUpGame {
    double gain = 0.001, smoothing = 0, drift = 0;     // rad per count; s; rad/s the camera turns by itself
    bool menu = false;                                 // the camera stands whatever the mouse does
    double frame = 1 / 60.0, later = 2.4;              // s; images come so many frames after the read (below 0: stamped at it)
    MouseHistory mouse;
    MouseClock clock;
    std::mt19937 rng{11};
    double now = 10, next_read = 10, yaw = 0, pitch = 0, target = 0, counts[2] = {};
    double worst = 0, sum = 0, gain_off = 0;
    int images = 0, told = 0;
    std::deque<std::array<double, 4>> coming;          // comes, read, yaw, pitch
    void run(double seconds, bool judge) {
        worst = sum = gain_off = 0; images = told = 0;
        std::uniform_real_distribution<double> uneven(-0.004, 0.004);
        for (const double end = now + seconds; now < end; now += 0.001) {
            const long dx = std::lround(9 * std::sin(now * 5.1) + 5 * std::sin(now * 13.7)), dy = std::lround(4 * std::sin(now * 3.3));
            mouse.add(now, dx, dy);
            if (!menu) { target += gain * dx; pitch -= 0.00075 * dy; }
            yaw += smoothing > 0 ? (target - yaw) * 0.001 / smoothing : target - yaw;
            target += drift * 0.001;
            if (now >= next_read) { next_read += frame; coming.push_back({now + (later < 0 ? 0.0 : frame * later + uneven(rng)), now, yaw, pitch}); }
            while (!coming.empty() && coming.front()[0] <= now) {
                const auto [comes, read, y, p] = coming.front();
                coming.pop_front();
                const MouseClock::Told t = clock.add(comes, y, p, true, mouse);
                ++images;
                if (t.read == 0) continue;
                ++told;
                if (!judge) continue;
                worst = std::max(worst, std::fabs(t.read - read));
                sum += std::fabs(t.read - read);
                if (t.gain[0] != 0) gain_off = std::max(gain_off, std::fabs(t.gain[0] / gain - 1));
            }
        }
    }
    void rest(double seconds) {                        // the mouse still: only then is anything taken up or given up
        coming.clear();
        for (const double end = now + seconds; now < end; now += 0.001)
            if (now >= next_read) { next_read += frame; yaw = target; clock.add(now + (later < 0 ? 0.0 : frame * later), yaw, pitch, true, mouse); }
    }
};
static void mouse_clock_learns() {
    MadeUpGame g;
    g.run(0.9, false);
    EXPECT(g.told == 0 && !g.clock.proven(), "nothing told at first");
    g.run(9, false);
    EXPECT(g.clock.proven() && std::fabs(g.clock.wait() - 0.040) < 0.003, "proven, the wait found (%.1f ms)", g.clock.wait() * 1000);
    EXPECT(g.told == 0, "not taken up while the mouse moves");
    g.rest(0.4);
    g.run(10, true);
    EXPECT(g.told == g.images && g.images > 500, "then every image is told (%d of %d)", g.told, g.images);
    EXPECT(g.sum / g.told < 0.0015 && g.worst < 0.006, "nearer its read than it came (mean %.2f, worst %.2f ms; the images come 2 ms unevenly on average)",
           g.sum / g.told * 1000, g.worst * 1000);
    EXPECT(g.gain_off < 0.02, "the turn per count (%.1f %% off)", g.gain_off * 100);
    // A menu: no word against it, and no new gain from it.
    g.menu = true; g.run(3, false); g.menu = false; g.run(1, false); g.run(3, true);
    EXPECT(g.clock.proven() && g.gain_off < 0.03, "a menu does no harm (%.1f %%)", g.gain_off * 100);
    // A scope turns half as much a count, and back.
    g.gain = 0.0005; g.run(2, false); g.run(3, true);
    EXPECT(g.clock.proven() && g.gain_off < 0.04, "a scope's turn per count is found (%.1f %% off)", g.gain_off * 100);
    g.gain = 0.001; g.run(2, false); g.run(3, true);
    EXPECT(g.clock.proven() && g.gain_off < 0.04, "and the one before again (%.1f %% off)", g.gain_off * 100);
    // From here the camera is something else's: given up.
    g.smoothing = 0.15; g.drift = 0.8; g.run(20, false); g.rest(0.4); g.run(5, false);
    EXPECT(!g.clock.proven() && g.told == 0, "a camera that no longer turns by the counts: dropped (%d of %d told)", g.told, g.images);
}
// The wait goes with the game's frames: another frame rate changes nothing that has to be learned again; another latency setting is found.
static void mouse_clock_keeps_the_rhythm() {
    MadeUpGame g;
    g.run(10, false); g.rest(0.4); g.run(5, true);
    EXPECT(g.told == g.images, "told (%d of %d)", g.told, g.images);
    g.frame = 1 / 40.0;
    g.run(1, false); g.run(6, true);
    EXPECT(g.told == g.images && g.sum / g.told < 0.002 && std::fabs(g.clock.wait() - 0.060) < 0.006,
           "at 40 frames a second as at 60: %d of %d told, %.2f ms off, %.1f ms before", g.told, g.images, g.sum / g.told * 1000, g.clock.wait() * 1000);
    EXPECT(!g.clock.at_stamp(), "not at the stamp");
    g.later = 0.8;
    g.run(12, false); g.rest(0.4); g.run(5, true);
    EXPECT(g.told == g.images && g.sum / g.told < 0.002, "0.8 frames instead of 2.4: found (%d of %d told, %.2f ms off)", g.told, g.images, g.sum / std::max(g.told, 1) * 1000);
}
// Stamped by a simulation start that is the read itself: seen as such.
static void mouse_clock_at_the_mark() {
    MadeUpGame g;
    g.later = -1;
    g.run(10, false); g.rest(0.4); g.run(5, true);
    EXPECT(g.told == g.images && g.clock.at_stamp() && g.gain_off < 0.02, "the marks are the reads (%.2f ms, gain %.1f %% off)", g.clock.wait() * 1000, g.gain_off * 100);
}
static void mouse_clock_stays_out() {
    for (int kind = 0; kind < 2; ++kind) {
        MadeUpGame g;
        if (kind == 0) g.smoothing = 0.12;
        else { g.menu = true; g.drift = 0.6; }
        for (int i = 0; i < 6; ++i) { g.run(4, false); EXPECT(g.told == 0, "%s: nothing told (%d)", kind ? "a camera turned by a stick" : "a smoothed camera", g.told); g.rest(0.4); }
        EXPECT(!g.clock.proven(), "not proven (%d)", kind);
    }
}

// Taking the engine's times up, and giving them up, moves nothing that is shown.
static void times_moved_back() {
    PoseModel a, b;
    PoseSettings ps;
    ps.freeze_fit = true;
    ps.auto_fraction = 0.5;
    a.configure(ps); b.configure(ps);
    const AxisParams yaw{0.001, 0.005, -0.04, 1, true}, pitch{-0.0008, 0.02, -0.05, 1, true};
    a.seed(yaw, pitch); b.seed(yaw, pitch);
    double worst = 0, apart_most = 0;
    for (int ms = 1; ms < 3000; ++ms) {
        const double t = ms * 0.001;
        if (ms % 8 == 0) for (PoseModel* m : {&a, &b}) m->mouse.add(t, 6, ms % 400 < 200 ? 3 : -3);
        if (ms % 16) continue;
        if (ms == 1600) { b.move_times_back(0.043); ps.max_horizon += 0.043; b.configure(ps); }
        if (ms == 2400) { b.move_times_back(-0.043); ps.max_horizon -= 0.043; b.configure(ps); }
        CameraBasis cam = camera_at(0.75 * t, 0.1 * std::sin(t));
        cam.pos = {300 * t, 0, 0};
        const double back = b.moved_back();
        a.add_source(ms / 16, t, t + 0.02, cam, false, t + 0.02);
        b.add_source(ms / 16, t - back, t + 0.02, cam, false, t + 0.02);
        for (double ahead : {0.0, 0.01, 0.03}) {
            for (PoseModel* m : {&a, &b}) m->set_position_clock(t + 0.021);
            const Prediction p = a.predict(t + 0.021 + ahead), q = b.predict(t + 0.021 + ahead);
            worst = std::max({worst, std::fabs(p.yaw - q.yaw), std::fabs(p.pitch - q.pitch), length(p.camera.pos - q.camera.pos)});
            apart_most = std::max(apart_most, std::fabs(p.yaw));
        }
    }
    EXPECT(worst < 1e-6 && apart_most > 0.005 && std::fabs(b.params(0).delay + 0.04) < 1e-12, "the same picture on either line of time: %.2e off", worst);
}

// A game that turns by an exact number per count and says when it read the mouse, its images 40 to 56 ms late: shown one report back, the
// camera is the hand's; and nothing told leaves the camera bit for bit as it was.
static void told_by_the_engine() {
    constexpr double gain = 0.001;
    PoseModel m, plain, zero;
    PoseSettings ps;
    ps.freeze_fit = true;
    for (PoseModel* x : {&m, &plain, &zero}) { x->configure(ps); x->seed({0.0006, 0.02, -0.04, 1, true}, {}); }  // (what was learned: wrong)
    std::mt19937 rng(9);
    std::uniform_real_distribution<double> late(0.040, 0.056);
    std::vector<double> aim(4001, 0.0);
    double worst = 0;
    for (int ms = 1; ms <= 4000; ++ms) {
        const int v = int(std::lround(12 * std::sin(ms * 0.004)));
        aim[ms] = aim[ms - 1] + v * gain / 8;
    }
    long given = 0;
    double due = 0; int due_ms = 0; std::uint64_t id = 0;
    for (int ms = 1; ms <= 4000; ++ms) {
        const double t = ms * 0.001;
        if (ms % 8 == 0) { const long c = std::lround(aim[ms] / gain) - given; given += c; for (PoseModel* x : {&m, &plain, &zero}) x->mouse.add(t, c, 0); }
        if (ms % 16 == 0 && ms < 3900) { due = t; due_ms = ms; }
        if (due_ms && ms == due_ms + 8) {  // (the image comes later than its read, unevenly: its age, not its time, is what varies here)
            CameraUpdate u{};
            const CameraBasis cam = camera_at(gain * std::lround(aim[due_ms] / gain), 0);
            const double now = t + late(rng) - 0.04;
            m.set_exact_gain(gain, 0, true);
            m.add_source(++id, due, now, aim_basis(cam, u, kUp), false, now);
            plain.add_source(id, due, now, cam, false, now);
            zero.set_exact_gain(0, 0, false);
            zero.add_source(id, due, now, aim_basis(cam, u, kUp), false, now);
        }
        if (ms > 1000) {
            const Prediction p = m.predict_camera_time(t - 0.008), q = plain.predict(t), r = zero.predict(t);
            worst = std::max(worst, std::fabs(m.source_theta(0) + p.yaw - aim[ms - 8]));
            EXPECT(q.yaw == r.yaw && q.pitch == r.pitch && q.horizon == r.horizon, "nothing told: the same bits");
        }
    }
    EXPECT(worst < 0.0035, "the hand's own turn, a report back: %.4f rad off at most", worst);

    // A menu: the mouse moves and the camera does not. Back in play it follows from the first view the engine tells of.
    PoseModel menu[2];
    for (int k = 0; k < 2; ++k) {
        menu[k].configure(ps); menu[k].seed({gain, 0, 0, 1, true}, {});
        for (int ms = 1; ms <= 1600; ++ms) {
            if (ms % 8 == 0) menu[k].mouse.add(ms * 0.001, 8, 0);
            if (ms % 16) continue;
            const bool back = ms > 1536;
            menu[k].set_exact_gain(gain, 0, k && back);
            menu[k].add_source(ms / 16, ms * 0.001, ms * 0.001 + 0.02, camera_at(back ? (ms - 1536) * gain : 0, 0), false, ms * 0.001 + 0.02);
        }
    }
    EXPECT(!menu[0].camera_follows_mouse() && menu[1].camera_follows_mouse(), "after a menu: followed at once where the engine tells");

    // The camera's pitch a view behind the aim's: the model goes by the aim, the warp starts from the image.
    CameraUpdate u{};
    const CameraBasis image = camera_at(0.4, 0.1);
    EXPECT(!fw::apart(u) && elevation(aim_basis(image, u, kUp).fwd, kUp) == elevation(image.fwd, kUp), "none pending: the image's camera");
    u.aim_qpc = 5; u.pending_pitch = 0.02f; u.turn_per_count[0] = 0.001f;
    Prediction p;
    p.camera = aim_basis(image, u, kUp);
    EXPECT(fw::apart(u) && std::fabs(from_render(p, image, kUp).pitch - 0.02) < 1e-6, "pending: the aim's");
    EXPECT(told(u, true).aim_qpc == 5 && !told(u, false).aim_qpc && told(u, false).pending_pitch == 0 && told(u, false).turn_per_count[0] == 0, "off: not told");
    u.pending_pitch = std::numeric_limits<float>::quiet_NaN();
    EXPECT(!told(u, true).aim_qpc, "nonsense: not told");
}

int main() {
    engine_clock_rules();
    mouse_clock_learns();
    mouse_clock_keeps_the_rhythm();
    mouse_clock_at_the_mark();
    mouse_clock_stays_out();
    times_moved_back();
    told_by_the_engine();
    glide_after_stop();
    report_speed_rules();
    view_target_rules();
    forecast_ease_rules();
    forecast_braking();
    flick_forecast_rules();
    feed_horizon_rules();
    movement_limit_windows();
    position_across_skipped_frames();
    frame_clock_tests();
    input_paced_tests();
    rotation_conventions();
    right_handed_projection();
    fit_recovers_smoothed_camera();
    for (int c = 0; c < 5; ++c) fit_unsmoothed_camera(c);
    fit_unsmoothed_camera(1, false);
    prediction_is_accurate_and_continuous();
    input_turn_matches_camera();
    driving_keeps_gain();
    cursor_gate_blocks_mouse();
    auto_latency_tracks_frame_interval();
    camera_time_exact();
    world_up_detection();
    mouse_ignored_in_menus();
    gain_survives_menus();
    controller_stick();
    mixed_input_and_swings();
    orbit_pivot_off_axis();
    worker_fit_matches();
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::printf("pose tests passed\n");
    return 0;
}
