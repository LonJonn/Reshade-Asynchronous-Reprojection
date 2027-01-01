#include "presenter/app/loop_state.hpp"
#include "presenter/app/watch_files.hpp"

namespace fw::presenter {

// Newest published frame whose GPU work is already complete (-1: none).
int LoopState::find_newest() {
    const std::uint64_t before = source_frame;
    const int newest = frame_slots().newest(source_frame, source_presented);
    if (source_frame != before)
        logf("the game's frame numbers started over (%llu after %llu): following them",
             static_cast<unsigned long long>(sh.slots[newest].frame_id), static_cast<unsigned long long>(before));
    return newest;
}

// Taking in a new game frame, in two steps. take_in_start converts it and, for games without a
// camera, records the motion samples the camera is estimated from; take_in_finish reads those,
// estimates the camera, builds the no-warp mask and makes the frame the source. Between refreshes
// the two steps are separate submissions, so the CPU never waits for the GPU in between.
bool LoopState::take_in_start(int newest, const Settings& settings) {
    if (InterlockedCompareExchange(&sh.slots[newest].state, kReading, kReady) != kReady) return false;
    const SlotMeta& m = sh.slots[newest];
    // The previous frame's colour feeds the learned HUD detector; not needed while the HUD comes from
    // the upscaler's output.
    const bool hud_from_output = settings.hud_from_scene == 1 && m.tex[kScene].valid;  // (combined: 2 needs it)
    renderer.set_keep_previous_colour(settings.no_warp_mask != 0 && !game_has_hud_layers && !hud_from_output);
    renderer.set_ui_from_hudless(settings.use_ui_tags != 0);
    // (before the first ingest, so frame 0 captures kPVmCover)
    renderer.set_viewmodel(settings.viewmodel_mask != 0);
    renderer.set_near_layer(hands_by_layer(settings));
    intake = {};
    intake.slot = newest;
    {   // (E061: cs_hudless_trust; as the frames taken in before left it)
        static bool marking = false, menu = false;
        if (marking != renderer.hud_marking()) {
            marking = renderer.hud_marking();
            logf(marking ? "HUD marking: the picture's alpha marks the game's HUD (proven) - used beside the HUD-less picture" : "HUD marking: not used, the picture's alpha does not mark the HUD any more");
        }
        if (menu != renderer.menu_held()) { menu = renderer.menu_held(); logf(menu ? "HUD marking: a menu over the whole screen, kept still" : "HUD marking: the menu closed"); }
    }
    const bool wants_samples = m.camera.estimated != 0;
    intake.s = renderer.ingest(sh, newest, [&](const IngestedSource& early) {
        bool want = wants_samples;
        // (E030: a direct camera proven and holding for the frame needs no samples - but one frame in a few, to go on checking it)
        if (wants_samples) {
            intake.direct = DirectCameraGate::prepare(m.matrix, std::min(m.matrices, kMatrixCandidates), m.camera.depth_inverted != 0,
                                                      early.depth_rect.w, early.depth_rect.h);
            want = direct_gate.wants_samples(intake.direct) || early.motion_candidate != 0;
        }
        if (want && early.has_depth && early.has_motion) intake.sampled = renderer.record_motion_samples(early, 80, 45);
    });
    held.push_back({newest, renderer.intake_submitted() + 1});
    const PictureArea picture = renderer.bars().has_bars() ? renderer.bars().area() : PictureArea{};
    sh.presenter.picture_w = picture.w; sh.presenter.picture_h = picture.h;  // (the add-on then takes HUD layers of that size too)
    return true;
}

bool LoopState::take_in_finish(const Settings& settings) {  // true: a valid frame was taken in
    const int newest = intake.slot;
    intake.slot = -1;
    if (newest < 0) return false;
    const SlotMeta& m = sh.slots[newest];
    const IngestedSource s = intake.s;
    const bool sampled = intake.sampled && renderer.read_motion_samples(raw_samples);
    // (the target found is gone: from the start - its candidates are other targets now)
    if (sh.motion_restarts != motion_restarts_seen) {
        motion_restarts_seen = sh.motion_restarts;
        motion_search.reset();
        for (auto& bits : sh.motion_ruled_out) bits = 0;
        logf("the game's motion vectors are gone (a new render target?): searching again");
    }
    // (nothing found for a good while: everything again - a target may have had a bad start, or the game was in a menu then. 3 minutes at 60 fps, a stopgap)
    // (counted also once every target is ruled out - then no candidate is handed over at all, and the count never ran: EDF6's six were
    // ruled out in its first 6 s and never tried again in that session, 2026-11-18)
    const bool any_ruled_out = std::any_of(std::begin(sh.motion_ruled_out), std::end(sh.motion_ruled_out), [](const auto& bits) { return bits != 0; });
    if ((s.motion_candidate || any_ruled_out) && s.valid && !sh.motion_found && ++search_frames > 10800) {
        search_frames = 0;
        motion_search.reset();
        for (auto& bits : sh.motion_ruled_out) bits = 0;
        logf("motion search: nothing found so far, trying every target again");
    }
    // The ReShade menu is drawn on the frames LARR takes in: nothing is learned from them - the camera model, the motion search -
    // nor from the first frames after it closes, measured against a frame with the menu on it. EDF6 (2026-11-18): the camera
    // estimate turned 150-180 degrees in half a second with the menu open and the stick still, the camera model learned from it
    // and the warp shook until it had learned again.
    const bool overlay_frame = sh.overlay_open != 0 || overlay_settle > 0;
    if (sh.overlay_open) overlay_settle = 3;
    else if (overlay_settle > 0 && s.valid) --overlay_settle;
    // The motion search: this frame's candidate against the motion the picture shows (see motion_search.hpp).
    if (sampled && s.valid && s.motion_candidate && !sh.motion_found && !overlay_frame) {
        constexpr std::size_t kCells = 80 * 45;
        if (raw_samples.size() >= kCells * 8) {
            search_samples.resize(kCells);
            for (std::size_t i = 0; i < kCells; ++i) {
                const float* v = &raw_samples[i * 4];
                const float* c = &raw_samples[(kCells + i) * 4];
                auto& q = search_samples[i];
                q.rx = v[0] * m.camera.mvec_scale[0]; q.ry = v[1] * m.camera.mvec_scale[1]; q.valid = v[3];
                q.x = float(i % 80); q.y = float(i / 80);
                for (int k = 0; k < 4; ++k) q.c[k] = c[k];
            }
            if (motion_search.add(s.motion_candidate, search_samples)) {
                const int counted = motion_search.frames(s.motion_candidate);
                if (counted % MotionSearch::kFramesNeeded == 0) {
                    float q[2], close[2], roughly[2];
                    motion_search.best_so_far(s.motion_candidate, q);
                    motion_search.steadiness(s.motion_candidate, close, roughly);
                    float now = 0, before = 0;
                    motion_search.timing(s.motion_candidate, now, before);
                    const MotionSearch::ClearCensus cc = motion_search.clear_census(s.motion_candidate);
                    logf("motion search: candidate %u, %d moving frames, best channels %.2f and %.2f (%.2f needed), frames near their scale %.2f %.2f, roughly %.2f %.2f, follows this frame %.2f, the one before %.2f%s; one value on most of the picture on %d of %d moving frames, the clear value's share median %.2f, lowest tenth %.2f", s.motion_candidate, counted, q[0], q[1], MotionSearch::kQuality, close[0], close[1], roughly[0], roughly[1], now, before,
                         !motion_search.partial(s.motion_candidate) ? "" : motion_search.on_top(s.motion_candidate) ? "; cleared where nothing is drawn, best as motion on top of the camera's" : "; cleared where nothing is drawn, best as the whole motion",
                         cc.majority, cc.moving, cc.median, cc.low);
                }
                MotionSearch::Found f = motion_search.decide();
                // (and a target shown to hold the frame before's motion: not taken, and the turns go to the others - motion_search.hpp)
                const bool late_target = motion_search.late(s.motion_candidate) && counted >= MotionSearch::kFramesNeeded;
                if (!f.found && s.motion_candidate < 256 && (late_target || motion_search.ruled_out(s.motion_candidate))) {
                    const std::uint64_t bit = std::uint64_t(1) << (s.motion_candidate % 64);
                    if (late_target && !(sh.motion_ruled_out[s.motion_candidate / 64] & bit)) {
                        float now = 0, before = 0;
                        motion_search.timing(s.motion_candidate, now, before);
                        logf("motion search: candidate %u follows the frame before (%.2f) better than its own (%.2f): a frame late, not used", s.motion_candidate, before, now);
                    } else if (!(sh.motion_ruled_out[s.motion_candidate / 64] & bit)) {
                        float q[2];
                        motion_search.best_so_far(s.motion_candidate, q);
                        logf("motion search: candidate %u ruled out - %d moving frames, best channels %.2f and %.2f (nothing shown: under %.2f, or next to nothing drawn)",
                             s.motion_candidate, counted, q[0], q[1], MotionSearch::kNothing);
                    }
                    sh.motion_ruled_out[s.motion_candidate / 64] |= bit;
                }
                // (vectors on top of the camera's, drawn only on what moves on its own: told, not used - the fill keeps what is drawn as it is,
                // the camera's motion is not added to it yet. No game seen so far: Dark Souls stores the whole motion)
                if (f.found && f.partial && !f.full) {
                    if (counted % MotionSearch::kFramesNeeded == 0)
                        logf("motion search: candidate %u would do, drawn only on what moves on its own, its vectors on top of the camera's: not used (not handled yet)", f.candidate);
                    f.found = false;
                }
                if (f.found) {
                    const float measured_x = f.scale_x, measured_y = f.scale_y;
                    MotionSearch::to_units(f, s.depth_rect.w, s.depth_rect.h);
                    sh.motion_candidate = f.candidate; sh.motion_channel_x = std::uint32_t(f.channel_x); sh.motion_channel_y = std::uint32_t(f.channel_y);
                    sh.motion_scale_x = f.scale_x; sh.motion_scale_y = f.scale_y;
                    sh.motion_partial = f.partial ? 1 : 0; sh.motion_clear_x = f.clear_x; sh.motion_clear_y = f.clear_y;
                    InterlockedExchange(&sh.motion_found, 1);
                    logf("the game's own motion vectors found: candidate %u, channels %d and %d, scale %g x %g (measured %g x %g), quality %.2f", f.candidate, f.channel_x, f.channel_y, f.scale_x, f.scale_y, measured_x, measured_y, f.quality);
                    if (f.partial)
                        logf("...drawn only on what moves on its own: %g, %g where nothing is drawn; its vectors %s", f.clear_x, f.clear_y, f.full ? "the whole motion on the screen" : "the motion on top of the camera's");
                }
            }
        }
    }
    if (s.valid) {
        // Games without a camera (DLSS without Streamline): estimate it from the motion vectors.
        Camera cam = m.camera;
        // A switch between the game's own camera and one estimated from motion vectors (e.g. the
        // player changed DLSS <-> FSR in a game that sends Streamline data only with DLSS): nothing
        // learned from one carries over to the other except the input calibration.
        // The same between an upscaler's motion vectors and LARR's own, estimated from the picture (a
        // game whose upscaler starts after its intro): a field of view, a motion vector scale or a HUD
        // learned from the one must not be kept for the other.
        if (have_source_kind && ((cam.estimated != 0) != source_was_estimated || s.motion_estimated != source_motion_estimated)) {
            g_app.model.reset_history();
            estimator.reset();
            mv_scale = MotionVectorScale{};
            camera_check = CameraCheck{};
            // (and the camera search's judge: which places win, which way the depth runs and whether the values are a frame
            // ahead were learned against the other source's motion - DOOM, DLSS then none: never found again, 2026-11-06)
            camera_worker.forget.store(true, std::memory_order_release);
            renderer.reset_hud_detection();
            // (the motion estimated from the picture is not needed with the game's own: its textures go)
            if (!s.motion_estimated) renderer.release_own_motion();
            logf("camera source switched to %s", !cam.estimated ? "the game's own camera data" :
                 s.motion_estimated ? "LARR's own motion vectors (estimated from the picture)" : "the upscaler's motion vectors (estimated)");
        }
        have_source_kind = true; source_was_estimated = cam.estimated != 0; source_motion_estimated = s.motion_estimated;
        // E030: the engine's own camera (direct_camera_gate.hpp) - judged against the frame's motion where it is sampled, followed where
        // the gate says so (the camera search's pick and the fit then sit out), as a reset on a cut; otherwise the generic way below.
        const DirectCameraGate::Frame direct = intake.direct;
        intake.direct = {};
        bool direct_used = false, camera_still_now = false, camera_agrees_now = false;
        std::uint32_t direct_reason = direct_camera::kUnavailable;
        const auto follow_direct = [&](double rw, double rh) {
            Camera game = m.camera;
            CameraEstimator::M3 turn{};
            CameraEstimator::V3 move{};
            if (direct.cut) {
                game.reset = 1;
                for (int i = 0; i < 3; ++i) turn[i][i] = 1;
            } else {
                for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) turn[i][j] = direct.motion.turn[i][j];
                move = {direct.motion.move[0], direct.motion.move[1], direct.motion.move[2]};
            }
            camera_followed_now = true;
            return estimator.follow(turn, move, direct.motion.now.fov, rw, rh, game, direct.cut ? 0.0 : direct.motion.before.fov);
        };
        if (cam.estimated && s.has_depth && s.has_motion && s.depth_rect.w && s.depth_rect.h) {
            constexpr std::uint32_t kGridW = 80, kGridH = 45;
            if (!sampled && direct.present) {
                // (no samples: the camera proven and holding for this frame - nothing to judge it by, nothing else to follow)
                direct_used = direct_gate.use(direct, DirectCameraGate::kNotJudged, direct_reason);
                if (direct_used) {
                    cam = follow_direct(s.depth_rect.w, s.depth_rect.h);
                    // (explained, as a frame followed with samples is: the camera model learns from it - estimate_trusted, below)
                    estimate_rejects.push_back(false);
                    if (estimate_rejects.size() > 60) estimate_rejects.pop_front();
                    int rejected = 0;
                    for (const bool r : estimate_rejects) rejected += r;
                    estimate_trusted = (estimate_rejects.size() < 30 || double(rejected) / double(estimate_rejects.size()) <= 0.3);
                }
            }
            if (sampled) {
                const double rw = s.depth_rect.w, rh = s.depth_rect.h;
                motion_samples.clear();
                for (std::uint32_t gy = 0; gy < kGridH; ++gy)
                    for (std::uint32_t gx = 0; gx < kGridW; ++gx) {
                        const float* v = &raw_samples[(gy * kGridW + gx) * 4];
                        MotionSample p{};
                        p.x = float((std::floor((gx + 0.5) * rw / kGridW)) + 0.5);
                        p.y = float((std::floor((gy + 0.5) * rh / kGridH)) + 0.5);
                        p.mx = v[0] * m.camera.mvec_scale[0]; p.my = v[1] * m.camera.mvec_scale[1];
                        // near / distance (0 = sky) whichever way round the game stores depth
                        p.depth = m.camera.depth_inverted ? v[2] : 1.0f - v[2];
                        p.valid = (v[3] > 0.5f && std::isfinite(p.mx) && std::isfinite(p.my) && std::fabs(p.mx) < 1e4f) ? 1.0f : 0.0f;
                        motion_samples.push_back(p);
                    }
                const double t0 = now_seconds();
                // The camera search (camera_search.hpp). What moved is compared with the motion measured, before a camera found puts anything in its place: judged against
                // what it predicts itself, it scored 1.00 whatever it was. On its own thread: over 20 ms a frame in the intake was a shake when running in Cyberpunk.
                std::uint32_t camera_count = std::min(m.matrices, kMatrixCandidates);
                // (E030: the direct camera's block leads the values - never one of the search's)
                const std::uint32_t camera_first = direct_camera::leading(m.matrix, camera_count);
                const MatrixCandidate* const camera_at = m.matrix + camera_first;
                camera_count -= camera_first;
                camera_some.clear();
                for (std::size_t i = 0; i < motion_samples.size(); i += 8) if (motion_samples[i].valid > 0.5f) { const MotionSample& p = motion_samples[i]; camera_some.push_back({p.x, p.y, p.mx, p.my, p.depth}); }
                // (E118: not the hands. They move by themselves: an item held before the eyes filled 0.8-0.98 of GAMMA's picture, and the engine's
                // camera was let go for 9 s each time)
                if (m.fp_depth[1] > m.fp_depth[0])
                    camera_some.erase(std::remove_if(camera_some.begin(), camera_some.end(), [&](const CameraSearch::Point& p) {
                        const float stored = m.camera.depth_inverted ? p.depth : 1.0f - p.depth;
                        return stored >= m.fp_depth[0] && stored <= m.fp_depth[1];
                    }), camera_some.end());
                std::vector<float> camera_values;
                for (const auto& p : camera_some) camera_values.push_back(std::hypot(p.mx, p.my));
                const float camera_size = camera_values.size() >= 32 ? CameraSearch::median(camera_values) : 0.0f;
                const bool camera_moving_now = camera_size >= CameraSearch::kMovingPx, camera_follows = camera_last_frame && camera_last_frame + 1 == m.frame_id;
                camera_still_now = !camera_moving_now && camera_values.size() >= 32;
                if (direct.present) {
                    // (not in play the picture's motion is the menu's: Fallout 4's Pip-Boy had the camera rejected for the 10 s of play after it, E113)
                    const DirectCameraGate::Judged judged = not_in_play() ? DirectCameraGate::kNotJudged : direct_gate.judge(direct, camera_some, rw, rh);
                    direct_used = direct_gate.use(direct, judged, direct_reason);
                }
                // (the places that win go back to the add-on, which then reads them every frame: Shared::camera_held)
                static_assert(CameraSearch::kPlaces == sizeof(sh.camera_held) / sizeof(sh.camera_held[0]));
                for (std::size_t k = 0; k < CameraSearch::kPlaces; ++k) {
                    const LONG key = static_cast<LONG>(camera_worker.places[k].load(std::memory_order_acquire));
                    if (sh.camera_held[k] != key) InterlockedExchange(&sh.camera_held[k], key);
                }
                // (and on a frame that does not move, nothing to search for: the search judges only frames that move. A miss before standing still kept Enshrouded
                // searching whole frames all through it - 164 of 300)
                if (const LONG worker = camera_worker.held_state.load(std::memory_order_acquire), state = camera_use_state && worker ? (camera_moving_now ? camera_use_state : 1) : worker; sh.camera_held_state != state)
                    InterlockedExchange(&sh.camera_held_state, state);
                if (!direct_used && camera_count && camera_follows && camera_moving_now && !camera_worker.busy.load(std::memory_order_acquire)) {
                    camera_worker.before2 = camera_previous2;
                    camera_worker.before = camera_previous;
                    camera_worker.now.assign(camera_at, camera_at + camera_count);
                    camera_worker.points = camera_some;
                    camera_worker.w = rw; camera_worker.h = rh;
                    camera_worker.start();
                }
                // A camera found: the estimate is given the motion that camera alone makes, not what the pictures or the game's vectors show - the value
                // that agrees best with the motion measured, this frame's values or the frame before's (CameraSearch::pick), and none if none agrees.
                camera_cur.assign(camera_at, camera_at + camera_count);
                if (!direct_used && !m.camera.reset && camera_follows && (!camera_cur.empty() || !camera_previous.empty()) && camera_some.size() >= 32) {
                    std::uint32_t places[CameraSearch::kPlaces];
                    for (std::size_t k = 0; k < CameraSearch::kPlaces; ++k) places[k] = camera_worker.places[k].load(std::memory_order_acquire);
                    const bool turned = camera_worker.turned.load(std::memory_order_acquire);
                    const std::vector<MatrixCandidate>* const ways[2][2] = {{&camera_cur, &camera_previous}, {&camera_previous, &camera_previous2}};
                    const float limit = std::max(2.0f, 0.25f * camera_size);  // (a stopgap)
                    const CameraSearch::Pick picked = CameraSearch::pick(ways, camera_worker.ahead.load(std::memory_order_acquire), camera_have_last ? &camera_last : nullptr, places,
                                                                         CameraSearch::kPlaces, turned, camera_some, rw, rh, limit, camera_points, camera_errors_now);
                    const MatrixCandidate* const best = picked.now;
                    const MatrixCandidate* const best_last = picked.last;
                    const float best_error = picked.error;
                    const bool best_ahead = picked.ahead;
                    const int pairs = picked.pairs;
                    const bool agrees = best && best_error <= limit;
                    camera_have_last = camera_agrees_now = agrees;
                    if (agrees) camera_last = *best;
                    // (followed on frames that move only: on a still one any matrix agrees - AC6 took one with a field of view of 174 degrees, kept for the frames after)
                    camera_found = agrees && camera_moving_now && CameraSearch::motion_of(CameraSearch::form_of(*best, turned), CameraSearch::matrix_of(*best), CameraSearch::matrix_of(*best_last), camera_motion);
                    if (agrees && !camera_found) {  // (followed: the estimate does not run, see below)
                        camera_points.clear();
                        for (const MotionSample& p : motion_samples) camera_points.push_back({p.x, p.y, p.mx, p.my, p.depth});
                        if (CameraSearch::predict(CameraSearch::form_of(*best, turned), CameraSearch::matrix_of(*best), CameraSearch::matrix_of(*best_last), camera_points, rw, rh))
                            for (std::size_t i = 0; i < motion_samples.size(); ++i) { motion_samples[i].mx = camera_points[i].mx; motion_samples[i].my = camera_points[i].my; }
                    }
                    // (only frames that move count, here and in the menu: on a still frame any matrix agrees, it says nothing)
                    if (camera_moving_now) {
                        camera_use_state = agrees ? 1 : 2;
                        ++camera_moving;
                        camera_used += agrees ? 1 : 0;
                        camera_none += pairs == 0 ? 1 : 0;
                        camera_capped += pairs >= CameraSearch::kPickPairs ? 1 : 0;
                        if (agrees) ++camera_from[best->key];
                        if (agrees && best_ahead) ++camera_used_ahead;
                        if (best) camera_errors.push_back(best_error / camera_size);
                        if (camera_moving % 60 == 0) {
                            InterlockedExchange(&sh.camera_share, static_cast<LONG>((camera_used - camera_used_before) * 100 / 60));
                            camera_used_before = camera_used;
                        }
                        if (camera_moving == 300) {
                            const float off = camera_errors.empty() ? 0.0f : CameraSearch::median(camera_errors);
                            std::vector<std::pair<int, std::uint32_t>> from;
                            for (const auto& [key, n] : camera_from) from.push_back({n, key});
                            std::sort(from.rbegin(), from.rend());
                            std::string text;
                            for (std::size_t i = 0; i < from.size() && i < 8; ++i) { char one[24]; std::snprintf(one, sizeof(one), " %08x:%d", from[i].second, from[i].first); text += one; }
                            logf("camera search: of 300 frames that moved, the camera found used on %llu (of them values a frame ahead %llu), no pair to try on %llu, pairs cut short on %llu, the best off by %.2f of the motion (median); from%s",
                                 static_cast<unsigned long long>(camera_used), static_cast<unsigned long long>(camera_used_ahead), static_cast<unsigned long long>(camera_none), static_cast<unsigned long long>(camera_capped), off, text.c_str());
                            camera_moving = camera_used = camera_used_before = camera_none = camera_capped = camera_used_ahead = 0;
                            camera_errors.clear();
                            camera_from.clear();
                        }
                    }
                }
                if (camera_follows) camera_previous2.swap(camera_previous); else camera_previous2.clear();
                camera_previous.assign(camera_at, camera_at + camera_count);
                camera_last_frame = m.frame_id;
                const double t1 = now_seconds();
                camera_ms_sum += (t1 - t0) * 1000.0;
                // (a camera found: followed, not estimated - see CameraEstimator::follow; the engine's own before it - E030)
                if (direct_used) {
                    cam = follow_direct(rw, rh);
                } else if (camera_found) {
                    CameraEstimator::M3 turn;
                    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) turn[i][j] = camera_motion.turn[i][j];
                    cam = estimator.follow(turn, CameraEstimator::V3{camera_motion.move[0], camera_motion.move[1], camera_motion.move[2]}, camera_motion.fov, rw, rh, m.camera);
                    ++camera_followed;
                    camera_followed_now = true;
                } else {
                    cam = estimator.update(motion_samples, rw, rh, m.camera, s.motion_estimated, sh.motion_found != 0);
                }
                camera_found = false;
                estimator_ms_sum += (now_seconds() - t1) * 1000.0; ++estimator_runs;
                {
                    estimate_rejects.push_back(estimator.last_rejected());
                    if (estimate_rejects.size() > 60) estimate_rejects.pop_front();
                    int rejected = 0;
                    for (const bool r : estimate_rejects) rejected += r;
                    const double share = double(rejected) / double(estimate_rejects.size());
                    const bool reliable = estimate_rejects.size() < 30 || share <= 0.3;
                    estimate_trusted = reliable && !estimator.last_rejected();
                    sh.presenter.estimate_unreliable_pct = reliable ? 0u : static_cast<std::uint32_t>(share * 100.0 + 0.5);
                    if (reliable != estimate_was_trusted) {
                        logf(reliable ? "camera estimate reliable again: the camera model learns from it"
                                      : "camera estimate unreliable (%.0f%% of the last frames unexplained): the camera model does not learn from it meanwhile",
                             share * 100.0);
                        estimate_was_trusted = reliable;
                    }
                }
                flush_ms_sum += intake_wait_ms;
                intake_wait_ms = 0;
                if (estimator_runs >= 300) {
                    const double by_consensus = estimator.consensus_fraction(), counted = estimator.valid_fraction();
                    const double unexplained = estimator.take_rejected_fraction();
                    char own[96] = "";
                    if (s.motion_estimated)
                        std::snprintf(own, sizeof(own), "; own motion vectors: %.0f%% of samples confident, %.0f%% of frames fitted by consensus",
                                      counted * 100.0, by_consensus * 100.0);
                    logf("camera found and followed on %llu of %d frames; the search's part (pairs tried, the camera used) %.2f ms a frame",
                         static_cast<unsigned long long>(camera_followed), estimator_runs, camera_ms_sum / estimator_runs);
                    camera_followed = 0;
                    camera_ms_sum = 0;
                    logf("camera estimation: %.2f ms CPU + %.2f ms waiting for the samples per game frame, residual %.2f px, field of view %.1f deg%s, "
                         "%.0f%% of frames unexplained, depth %s%s",
                         estimator_ms_sum / estimator_runs, flush_ms_sum / estimator_runs, estimator.last_residual(),
                         estimator.vertical_fov() * 180.0 / 3.14159265358979, estimator.fov_locked() ? "" : " (learning)",
                         unexplained * 100.0, m.camera.depth_inverted ? "reversed" : "standard", own);
                    estimator_ms_sum = 0; flush_ms_sum = 0; estimator_runs = 0;
                    // The game's camera was found unusable: the estimate has to do better. When it explains
                    // less than half of the frames for two such stretches in a row, the game's camera stays
                    // (and is not checked again).
                    // (judged on an upscaler's motion vectors only: LARR's own, estimated from the picture,
                    // are harder to explain and say nothing about the game's camera)
                    if (sh.game_camera_check == 1 && !s.motion_estimated) {
                        poor_estimate_windows = unexplained > 0.6 ? poor_estimate_windows + 1 : 0;
                        if (poor_estimate_windows >= 2) {
                            InterlockedExchange(&sh.game_camera_check, 2);
                            logf("the estimated camera explains the motion vectors no better (%.0f%% of frames unexplained): back to the game's own camera",
                                 unexplained * 100.0);
                        }
                    }
                }
                if (!estimator_logged) { logf("no camera from the game: estimating it from the upscaler's motion vectors"); estimator_logged = true; }
                // The upscaler's motion vector settings, once (FSR games).
                if (!fsr_logged && g_app.shared->fsr.upscale_dispatches) {
                    const FsrStats& fs = g_app.shared->fsr;
                    logf("FSR: render %ux%u -> %ux%u, motion vector scale %g x %g, create flags 0x%x, near %g far %g, field of view %.1f deg",
                         fs.render_w, fs.render_h, fs.out_w, fs.out_h, fs.mv_scale[0], fs.mv_scale[1], fs.create_flags, fs.near_plane,
                         fs.far_plane, fs.fov * 180.0 / 3.14159265358979);
                    fsr_logged = true;
                }
                if (estimator.game_fov_mode() != logged_fov_mode) {
                    logged_fov_mode = estimator.game_fov_mode();
                    const double deg = 180.0 / 3.14159265358979;
                    if (logged_fov_mode == 1) logf("the game's field of view matches the picture: %.1f deg vertical", m.camera.fov * deg);
                    else if (logged_fov_mode == 2)
                        logf("the game's field of view (%.1f deg) is the horizontal one: %.1f deg vertical", m.camera.fov * deg, 2.0 * std::atan(std::tan(m.camera.fov * 0.5) * rh / rw) * deg);
                    else if (logged_fov_mode == 3)
                        logf("the game's field of view (%.1f deg) does not match the picture: using the learned %.1f deg vertical", m.camera.fov * deg,
                             estimator.learned_fov() * deg);
                }
                if (estimator.fov_locked() && !fov_logged) {
                    logf("field of view learned: %.1f deg vertical", estimator.vertical_fov() * 180.0 / 3.14159265358979);
                    fov_logged = true;
                }
            }
        }
        // (E030: the verdict the add-on goes by, the counts - and every 600 frames with a block, what happened to them)
        if (direct.present || direct_gate.verdict() != sh.direct.verdict) {
            const LONG verdict_before = sh.direct.verdict;
            InterlockedExchange(&sh.direct.verdict, direct_gate.verdict());
            InterlockedExchange(&sh.direct.presenter_reason, static_cast<LONG>(direct_used ? direct_camera::kOk : direct_reason));
            InterlockedExchange64(&sh.direct.used, static_cast<LONG64>(direct_gate.used()));
            InterlockedExchange64(&sh.direct.verified, static_cast<LONG64>(direct_gate.verified()));
            InterlockedExchange64(&sh.direct.disagreed, static_cast<LONG64>(direct_gate.disagreed()));
            InterlockedExchange64(&sh.direct.presenter_fallback, static_cast<LONG64>(direct_gate.fallback()));
            InterlockedExchange64(&sh.direct.cuts, static_cast<LONG64>(direct_gate.cuts()));
            if (verdict_before != sh.direct.verdict)
                logf("direct camera: %s (agreed on %llu frames, disagreed on %llu; last error %.2f px of %.2f px of motion)",
                     sh.direct.verdict == kDirectProven ? "proven against the frames' motion - followed without the camera search or the fit"
                     : sh.direct.verdict == kDirectRejected ? "rejected - the camera search and the fit until it is checked again"
                                                             : "being checked", static_cast<unsigned long long>(direct_gate.verified()),
                     static_cast<unsigned long long>(direct_gate.disagreed()), direct_gate.last_error(), direct_gate.last_size());
            if (direct.present && ++direct_logged_frames % 600 == 0) {
                std::string why;
                for (std::uint32_t r = 1; r < direct_camera::kReasonCount; ++r)
                    if (const std::uint64_t n = direct_gate.by_reason(r)) { char one[64]; std::snprintf(one, sizeof one, "%s%s %llu", why.empty() ? "" : ", ", direct_camera::reason_text(r), static_cast<unsigned long long>(n)); why += one; }
                logf("direct camera: followed on %llu frames (cuts %llu), checked and agreed on %llu, disagreed on %llu, the generic way on %llu (%s); "
                     "the add-on: %lld frames captured, %lld sent, the camera search skipped on %lld, none sent on %lld (last: %s)",
                     static_cast<unsigned long long>(direct_gate.used()), static_cast<unsigned long long>(direct_gate.cuts()),
                     static_cast<unsigned long long>(direct_gate.verified()), static_cast<unsigned long long>(direct_gate.disagreed()),
                     static_cast<unsigned long long>(direct_gate.fallback()), why.empty() ? "none" : why.c_str(), static_cast<long long>(sh.direct.captured),
                     static_cast<long long>(sh.direct.sent), static_cast<long long>(sh.direct.search_skipped), static_cast<long long>(sh.direct.addon_fallback),
                     direct_camera::reason_text(static_cast<std::uint32_t>(sh.direct.addon_reason)));
            }
        }
        // LARR's own motion vectors (estimated from the picture) are in uv by construction: nothing to
        // learn, and their noise must not teach a scale.
        if (s.motion_estimated && !(mv_scale.valid && !mv_scale.pixel_units && mv_scale.locked[0] == 1.0 && mv_scale.locked[1] == 1.0)) {
            mv_scale = MotionVectorScale{};
            mv_scale.valid = true;
            mv_scale.locked[0] = mv_scale.locked[1] = 1.0;
            logf("no motion vectors from the game: estimating them from the picture");
        }
        // (the scale the search settled on, for the warp too: learned from a camera estimated from these same vectors it would only wander)
        const bool from_search = sh.motion_found && !s.motion_estimated;
        if (scale_from_search && !from_search && !s.motion_estimated) mv_scale = MotionVectorScale{};  // (an upscaler's now: learned again)
        scale_from_search = from_search;
        if (from_search) {
            mv_scale.valid = true;
            mv_scale.pixel_units = false;
            mv_scale.locked[0] = sh.motion_scale_x / s.depth_rect.w;
            mv_scale.locked[1] = sh.motion_scale_y / s.depth_rect.h;
        }
        // (camera_agrees_now: the value found agrees with this frame's motion, however small; camera_use_state 1: with the last frame that moved)
        camera_exact_now = !cam.estimated || direct_used || (sampled && (camera_agrees_now || (camera_still_now && camera_use_state == 1)));
        camera_unknown = cam.reset ? kCameraLost : camera_exact_now ? 0 : std::min(camera_unknown + 1, int(kCameraLost));
        const CameraBasis basis = to_basis(cam);
        const CameraUpdate update = learned_times(lent_image(told(m.update), m, cam, basis), m, cam, basis, settings);
        // Frames that come without a simulation time and with an estimated camera (the ReShade path, its motion estimated or found;
        // an upscaler's data alone): timed at the game's steady pace instead of when they were presented (see FrameClock).
        const double presented = seconds(m.qpc_sim_start ? m.qpc_sim_start : m.qpc_constants);
        source_has_sim = m.qpc_sim_start != 0 && !cam.estimated;  // (a marker of the game's alone does not say it is this frame's: Reflex without a camera, Cyberpunk without DLSS)
        if (!m.qpc_sim_start && (s.motion_estimated || cam.estimated)) source_time = frame_clock.next(m.frame_id, presented);
        else { source_time = presented; frame_clock.reset(); }
        source_presented = source_time;
        take_engine_time(update);
        source_frame = m.frame_id;
        g_bench.note_frame(m.frame_id, m.qpc_present);
        frame_times.emplace_back(m.frame_id, source_time);
        if (frame_times.size() > 8) frame_times.pop_front();
        g_app.model.set_camera_trusted((!cam.estimated || estimate_trusted) && !overlay_frame);
        if (!cam.estimated) sh.presenter.estimate_unreliable_pct = 0;
        const CameraBasis aim = aim_basis(basis, update, g_app.model.world_up());
        g_app.model.add_source(m.frame_id, source_time, seconds(qpc_now()), aim, cam.reset != 0, now_seconds(), cam.position_epoch);
        judge_play(aim, cam.reset != 0, cam.position_epoch, cam.estimated && !camera_followed_now,
                   (!cam.estimated || estimate_trusted) && !overlay_frame);
        if (rec(g_app.csv_sources)) {
            const auto& c = cam;
            wr(g_app.csv_sources,
                         "%llu,%lld,%lld,%lld,%lld,%.4f,%.4f,%.4f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.5f,%.5f,%u,%d,%d,%d",
                         static_cast<unsigned long long>(m.frame_id), m.qpc_sim_start, m.qpc_constants, m.qpc_present, qpc_now(),
                         c.pos[0], c.pos[1], c.pos[2], c.fwd[0], c.fwd[1], c.fwd[2], c.up[0], c.up[1], c.up[2],
                         c.right[0], c.right[1], c.right[2], c.fov, c.aspect, c.reset, int(g_app.model.mouse_gate()),
                         int(s.has_depth), int(s.has_hudless));
            // Projection and the game's frame-to-frame reprojection (same line, appended).
            for (float v : c.view_to_clip) wr(g_app.csv_sources, ",%.7g", v);
            for (float v : c.clip_to_prev_clip) wr(g_app.csv_sources, ",%.7g", v);
            const auto& u = update;
            // (fed_x, fed_y: the counts the game was lent when it read the mouse for this image - E140; 0 without the mouse lead)
            const bool lent = u.active == kCameraMouse;
            wr(g_app.csv_sources, ",%.0f,%.0f,%llu,%s,%s,%ld,%lld,%lld,%lld,%.0f,%.0f,%.0f,%.0f,%.8f,%.8f,%u,%.6f,%lld,%.0f,%.7g,%.7g\n",
               lent ? u.forecast[0] : 0.0f, lent ? u.forecast[1] : 0.0f, static_cast<unsigned long long>(sh.session),
               camera_mode_name(u.requested), camera_mode_name(u.active), u.reason, u.read_qpc, u.render_qpc, u.report_qpc,
               u.unread[0], u.unread[1], u.forecast[0], u.forecast[1], u.applied[0], u.applied[1], u.report_times, 0.0,
               frame_reads.learned() ? 0 : u.aim_qpc, source_time * double(g_qpc_frequency),  // (aim_qpc and told_: only what the engine told)
               frame_reads.learned() ? 0 : u.turn_per_count[0], frame_reads.learned() ? 0 : u.turn_per_count[1]);
        }
        game_has_hud_layers = s.has_hudless && s.has_ui && settings.use_ui_tags;
        hud_layers_seen |= game_has_hud_layers;
        // With trusted HUD layers the presenter routes the exact viewmodel mask directly to
        // Latewarp.NoWarpMask and HUD via HudlessColor/UIColorAlpha, avoiding redundant generic mask work.
        // (E082: but for the hands where no adapter tells them and they are to be found by their motion, Settings::hands_by_motion)
        // (E132: their layer of depth takes the exact outline's place instead, and needs no generic mask)
        const bool hands_by_motion = settings.hands_by_motion == 1 && settings.keep_attached != 0 && settings.viewmodel_mask == 0;
        const bool hybrid_skip_generic = !frame_generation && game_has_hud_layers && !hands_by_motion;
        // Two independent parts of the no-warp mask: the HUD (only games without HUD layers) and
        // what moves with the camera (every game: third-person character, first-person weapon).
        const bool hud_mask = settings.no_warp_mask && !game_has_hud_layers && s.has_depth;
        const bool attached_mask = !hybrid_skip_generic && settings.keep_attached && s.has_depth && s.has_motion;
        const bool mask = hud_mask || attached_mask;
        // E036B: In single-queue verified NVIDIA hybrid with no generic mask or kPObject consumer on this frame,
        // run fit-only motion analysis (no kPObject allocation/writes) while keeping all scale/camera fit math.
        const bool analyze_fit_only = hybrid_skip_generic && session.hybrid_module_logged && !mask &&
                                      !dump_requested && dump_stage == 0 && !g_rec.active && !settings.show_mask;
        // Every frame with depth and motion vectors is analysed, whatever is kept still: besides the masks
        // the analysis gives the per-frame fit that locks the motion
        // vector scale and checks the game's camera (camera_check.hpp), which every game needs. (It does
        // nothing without depth or motion vectors.)
        renderer.pass_stamp(Renderer::kPassStart);
        renderer.set_rig_check(true);  // (objects the player follows by turning are not held: see cs_analyze)
        // (after the camera search judged this frame against the motion sampled at ingest: never against motion made from the camera judged)
        if (camera_followed_now && mv_scale.valid)
            renderer.fill_from_camera(cam.clip_to_prev_clip, float(mv_scale.scale(0, s.depth_rect.w)), float(mv_scale.scale(1, s.depth_rect.h)));
        camera_followed_now = false;
        renderer.analyze_motion(s, cam.clip_to_prev_clip, float(mv_scale.scale(0, s.depth_rect.w)),
                                float(mv_scale.scale(1, s.depth_rect.h)), mv_scale.valid, cam.depth_inverted != 0,
                                settings.near_camera_rule != 0, settings.turn_rule != 0, m.frame_id, 0.0f,
                                analyze_fit_only);
        if (settings.hands_relearn != last_hands_relearn) {  // (E143: the panel's "The weapon or character smears")
            last_hands_relearn = settings.hands_relearn;
            renderer.set_near_memory(-1, renderer.near_inverted());
            renderer.reset_share();
            save_hands(-1, renderer.near_inverted());
            weapon_check = {};
            logf("hands and weapon: found anew (panel)");
        }
        if (hands_by_layer(settings)) {  // (E132)
            static std::uint32_t was = ~0u;
            const NearLayer& layer = renderer.near_layer();
            const std::uint32_t now = layer.proven() ? 1u + layer.why() + (layer.recalled() ? 8u : 0u) : 0u;
            if (now != was && diag()) {
                logf("hands by their layer: %s%s (reach %.2f near planes; doubted by %d frames, ridden out %u times)", !layer.proven() ? "learning" : layer.why() == NearLayer::kInUse ? "in use"
                     : layer.why() == NearLayer::kLearning ? "no frame judged yet"
                     : layer.why() == NearLayer::kNoneNear ? "nothing that near" : layer.why() == NearLayer::kTouching ? "not held, something touches it"
                     : "not held, it did not stay with the camera", layer.recalled() ? ", remembered and not proven yet" : "", layer.reach(), layer.doubts(), layer.ridden());
                // (E139: what a loss was about, a line for each of the first ones)
                static int losses = 0;
                if (layer.proven() && (layer.why() == NearLayer::kContradicted || layer.why() == NearLayer::kTouching) && losses < 300) {
                    ++losses;
                    const auto &l = layer.seen(), &p = layer.last_proven();
                    const auto far_off = [](int bin) { return std::exp2(bin / 8.0); };
                    logf("hands by their layer: the nearest thing from %.2f to %.2f near planes, %.2f%% of the picture; told %.2f%%, stays %.2f%%, goes with the scenery %.2f%% | when last proven "
                         "from %.2f to %.2f, %.2f%%", far_off(l.lo), far_off(l.hi + 1), 100 * l.pixels, 100 * l.told, 100 * l.stays, 100 * l.goes, far_off(p.lo), far_off(p.hi + 1), 100 * p.pixels);
                }
            }
            was = now;
            if (!not_in_play() && g_app.model.mouse_gate())
                weapon_check.frame(now_seconds(), layer.proven() && layer.why() == NearLayer::kInUse, layer.proven() && (layer.why() == NearLayer::kTouching || layer.why() == NearLayer::kContradicted));
            // Kept for the next start once it is sure, taken back once it proves wrong.
            if (const int bin = layer.worth(); bin >= 0 ? bin != g_app.hands_bin || renderer.near_inverted() != g_app.hands_inverted : layer.dropped() && g_app.hands_bin >= 0)
                save_hands(bin, renderer.near_inverted());
        }
        // The scenery behind the hands. A frame missed between leaves nothing to follow it by: it starts again.
        // E064: by itself, in any game whose frames bring what it takes (shared/fill_rule.hpp).
        // Without an adapter the hands are known by their layer of depth, the camera may be one LARR found (exact on the frames it was judged on), and
        // where the HUD is not known apart from the picture (whole), it is taken with the hands as the no-warp mask holds both: after that is built.
        const bool by_layer = hands_by_layer(settings), whole = by_layer && !game_has_hud_layers;
        if (infill_said[0] != settings.infill_weapon || infill_said[1] != settings.infill_edges) {
            infill_said[0] = settings.infill_weapon; infill_said[1] = settings.infill_edges;
            logf("infill trial: behind the weapon %s, screen edges %s", infill_said[0] == kInfillWarp ? "NVIDIA only" : infill_said[0] == kInfillKept ? "old" : "new",
                 infill_said[1] == kEdgesRepeated ? "old" : "new");
        }
        const auto fill_scenery = [&] {
            FillRule::Frame f;
            f.wanted = !settings.show_mask && settings.infill_weapon != kInfillWarp;
            f.outline = settings.viewmodel_mask != 0 || by_layer;
            f.memory_short = memory_guard.level > 0;
            f.room = renderer.fill_allocated() || vram.budget_mb <= 0 || vram.own_mb + renderer.fill_megabytes(s) < 0.9 * vram.budget_mb;
            f.generated = frame_generation;
            f.depth = s.has_depth;
            f.hudless = whole || (s.has_hudless && settings.use_ui_tags);
            f.layer = whole || s.has_ui;
            // (sent by the game and matching its motion vectors, or read out of its engine and proven - the direct camera)
            const bool found = by_layer && source_was_estimated && camera_known(cam);
            f.own_camera = !source_was_estimated || direct_used || found;
            f.camera_proven = direct_used || found || camera_check.verdict == CameraCheck::kTrusted;
            f.hands = renderer.viewmodel_cover_mask(s) != nullptr && (!whole || mask);
            if (fill_rule.step(f)) {
                if (!renderer.fill_behind_hands(s, cam.clip_to_prev_clip, cam.depth_inverted != 0, cam.reset != 0 || m.frame_id != fill_frame + 1,
                                                settings.viewmodel_mask == 2, whole, settings.infill_weapon == kInfillKept)) fill_rule.failed();
                fill_frame = m.frame_id;
            } else {
                renderer.skip_filled();
                if (fill_rule.let_go()) renderer.release_filled();
            }
            const std::uint32_t why = fill_rule.why();
            sh.presenter.fill_state = why;
            // (said once it has been so for a moment: a weapon going down and up again is not worth a line)
            fill_same = why == fill_said || why == FillRule::kProving ? 0 : fill_same + 1;
            if (fill_same >= 15) {
                fill_said = why; fill_same = 0;
                if (why == FillRule::kOn)
                    logf("scenery behind the weapon: filled from the frames before (%s, about %.0f MB)",
                         whole ? "the hands by their layer, with the HUD found" : s.ui_from_hudless ? "the HUD from the game's two pictures" : "the game's own HUD layer", renderer.fill_megabytes(s));
                else logf("scenery behind the weapon: not filled - %s%s", FillRule::text(why),
                          why != FillRule::kFailed || renderer.fill_note().empty() ? "" : (": " + renderer.fill_note()).c_str());
            }
        };
        if (!whole) fill_scenery();
        // The camera known exactly for this very frame: the engine's, the game's proven by its vectors, or found by the search and agreeing with
        // this frame's motion (E142: no adapter needed). A camera merely estimated from the motion is not: what moves by itself bends it.
        const bool camera_sure = direct_used || (!source_was_estimated ? camera_check.verdict == CameraCheck::kTrusted : camera_exact_now);
        // The HUD's marks on things in the world (Settings::carry_marks, E118): with such a camera, and in play.
        int marks = 0;
        if (settings.carry_marks && settings.use_ui_tags && !settings.show_mask && !frame_generation && memory_guard.level == 0) {
            // (nor in a menu over the whole screen: all of it is HUD, and a prompt's place in it was drawn from somewhere else - E148)
            if (camera_sure && !not_in_play() && !renderer.menu_held()) {
                if (renderer.carry_marks(s, cam, m.update, cam.reset != 0 || m.frame_id != marks_frame + 1)) { marks_frame = m.frame_id; marks = 1; }
                else if (marks = renderer.marks_note().empty() ? 0 : -1; marks && !marks_said) { marks_said = true; logf("marks on things in the world: held still - %s", renderer.marks_note().c_str()); }
            }
        } else renderer.release_marks();
        // What moves by itself (Settings::carry_objects, E077): the game's own vectors only, such a camera, and the hands' outline.
        const std::uint32_t objects = !settings.carry_objects || !settings.use_ui_tags ? kObjectsOff
                                    : settings.show_mask ? kObjectsMask
                                    : frame_generation ? kObjectsGenerated
                                    : memory_guard.level != 0 ? kObjectsMemory
                                    : !s.has_motion || s.motion_estimated || !mv_scale.valid ? kObjectsNoVectors
                                    : !camera_sure ? kObjectsNoCamera : kObjectsOn;
        sh.presenter.objects_state = objects;
        if (objects == kObjectsOn) {
            const std::size_t n = frame_times.size();
            const double last = n > 2 ? frame_times[n - 2].second - frame_times[n - 3].second : 0;
            objects_interval = n > 1 ? frame_times[n - 1].second - frame_times[n - 2].second : 0;
            const bool follows = m.frame_id == objects_frame + 1 && last > 0.001 && objects_interval > 0.001;
            if (renderer.find_objects(s, cam.clip_to_prev_clip, mv_scale.scale(0, s.depth_rect.w), mv_scale.scale(1, s.depth_rect.h),
                                      follows ? objects_interval / last : 1.0, cam.depth_inverted != 0, cam.reset != 0 || !follows)) {
                objects_frame = m.frame_id;
                if (!objects_said) { objects_said = true; logf("people and vehicles moved between frames: in use, looked for from frame %llu on", static_cast<unsigned long long>(m.frame_id)); }
            } else sh.presenter.objects_state = kObjectsNoOutline;
        } else if (settings.carry_objects && memory_guard.level == 0) renderer.forget_objects();
        else renderer.release_objects();
        say_dropouts(settings, m.hudless_exact, direct_used, direct.present, direct_reason, marks);
        // (2: the viewmodel mask's first-person depth slice - Renderer::viewmodel_character, with the mask on and its coverage in)
        sh.presenter.character_source = renderer.character_source();
        {
            static std::uint32_t was = 0;
            if (sh.presenter.character_source != was)
                logf("character mask: %s", sh.presenter.character_source == 2 ? "the viewmodel mask's first-person depth slice"
                                           : sh.presenter.character_source == 3 ? "the layer of depth the hands and weapon fill"
                                           : "estimated from the motion");
            was = sh.presenter.character_source;
        }
        {   // (the panel's Relearn - or the test bench's: the presenter's scores start over too - kept, the add-on was handed
            // the same point again a second later, EDF6 2026-11-24. The add-on's own drops keep them: see hud_learn.cpp)
            static std::uint32_t relearn_seen = settings.hud_relearn + sh.presenter.bench_relearn;
            if (settings.hud_relearn + sh.presenter.bench_relearn != relearn_seen) {
                relearn_seen = settings.hud_relearn + sh.presenter.bench_relearn;
                renderer.hud_learn_forget();
                logf("HUD: Relearn - everything learned of the game's HUD forgotten (candidates, layer check, colour fit, detected map)");
            }
        }
        renderer.set_probe_csv(rec(g_app.csv_probe));  // (diagnostics: every probed frame - see hud_learn_rules.hpp)
        renderer.score_hud_probe(s, cam.clip_to_prev_clip, cam.reset != 0);  // (HUD learning: see hud_learn.hpp)
        sh.presenter.hud_learn_pick = renderer.hud_learn_pick();
        sh.presenter.hud_learn_fail = renderer.hud_learn_fail();
        // Whole characters held (option): before the mask and the moving objects, which both read the analysis.
        int rec_share_mode = -1;  // (for the sequence recording: the share step's mode this frame, -1 not run)
        {
            static bool was_sharing = false;
            rec_share_mode = -1;
            // (or by the share of the turn each spot follows, Settings::follow_share)
            const bool sharing = settings.follow_share != 0 && attached_mask;
            if (sharing) {
                if (!was_sharing) renderer.reset_share();
                // (two shares, Settings::share_from_input: this frame's turn the input's if there was any input since a
                // little before the frame the motion is measured from - the game's previous frame for its own motion
                // vectors, the previous one taken for LARR's estimate - otherwise the rest's: a car's steering, a camera
                // turning by itself)
                int share_mode = 0;
                if (settings.share_from_input && frame_times.size() >= 2) {
                    const auto& prev = frame_times[frame_times.size() - 2];
                    double prev_t = prev.second;
                    if (!s.motion_estimated && prev.first + 1 != m.frame_id && g_app.model.frame_interval() > 0)
                        prev_t = source_time - g_app.model.frame_interval();
                    share_mode = g_app.model.input_active(prev_t - PoseModel::kInputLately, source_time) ? 1 : 2;
                }
                rec_share_mode = share_mode;
                // (the share measured against the camera's whole motion - its matrix explains the scenery, turn and movement
                // alike; see share_measure_at. An estimated camera too: measured against the turn alone, the scenery
                // of a camera moving as it turns came out 0.7 and followed that much of the turn, a fast turn's scenery 41 px
                // off in RE2. Recordings: Enshrouded's error -68%, RE2 -25%, AC6 -17%; synthetic orbit_est -58..63%)
                // (the projection against the frame before - a zoom, aiming's field of view: see Renderer::set_projection_changed)
                static float prev_sx = 0.0f, prev_sy = 0.0f;
                const float sx = cam.view_to_clip[0], sy = cam.view_to_clip[5];
                renderer.set_projection_changed(prev_sx != 0.0f && (std::fabs(sx - prev_sx) > 1e-5f * std::fabs(prev_sx) ||
                                                                     std::fabs(sy - prev_sy) > 1e-5f * std::fabs(prev_sy)));
                prev_sx = sx; prev_sy = sy;
                renderer.follow_share(s, cam.clip_to_prev_clip, mv_scale.valid, cam.depth_inverted != 0, share_mode);
            }
            was_sharing = sharing;
        }
        renderer.pass_stamp(Renderer::kPassAnalyze);
        if (mask) {
            // HUD from the upscaler's output only when chosen (opt-in: its colour model cannot be
            // proven for every game); otherwise the learned HUD map, which works everywhere.
            IngestedSource for_mask = s;
            if (!settings.hud_from_scene) for_mask.has_scene = false;
            // (the check of the game's HUD layer starts over when the option is off: no layer is taken then)
            if (!settings.game_hud_layers) renderer.reset_layer_trust();
            renderer.build_no_warp_mask(for_mask, cam.clip_to_prev_clip, hud_mask, s.has_motion && mv_scale.valid, attached_mask,
                                        cam.depth_inverted != 0, settings.hud_from_scene == 2,
                                        settings.hold_reticles != 0, settings.follow_share != 0);
            if (++mask_builds >= 300 && diag()) {
                mask_builds = 0;
                const HudStats hs = renderer.take_hud_stats();
                if (hs.scene_frames) {
                    double fits = 0;
                    for (int i = 0; i + 1 < 18; ++i) fits += hs.scene_pass_ms[i];
                    logf("HUD from the upscaler's output: %d frames, %.1f%% of the screen on average; GPU ms per frame: fits %.2f, final %.2f",
                         hs.scene_frames, 100.0 * hs.scene_share_sum / hs.scene_frames, fits / hs.scene_frames,
                         hs.scene_pass_ms[17] / hs.scene_frames);
                }
                if (hs.frames)
                    logf("HUD detection: %d frames, learned from %d (HUD-like share %.0f%%), %d with too little detail, %d held back by the guard"
                         " (telling px a frame: unchanged %.0f, changed %.0f)%s",
                         hs.frames, hs.learned, hs.learned ? 100.0 * hs.share_sum / hs.learned : 0.0, hs.too_little, hs.guarded,
                         hs.evidence_sum / hs.frames, hs.changed_sum / hs.frames,
                         settings.hud_from_scene == 2 && hs.scene_frames ? (renderer.learning_stalled()
                             ? " - barely learning: the upscaler output's HUD taken without its confirmation"
                             : " - confirming the upscaler output's HUD") : "");
            }
            if (!mask_logged) { logf("no-warp mask: %s%s", hud_mask ? "HUD (the game has no HUD layers)" : "", attached_mask ? (hud_mask ? " + character/weapon" : "character/weapon") : ""); mask_logged = true; }
            if (settings.hold_reticles && attached_mask && !reticles_logged) {
                logf("sight reticles: what is on the glass the character/weapon encloses is learned as a layer that moves with the gun");
                reticles_logged = true;
            }
            if (hud_mask && s.has_hudless && !s.has_ui && !hudless_hud_logged) {
                logf("HUD: found from the game's HUD-less picture (sent without a UI layer)");
                hudless_hud_logged = true;
            }
            // The game's HUD layer checked (see Renderer::layer_trust): the verdict to the add-on and the log (and the
            // check's numbers every 300 frames while it runs).
            const int trust = renderer.layer_trust();
            static std::uint64_t check_logged = 0;
            if (trust == 0 && renderer.layer_frames_checked() >= check_logged + 300) {
                check_logged = renderer.layer_frames_checked();
                logf("HUD layer check: %llu frames, the layer covers %.1f%% of the screen on them, %.0f%% of that drawn over the "
                     "finished picture", static_cast<unsigned long long>(check_logged), 100.0 * renderer.layer_cover_share(),
                     100.0 * renderer.layer_drawn_over_share());
            }
            if (trust == 0 && renderer.layer_frames_checked() < check_logged) check_logged = 0;
            if (trust != int(sh.presenter.layer_trust)) {
                if (trust == 1)
                    logf("HUD: the game's own HUD layer checked - %.0f%% of what it covers is drawn over the finished picture: it is the "
                         "HUD (frames without it show none)", 100.0 * renderer.layer_drawn_over_share());
                else if (trust == 2)
                    logf("HUD: the layer taken as the game's HUD is not drawn over the finished picture (%.0f%% of it, covering %.1f%% "
                         "of the screen): not a HUD - ignored, the HUD is detected", 100.0 * renderer.layer_drawn_over_share(),
                         100.0 * renderer.layer_cover_share());
                sh.presenter.layer_trust = std::uint32_t(trust);
            }
            // (for the panel: where the HUD comes from - a checked layer the game hides counts as its HUD layer)
            const bool own_layer = (s.has_ui && !s.has_hudless && trust != 2) || (!s.has_ui && !s.has_hudless && renderer.layer_hides_hud() && (trust == 1 || !s.has_scene));
            sh.presenter.hud_source = !hud_mask ? (game_has_hud_layers ? 1u : 0u) : s.has_hudless && !s.has_ui ? 2u
                                      : own_layer ? (s.hud_learned ? 7u : 3u)
                                      : settings.hud_from_scene && s.has_scene ? (settings.hud_from_scene == 2 ? 5u : 4u) : 6u;
            // (every 600 frames: how many had the game's own HUD layer, how many fell back to detecting it)
            ++hud_source_counts[std::min<std::uint32_t>(sh.presenter.hud_source, 7)];
            if (++hud_source_frames >= 600) {
                logf("HUD source over %u frames: game's HUD layers %u, HUD-less picture %u, game's own HUD layer %u, learned HUD point %u, detected %u (frames with a UI layer %u, with a HUD-less picture %u); a colour layer's blend measured: %s, its colour %s, %s",
                     hud_source_frames, hud_source_counts[1], hud_source_counts[2], hud_source_counts[3], hud_source_counts[7],
                     hud_source_counts[4] + hud_source_counts[5] + hud_source_counts[6], hud_with_ui, hud_with_hudless,
                     renderer.blend_linear() ? "linear light" : "stored values", renderer.layer_linear() ? "linear" : "as stored",
                     renderer.layer_fits() ? "laid as it holds it - its colour used" : "not laid as it holds it - its coverage alone");
                hud_source_frames = hud_with_ui = hud_with_hudless = 0;
                for (auto& n : hud_source_counts) n = 0;
            }
            hud_with_ui += s.has_ui ? 1u : 0u;
            hud_with_hudless += s.has_hudless ? 1u : 0u;
            if (hud_mask && s.has_ui && !s.has_hudless && !layer_hud_logged) {
                logf("HUD: taken from the game's own HUD layer (the add-on found it where the game blends it onto the picture)");
                layer_hud_logged = true;
            }
        } else if (game_has_hud_layers) {
            sh.presenter.hud_source = 1;  // (no mask to build: the panel still says so, and offers hands_by_motion by it)
        }
        if (whole) fill_scenery();
        watch_picture(settings, s, cam, m.frame_id, mask);
        // Sequence recording: this frame, as taken in, and its line in frames.txt.
        if (g_rec.active && renderer.record_frame(m.frame_id, s.has_ui)) {
            char line[1600];
            int len = std::snprintf(line, sizeof(line),
                "frame %llu time %.6f color_rect %u %u %u %u depth_rect %u %u %u %u mv_scale %.9g %.9g %d depth_inverted %u estimated %u "
                "ui %d hudless %d share_mode %d orbit %d motion_estimated %d view_to_clip", static_cast<unsigned long long>(m.frame_id), source_time,
                s.color_rect.x, s.color_rect.y, s.color_rect.w, s.color_rect.h, s.depth_rect.x, s.depth_rect.y, s.depth_rect.w,
                s.depth_rect.h, mv_scale.scale(0, s.depth_rect.w), mv_scale.scale(1, s.depth_rect.h), int(mv_scale.valid),
                cam.depth_inverted, cam.estimated, int(s.has_ui), int(s.has_hudless), rec_share_mode, 0, int(s.motion_estimated));
            for (float v : cam.view_to_clip) len += std::snprintf(line + len, sizeof(line) - len, " %.9g", v);
            len += std::snprintf(line + len, sizeof(line) - len, " clip_to_prev_clip");
            for (float v : cam.clip_to_prev_clip) len += std::snprintf(line + len, sizeof(line) - len, " %.9g", v);
            g_rec.note(m.frame_id, line);
        } else if (g_rec.active) {
            ++g_rec.dropped;
        }
        ++stat_sources;
        source = s;
        shown_camera.image(source_basis, source_update, shown_frame, basis, update, source_frame,
                           cam.reset || cam.position_epoch != source_camera.position_epoch, now_seconds());
        fault_record.image(source_frame, qpc_now(), basis, cam.reset || cam.position_epoch != source_camera.position_epoch);
        source_update = update;
        sh.presenter.update = source_update;
        source_camera = cam;
        source_basis = basis;
        source_masked = mask;
        first_eval = true;
        shown_frame = source_frame;
    }
    return s.valid;
}

