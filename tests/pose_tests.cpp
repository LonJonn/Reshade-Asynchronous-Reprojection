#include "presenter/pose.hpp"
#include "presenter/frame_clock.hpp"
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
    // An unmoved camera gives the identity in float (the own engine then shows the frame as it is), for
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
    // fdx, fdy: counts fed to the game at this read (the predicted camera) - the game takes them as mouse, the model is told apart.
    void step(long dx, long dy, long fdx = 0, long fdy = 0) {
        t += 0.001;
        mouse_out(dx, dy);
        if (fdx || fdy) model->add_fed(t, fdx, fdy);
        if (!menu) { target[0] += gain_x * (dx + fdx); target[1] += gain_y * (dy + fdy); }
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
    // Steering alone for a while: the input's part of the prediction is none of the turn going on.
    for (int i = 0; i < 1500; ++i) { g.self_turn = 1.0; g.step(0, 0); }
    const Prediction p = model.predict(g.t);
    std::printf("  driving: predicted turn %.4f rad, of it the input's %.4f\n", p.yaw, p.input_yaw);
    EXPECT(std::fabs(p.input_yaw) < 1e-6, "steering alone: no input part (%.5f of %.5f)", p.input_yaw, p.yaw);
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
// 3-9% high (to-consolidate #13, dev/PLAN_camera_fit.md). With the glide (PoseModel::glide) a short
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
            // (the test game's turn, aim and strafe paths - dev/testgame/scene.hpp - the mouse sent every ms as it does)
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
    double worst_zero = 0, worst_one_late = 0, worst_one_vs_free = 0, worst_big = 0, free_late = 0, held_zero = 0, held_one_late = 0;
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
        held_zero = std::max(held_zero, models[1].position_frames_back());  // (the held weapon and moving objects, shown at the same moment)
        worst_one_vs_free = std::max(worst_one_vs_free, behind[2] - behind[0]);
        worst_big = std::max(worst_big, std::fabs(behind[3] - behind[0]));
        if (since >= 0.5 / fps) {
            worst_one_late = std::max(worst_one_late, behind[2]); free_late = std::max(free_late, behind[0]);
            held_one_late = std::max(held_one_late, models[2].position_frames_back());
        }
    }
    EXPECT(worst_zero < 1e-3, "no interpolation: the position shown is the newest frame's (off by %.4f)", worst_zero);
    EXPECT(worst_one_vs_free < 1e-3, "one refresh: never farther behind the newest frame than without a limit (%.4f)", worst_one_vs_free);
    EXPECT(free_late > 0.1 && worst_one_late < 0.5 * free_late, "one refresh: the glide has ended by half the interval (%.3f against %.3f)", worst_one_late, free_late);
    EXPECT(held_zero < 1e-9 && held_one_late < 0.05, "the held weapon's moment follows the limit (%.3f with none, %.3f late with one refresh)", held_zero, held_one_late);
    EXPECT(worst_big < 1e-3, "a limit past the frame interval is no limit (%.4f)", worst_big);
}


// The predicted camera (input_feed.hpp) as the add-on feeds it: at each of the game's reads, feed_target on the raw mouse (its
// speed over the last 16 ms x the horizon), less what is fed already.
struct Feeder {
    static constexpr std::int64_t kFreq = 10000000;
    double h = 0.032;
    bool on = false;
    bool report_times = false;  // (Settings::predict_report_times)
    bool axis_on[2] = {true, true};  // (per axis: pitch_ok)
    std::unique_ptr<PredictFeed> f = std::make_unique<PredictFeed>();
    long total[2] = {0, 0};
    static std::int64_t q(double t) { return std::llround(t * double(kFreq)) + 100 * kFreq; }
    void mouse(double t, long dx, long dy) {
        if (!dx && !dy) return;
        const LONG64 n = f->raw_count;
        f->raw[n % PredictFeed::kRing] = {q(t), std::int32_t(dx), std::int32_t(dy)};
        f->raw_count = n + 1;
    }
    void at_read(double t, long out[2]) {
        double target[2] = {0, 0};
        if (on) {
            f->ok = 1; f->pitch_ok = 1; f->reason = kFeedOn; f->published_qpc = q(t);
            Settings s{};
            s.enabled = 1; s.predict_camera = kCameraLegacy; s.predict_strength = 1.0f; s.predict_horizon_ms = float(h * 1000.0);
            s.predict_report_times = report_times;
            LONG reason;
            feed_target(*f, s, false, true, q(t), kFreq, target, reason);
        }
        for (int k = 0; k < 2; ++k) {
            out[k] = std::lround(axis_on[k] ? target[k] : 0.0) - total[k];
            total[k] += out[k];
        }
    }
};

