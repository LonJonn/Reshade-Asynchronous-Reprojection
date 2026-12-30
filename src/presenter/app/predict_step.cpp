#include "presenter/app/loop_state.hpp"

namespace fw::presenter {

void LoopState::configure_pose(const Settings& settings) {
    PoseSettings ps;
    ps.async_fit = true;  // (the fit runs on its own thread: tens of ms with a controller)
    ps.prediction = 0;
    // 5 and 6 start from half a game frame, or a quarter when the game sends no HUD layers - the HUD/weapon mask
    // misses some pixels (semi-transparent HUD), and a shorter warp moves them less. A whole game frame
    // when LARR estimates the motion from the picture itself (no DLSS or FSR): its camera cannot be
    // carried ahead of the newest frame as well (RE2: raw mouse input, ~100 mouse events a second to go
    // by), and showing the moment between the last two frames instead held the view on the camera
    // (slow wander in a replay: 11 px with a quarter, 3 px with a whole frame).
    ps.auto_fraction = source_motion_estimated ? 1.0 : game_has_hud_layers ? 0.5 : 0.25;
    ps.max_horizon = 0.1 + g_app.model.moved_back();  // (set by when the images come: EngineClock's times lie before that)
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
        // (E143: "Turning feels wrong" - all that is learned of the mouse: also when the game reads it, and how far the mouse lead goes)
        frame_reads.forget();
        lead_strength = {};
        if (lead_saved > 0) save_lead(lead_saved = 0);
        logf("calibration reset");
    }
}

Prediction LoopState::predict_target_camera(const Settings& settings, double now) {
    // (paced: the camera as of the planned wake-up, a fixed time before the refresh it is meant for - not
    // the moment the loop got there, which varies by a fraction of a millisecond and would jitter the motion)
    const double t_camera = frame_tick && seconds(frame_tick) <= now ? seconds(frame_tick) : now;
    planned_camera_t = t_camera;
    g_app.model.set_position_clock(t_camera);
    const Prediction p = shown_camera.at(t_camera, settings.auto_prediction, frame_reads.known(), g_app.model, source_basis, source_update);
    {   // (the predicted camera's auto horizon: how far past its frame's input cutoff the camera shown is - median, ~2 s)
        const double cutoff = g_app.model.params(0).delay;
        // (not while the picture stands still - a loading screen, a hitch: the camera runs on past an old frame to the horizon's limit, and
        // the first views after it were turned that far: up to 24 degrees in S.T.A.L.K.E.R. 2 (E053), 100 ms ahead in Anomaly (E056))
        if (!picture_stands(t_camera - g_app.model.source_time(), g_app.model.latency(), g_app.model.frame_interval())) {
            feed_horizon.add(p.horizon - cutoff);
            feed_ahead.add(p.horizon);
        }
    }
    if (g_app.model.paced_last()) ++log_paced;
    return p;
}

}  // namespace fw::presenter