// E149: LARR's own picture against the game's next image. It says what it finds and changes nothing. At every image while detailed diagnostics are
// recorded; else now and then for some seconds of turning (light_check.hpp).
void LoopState::watch_picture(const Settings& settings, const IngestedSource& s, const Camera& cam, std::uint64_t frame, bool masked) {
    const bool every = diag() && settings.record_diagnostics && !light_test;
    PictureJudge& judge = renderer.picture_judge();
    // (only what is warped can be wrong)
    bool look = settings.enabled && !settings.show_original && !settings.show_mask && !sh.overlay_open && !frame_generation && !not_in_play();
    if (every) light_bits = 0;  // (recorded already: nothing to recommend)
    else {
        bool begins = false;
        const bool wanted = memory_guard.level == 0 && (look ? light_check.looks(now_seconds(), begins) : light_check.looking());
        if (!wanted) { renderer.release_watch(); return; }
        if (begins) { judge.reset(); watch_images = 0; watch_stood = 0; watch_want = 0; light_ran = 0; light_took = 0; light_picture = {}; }
        const double by = PictureWatch::divide(s.color_rect.w);
        look = look && turned_px(cam.clip_to_prev_clip, cam.depth_inverted != 0, s.color_rect.w / by, s.color_rect.h / by) >= LightCheck::kTurns;
    }
    const double t0 = now_seconds();
    if (!look) renderer.forget_watch();
    else if (!renderer.watch_picture(s, cam.clip_to_prev_clip, game_has_hud_layers, masked, cam.reset != 0 || frame != watch_frame + 1, watch_want != 0) && !watch_said && !renderer.watch_note().empty()) {
        watch_said = true;
        logf("picture watch: not running - %s", renderer.watch_note().c_str());
    }
    if (look) { ++light_ran; light_took = std::max(light_took, now_seconds() - t0); }
    watch_frame = frame;
    if (judge.images() == watch_images) return;
    watch_images = judge.images();
    unsigned standing = 0;
    for (int k = 1; k < PictureJudge::kFaults; ++k) standing |= judge.standing(k) ? 1u << k : 0u;
    if (rec(g_app.csv_watch)) {
        const auto &a = judge.now(PictureJudge::kCarried), &b = judge.now(PictureJudge::kStuck);
        wr(g_app.csv_watch, "%lld,%llu,%.4f,%.3f,%.3f,%.4f,%.3f,%.3f,%.4f,%.4f,%u\n", qpc_now(), static_cast<unsigned long long>(watch_images), a.share, a.x, a.y, b.share, b.x, b.y,
           judge.now(PictureJudge::kTooLittle).share, judge.now(PictureJudge::kTooFar).share, standing);
    }
    if (const std::string said = judge.said(); !said.empty()) logf("%s", said.c_str());
    if (!every) {
        watch_want = light_check.wants(judge);
        if (WatchPicture p; renderer.take_watch_picture(p.px, p.w, p.h) && watch_want && judge.now(watch_want).fault) light_picture = std::move(p);
        if (light_check.judged(judge, !light_picture.px.empty(), now_seconds())) end_look(settings);
        return;
    }
    // A picture of each fault as it is first named: of the next image that shows it.
    for (int k = 1; k < PictureJudge::kFaults && !watch_want; ++k)
        if ((standing & ~watch_stood) >> k & 1 && watch_files < 8) watch_want = k;
    watch_stood = standing;
    if (WatchPicture p; renderer.take_watch_picture(p.px, p.w, p.h) && watch_want && judge.now(watch_want).fault) {
        const std::wstring name = L"picture_watch_" + std::to_wstring(++watch_files) + L"_" + watch_word(watch_want) + L".bmp";
        const auto& f = judge.now(watch_want);
        logf("picture watch: saved %ls (as shown, as the game had it, apart), round %.2f, %.2f", name.c_str(), f.x, f.y);
        write_watch_picture(g_app.data_dir / L"logs" / name, std::move(p));
        watch_want = 0;
    }
}

