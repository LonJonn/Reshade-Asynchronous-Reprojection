#include "presenter/loop_state.hpp"
#include "shared/capture_key.hpp"

namespace fw::presenter {

void LoopState::poll_generation_capture(const Settings& settings) {
    const bool dump_down = settings.record_diagnostics != 0 && capture_key_down();
    const double now = now_seconds();
    // (hands-free: one press, then six captures while playing. Moving and pressing a shortcut at once is hard on a small keyboard)
    constexpr int kSeries = 6;
    constexpr double kFirst = 3.0, kEvery = 4.5;
    if (dump_down && !g_app.dump_was_down) {
        fg_series_left = fg_series_left ? 0 : kSeries;
        fg_series_next = now + kFirst;
        MessageBeep(fg_series_left ? MB_OK : MB_ICONASTERISK);
        logf("frame generation: a series of captures %s", fg_series_left ? "asked for" : "stopped");
    }
    if (fg_series_left && now > fg_series_next + 10.0) fg_series_left = 0;  // (frame generation was off meanwhile)
    if (fg_series_left && now >= fg_series_next && now >= fg_capture_until) {
        fg_capture_from = now + 0.7;
        fg_capture_until = now + 4.0;
        fg_series_next = now + kEvery;
        --fg_series_left;
        logf("frame generation: a capture begins, its frames taken in for it%s (%d to come)", fg_live ? "" : ", nothing shown", fg_series_left);
    }
    g_app.dump_was_down = dump_down;
}

// Whether the frames come with the pictures frame generation makes, looked at in the slots: also while stepped aside, when none is taken in.
void LoopState::poll_generated(const Settings& settings) {
    const double now = now_seconds();
    for (const auto& m : sh.slots)
        if ((m.state == kReady || m.state == kReading) && m.generated > 0 && m.frame_id != fg_made_frame) { fg_made_frame = m.frame_id; fg_made_seen = now; }
    const bool live = frame_generation && settings.show_generated && settings.enabled && now - fg_made_seen < 1.0;
    if (live != fg_live) {
        fg_live = live;
        if (frame_generation)
            logf(live ? "frame generation: its pictures come with the frames - both shown, warped to the newest input"
                      : settings.show_generated ? "frame generation: none of its pictures for a second - stepping aside" : "frame generation: not to be shown (setting) - stepping aside");
        made_used = made_left = 0; made_why = ""; made_told = now;
    }
    if (fg_live && now - made_told >= 10.0) {
        if (made_used + made_left)
            logf("frame generation: its picture shown before %u of the last %u frames%s%s", made_used, made_used + made_left, *made_why ? "; last left out: " : "", made_why);
        made_used = made_left = 0; made_why = ""; made_told = now;
    }
}

// What its picture takes to be shown before this frame. (The HUD is taken out of it and the hands' outline moved by the frame's own.)
bool LoopState::may_show_generated(const IngestedSource& s, const Camera& cam, std::uint64_t frame, bool generic_mask, const Settings& settings) {
    if (!fg_live) return false;
    const char* why = s.generated <= 0 ? "the frame came without one"
                    : !source.valid || frame != shown_frame + 1 ? "not the frame after the last"
                    : cam.reset || cam.position_epoch != source_camera.position_epoch ? "a cut"
                    : cam.estimated ? "the camera is estimated"
                    : !s.has_hudless || !s.has_ui || !settings.use_ui_tags || generic_mask ? "the HUD is not known as a layer"
                    : !s.has_depth || !s.has_motion || !mv_scale.valid ? "no depth or motion"
                    : !(g_app.model.frame_interval() > 0) ? "the frame rate is not known yet" : "";
    if (*why) made_why = why;
    return !*why;
}

void LoopState::show_generated_first(const CameraBasis& before, bool fill) {
    made_before = before;
    made_basis = camera_between(before, source_basis, source.generated_back());
    made_since = now_seconds();
    made_interval = std::min(g_app.model.frame_interval(), 0.1);
    made_index = 0;
    made_fill = fill;
    made_shown = true;
}

void LoopState::step_generated(double now, const Settings& settings) {
    if (!made_shown) return;
    // (each as long as it lies before the next: the first came in at made_since)
    const double back = source.generated_back() - (made_interval > 0 ? (now - made_since) / made_interval : 1.0);  // (how far back is due now)
    if (fg_live && back > 0) {
        int due = made_index;
        while (due + 1 < source.generated && source.generated_back(due + 1) >= back) ++due;
        if (due == made_index) return;
        made_index = due;
        first_eval = true;
        if (renderer.prepare_generated(source, source_camera.clip_to_prev_clip, float(mv_scale.scale(0, source.depth_rect.w)), float(mv_scale.scale(1, source.depth_rect.h)),
                                       source_camera.depth_inverted != 0, made_fill, settings.viewmodel_mask == 2, made_index, true)) {
            made_basis = camera_between(made_before, source_basis, source.generated_back(made_index));
            return;
        }
        made_why = "the next one could not be made ready";
    }
    made_shown = false;  // (the frame itself, from here on)
    first_eval = true;
}

int LoopState::handle_capture_keys(const Settings& settings) {
    // Ctrl+Shift+M marks "it looks bad now" in the log. Both keys (this and Ctrl+Shift+D below) only with
    // "Record detailed diagnostics" ticked: pressed by accident, a capture freezes the game for a second.
    const bool keys_on = settings.record_diagnostics != 0;
    const bool mark_down = keys_on && (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) && (GetAsyncKeyState('M') & 0x8000);
    const int mark = mark_down && !g_app.mark_was_down ? 1 : 0;
    g_app.mark_was_down = mark_down;
    if (mark) logf("MARK (user flagged a bad moment)");
    // Ctrl+Shift+D (development): saves the newest game frame, the warped output, the upscaler's output,
    // depth, motion vectors, the motion analysis and the masks (half-float RGBA, 8-byte header: width,
    // height) to captures\.
    const bool dump_down = keys_on && capture_key_down();
    // The key keeps the current game frame's picture, depth and motion vectors on the GPU (quick), and the
    // next game frame's too; the capture itself is written on the one after, together with the two kept
    // ("prev2_", "prev_"): three consecutive game frames, and their cameras (_cameras.txt). (Reading
    // everything back and writing it stalls the presenter for about a second, so the frame after a capture
    // would be dozens of frames later.)
    auto dump_frame = [&]() {
        DumpFrame d;
        d.frame = shown_frame; d.cam = source_camera; d.s = source; d.mv_valid = mv_scale.valid;
        for (const auto& [f, t] : frame_times) if (f == shown_frame) d.time = t;
        for (int k = 0; k < 2; ++k) d.mv[k] = mv_scale.scale(k, k ? source.depth_rect.h : source.depth_rect.w);
        return d;
    };
    if (fg_capture_from > 0 && now_seconds() >= fg_capture_from) { fg_capture_from = 0; dump_requested = true; }
    const bool dump_now = source.valid && intake.slot < 0;
    if (dump_down && !g_app.dump_was_down && !dump_stage) dump_requested = true;
    if (dump_requested && dump_now) {
        dump_requested = false;
        renderer.stash_source(1, source.has_hudless);
        dump_frames[0] = dump_frame();
        dump_stage = 1; dump_after = shown_frame;
    } else if (dump_stage == 1 && dump_now && shown_frame != dump_after) {
        renderer.stash_source(0, source.has_hudless);
        dump_frames[1] = dump_frame();
        dump_stage = 2; dump_after = shown_frame;
    } else if (dump_stage == 2 && dump_now && shown_frame != dump_after) {
        dump_stage = 0;
        dump_frames[2] = dump_frame();
        static int captures = -1;
        const auto dir = g_app.data_dir / L"captures";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (captures < 0) {  // (continue after the captures already there: a new session used to overwrite them)
            captures = 0;
            for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                const std::wstring name = entry.path().filename().wstring();
                if (name.rfind(L"capture_", 0) == 0) captures = std::max(captures, _wtoi(name.c_str() + 8));
            }
        }
        const int n = ++captures;
        for (const auto& [which, name] : {std::pair{0, L"frame"}, std::pair{1, L"output"}, std::pair{2, L"scene"}, std::pair{3, L"depth"},
                                          std::pair{4, L"motion"}, std::pair{5, L"object"}, std::pair{6, L"mask"}, std::pair{7, L"hudscore"},
                                          std::pair{8, L"world"}, std::pair{10, L"prev_frame"},
                                          std::pair{11, L"prev_depth"}, std::pair{12, L"prev_motion"}, std::pair{14, L"prev_hudless"},
                                          std::pair{15, L"prev2_frame"}, std::pair{16, L"prev2_hudless"}, std::pair{17, L"prev2_depth"},
                                          std::pair{18, L"prev2_motion"}, std::pair{19, L"hudless"},
                                          std::pair{20, L"generated1"}, std::pair{21, L"generated2"}, std::pair{22, L"generated3"},
                                          std::pair{23, L"viewmodel"},
                                          std::pair{26, L"ui"},
                                          std::pair{35, L"share"}}) {
            std::vector<std::uint16_t> px;
            std::uint32_t cw = 0, ch = 0;
            if (which == 2 && !source.has_scene) { logf("capture %d: no upscaler output this frame", n); continue; }
            if (which == 19 && !source.has_hudless) continue;
            if (which == 26 && !source.has_ui) continue;
            if (which >= 20 && which <= 22 && which - 20 >= source.generated) continue;
            if (which == 23 && !source.has_viewmodel) continue;
            if (!renderer.read_back(which, px, cw, ch)) continue;
            const auto path = dir / (L"capture_" + std::to_wstring(n) + L"_" + name + L".f16");
            FILE* f = nullptr;
            if (_wfopen_s(&f, path.c_str(), L"wb") == 0 && f) {
                const std::uint32_t header[2] = {cw, ch};
                std::fwrite(header, sizeof(header), 1, f);
                std::fwrite(px.data(), 2, px.size(), f);
                std::fclose(f);
            }
        }
        // Per frame (prev2, prev, current): the frame, its time, the rectangles of the picture and the depth, the
        // motion vector scale (to uv), depth_inverted, then the projection and the game's reprojection to the
        // previous frame (row vector: prev = clip * M).
        FILE* f = nullptr;
        if (_wfopen_s(&f, (dir / (L"capture_" + std::to_wstring(n) + L"_cameras.txt")).c_str(), L"w") == 0 && f) {
            static const char* const kNames[] = {"prev2", "prev", "current"};
            for (int i = 0; i < 3; ++i) {
                const DumpFrame& d = dump_frames[i];
                std::fprintf(f, "%s frame %llu time %.6f color_rect %u %u %u %u depth_rect %u %u %u %u mv_scale %.9g %.9g %d depth_inverted %u estimated %u hudless %d generated %d per_frame %d\n",
                             kNames[i], static_cast<unsigned long long>(d.frame), d.time, d.s.color_rect.x, d.s.color_rect.y, d.s.color_rect.w,
                             d.s.color_rect.h, d.s.depth_rect.x, d.s.depth_rect.y, d.s.depth_rect.w, d.s.depth_rect.h, d.mv[0], d.mv[1],
                             int(d.mv_valid), d.cam.depth_inverted, d.cam.estimated, int(d.s.has_hudless), d.s.generated, d.s.per_frame);
                std::fprintf(f, "%s view_to_clip", kNames[i]);
                for (float v : d.cam.view_to_clip) std::fprintf(f, " %.9g", v);
                std::fprintf(f, "\n%s clip_to_prev_clip", kNames[i]);
                for (float v : d.cam.clip_to_prev_clip) std::fprintf(f, " %.9g", v);
                // (the engine's camera, and the one the picture was drawn with where the view was turned)
                std::fprintf(f, "\n%s axes", kNames[i]);
                for (const float* v : {d.cam.right, d.cam.up, d.cam.fwd, d.cam.pos}) std::fprintf(f, " %.9g %.9g %.9g", v[0], v[1], v[2]);
                std::fprintf(f, "\n%s gen_index %d %d %d\n", kNames[i], d.s.gen_index[0], d.s.gen_index[1], d.s.gen_index[2]);
            }
            std::fclose(f);
        }
        logf("capture %d saved: game frames %llu (prev2_), %llu (prev_), %llu", n, static_cast<unsigned long long>(dump_frames[0].frame),
             static_cast<unsigned long long>(dump_frames[1].frame), static_cast<unsigned long long>(shown_frame));
        if (fg_capture_until > 0 && !fg_series_left) MessageBeep(MB_ICONASTERISK);  // (the series is done)
        fg_capture_until = 0;
        renderer.release_stash();  // (its copies of the earlier frames: written, not kept in video memory)
    }
    g_app.dump_was_down = dump_down;
    // Ctrl+Shift+F8 (development): starts / stops a sequence recording (see SequenceRecorder). (Not R: AMD's recording key; not P: RE2 pauses.)
    const bool record_down = keys_on && (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) && (GetAsyncKeyState(VK_F8) & 0x8000);
    if (record_down && !g_app.record_was_down) {
        if (!g_rec.busy) {
            wchar_t local[MAX_PATH] = {}, exe[MAX_PATH] = {};
            DWORD len = MAX_PATH;
            const std::wstring game = g_app.game_process && QueryFullProcessImageNameW(g_app.game_process, 0, exe, &len)
                                          ? std::filesystem::path(exe).stem().wstring() : g_app.base_dir.parent_path().filename().wstring();
            std::filesystem::path root = g_app.data_dir / L"recordings";
            if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH)) root = std::filesystem::path(local) / L"FrameWarp" / L"recordings" / game;
            char header[512];
            std::snprintf(header, sizeof(header),
                          "settings follow_share %d share_from_input %d keep_attached %d no_warp_mask %d game_hud_layers %d use_ui_tags %d "
                          "hold_reticles %d measured_orbit %d\n",
                          int(settings.follow_share), int(settings.share_from_input), int(settings.keep_attached), int(settings.no_warp_mask),
                          int(settings.game_hud_layers), int(settings.use_ui_tags), int(settings.hold_reticles), int(measured_orbit()));
            g_rec.start(renderer, root, header);
            logf("sequence recording started: %ls", g_rec.dir.c_str());
        } else if (g_rec.active) {
            g_rec.active = false;
            logf("sequence recording stopped (key): writing it out");
        }
    }
    g_app.record_was_down = record_down;
    if (g_rec.active && now_seconds() - g_rec.started > SequenceRecorder::kRecMaxSeconds) g_rec.active = false;
    return mark;
}

}  // namespace fw::presenter
