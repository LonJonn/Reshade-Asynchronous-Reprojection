#include "presenter/loop_state.hpp"

namespace fw::presenter {

bool LoopState::wait_for_refresh(const Settings& settings, bool generation_aside, bool latewarp_aside) {
    // A frame that is not finished just before a vblank waits a whole refresh. Render `lead` ms before the
    // next vblank so the GPU has room even when the game delays our work.
    vblank.set_display_hz(g_app.display_mode_hz.load());
    vblank.update(renderer.present_stats());
    // With a frame latency of 1 the swapchain only frees us at the display's vblank. With a lead we allow
    // one queued frame and wake `lead` ms before each vblank instead, one frame per refresh (a new target
    // is always a later vblank than the previous one).
    if (settings.present_lead_auto && vblank.valid()) auto_lead.glide(vblank.period * 1000.0 / double(g_qpc_frequency));
    const double lead_ms = settings.present_lead_auto ? auto_lead.lead_ms : double(settings.present_lead_ms);
    const bool paced = lead_ms > 0 && vblank.valid();
    frame_tick = frame_vblank = 0;
    paced_last = paced;
    renderer.set_frame_latency(paced ? 2 : 1);
    if (paced) {
        const double f = double(g_qpc_frequency);
        const std::int64_t lead = static_cast<std::int64_t>(lead_ms * 1e-3 * f);
        // (the manual lead counts from 2.5 ms after a vblank, as the setting always has)
        const std::int64_t compose = settings.present_lead_auto ? 0 : static_cast<std::int64_t>(2.5e-3 * f);
        const std::int64_t now_q = qpc_now();
        // (Pacing to the screen's own refreshes, VRR or not: XPAR's window is always composed by Windows, so a VRR
        // screen runs at its maximum with it - a pace below that, Blur Busters' VRR rule, only repeated frames;
        // tried 2026-10-07, the TV stayed at 119 Hz with NVIDIA's windowed G-SYNC on, for the presenter as well.)
        std::int64_t v = vblank.next_after(now_q - compose + lead);  // first vblank whose deadline - lead is ahead
        if (last_target_vblank && v <= last_target_vblank + static_cast<std::int64_t>(vblank.period / 2))
            v = last_target_vblank + static_cast<std::int64_t>(vblank.period);
        last_target_vblank = v;
        // New game frames are taken in while waiting for the refresh, each as its own GPU submission, so
        // the refresh itself only warps (taking a frame in costs several ms of GPU at 4K). One that
        // arrives too close to the refresh waits until just after it.
        const std::int64_t tick = v + compose - lead;
        frame_tick = tick; frame_vblank = v;
        const std::int64_t budget = static_cast<std::int64_t>((intake_ms + 1.0) * 1e-3 * f);
        const bool can_take_in = g_app.visible && !generation_aside && !latewarp_aside && renderer.session_open(sh.session) &&
                                 sh.backbuffer_width == renderer.width() && sh.backbuffer_height == renderer.height();
        for (;;) {
            const std::int64_t t = qpc_now();
            // A frame whose motion samples are on their way: finished as soon as the GPU has them, and
            // before the refresh at the latest.
            if (intake.slot >= 0) {
                if (renderer.intake_completed(intake_fence) || t >= tick) {
                    const double w0 = now_seconds();
                    renderer.wait_for_intake(intake_fence);
                    const double w1 = now_seconds();
                    intake_wait_ms += (w1 - w0) * 1000.0;
                    renderer.begin_intake();
                    take_in_finish(settings);
                    renderer.submit_work(true);
                    const double sample_ms = intake_cpu_ms + (w1 - w0) * 1000.0 + (now_seconds() - w1) * 1000.0;
                    intake_ms = std::clamp(0.8 * intake_ms + 0.2 * std::max<double>(renderer.last_intake_gpu_ms(), sample_ms), 2.0, 12.0);
                    if (++intakes % 600 == 0) logf("game frames taken in between refreshes: %.1f ms each (smoothed)", intake_ms);
                    continue;
                }
                sleep_until(std::min(tick, t + static_cast<std::int64_t>(2.5e-4 * double(g_qpc_frequency))));
                continue;
            }
            if (t >= tick) break;
            const int newest = can_take_in ? find_newest() : -1;
            if (newest >= 0 && sh.slots[newest].frame_id != waiting_frame) { waiting_frame = sh.slots[newest].frame_id; waiting_since = t; }
            // ...unless it has already waited a whole refresh (taking in would never fit otherwise).
            const bool overdue = newest >= 0 && t - waiting_since > static_cast<std::int64_t>(vblank.period);
            if (newest >= 0 && (t + budget < tick || overdue)) {
                renderer.begin_intake();
                const double t0 = now_seconds();
                const bool taken = take_in_start(newest, settings);
                if (taken && intake.sampled) {  // the rest once the samples are back (above)
                    renderer.submit_work();
                    intake_fence = renderer.intake_submitted();
                    intake_cpu_ms = (now_seconds() - t0) * 1000.0;
                    continue;
                }
                if (taken) take_in_finish(settings);
                renderer.submit_work();
                if (taken) {
                    intake_ms = std::clamp(0.8 * intake_ms + 0.2 * std::max<double>(renderer.last_intake_gpu_ms(), (now_seconds() - t0) * 1000.0), 2.0, 12.0);
                    if (++intakes % 600 == 0)
                        logf("game frames taken in between refreshes: %.1f ms each (smoothed)%s", intake_ms, overdue ? ", this one late" : "");
                }
                continue;
            }
            sleep_until(std::min(tick, t + static_cast<std::int64_t>(1e-3 * f)));  // look for new frames every ms
        }
    } else {
        last_target_vblank = 0;
    }
    wake_qpc = qpc_now();
    return paced;
}

void LoopState::resync_pacing() {
    if (pacing_paused) {
        // Back from a pause (alt-tab, hidden overlay): the frame statistics and our vblank schedule are
        // stale. Start over exactly like switching the present lead off and on again.
        pacing_paused = false;
        vblank = VblankClock{};
        vblank.set_display_hz(g_app.display_mode_hz.load());
        last_target_vblank = 0;
        renderer.set_frame_latency(1);
        logf("pacing re-synchronised after a pause");
    }
}

void LoopState::update_latency_and_lead(const Settings& settings, bool same_picture, bool warped, const Prediction& applied, double now) {
    const auto ps = renderer.present_stats();
    if (!same_picture && warped && ps.last_present_count) {
        const double camera_t = g_app.model.source_time() + applied.horizon;
        lat_behind.push_back((now - camera_t) * 1000.0);
        shown_presents[ps.last_present_count % 64] = {ps.last_present_count, now_seconds(), camera_t, false, frame_vblank};
        if (planned_camera_t > 0) {  // (Auto latency 7: from the planned wake-up to the present)
            const double wait = now_seconds() - planned_camera_t;
            if (wait >= 0 && wait < 0.05) present_waits.push_back(wait);
            while (present_waits.size() > 120) present_waits.pop_front();
        }
        if (ps.hr == S_OK && ps.present_count && ps.last_present_count >= ps.present_count)
            lat_queued.push_back(double(ps.last_present_count - ps.present_count));
    }
    if (!same_picture && warped && frame_tick) { planned[planned_at] = {renderer.last_submit_qpc(), frame_tick}; planned_at = (planned_at + 1) % 16; }
    // GPU timing comes back a few frames later: matched with its frame's planned wake-up by submit time.
    const auto tm = renderer.last_timing();
    if (tm.valid && tm.submit != timing_seen) {
        timing_seen = tm.submit;
        for (const auto& pf : planned)
            if (pf.submit == tm.submit && tm.gpu_end > pf.tick) {
                auto_lead.finished(double(tm.gpu_end - pf.tick) * 1000.0 / double(g_qpc_frequency));
                break;
            }
    }
    if (ps.hr == S_OK) auto_lead.statistics(ps.present_count, ps.present_refresh);
    if (ps.hr == S_OK && ps.sync_qpc && ps.present_count) {
        auto& e = shown_presents[ps.present_count % 64];
        if (e.count == ps.present_count && !e.done) {
            e.done = true;
            const double screen_t = seconds(ps.sync_qpc);
            if (screen_t >= e.present_t && screen_t - e.present_t < 0.25) {
                lat_display.push_back((screen_t - e.present_t) * 1000.0);
                lat_age.push_back((screen_t - e.camera_t) * 1000.0);
                if (settings.fps_counter && settings.latency_counter && g_app.model.latency_median() > 0)
                    latency_rows.add(now_seconds(), (e.present_t - e.camera_t - g_app.model.latency_median()) * 1000.0);
            }
            if (e.target && vblank.period > 0) auto_lead.shown(ps.present_count, std::llround(double(ps.sync_qpc - e.target) / vblank.period));
        }
    }
    auto_lead.settle(settings.present_lead_auto != 0);
}

}  // namespace fw::presenter
