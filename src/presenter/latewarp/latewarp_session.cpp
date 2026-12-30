#include "presenter/app/loop_state.hpp"
#include "shared/camera_motion.hpp"

namespace fw::presenter {

void LatewarpSession::initialize(Renderer& renderer) {
    {
        std::filesystem::path env_dir;
        {
            wchar_t dir_buf[MAX_PATH * 4]{};
            const DWORD n = GetEnvironmentVariableW(L"FW_LATEWARP_DIR", dir_buf, static_cast<DWORD>(std::size(dir_buf)));
            if (n > 0 && n < std::size(dir_buf)) env_dir = std::filesystem::path(dir_buf);
        }
        char sha_buf[128]{};
        const DWORD n = GetEnvironmentVariableA("FW_LATEWARP_EXPECT_SHA256", sha_buf, static_cast<DWORD>(std::size(sha_buf)));
        const LatewarpChoice choice = choose_latewarp(env_dir, g_app.base_dir,
                                                      (n > 0 && n < std::size(sha_buf)) ? std::string(sha_buf) : std::string(kLatewarp310_7Sha256),
                                                      inspect_latewarp_file);
        hybrid_expect = choice.expect;
        logf("E033 NVIDIA hybrid: always on (dir=%s, source=%s, strict=1)", choice.dir.u8string().c_str(), choice.source);
        std::string line;
        if (!choice.check.ok) {
            line = latewarp_state.unavailable("no verified 310.7 runtime: " + choice.check.reason, false);
        } else {
            logf("E033 NVIDIA hybrid: pre-flight 310.7 verified on disk (path=%s, version=%s, sha256=%s)",
                 choice.info.path.u8string().c_str(), choice.info.version_string.c_str(), choice.info.sha256.c_str());
            if (!latewarp.initialize(renderer.device(), choice.dir, g_app.data_dir / L"logs")) {
                line = latewarp_state.unavailable(latewarp.status(), true);
            } else if (const auto& mi = latewarp.module_info(); mi.loaded) {
                logf("latewarp ready (loaded=%s, version=%s, sha256=%s, count=%u)",
                     mi.path.u8string().c_str(), mi.version_string.c_str(), mi.sha256.c_str(), mi.module_count);
                hybrid_module_logged = true;
                if (const auto chk = verify_latewarp_module(mi, hybrid_expect, true); !chk.ok) {
                    const bool shadowed = is_shadowed_by_adjacent_dll(mi, g_app.base_dir, hybrid_expect.expected_dll);
                    line = latewarp_state.unavailable((shadowed ? "shadowed by presenter-adjacent nvngx_latewarp.dll: " : "") + chk.reason, true);
                }
            } else {
                logf("latewarp ready (dir=%s; runtime loads on first evaluation)", latewarp.feature_dir().u8string().c_str());
            }
        }
        if (!line.empty()) logf("%s", line.c_str());
    }
}

// zoom_held (E137): the picture stays up, cropped and unwarped, while Latewarp fails - aside, the game's wide picture would jump in.
bool LoopState::service_latewarp(bool zoom_held) {
    // Latewarp given up on: let go of here, where no command list is open, once the GPU is past it.
    if (session.latewarp_state.pending_release() != LatewarpState::kKeep && now_seconds() >= session.latewarp_release_next) {
        exit_if_device_lost();
        if (renderer.wait_idle()) {
            if (session.latewarp_state.pending_release() == LatewarpState::kShutdown) session.latewarp.shutdown();
            else session.latewarp.release_feature();
            session.latewarp_state.released();
        } else {
            session.latewarp_release_next = now_seconds() + 1.0;  // (work still running after 2 s: later)
        }
    }
    if (session.latewarp_state.begin_try(now_seconds()) && !zoom_held) source.valid = false;  // (tried on a new game frame, not the one shown last)
    const bool latewarp_aside = session.latewarp_state.aside() && !(zoom_held && session.latewarp_state.state() == LatewarpState::kFailed);
    sh.presenter.latewarp = session.latewarp_state.ready() ? 2u : 1u;
    if (!session.latewarp_state.ready() && now_seconds() - session.latewarp_told >= 0.5) {  // (aside, nothing below the pause runs: said here)
        session.latewarp_told = now_seconds();
        exit_if_device_lost();
        set_status("%s", session.latewarp_state.panel_text(now_seconds()).c_str());
        sh.presenter.heartbeat_qpc = qpc_now();
    }
    return latewarp_aside;
}

WarpResult LoopState::evaluate_latewarp(ID3D12GraphicsCommandList* list, const Settings& settings, const Prediction& p, double now) {
    WarpResult result;
    auto& [warped, hybrid_decision, hybrid_vm_used] = result;
    const Vec3 origin = source_basis.pos;
    Mat4 projection;
    std::memcpy(projection.data(), source_camera.view_to_clip, sizeof(projection));
    auto inputs = renderer.latewarp_inputs(source, settings.use_ui_tags != 0);
    inputs.depth_inverted = source_camera.depth_inverted != 0;
    if (source_masked) {
        inputs.no_warp_mask = renderer.no_warp_mask();
        inputs.mask_rect = source.color_rect;
    }
    const double z_sign = view_z_sign(source_camera.view_to_clip);
    const NvidiaFramePrepResult prep = prepare_nvidia_frame(
        inputs,
        NvidiaFramePrepInput{
            frame_generation,
            source.has_hudless && source.has_ui && settings.use_ui_tags != 0,
            settings.viewmodel_mask != 0 || hands_by_layer(settings),
            source_masked,
            source.ui_from_hudless,
            renderer.viewmodel_cover_mask(source),
            source_masked ? renderer.no_warp_mask() : nullptr,
            source.color_rect,
            settings.hands_by_motion == 1,
        },
        session.hybrid_log_state);
    hybrid_decision = prep.decision;
    hybrid_vm_used = prep.hybrid_vm_used;
    const bool filled = (hybrid_vm_used || renderer.filled_whole()) && renderer.use_filled(source, inputs);  // (Settings::fill_behind: this frame's, filled when it was taken in)
    if (settings.carry_objects && source_frame == objects_frame)  // (E077: what moves by itself, where it is at this refresh)
        renderer.carry_objects(inputs, object_clock.at(planned_camera_t, source_time, objects_interval));
    if (prep.state_changed) {
        logf("E033 NVIDIA hybrid state: active=%d, mode=%s", int(hybrid_decision.active), hybrid_decision.reason);
    }
    const NvidiaSubmitResult sub = submit_nvidia_frame(
        session.latewarp,
        NvidiaSubmitInput{
            list,
            &inputs,
            first_eval,
            view_matrix(p.camera, origin, z_sign),
            view_matrix(source_basis, origin, z_sign),
            projection,
            session.hybrid_module_logged,
            &session.hybrid_expect,
            &g_app.base_dir,
        });
    warped = sub.warped;
    session.hybrid_module_logged = sub.module_logged;
    if (sub.module_inspected && sub.module_logged) {
        const auto& mi = sub.module_info;
        logf("latewarp loaded module: loaded=%d path=%s version=%s sha256=%s count=%u (eval_ok=%d)",
             int(mi.loaded), mi.path.u8string().c_str(), mi.version_string.c_str(), mi.sha256.c_str(),
             mi.module_count, int(sub.eval_ok));
    }
    if (sub.module_rejected) {
        // (marked only: the command list that used it is still open - let go of at the top of the loop)
        const std::string line = session.latewarp_state.unavailable(sub.reject_reason, true);
        if (!line.empty()) logf("%s", line.c_str());
    } else if (sub.evaluated) {
        const std::string line = session.latewarp_state.evaluated(sub.eval_ok, session.latewarp.status(), now);
        if (!line.empty()) logf("%s", line.c_str());
    }
    if (warped && filled && settings.edge_memory && !not_in_play() && !sh.overlay_open && memory_guard.level == 0 &&
        now - source_time <= .25 && renderer.edges_allocated()) {
        const auto target = m4_from(view_matrix(p.camera, origin, z_sign).data());
        const auto current = m4_from(view_matrix(source_basis, origin, z_sign).data());
        const auto proj = m4_from(projection.data());
        M4 inv_target{}, inv_proj{};
        if (invert(target, inv_target) && invert(proj, inv_proj)) {
            Mat4 to_current{};
            for (int i = 0; i < 4; ++i) {
                const auto row = mul(mul(mul(inv_proj[i], inv_target), current), proj);
                for (int j = 0; j < 4; ++j) to_current[4*i+j] = float(row[j]);
            }
            renderer.draw_edges(to_current.data());
        }
    }
    if (warped && hybrid_vm_used) ++session.hybrid_vm_warps_total;
    if (warped) first_eval = false;
    if (warped && settings.show_mask && inputs.no_warp_mask) renderer.tint_mask();
    return result;
}

}  // namespace fw::presenter