// A look of the light check is over: what it told goes to the menu, and once, with a picture, to logs/self_check.
void LoopState::end_look(const Settings& settings) {
    const std::string said = light_check.said();
    logf("%s (the watch ran on %d images, %.2f ms here at most)", said.c_str(), light_ran, light_took * 1e3);
    const int f = light_check.told();
    const auto& at = light_check.where();
    const auto third = [](double x) { return std::uint32_t(std::clamp(int(x * 3), 0, 2)); };
    light_bits = !f ? 0u : f == PictureJudge::kCarried || f == PictureJudge::kStuck
                     ? (f == PictureJudge::kCarried ? kSelfCheckCarried : kSelfCheckStuck) | (1 + third(at.x) + 3 * third(at.y)) << kSelfCheckPlaceShift : std::uint32_t(kSelfCheckTurn);
    if (light_check.fresh()) {
        char why[700];
        std::snprintf(why, sizeof why, "self-check: in the picture, %s, %.1f %% of the screen round %.2f, %.2f\n%s\n\nLARR " FW_VERSION ", %s, qpc frequency %lld\npicture %ux%u, HUD %u, weapon %u, outline %u, "
                      "motion %s, hands %u\n", PictureJudge::text(f), 100 * at.share, at.x, at.y, said.c_str(), g_app.profile_path.stem().string().c_str(), g_qpc_frequency, source.color_rect.w, source.color_rect.h,
                      sh.presenter.hud_source, sh.presenter.character_source, sh.presenter.viewmodel_state, source.motion_estimated ? "LARR's own" : "the game's", settings.hands_by_motion);
        fault_record.write(g_app.data_dir / L"logs", why, std::move(light_picture));
    }
    light_picture = {};
    watch_want = 0;
}