// Two games with the same mouse, one of them fed ahead: the camera shown must be the same (the fed part taken out once), the
// fit must learn the same gain from what the game received, the warp must drop on a steady pan, and the stop (the fed counts
// given back) must not jump. On the way: the feed switched off mid-turn and back on (all given back at one read), and a 250 ms
// stall (no frames, no reads). jitter: each frame's read 0-4 ms before it, at random, not 1 ms.
static void predicted_camera(bool jitter, bool report_times) {
    std::printf("  predicted camera%s%s:\n", jitter ? ", the read 0-4 ms before its frame" : "",
                report_times ? ", speed from report times" : "");
    std::mt19937 rng(11);
    std::uniform_int_distribution<int> early(0, 4);
    int read_early = 1;
    double read_for = -1.0;  // (the frame the last read was for: its time)
    const double kPi = 3.14159265358979;
    auto sn = [&](double t, double period) { return std::sin(2 * kPi * t / period); };
    PoseSettings ps;
    ps.auto_fraction = 0.0;  // (the camera as of now: shown past the newest frame - what the feed is for)
    PoseModel plain, fed;
    plain.configure(ps); fed.configure(ps);
    Game a, b;
    a.model = &plain; b.model = &fed;
    for (Game* g : {&a, &b}) { g->tau = 1e-6; g->delay = 0.0; g->fps = 41.1; g->latency = 0.02; g->gain_x = 0.0005; g->gain_y = 0.0005; }
    Feeder feeder;
    feeder.report_times = report_times;
    double sent[2] = {0, 0};
    double diff2 = 0, fed2 = 0, warp_plain = 0, warp_fed = 0, worst_plain = 0, worst_fed = 0, prev[2] = {0, 0};
    double pan_plain = 0, pan_fed = 0, horizon = 0, past2 = 0, near2 = 0, worst_toggle = 0, worst_other = 0;
    int n = 0, nw = 0, pans = 0, steps = 0, pasts = 0, nears = 0;
    bool have_prev = false;
    for (int i = 0; i < 30000; ++i) {
        const double t = a.t + 0.001;
        // 0..10 s learning (no feed), then the feed on; 26..28 s a steady pan, then a stop. 23.5..23.8 s the feed off mid-turn;
        // 24.5..24.75 s the game stalled.
        const bool pan = i >= 26000 && i < 28000, stop = i >= 28000;
        if (i == 23500 || i == 23800) feeder.on = i == 23800;
        a.stall = b.stall = i >= 24500 && i < 24750;
        long dx, dy;
        if (pan) { dx = 4; dy = 1; }
        else if (stop) { dx = dy = 0; }
        else {
            const double yaw = 0.9 * sn(t, 2.0) + 0.21 * sn(t, 0.9), pitch = 0.05 * sn(t, 1.3);
            dx = std::lround((yaw - sent[0]) / a.gain_x); dy = std::lround((pitch - sent[1]) / a.gain_y);
            sent[0] += dx * a.gain_x; sent[1] += dy * a.gain_y;
        }
        feeder.mouse(t, dx, dy);
        long f[2] = {0, 0};
        // (the read for a frame comes before it: the test game's camera takes the input of the step before - 1 ms, or 0-4 ms jittered.
        // None while stalled: the game reads its mouse once a frame)
        if (!b.stall && read_for != b.next_frame && t + 0.001 * read_early >= b.next_frame - 1e-9) {
            feeder.at_read(t, f);
            read_for = b.next_frame;
            read_early = jitter ? 1 + early(rng) : 1;
        }
        a.step(dx, dy);
        b.step(dx, dy, f[0], f[1]);
        // (the horizon: how far past its frame's time the camera shown is - what FeedHorizon measures in the presenter)
        if (i > 5000 && i < 10000 && i % 4 == 0) { horizon += plain.predict(a.t).horizon; ++n; }
        if (i == 10000) { plain.fit(); fed.fit(); feeder.on = true; feeder.h = horizon / n; horizon = 0; n = 0; }
        if (i == 22000) {
            plain.fit(); fed.fit();
            const double gp = plain.params(0).gain, gf = fed.params(0).gain;
            std::printf("  predicted camera: yaw gain learned %g fed, %g not fed (true %g)\n", gf, gp, b.gain_x);
            EXPECT(std::fabs(gf / b.gain_x - 1.0) < 0.05, "the fit learns the gain with the feed on: %g (true %g)", gf, b.gain_x);
            // (the delay less the smoothing: a short smoothing with as much more delay is the same camera - fit_unsmoothed_camera)
            auto lag = [](const AxisParams& p) { return p.delay - std::max(p.tau, 0.0); };
            EXPECT(std::fabs(lag(fed.params(0)) - lag(plain.params(0))) < 0.002, "...and the same delay less smoothing (%.4f, %.4f)",
                   lag(fed.params(0)), lag(plain.params(0)));
        }
        if (i <= 22000 || i % 4) continue;  // (a 250 Hz display)
        const Prediction pa = plain.predict(a.t), pb = fed.predict(b.t);
        const double shown_a = plain.source_theta(0) + pa.yaw, shown_b = fed.source_theta(0) + pb.yaw;
        if (!pan && !stop) {
            // (and earlier cameras: between the past frames, and about the newest frame's time - predict's other branches)
            for (int o = 0; o < 2; ++o) {
                const double back = o ? 0.045 : 0.012;  // (12 ms: the horizon either side of 0)
                const Prediction qa = plain.predict(a.t - back), qb = fed.predict(b.t - back);
                const double e = (fed.source_theta(0) + qb.yaw) - (plain.source_theta(0) + qa.yaw);
                (qa.horizon < 0 ? past2 : near2) += e * e;
                ++(qa.horizon < 0 ? pasts : nears);
            }
            diff2 += (shown_b - shown_a) * (shown_b - shown_a);
            const bool toggled = (i >= 23500 && i < 24000) || (i >= 24500 && i < 25000);  // (the feed off and on; the stall)
            (toggled ? worst_toggle : worst_other) = std::max(toggled ? worst_toggle : worst_other, std::fabs(shown_b - shown_a));
            fed2 += fed.source_fed_angle(0) * fed.source_fed_angle(0);
            if (!toggled) { warp_plain += std::fabs(pa.yaw); warp_fed += std::fabs(pb.yaw); ++nw; }  // (the warp with the feed on)
            horizon += pa.horizon;
            ++n;
        }
        if (pan && i >= 26500) { pan_plain += pa.yaw; pan_fed += pb.yaw; ++pans; }  // (signed: the warp's sawtooth over each frame stays)
        if ((pan || stop) && have_prev) {
            worst_plain = std::max(worst_plain, std::fabs(shown_a - prev[0]));
            worst_fed = std::max(worst_fed, std::fabs(shown_b - prev[1]));
            ++steps;
        }
        prev[0] = shown_a; prev[1] = shown_b; have_prev = pan || stop;
    }
    const double diff = std::sqrt(diff2 / n), fed_rms = std::sqrt(fed2 / n);
    std::printf("  predicted camera: shown camera fed vs not %.3f mrad rms (the fed angle %.3f mrad rms); warp %.3f vs %.3f mrad mean "
                "(horizon %.1f ms)\n", diff * 1000, fed_rms * 1000, warp_fed / nw * 1000, warp_plain / nw * 1000, horizon / n * 1000);
    std::printf("  predicted camera: steady pan, mean warp %.3f vs %.3f mrad; pan and stop worst 4 ms step %.3f vs %.3f mrad\n",
                pan_fed / pans * 1000, pan_plain / pans * 1000, worst_fed * 1000, worst_plain * 1000);
    const double past = std::sqrt(past2 / std::max(pasts, 1)), near_ = std::sqrt(near2 / std::max(nears, 1));
    std::printf("  predicted camera: earlier cameras fed vs not - between past frames %.3f mrad rms (%d), past the newest %.3f (%d)\n",
                past * 1000, pasts, near_ * 1000, nears);
    EXPECT(pasts > 100 && past < 0.2 * fed_rms, "between past frames: the same camera, fed or not (%.3f mrad)", past * 1000);
    EXPECT(nears > 100 && near_ < 0.2 * fed_rms, "about the newest frame's time: the same camera (%.3f mrad)", near_ * 1000);
    std::printf("  predicted camera: shown camera fed vs not, worst %.3f mrad with the feed off/on and the stall, %.3f elsewhere\n",
                worst_toggle * 1000, worst_other * 1000);
    EXPECT(fed_rms > 1e-3 && diff < 0.2 * fed_rms, "the same camera shown, fed or not (%.3f mrad apart, %.3f fed)", diff * 1000, fed_rms * 1000);
    EXPECT(worst_toggle < 1.5 * worst_other + 1e-4, "the feed off mid-turn and on again, and a stall: the same camera shown (worst %.3f vs %.3f mrad)",
           worst_toggle * 1000, worst_other * 1000);
    EXPECT(warp_fed < 0.7 * warp_plain, "the warp drops with the feed (%.3f vs %.3f mrad)", warp_fed / nw * 1000, warp_plain / nw * 1000);
    // (what is left on a pan is the warp's sawtooth over each game frame - from nothing to a frame's turn - not an offset)
    EXPECT(std::fabs(pan_fed) < 0.15 * std::fabs(pan_plain), "a steady pan: the frame rendered where it is shown, on average (%.3f vs %.3f mrad)",
           pan_fed / pans * 1000, pan_plain / pans * 1000);
    EXPECT(steps > 100 && worst_fed < worst_plain * 1.25 + 1e-4, "the stop gives the feed back without a jump (%.3f vs %.3f mrad)",
           worst_fed * 1000, worst_plain * 1000);
    EXPECT(feeder.total[0] == 0 && feeder.total[1] == 0, "all of it given back at the stop (%ld, %ld)", feeder.total[0], feeder.total[1]);
}

