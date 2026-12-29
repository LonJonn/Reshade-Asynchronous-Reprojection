#include "presenter/app/loop_state.hpp"

namespace fw::presenter {

void LoopState::update_viewmodel_status(const Settings& settings) {
    // The viewmodel mask (Settings::viewmodel_mask - automatic since E020: the add-on sets it while the game adapter tells the
    // first-person draws): the first-person models by their exact outline, from the adapter's coverage and depth range
    // (Renderer::set_viewmodel) - Latewarp's NoWarpMask, with the game's HUD layers; for a frame without them, the warp as without
    // it. The panel's line: the last 10 s.
    renderer.set_viewmodel(settings.viewmodel_mask != 0);
    {
        static std::uint32_t vm_refreshes = 0, vm_with = 0, hybrid_vm_at = 0;
        static std::int64_t vm_window = 0;
        const bool wanted = settings.viewmodel_mask != 0;
        if (wanted && source.valid) {
            ++vm_refreshes;
            if (source.has_viewmodel) ++vm_with;
        }
        const char* note = !wanted ? ""
            : !source.has_viewmodel ? "no coverage from the game this frame (adapter off or still checking, no weapon out, a menu)"
            : "";
        const std::uint32_t state = !wanted ? 0u : note[0] ? 2u : 1u;
        if (state != sh.presenter.viewmodel_state) {
            if (state == 1) logf("viewmodel mask: in use (E033 NVIDIA hybrid NoWarpMask)");
            else if (state == 2) logf("viewmodel mask: available but not in use: %s", note);
            else logf("viewmodel mask: off (no game adapter tells the first-person draws)");
        }
        std::snprintf(sh.presenter.viewmodel_note, sizeof(sh.presenter.viewmodel_note), "%s", note);
        sh.presenter.viewmodel_state = state;
        const std::int64_t q = qpc_now();
        if (q - vm_window >= 10 * g_qpc_frequency) {
            const std::uint32_t warps = session.hybrid_vm_warps_total - hybrid_vm_at;
            if (wanted && vm_window) logf("viewmodel mask: last 10 s %u refreshes, %u with a coverage, %u warps drew with it", vm_refreshes, vm_with, warps);
            sh.presenter.viewmodel_refreshes = vm_refreshes;
            sh.presenter.viewmodel_warped = warps;
            vm_refreshes = vm_with = 0;
            hybrid_vm_at = session.hybrid_vm_warps_total;
            vm_window = q;
        }
    }
}

void LoopState::say_dropouts(const Settings& settings, std::uint32_t hud_known, bool direct_used, bool direct_came, std::uint32_t direct_reason, int marks) {
    const double t = now_seconds();
    const bool play = settings.enabled && !settings.show_original && !sh.overlay_open && !not_in_play() && !frame_generation && g_app.model.mouse_gate();
    const auto say = [&](Dropout& part, bool asked, bool there, const char* why) {
        const std::string line = part.step(t, !play || !asked ? Dropout::kNotAsked : there ? Dropout::kThere : Dropout::kMissing, why);
        if (!line.empty()) logf("%s", line.c_str());
    };
    const bool own = direct_used || (!source_was_estimated && camera_check.verdict == CameraCheck::kTrusted);
    // (nothing has moved yet - a main menu - so there was nothing to check the camera against: no lack. One that is wrong disagrees)
    const bool still = direct_came ? direct_reason == direct_camera::kUnproven : !source_was_estimated && camera_check.verdict == CameraCheck::kUndecided;
    say(camera_out, !still, own, direct_came ? direct_camera::reason_text(direct_reason) : "none came with the frame that fits its motion: estimated from it");
    say(hud_out, settings.use_ui_tags != 0, game_has_hud_layers, "none came with the frame: the HUD is looked for in the finished picture");
    say(opacity_out, game_has_hud_layers && hud_known != kHudNotCopied && hud_known != kHudNone, hud_known == kHudOpacity, hud_known_text(hud_known));
    // (what only lacks the camera is the camera's line, above)
    const std::uint32_t fill = fill_rule.why();
    say(fill_out, own && settings.viewmodel_mask != 0 && fill != FillRule::kOff && fill != FillRule::kNoHands && fill != FillRule::kProving, fill == FillRule::kOn, FillRule::text(fill));
    say(marks_out, marks != 0, marks > 0, renderer.marks_note().c_str());
    const std::uint32_t objects = sh.presenter.objects_state;
    say(objects_out, own && source.has_viewmodel && objects != kObjectsOff && objects != kObjectsMask, objects == kObjectsOn, objects_text(objects));
    // (the view not turned because nothing turns, or nobody plays, is no lack)
    const LONG r = LONG(source_update.reason);
    const bool turned = source_update.active == kCameraPredict || source_update.active == kCameraLate;
    say(view_out, source_update.requested == kCameraPredict && r != kFeedNoPresenter && r != kFeedMenu && r != kFeedNothing && r != kViewStationary && r != kViewInvalid, turned, feed_reason_text(r));
}

void LoopState::write_output_csv(const Settings& settings, bool same_picture, bool warped, const Prediction& applied,
                                 const HybridDecision& hybrid_decision, bool hybrid_vm_used, int mark) {
    if (rec(g_app.csv_outputs)) {
        const auto tm = renderer.last_timing();
        const auto pstats = renderer.present_stats();
        // (the displayed camera too: position and forward, in the game's world; and the distance of the pivot the
        // recent turns agree on - see PoseModel::orbit_pivot)
        const auto& dc = applied.camera;
        // (vm: this refresh's warp drew with the viewmodel mask)
        const int vm = warped && hybrid_vm_used ? 1 : 0;
        const char* engine_label = presenter_engine_label(warped, hybrid_decision);
        wr(g_app.csv_outputs, "%lld,%llu,%d,%.6f,%.6f,%.4f,%.3f,%d,%lld,%lld,%lld,%u,%u,%u,%u,%lld,%ld,%lld,%.4f,%.4f,%.4f,%.6f,%.6f,%.6f,%.4f,%d,%.6f,%.6f,%.2f,%llu,%llu,%s,%s,%ld,%.8f,%.8f,%d,%s,%d\n",
                     qpc_now(), static_cast<unsigned long long>(source_frame), same_picture ? 2 : int(warped), applied.yaw, applied.pitch,
                     applied.horizon * 1000.0, renderer.last_gpu_ms(), mark, tm.submit, tm.gpu_start, tm.gpu_end, pstats.last_present_count,
                     pstats.present_count, pstats.present_refresh, pstats.sync_refresh, pstats.sync_qpc, static_cast<long>(pstats.hr), wake_qpc,
                     dc.pos.x, dc.pos.y, dc.pos.z, dc.fwd.x, dc.fwd.y, dc.fwd.z, g_app.model.consistent_orbit(), vm,
                     source_update.active == kCameraMouse ? source_update.applied[0] : 0.0f, source_update.active == kCameraMouse ? source_update.applied[1] : 0.0f,  // (what the mouse lead turned it by)
                     double(sh.feed.horizon_ms),
                     static_cast<unsigned long long>(sh.session), static_cast<unsigned long long>(shown_frame),
                     camera_mode_name(source_update.requested), camera_mode_name(source_update.active), source_update.reason,
                     source_update.applied[0], source_update.applied[1], warped ? int(settings.auto_prediction) : -1,
                     engine_label, 0);  // (overscan_on: LARR's own warp only - retired)
    }
}

void LoopState::poll_renderer_notes_and_fit(double now) {
    const auto notes = renderer.take_notes();
    for (const auto& note : notes) logf("%s", note.c_str());
    MotionFit fit;
    const bool have_fit = renderer.take_motion_fit(fit);
    if (have_fit && rec(g_app.csv_motion)) {
        // How well the game's motion vectors match the camera motion computed from depth (1: exactly, for
        // the static scene), with the locked scale; a frame whose depth does not belong to its picture
        // drops here. (Fits come back a few frames later, each with its own frame.)
        const std::uint64_t f = fit.frame;
        double agree[2] = {-1, -1};
        for (int k = 0; k < 2 && mv_scale.valid; ++k) {
            const double sc = mv_scale.scale(k, k ? source.depth_rect.h : source.depth_rect.w);
            if (fit.cc[k] > 0) agree[k] = 1.0 - (sc * sc * fit.gg[k] - 2 * sc * fit.gc[k] + fit.cc[k]) / fit.cc[k];
        }
        // camera_fit: how much of the camera's motion the motion vectors explain at their best scale
        // (needs no locked scale; -1: the camera stood still), see camera_check.hpp.
        double camera_fit = -1;
        if (!CameraCheck::quality(fit.gc, fit.gg, fit.cc, fit.samples, camera_fit)) camera_fit = -1;
        wr(g_app.csv_motion, "%lld,%llu,%.0f,%.4f,%.4f,%.4f,%u,%u,%.4f\n", qpc_now(), static_cast<unsigned long long>(f), fit.samples,
                     fit.samples > 0 ? fit.moving / fit.samples : 0.0, agree[0], agree[1], source.depth_rect.w, source.depth_rect.h,
                     camera_fit);
    }
    if (have_fit) learn_from_fit(fit);
    vram.poll(now, notes.empty() ? nullptr : "texture change");
    sh.presenter.vram_pressure = vram.pressure_until >= now ? 1u : 0u;
    sh.presenter.vram_adapter_mb = float(vram.total_mb); sh.presenter.vram_adapter_size_mb = float(vram.size_mb);
}

void LoopState::publish_periodic_status(const Settings& settings, bool warped, const HybridDecision& hybrid_decision, double now) {
    if (now - stat_start >= 0.5) {
        {  // (a wait for the GPU that ran out over a second: its command allocator replaced, not reset - see Renderer::reset_allocator)
            static std::uint64_t replaced_logged = 0;
            if (renderer.allocators_replaced() != replaced_logged) {
                replaced_logged = renderer.allocators_replaced();
                logf("GPU work still running after the wait for it ran out: command allocator replaced (%llu so far)", static_cast<unsigned long long>(replaced_logged));
            }
            static std::uint64_t unallocated_logged = 0;
            if (renderer.intakes_unallocated() != unallocated_logged) {
                unallocated_logged = renderer.intakes_unallocated();
                logf("game frame left out: a texture it needs could not be made - GPU memory full? (%llu so far)",
                     static_cast<unsigned long long>(unallocated_logged));
            }
            static unsigned peak_logged = 0;  // (the most descriptor copies one command list used: logged as it doubles)
            if (renderer.bank_peak() >= 1024 && renderer.bank_peak() >= 2 * peak_logged) {
                peak_logged = renderer.bank_peak();
                logf("descriptor tables: at most %u copies in one command list so far (a bank holds 16384)", peak_logged);
            }
            static std::uint64_t overflows_logged = 0;
            if (renderer.bank_overflows() != overflows_logged) {
                overflows_logged = renderer.bank_overflows();
                logf("descriptor tables: a command list used more than its bank holds (%llu so far, most %u)",
                     static_cast<unsigned long long>(overflows_logged), renderer.bank_peak());
            }
        }
        exit_if_device_lost();
        auto& st = sh.presenter;
        st.output_fps = float(stat_frames / (now - stat_start));
        st.source_fps = float(stat_sources / (now - stat_start));  // (over the window: one interval alone swings from 7 to 35 ms in Enshrouded)
        st.warp_gpu_ms = renderer.last_gpu_ms();
        st.source_age_ms = source.valid ? float((now - source_time) * 1000.0) : 0.0f;
        const auto &px = g_app.model.params(0), &py = g_app.model.params(1);
        st.gain_x = float(g_app.model.gain(0)); st.gain_y = float(g_app.model.gain(1));
        st.delay_ms = float(px.delay * 1000.0);
        st.tau_x_ms = float(std::max(0.0, px.tau) * 1000.0); st.tau_y_ms = float(std::max(0.0, py.tau) * 1000.0);  // (kNoSmoothing shown as 0)
        st.latency_ms = float(g_app.model.latency() * 1000.0);
        st.effective_prediction_ms = float(g_app.model.effective_prediction() * 1000.0);
        st.mv_scale_x = mv_scale.valid ? float(mv_scale.scale(0, source.depth_rect.w)) : 0.0f;
        // What the presenter costs the GPU (shared with the game), every 10 s.
        if (diag() && now - last_usage_log >= 10.0) {
            const Renderer::GpuUsage u = renderer.take_gpu_usage();
            const double span = last_usage_log > 0 ? now - last_usage_log : 0.0;
            last_usage_log = now;
            // (the HUD/masks/motion part of it, pass by pass)
            const Renderer::PassTimes pt = renderer.take_pass_times();
            if (pt.frames) {
                const double k = 1.0 / pt.frames;
                logf("game frame GPU by pass (ms, %u frames): motion analysis %.2f, HUD %.2f, "
                     "character/weapon %.2f, mask %.2f", pt.frames, pt.ms[Renderer::kPassAnalyze] * k,
                     pt.ms[Renderer::kPassHud] * k, pt.ms[Renderer::kPassCharacter] * k,
                     pt.ms[Renderer::kPassMask] * k);
            }
            const auto subs = renderer.take_submissions();
            if (span > 0) logf("GPU submissions: %.1f/s on the refresh queue", subs / span);
            if (span > 0 && (u.intakes || u.warps)) {
                const double n = std::max<double>(1, u.split);
                logf("presenter GPU: %.0f%% of the time | game frames %.1f/s, %.2f ms each (reaching the game's textures %.2f, depth+motion %.2f, "
                     "colour copies %.2f, HUD/masks/motion %.2f) | refreshes %.1f/s drawn (%.2f ms each), %.1f/s with nothing new (not drawn)",
                     (u.intake_ms + u.warp_ms) / (span * 10.0), u.intakes / span, u.intakes ? u.intake_ms / u.intakes : 0.0,
                     u.access_ms / n, u.depth_ms / n, u.colour_ms / n, u.rest_ms / n, u.warps / span, u.warps ? u.warp_ms / u.warps : 0.0,
                     u.skipped / span);
                // (what the presenter's video memory holds, once a minute)
                static int memory_reports = 0;
                if (memory_reports++ % 6 == 0) logf("presenter memory: %s", renderer.memory_report().c_str());
                // (one line per candidate: the whole report is longer than a log line)
                if (const std::string learn = renderer.hud_learn_report(); !learn.empty())
                    for (std::size_t at = 0; at < learn.size();) {
                        std::size_t end = learn.find(" | ", at);
                        if (end == std::string::npos) end = learn.size();
                        if (end > at) logf("HUD learning: %s%s", at ? "  " : "", learn.substr(at, end - at).c_str());
                        at = end + 3;
                    }
            }
        }
        {
            LARGE_INTEGER qf; QueryPerformanceFrequency(&qf);
            st.display_hz = vblank.period > 0 ? float(double(qf.QuadPart) / vblank.period) : 0.0f;
        }
        st.fit_quality_x = float(px.quality); st.fit_quality_y = float(py.quality);
        {
            // (the camera model, when it changes notably: gain by a fifth, quality by 0.1)
            static double logged[4] = {0, 0, -1, -1};
            auto changed = [](double a, double b) { return (a == 0) != (b == 0) || (a != 0 && std::fabs(b / a - 1.0) > 0.2); };
            if (changed(logged[0], px.gain) || changed(logged[1], py.gain) || std::fabs(logged[2] - px.quality) > 0.1 ||
                std::fabs(logged[3] - py.quality) > 0.1) {
                // (smoothing "none": kNoSmoothing - the camera by the input alone; 0 ms: the previous turn carried on, the input on top)
                auto smooth = [](double tau) { char b[24]; if (tau < 0) std::snprintf(b, sizeof(b), "none"); else std::snprintf(b, sizeof(b), "%.0f ms", tau * 1000.0); return std::string(b); };
                logf("camera model: yaw gain %.4g (quality %.2f, smoothing %s, delay %.0f ms), pitch gain %.4g (quality %.2f, smoothing %s, delay %.0f ms)",
                     px.gain, px.quality, smooth(px.tau).c_str(), px.delay * 1000.0, py.gain, py.quality, smooth(py.tau).c_str(), py.delay * 1000.0);
                logged[0] = px.gain; logged[1] = py.gain; logged[2] = px.quality; logged[3] = py.quality;
            }
        }
        st.controller = g_app.controller ? 1u : 0u;
        st.stick_gain_x = float(px.stick_gain); st.stick_gain_y = float(py.stick_gain);
        st.stick_power_x = float(px.stick_power); st.stick_power_y = float(py.stick_power);
        st.calibrated_x = px.fitted; st.calibrated_y = py.fitted;
        st.heartbeat_qpc = qpc_now();
        if (!session.latewarp_state.ready()) {}  // (said at the top of the loop)
        else if (!source.valid) set_status("Waiting for frames (need Streamline tags + camera constants)");
        else if (!source.has_depth) set_status("No depth tag from the game: showing unwarped frames");
        else set_status("%s (%s) | queue %s, process %s | HUD split %s | mouse %s | %s",
                        warped ? "warping" : "passthrough",
                        hybrid_decision.active ? hybrid_decision.reason : "latewarp",
                        renderer.queue_priority(), g_gpu_priority,
                        (source.has_hudless && source.has_ui) ? "yes" : "no",
                        !g_app.model.mouse_gate() ? "cursor visible (ignored)" : g_app.model.camera_follows_mouse() ? "camera" : "camera not following (ignored)", session.latewarp.status().c_str());
        {
            // Held back from outside: under 80% of the refresh rate, and the presents themselves took more
            // than half of each output frame's time - for 3 s in a row (6 windows); cleared the same way.
            const double span_ms = (now - stat_start) * 1000.0;
            const bool capped = st.display_hz > 1.0f && stat_frames >= 2 && st.output_fps < 0.8f * st.display_hz &&
                                present_call_ms > 0.5 * span_ms;
            capped_windows = capped ? std::min(capped_windows + 1, 12u) : (capped_windows > 6 ? 6u : capped_windows > 0 ? capped_windows - 1 : 0u);
            const std::uint32_t before = st.outside_cap_fps;
            st.outside_cap_fps = capped_windows >= 6 ? std::max(1u, std::uint32_t(st.output_fps + 0.5f)) : 0u;
            if (!before && st.outside_cap_fps)
                logf("output held at %u fps from outside LARR (the presents themselves are held: a frame rate cap of the graphics driver?)", st.outside_cap_fps);
            else if (before && !st.outside_cap_fps)
                logf("output no longer held from outside LARR");
            log_swap_wait_ms += swap_wait_ms; log_present_call_ms += present_call_ms; log_presents += stat_frames;
            swap_wait_ms = present_call_ms = 0;
            if (now - log_since >= 5.0) {
                auto median = [](std::vector<double>& v) {
                    if (v.empty()) return 0.0;
                    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
                    return v[v.size() / 2];
                };
                st.lat_behind_ms = float(median(lat_behind)); st.lat_display_ms = float(median(lat_display));
                st.lat_age_ms = float(median(lat_age));
                st.presents_queued = lat_queued.empty() ? 0.0f : float(median(lat_queued));
                st.present_lead_ms = paced_last ? float(settings.present_lead_auto ? auto_lead.lead_ms : settings.present_lead_ms) : 0.0f;
                if (!lat_behind.empty())
                    logf("latency: game %.1f ms (input to frame, p90) | displayed camera %.1f ms behind when rendered | present to screen %.1f ms "
                         "| camera age on screen %.1f ms (medians; %zu presents matched) | present lead %.2f ms (%s, margin %.2f) | "
                         "presents queued %.1f | late %d of %d (usual: shown %d refreshes after the target vblank)",
                         g_app.model.latency() * 1000.0, st.lat_behind_ms, st.lat_display_ms, st.lat_age_ms, lat_age.size(), st.present_lead_ms,
                         settings.present_lead_auto ? "automatic" : "manual", auto_lead.margin_ms, st.presents_queued, auto_lead.late_logged,
                         auto_lead.matched_logged, auto_lead.usual);
                {
                    const auto& hk = sh.hooks;
                    if (sh.settings.frame_cap && hk.cap_reflex) logf("prevent GPU queueing: standing aside, the game's NVIDIA Reflex is on");
                    else if (sh.settings.frame_cap && hk.cap_gpu_bound)
                        logf("prevent GPU queueing: the GPU is the limit - one frame queued at most | game %.1f fps | GPU done %.1f ms after the game's present, %.1f ms after its frame start | held %.1f ms per frame | queued %.0f%%",
                             hk.cap_game_fps, hk.cap_present_to_done_ms, hk.cap_start_to_done_ms, hk.cap_wait_ms, hk.cap_queued_pct);
                    else if (hk.cap_active)
                        logf("prevent GPU queueing: nothing queues | game %.1f fps | GPU done %.1f ms after the game's present, %.1f ms after its frame start",
                             hk.cap_game_fps, hk.cap_present_to_done_ms, hk.cap_start_to_done_ms);
                }
                lat_behind.clear(); lat_display.clear(); lat_age.clear(); lat_queued.clear();
                auto_lead.late_logged = auto_lead.matched_logged = 0;
                const double span = now - log_since;
                logf("refresh loop: %.1f presents/s | per present: Present call %.2f ms (max %.1f), swapchain wait %.2f ms | display %.1f Hz",
                     log_presents / span, log_presents ? log_present_call_ms / log_presents : 0.0, log_present_call_max,
                     log_presents ? log_swap_wait_ms / log_presents : 0.0, st.display_hz);
                if (log_paced)
                    logf("even pacing: the stick's turn shown evenly on %.0f%% of presents", 100.0 * double(log_paced) / std::max(1.0, double(log_presents)));
                log_paced = 0;
                if (settings.edge_memory)  // (E135: said also when it did nothing)
                    logf("screen edges from memory: drawn on %.1f%% of presents (%llu)", 100.0 * double(renderer.edges_drawn) / std::max(1.0, double(log_presents)),
                         static_cast<unsigned long long>(renderer.edges_drawn));
                renderer.edges_drawn = 0;
                log_swap_wait_ms = log_present_call_ms = log_present_call_max = 0; log_presents = 0; log_since = now;
            }
        }
        record_hooks(sh, now);
        stat_frames = stat_sources = 0; stat_start = now;
        if (now - last_profile_save > 10.0) { save_profile(); last_profile_save = now; }
    }
}

}  // namespace fw::presenter