// Both steps on the current command list (the refresh itself, without pacing): the samples, if
// any, are waited for in between.
bool LoopState::take_in(int newest, const Settings& settings) {
    if (!take_in_start(newest, settings)) return false;
    if (intake.sampled) {
        const double w0 = now_seconds();
        renderer.flush_and_wait();
        intake_wait_ms += (now_seconds() - w0) * 1000.0;
    }
    take_in_finish(settings);
    return true;
}

// E066, E071: what an adapter tells (CameraUpdate::aim_qpc and the turn per count) for a game without that, learned from its own camera
// (FrameTimes). A game that marks its simulation's start is learned by that mark: some read the mouse there (X-Ray), others a frame or more
// before it (S.T.A.L.K.E.R. 2). Not for an estimated camera (its noise is no turn) - but for the mouse lead (E140) for one LARR found by itself,
// which turns as exactly as the game's: any game without an adapter that hands no camera over. Not with the game's frame generation (its images come in
// another rhythm: found badly or not at all), and never again once an adapter told, while it is on.
CameraUpdate LoopState::learned_times(CameraUpdate update, const SlotMeta& m, const Camera& cam, const CameraBasis& basis, const Settings& settings) {
    if (settings.adapter_off & kAdapterTiming) engine_tells = false;  // (switched off in the panel: as a game without one)
    engine_tells = engine_tells || m.update.aim_qpc != 0;
    engine_silent = m.update.aim_qpc ? 0 : engine_silent + 1;
    if (engine_silent > 120 && lead && lead->wanted) engine_tells = false;  // (E140: its predictive view switched off for the mouse lead)
    const bool marked = m.qpc_sim_start != 0;
    const bool found = cam.estimated && lead && lead->wanted && camera_known(cam);
    FrameTimes::Image i;
    i.id = m.frame_id;
    i.stamp = seconds(marked ? m.qpc_sim_start : m.qpc_constants);
    i.marked = marked;
    i.basis = basis;
    i.cut = cam.reset != 0;
    i.teaches = !found || camera_exact_now;
    i.fov = cam.view_to_clip[5] > 0 ? 2 * std::atan(1.0 / cam.view_to_clip[5]) : 0;
    return frame_reads.learn(update, i, !engine_tells && !frame_generation && (found || (!cam.estimated && !source.motion_estimated)), g_app.model, double(g_qpc_frequency));
}