// A model that starts wrong (a profile like Anomaly's pitch on 2026-12-01: smoothing 30 ms, delay -50 ms on the grid's edge, a gain
// 8x too small) with a history fed all along must learn the camera again - the fed counts are in the mouse history the fit reads,
// at their reads (PoseModel::add_fed).
static void predicted_camera_relearns() {
    const double kPi = 3.14159265358979;
    PoseSettings ps;
    ps.auto_fraction = 0.0;
    PoseModel m;
    m.configure(ps);
    Game g;
    g.model = &m;
    g.tau = 1e-6; g.delay = 0.0; g.fps = 41.1; g.latency = 0.02; g.gain_x = 0.0005; g.gain_y = -0.0004;
    AxisParams bad;
    bad.gain = 0.0003; bad.tau = 0.03; bad.delay = -0.05; bad.quality = 0.29; bad.fitted = true;
    m.seed(bad, bad);
    Feeder feeder;
    feeder.on = true; feeder.h = 0.033;
    double sent[2] = {0, 0};
    for (int i = 0; i < 30000; ++i) {
        const double t = g.t + 0.001;
        const double yaw = 0.9 * std::sin(2 * kPi * t / 2.0) + 0.21 * std::sin(2 * kPi * t / 0.9);
        const double pitch = 0.3 * std::sin(2 * kPi * t / 1.3) + 0.08 * std::sin(2 * kPi * t / 0.7);
        const long dx = std::lround((yaw - sent[0]) / g.gain_x), dy = std::lround((pitch - sent[1]) / g.gain_y);
        sent[0] += dx * g.gain_x; sent[1] += dy * g.gain_y;
        feeder.mouse(t, dx, dy);
        long f[2] = {0, 0};
        if (t + 0.001 >= g.next_frame) feeder.at_read(t, f);
        g.step(dx, dy, f[0], f[1]);
        if (i % 10000 == 9999) m.fit();
    }
    const AxisParams &y = m.params(0), &p = m.params(1);
    std::printf("  predicted camera, relearned while fed: yaw %g (true %g) delay %.0f ms q %.2f, pitch %g (true %g) delay %.0f ms q %.2f\n",
                y.gain, g.gain_x, y.delay * 1000, y.quality, p.gain, g.gain_y, p.delay * 1000, p.quality);
    EXPECT(std::fabs(y.gain / g.gain_x - 1) < 0.05 && std::fabs(p.gain / g.gain_y - 1) < 0.05, "the gains learned again while fed");
    EXPECT(std::fabs(y.delay - std::max(y.tau, 0.0)) <= 0.0101 && std::fabs(p.delay - std::max(p.tau, 0.0)) <= 0.0101,
           "...and the delays less the smoothing (%.0f - %.0f, %.0f - %.0f ms)", y.delay * 1000, y.tau * 1000, p.delay * 1000, p.tau * 1000);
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
}

