#include "presenter/loop_state.hpp"

namespace fw::presenter {

void LoopState::configure_pose(const Settings& settings) {
    PoseSettings ps;
    ps.use_mouse = settings.use_mouse != 0;
    ps.use_stick = settings.use_controller != 0;
    ps.input_paced = settings.even_pacing != 0;  // (Even pacing: the stick's turn shown evenly - PoseModel::input_paced_theta)
    ps.async_fit = true;  // (the fit runs on its own thread: tens of ms with a controller)
    ps.rotation_extrapolation = settings.rotation_extrapolation;
    ps.movement_refreshes = settings.movement_frames >= fw::kMovementNoLimit ? -1 : int(settings.movement_frames);
    ps.prediction = settings.auto_prediction == 7 ? 0.0 : settings.prediction_ms / 1000.0;  // (7: none - see predict_camera_time)
    // Auto: half a game frame, or a quarter when the game sends no HUD layers - the HUD/weapon mask
    // misses some pixels (semi-transparent HUD), and a shorter warp moves them less. A whole game frame
    // when XPAR estimates the motion from the picture itself (no DLSS or FSR): its camera cannot be
    // carried ahead of the newest frame as well (RE2: raw mouse input, ~100 mouse events a second to go
    // by), and showing the moment between the last two frames instead held the view on the camera
    // (slow wander in a replay: 11 px with a quarter, 3 px with a whole frame).
    // (camera as of now, 5: starts from Auto's choice, see the prediction below)
    const std::uint32_t fraction = settings.auto_prediction == 3 || settings.auto_prediction == 5 || settings.auto_prediction == 6
                                       ? (source_motion_estimated ? 1u : game_has_hud_layers ? 2u : 4u)
                                                                 : settings.auto_prediction;
    ps.auto_fraction = (fraction == 1 || fraction == 2 || fraction == 4) ? 1.0 / fraction : 0.0;
    ps.orbit_distance = 0.0;
    ps.use_measured_orbit = measured_orbit();
    const double moved_back = g_app.model.moved_back();  // (set by when the images come: EngineClock's times lie before that)
    ps.max_horizon = settings.max_horizon_ms / 1000.0 + moved_back;
    ps.manual_gain = settings.manual_gain != 0;
    ps.manual_gain_x = settings.manual_gain_x; ps.manual_gain_y = settings.manual_gain_y;
    ps.manual_delay = settings.manual_delay_ms / 1000.0 + moved_back;
    g_app.model.configure(ps);
    {
        CURSORINFO cursor{sizeof(cursor)};
        const bool cursor_visible = GetCursorInfo(&cursor) && (cursor.flags & CURSOR_SHOWING);
        // (TestBench, the test game's script driving the mouse: the cursor is the user's, working in another window - not a menu.
        // E030: a game adapter's fresh evidence that its engine holds the mouse - X-Ray shows a stray Windows cursor in play and
        // draws its menus' cursor itself - stands in for the cursor only, with the game in the foreground and the ReShade menu
        // closed; absent, stale or not claimed, the cursor decides - shared/game_input.hpp)
        static gameinput::Reader game_input;
        static int logged_basis = -1;
        static LONG logged_why = -1;
        static bool logged_open = false;
        static double logged_at = 0;
        const bool bench = g_bench_input_owned.load(std::memory_order_relaxed);
        const gameinput::Verdict gi = cursor_visible && !bench ? gameinput::verdict(game_input.get(g_app.pid), qpc_now(), g_qpc_frequency)
                                                               : gameinput::Verdict{};
        const bool game_front = gi.captured && game_in_foreground();  // (asked only where it can decide)
        const bool overlay = sh.overlay_open != 0;
        const bool open = gameinput::mouse_gate_open(cursor_visible, bench, gi, game_front, overlay);
        g_app.model.set_mouse_gate(open);
        // (the log: every opening and closing at once, a change of what decided it at most once a second - held back, it is
        // logged later if it lasts)
        const int basis = gameinput::gate_basis(cursor_visible, bench, gi, game_front, overlay);
        const LONG why = basis == gameinput::kBasisCursorVisible ? (!gi.present ? -2 : !gi.fresh ? -3 : gi.captured ? -4 : gi.why) : -1;
        const double t_gate = now_seconds();
        if ((basis != logged_basis || why != logged_why) && (open != logged_open || logged_basis < 0 || t_gate - logged_at >= 1.0)) {
            if (basis != gameinput::kBasisCursorVisible)
                logf("mouse gate: open (%s)", basis == gameinput::kBasisCursorHidden ? "Windows cursor hidden"
                                              : basis == gameinput::kBasisBench ? "the test bench drives the mouse"
                                              : "Windows cursor showing, ignored: the game's engine holds the mouse");
            else
                logf("mouse gate: closed (Windows cursor showing; the game's engine is not shown to hold the mouse: %s)",
                     why == -2 ? "no evidence from the game's adapter" : why == -3 ? "its evidence is stale"
                     : why == -4 ? (overlay ? "the ReShade menu is open" : "the game is not the foreground window")
                     : gameinput::why_text(why));
            logged_basis = basis;
            logged_why = why;
            logged_open = open;
            logged_at = t_gate;
        }
    }
    if (settings.reset_calibration != last_reset) {
        last_reset = settings.reset_calibration;
        g_app.model.reset_fit();
        std::error_code ec; std::filesystem::remove(g_app.profile_path, ec);
        logf("calibration reset");
    }
}

Prediction LoopState::predict_target_camera(const Settings& settings, double now) {
    // (paced: the camera as of the planned wake-up, a fixed time before the refresh it is meant for - not
    // the moment the loop got there, which varies by a fraction of a millisecond and would jitter the motion)
    const double t_camera = frame_tick && seconds(frame_tick) <= now ? seconds(frame_tick) : now;
    planned_camera_t = t_camera;
    if (settings.auto_prediction != 7) zero_offset_set = false;
    g_app.model.set_position_clock(t_camera);
    g_app.model.set_refresh_interval(vblank.period > 0 ? vblank.period / double(g_qpc_frequency) : 0.0);
    auto relative = [&](Prediction p) {
        return apart(source_update)
            ? from_render(p, source_basis, g_app.model.world_up()) : p;
    };
    auto predict = [&](double t) { return relative(g_app.model.predict(t)); };
    Prediction p = predict(t_camera);
    // Camera as of now (Auto latency 5): Auto's camera moved forward to this moment, the mouse up to now
    // through the learned model - as far as the uncovered edge allows: no more of the screen than
    // edge_limit_pct of its width beyond what Auto's own camera uncovers (bisection on the time; the
    // edge grows with it during a turn).
    // The limit is Auto's own turn away from the game's frame right now, per axis (left/right, up/down): the
    // warp may not uncover more at either edge - nor warp the scenery behind a held weapon further - than
    // Auto does, plus the extra allowed. (Against Auto's largest turn of the last 100 ms, quick back-and-forth
    // kept the limit high: "now" stayed turned that far all the time, and the weapon showed artifacts.) The
    // time ahead follows the allowed one gradually (at most 0.6 ms back / 0.25 ms forward per refresh):
    // jumping to it every refresh made the camera tremble.
    if (settings.auto_prediction == 5) {
        // (timed by the engine's mouse read, "now" is the newest movement there is, and Windows hands the mouse over some 8 ms at a time:
        // shown right up to it the turn goes in those steps, 0.38 degrees off the hand's a refresh. One report back it is even: 0.02 - E056)
        const double hold = engine_clock.known() ? std::min(g_app.model.mouse.usual_gap(), 0.01) : 0.0;
        const double ahead = std::max(0.0, g_app.model.latency() - g_app.model.effective_prediction() - hold);
        const double sx = std::fabs(source_camera.view_to_clip[0]), sy = std::fabs(source_camera.view_to_clip[5]);
        auto edge_x = [&](const Prediction& q) { return 0.5 * std::tan(std::min(std::fabs(q.yaw), 1.4)) * sx; };
        auto edge_y = [&](const Prediction& q) { return 0.5 * std::tan(std::min(std::fabs(q.pitch), 1.4)) * sy; };
        const double extra = std::max(0.0f, settings.edge_limit_pct) / 100.0;
        const double limit_x = edge_x(p) + extra, limit_y = edge_y(p) + extra;
        auto within = [&](const Prediction& q) { return edge_x(q) <= limit_x && edge_y(q) <= limit_y; };
        double allowed = ahead;
        if (!settings.edge_unlimited && !within(predict(t_camera + ahead))) {
            double lo = 0, hi = ahead;
            for (int it = 0; it < 7; ++it) {
                const double mid = 0.5 * (lo + hi);
                if (within(predict(t_camera + mid))) lo = mid; else hi = mid;
            }
            allowed = lo;
        }
        now_ahead = std::clamp(now_ahead + std::clamp(allowed - now_ahead, -0.6e-3, 0.25e-3), 0.0, ahead);
        if (now_ahead > 0) p = predict(t_camera + now_ahead);
    } else if (steady_balanced(settings)) {
        const double gap = engine_clock.known() ? g_app.model.mouse.usual_gap() : 0.0;  // (as in Newest)
        const double ahead = steady_ahead(g_app.model.latency(), g_app.model.effective_prediction(), gap);
        now_ahead += std::clamp(ahead - now_ahead, -0.6e-3, 0.25e-3);
        if (now_ahead != 0) p = predict(t_camera + now_ahead);
    } else if (settings.auto_prediction == 6) {
        // Lowest latency without edge fill: the latest camera time whose view stays between the game's last two
        // frames' cameras (per axis) - everything the warp reveals then was rendered by one of them (the older
        // one's part is what Latewarp has to fill). From now back to one game frame before the newest. The time follows
        // gradually: back faster (1.5 ms per refresh, a flick's edge), forward slowly (0.25 ms).
        const double ahead = std::max(0.0, g_app.model.latency() - g_app.model.effective_prediction());
        const double frame = g_app.model.frame_interval();
        double previous[2] = {0, 0};
        if (render_history.corrected || (shown_frame != source_frame && apart(source_update)))
            render_history.delta(source_basis, g_app.model.world_up(), previous);
        else g_app.model.previous_source_delta(previous);
        constexpr double kTolerance = 1e-3;  // radians (~0.06 degrees)
        auto covered = [&](const Prediction& q) {
            const double d[2] = {q.yaw, q.pitch};
            for (int k = 0; k < 2; ++k)
                if (d[k] < std::min(0.0, previous[k]) - kTolerance || d[k] > std::max(0.0, previous[k]) + kTolerance) return false;
            return true;
        };
        // (predict(t) shows the camera as of t - ahead: the oldest allowed is one frame before the newest frame)
        const double oldest = std::min(0.0, g_app.model.source_time() - (frame > 0 ? frame : 0.0) + ahead - t_camera);
        double allowed = ahead;
        const Prediction furthest = predict(t_camera + ahead);
        // (forward only while the camera turns: standing still everything is covered, which says nothing - the time crept up to
        // all of `ahead` in about a second, 0.25 ms a refresh, and the next turn started a whole game frame further on, with
        // the room of none: a big smear across the screen every time, in every game, while a turn kept going never had it)
        const bool turning = std::fabs(previous[0]) > kTolerance || std::fabs(previous[1]) > kTolerance ||
                             std::fabs(furthest.yaw) > kTolerance || std::fabs(furthest.pitch) > kTolerance;
        if (apart(source_update)) {
            allowed = latest_covered(oldest, ahead, [&](double t) {
                const Prediction q = predict(t_camera + t);
                const double d[2] = {q.yaw, q.pitch};
                double out = 0;
                for (int k = 0; k < 2; ++k)
                    out = std::max({out, d[k] - std::max(0.0, previous[k]) - kTolerance, std::min(0.0, previous[k]) - kTolerance - d[k]});
                return out;
            });
        } else if (!covered(furthest)) {
            double lo = oldest, hi = ahead;
            for (int it = 0; it < 8; ++it) {
                const double mid = 0.5 * (lo + hi);
                if (covered(predict(t_camera + mid))) lo = mid; else hi = mid;
            }
            allowed = lo;
        }
        // (even pacing driving the turn - PoseModel::input_paced_theta: the allowed time steps back whenever a game frame
        // carrying less game time comes - EDF6's one-tick frames - and following it took back up to 1.5 ms of the turn in
        // a refresh: a dip of a fifth of its step, now and then (2026-11-19, seq_4). So the lowest allowed time of the last
        // second, followed at most 0.1 ms a refresh either way: the pace of the turn stays the stick's; now and then a
        // sliver of edge, a fraction of a tick, may want the edge fill)
        const bool paced = g_app.model.paced_last();
        paced_allowed.emplace_back(now, allowed);
        while (!paced_allowed.empty() && paced_allowed.front().first < now - 1.0) paced_allowed.pop_front();
        if (paced) {
            double low = allowed;
            for (const auto& a : paced_allowed) low = std::min(low, a.second);
            now_ahead = std::clamp(now_ahead + std::clamp(low - now_ahead, -0.1e-3, 0.1e-3), oldest, ahead);
        } else
            now_ahead = std::clamp(now_ahead + std::clamp(allowed - now_ahead, -1.5e-3, turning ? 0.25e-3 : 0.0), oldest, ahead);
        if (now_ahead != 0) p = predict(t_camera + now_ahead);
    } else if (settings.auto_prediction == 7) {
        // XPAR adds no latency: the turn shown as of the present less the game's own latency - the median the XPAR row
        // under the frame counter counts against (LatencyRows), which then reads 0. Not ahead of the game's latency (5,
        // camera as of now), not behind it (the fractions; 6 in turns), whatever the frame time does: in a turn the view
        // runs past the newest frame by its age (the edge fill covers what that uncovers), and past a late frame it runs on
        // instead of falling behind (up to max_horizon). Movement is not predicted (position_at: as in every mode).
        double wait = 0;
        if (!present_waits.empty()) {
            std::vector<double> v(present_waits.begin(), present_waits.end());
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            wait = v[v.size() / 2];
        }
        const double game_latency = g_app.model.latency_median() > 0 ? g_app.model.latency_median() : g_app.model.latency();
        const double target = wait - game_latency;  // (the camera's time against the planned wake-up)
        // (followed at most 0.1 ms a refresh: the median steps as frames come in - a jump would show as a hitch in a turn)
        if (!zero_offset_set) { zero_offset = target; zero_offset_set = true; }
        else zero_offset += std::clamp(target - zero_offset, -0.1e-3, 0.1e-3);
        p = relative(g_app.model.predict_camera_time(t_camera + zero_offset));
        now_ahead = zero_offset + g_app.model.latency();  // (the same time, as predict(t_camera + now_ahead) asks it)
    } else {
        now_ahead = 0;
    }
    g_app.model.set_display_ahead(now_ahead);
    {   // (the predicted camera's auto horizon: how far past its frame's input cutoff the camera shown is - median, ~2 s)
        const double cutoff = settings.manual_gain ? settings.manual_delay_ms / 1000.0 + g_app.model.moved_back() : g_app.model.params(0).delay;
        // (not while the picture stands still - a loading screen, a hitch: the camera runs on past an old frame to the horizon's limit, and
        // the first views after it were turned that far: up to 24 degrees in S.T.A.L.K.E.R. 2 (E053), 100 ms ahead in Anomaly (E056))
        if (!picture_stands(t_camera - g_app.model.source_time(), g_app.model.latency(), g_app.model.frame_interval())) {
            feed_horizon.add(p.horizon - cutoff);
            feed_ahead.add(p.horizon);
        }
    }
    if (g_app.model.paced_last()) ++log_paced;
    if (settings.invert_warp) p.camera = apply_rotation(source_basis, g_app.model.world_up(), -p.yaw, -p.pitch, source_basis.pos);
    return p;
}

}  // namespace fw::presenter