// The frame's time from its engine's own mouse read, where that is told (EngineClock) or learned (MouseClock): source_time, and the model's past with it when the
// engine's times are taken up or given up, so that the camera shown does not jump.
void LoopState::take_engine_time(const CameraUpdate& update) {
    double back = 0;
    source_time = frame_reads.take(source_time, update, g_app.model, double(g_qpc_frequency), back);
    if (back == 0) return;
    for (auto& f : frame_times) f.second -= back;
    logf(back <= 0 ? "frame times: by when the images come (%.1f ms later)" : frame_reads.learned() ? "frame times: by the mouse read learned from the camera, %.1f ms before the images come"
                  : "frame times: by the engine's own mouse read, %.1f ms before the images come", std::fabs(back) * 1000.0);
}

// One image for the judgement of whether the player is in play, where the game's adapter does not say (PlayJudge).
void LoopState::judge_play(const CameraBasis& aim, bool cut, std::uint32_t epoch, bool estimated, bool trusted) {
    if (sh.game_play != kPlayUnknown) { play_judge.reset(); return; }
    PlayJudge::Image i;
    i.t = source_time;
    const Vec3* const from[3] = {&aim.fwd, &aim.up, &aim.pos};
    double* const to[3] = {i.fwd, i.up, i.pos};
    for (int k = 0; k < 3; ++k) { to[k][0] = from[k]->x; to[k][1] = from[k]->y; to[k][2] = from[k]->z; }
    i.cut = cut;
    i.epoch = epoch;
    i.estimated = estimated;
    i.trusted = trusted;
    i.counts = g_app.model.mouse.counts(0, play_judge.last(), source_time);
    i.gain = g_app.model.gain(0);
    play_judge.add(i);
}