// view_target (the view turn): what waits at the game's device counts in full, the speed only over the rest of the horizon past
// now; the same gates as feed_target.
static void view_target_rules() {
    static PredictFeed f{};
    const std::int64_t freq = 10000000, ms = freq / 1000, now = 50 * freq;
    for (int i = 0; i < 200; ++i) f.raw[i] = {now - (199 - i) * ms, 10, 5};  // (10000, 5000 counts a second)
    f.raw_count = 200;
    f.ok = 1; f.pitch_ok = 1; f.reason = kFeedOn; f.horizon_ms = 30.0f; f.published_qpc = now - ms;
    Settings s{};
    s.enabled = 1; s.predict_camera = kCameraPredict; s.predict_strength = 1.0f; s.predict_report_times = 1;
    const double unread[2] = {120.0, 60.0};
    double t[2];
    LONG reason;
    EXPECT(view_target(f, s, false, true, now, now - 12 * ms, freq, unread, t, reason) && reason == kFeedOn, "turning (reason %ld)", long(reason));
    EXPECT(std::fabs(t[0] - 300.0) < 5.0 && std::fabs(t[1] - 150.0) < 3.0, "unread + speed x (horizon - age): %.1f, %.1f (300, 150)", t[0], t[1]);
    view_target(f, s, false, true, now, now - 40 * ms, freq, unread, t, reason);
    EXPECT(std::fabs(t[0] - 120.0) < 1e-6, "a read older than the horizon: what is known, no more (%.1f)", t[0]);
    s.predict_camera = kCameraLate;
    s.predict_strength = 0;
    f.horizon_ms = 0;
    view_target(f, s, false, true, now, now - 12 * ms, freq, unread, t, reason);
    EXPECT(t[0] == 120 && t[1] == 60, "late input requires neither forecast nor horizon");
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
// steady or faster motion, rests and thin evidence keep it. Legacy input is never eased.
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
    // A longer horizon reaches the stopping distance with either speed choice. Legacy input is not eased.
    f.ok = 1; f.pitch_ok = 1; f.reason = kFeedOn; f.horizon_ms = 30.0f; f.published_qpc = last;
    Settings s{};
    s.enabled = 1; s.predict_strength = 1.0f;
    const std::int64_t now = last + 67 * ms / 10, read = now - 2 * ms;
    const double unread[2] = {14.0, 0.0};
    for (const std::uint32_t times : {0u, 1u}) {
        s.predict_report_times = times;
        s.predict_camera = kCameraPredict;
        double v[2], t[2];
        LONG reason;
        mouse_speed(f, s, now, freq, v);
        view_target(f, s, false, true, now, read, freq, unread, t, reason);
        const double full = v[0] * 0.028;
        // 15 counts per 8 ms after the allowance, losing 6 per interval. The midpoint was 10.7 ms ago.
        const double remaining = 15.0 - 6.0 * 10.7 / 8.0;
        EXPECT(reason == kFeedOn && full > 30 && std::fabs(t[0] - 14.0 - remaining * remaining / 12.0) < 1e-6,
               "report times %u: forecast %.2f of %.2f, measured kept", times, t[0] - 14.0, full);
        s.predict_camera = kCameraLegacy;
        f.published_qpc = now;
        feed_target(f, s, false, true, now, freq, t, reason);
        EXPECT(reason == kFeedOn && std::fabs(t[0] - v[0] * 0.03) < 1e-6, "report times %u: legacy feed not eased (%.2f)", times, t[0]);
        f.published_qpc = last;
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
    s.predict_report_times = 1;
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
        // No earlier slowing, so retain the ordinary two-span ease of 2/3.
        const double single_drop = sign * (25.0 * 28 / 16) * (2.0 / 3.0);
        f.raw_count = 0;
        for (int i = -PredictFeed::kRing; i <= 0; ++i) add(i * 8, sign * 15, 8);
        add(8, sign * 10, 8);
        check(12, sign * 7, single_drop, 28);
        f.raw_count = 0;
        add(0, 30 * sign, 8);
        add(24, 25 * sign, 8);
        add(32, 15 * sign, 8);
        add(40, 10 * sign, 8);
        check(44, sign * 7, single_drop, 28);
        // Mixed older direction, recent reversal, then zero on x. The longer window still points forward.
        f.raw_count = 0;
        for (int i = 0; i <= 16; ++i)
            add(i, sign * (i >= 15 ? 0 : i > 10 || i == 6 ? -1 : 5), 1);
        check(16, sign * 2, 0, 28);
        for (int i = 17; i <= 32; ++i) add(i, -2 * sign, 1);
        check(32, -sign * 2, -sign * 56, 28);
    }
}

// feed_target: the reasons, the pitch limit, the horizon's cap, the menu.
static void feed_target_rules() {
    static PredictFeed f{};
    const std::int64_t freq = 10000000, now = 50 * freq;
    for (int i = 0; i < 200; ++i) f.raw[i] = {now - (199 - i) * (freq / 1000), 10, 5};  // (oldest first; 10, 5 counts every ms: 10000, 5000 counts/s)
    f.raw_count = 200;
    f.ok = 1; f.pitch_ok = 1; f.reason = kFeedOn; f.horizon_ms = 20.0f; f.published_qpc = now - freq / 1000;
    Settings s{};
    s.enabled = 1; s.predict_camera = kCameraLegacy; s.predict_strength = 1.0f;
    double t[2];
    LONG reason;
    EXPECT(feed_target(f, s, false, true, now, freq, t, reason) && reason == kFeedOn, "feeding (reason %ld)", long(reason));
    EXPECT(std::fabs(t[0] - 200.0) < 15.0 && std::fabs(t[1] - 100.0) < 8.0, "speed x horizon: %.1f, %.1f (200, 100)", t[0], t[1]);
    f.pitch_ok = 0;
    feed_target(f, s, false, true, now, freq, t, reason);
    EXPECT(t[0] > 0 && t[1] == 0.0, "past the pitch limit: yaw only (%.1f, %.1f)", t[0], t[1]);
    f.pitch_ok = 1;
    s.predict_horizon_ms = 500.0f;
    feed_target(f, s, false, true, now, freq, t, reason);
    EXPECT(std::fabs(t[0] - 1000.0) < 30.0, "the horizon capped at 100 ms (%.1f)", t[0]);
    s.predict_horizon_ms = 0.0f;
    EXPECT(!feed_target(f, s, true, true, now, freq, t, reason) && reason == kFeedMenu, "the menu open: nothing changed");
    feed_target(f, s, false, false, now, freq, t, reason);
    EXPECT(reason == kFeedNotTrusted && t[0] == 0.0, "the adapter not trusted: give back");
    feed_target(f, s, false, true, now + freq, freq, t, reason);
    EXPECT(reason == kFeedNoPresenter && t[0] == 0.0, "the presenter silent: give back");
    f.ok = 0; f.reason = kFeedNotFollowing;
    feed_target(f, s, false, true, now, freq, t, reason);
    EXPECT(reason == kFeedNotFollowing && t[0] == 0.0, "the presenter's reason passed on");
    f.ok = 1; f.reason = kFeedOn;
    s.predict_camera = 0;
    feed_target(f, s, false, true, now, freq, t, reason);
    EXPECT(reason == kFeedOff && t[0] == 0.0, "off: give back");
    s.predict_camera = kCameraLegacy;
    for (const auto mode : {kCameraLate, kCameraPredict}) {
        s.predict_camera = mode;
        feed_target(f, s, false, true, now, freq, t, reason);
        EXPECT(reason == kFeedOff && !t[0] && !t[1], "view mode cannot request legacy counts");
    }
    s.predict_camera = kCameraLegacy;
    // The speed: the counts over the last 16 ms alone - a speed that doubled 10 ms ago counts at its share of the window; the
    // strength scales it.
    {
        static PredictFeed u{};
        u = f;
        for (int i = 0; i < 100; ++i) u.raw[i] = {now - (99 - i) * (freq / 1000), i >= 90 ? 20 : 10, 0};
        u.raw_count = 100;
        Settings a = s;
        a.predict_horizon_ms = 20.0f;
        feed_target(u, a, false, true, now, freq, t, reason);
        const double expect = (10 * 20 + 6 * 10) / 0.016 * 0.02;  // (10 events of 20 and 6 of 10 in the 16 ms)
        EXPECT(std::fabs(t[0] - expect) < 1.0, "the speed over the last 16 ms x the horizon: %.1f (%.1f)", t[0], expect);
        const double whole = t[0];
        a.predict_strength = 0.5f;
        feed_target(u, a, false, true, now, freq, t, reason);
        EXPECT(std::fabs(t[0] - 0.5 * whole) < 1.0, "strength 0.5: half (%.1f of %.1f)", t[0], whole);
        a.predict_strength = 0.0f;
        feed_target(u, a, false, true, now, freq, t, reason);
        EXPECT(t[0] == 0.0, "strength 0: nothing (%.1f)", t[0]);
    }
    // Events after the read are not counted (the ring written on while the add-on reads).
    {
        static PredictFeed g{};
        g = f;
        g.raw[g.raw_count % PredictFeed::kRing] = {now + freq / 1000, 1000, 0};
        ++g.raw_count;
        feed_target(g, s, false, true, now, freq, t, reason);
        EXPECT(std::fabs(t[0] - 200.0) < 15.0, "an event after the read: not counted (%.1f)", t[0]);
    }
}

// FeedHorizon: the median of the last 480 refreshes' shown time past the frame's cutoff, taken every 60; capped at 100 ms; none
// below 0.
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

int main() {
    glide_after_stop();
    predicted_camera(false, false);
    predicted_camera(true, false);
    predicted_camera(false, true);
    predicted_camera(true, true);
    predicted_camera_relearns();
    feed_target_rules();
    report_speed_rules();
    view_target_rules();
    forecast_ease_rules();
    forecast_braking();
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