// What the intake's motion fits teach (they come back a few frames later): the motion vectors' scale and whether the
// game's camera matches them.
void LoopState::learn_from_fit(const MotionFit& fit) {
    if (!source.motion_estimated && !scale_from_search && mv_scale.add(fit, source.depth_rect.w, source.depth_rect.h))
        logf("motion vectors locked: %s, scale %.4g x %.4g (sign %+.0f %+.0f), fit quality %.3f",
             mv_scale.pixel_units ? "render pixels" : std::fabs(std::fabs(mv_scale.locked[0]) - 1) < 1e-9 ? "uv" :
             std::fabs(std::fabs(mv_scale.locked[0]) - 0.5) < 1e-9 ? "ndc" : "custom units", mv_scale.scale(0, source.depth_rect.w),
             mv_scale.scale(1, source.depth_rect.h), mv_scale.locked[0] < 0 ? -1.0 : 1.0, mv_scale.locked[1] < 0 ? -1.0 : 1.0,
             mv_scale.quality);
    // The game's own camera against its motion vectors (camera_check.hpp): when they never agree
    // while the camera moves, the camera is estimated from the motion vectors from here on.
    if (have_source_kind && !source_was_estimated && g_app.shared->game_camera_check == 0 &&
        camera_check.verdict == CameraCheck::kUndecided) {
        const auto verdict = camera_check.add(fit.gc, fit.gg, fit.cc, fit.samples, mv_scale.valid);
        if (verdict == CameraCheck::kTrusted)
            logf("the game's camera matches its motion vectors");
        else if (verdict == CameraCheck::kUnusable) {
            InterlockedExchange(&g_app.shared->game_camera_check, 1);
            poor_estimate_windows = 0;
            logf("the game's camera does not match its motion vectors (%d of %d frames with camera motion): "
                 "estimating the camera from the motion vectors instead", camera_check.consistent, camera_check.frames);
        }
    }
}

}  // namespace fw::presenter
