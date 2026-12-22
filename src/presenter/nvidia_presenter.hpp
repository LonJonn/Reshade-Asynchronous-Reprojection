#pragma once
// E035: Independent NVIDIA Reflex 2 Frame Warp presenter preparation and submission helpers.
// Keeps NVIDIA-specific hybrid policy, mask/HUD routing, and first-eval module verification
// out of main.cpp's frame loop without virtual interfaces or per-frame heap allocations.
#include "presenter/nvidia_hybrid.hpp"
#include <filesystem>
#include <string>

namespace fw {

// Shared static/mode eligibility predicate for E033/E035 NVIDIA hybrid paths.
// Dynamic per-frame guards (e.g. !frame_generation, game_has_hud_layers) remain at call sites.
struct NvidiaHybridEligibility {
    bool opt_in = false;
    bool own_engine = true;
    bool in_process = false;
    bool split_queues = false;
    bool warp_only = false;
};

inline bool is_nvidia_hybrid_eligible(const NvidiaHybridEligibility& e) {
    return e.opt_in && !e.own_engine && !e.in_process && !e.split_queues && !e.warp_only;
}

// Diagnostic engine label for output CSV / telemetry. Preserves all existing labels verbatim.
inline const char* presenter_engine_label(bool warped, bool own_engine, const HybridDecision& hybrid_decision) {
    if (!warped) return "none";
    if (own_engine) return "xpar";
    if (!hybrid_decision.active) return "latewarp";
    if (hybrid_decision.mask_mode == HybridMaskMode::kExactViewmodel) return "latewarp-hybrid-vm";
    if (hybrid_decision.mask_mode == HybridMaskMode::kTrustedHudOnly) return "latewarp-hybrid-hud";
    return "latewarp-hybrid";
}

struct NvidiaFramePrepInput {
    bool opt_in = false;
    bool own_engine = false;
    bool latewarp_ready = false;
    bool in_process = false;
    bool split_queues = false;
    bool warp_only = false;
    bool frame_generation = false;
    bool trusted_hud_layers = false;
    bool viewmodel_enabled = false;
    bool source_masked = false;
    bool source_ui_from_hudless = false;
    bool module_verified = true;
    int hybrid_ui_premul = -1;  // -1: auto from source_ui_from_hudless; 0: off; 1: on
    ID3D12Resource* exact_viewmodel_mask = nullptr;
    ID3D12Resource* standard_no_warp_mask = nullptr;
    Rect2 color_rect{};
};

struct NvidiaHybridLogState {
    bool last_active = false;
    HybridMaskMode last_mode = HybridMaskMode::kStandard;
};

struct NvidiaFramePrepResult {
    HybridDecision decision{};
    bool hybrid_vm_used = false;
    bool state_changed = false;
};

// Applies NVIDIA-only hybrid policy, premultiplied HUD alpha choice, and exact/HUD-only mask routing
// directly to `inputs` (no texture copies, no allocations).
inline NvidiaFramePrepResult prepare_nvidia_frame(LatewarpInputs& inputs,
                                                  const NvidiaFramePrepInput& in,
                                                  NvidiaHybridLogState& log_state) {
    NvidiaFramePrepResult out{};
    if (!in.opt_in || in.own_engine) return out;

    HybridPolicyInput hpi{};
    hpi.opt_in = true;
    hpi.own_engine = in.own_engine;
    hpi.latewarp_ready = in.latewarp_ready;
    hpi.in_process = in.in_process;
    hpi.split_queues = in.split_queues;
    hpi.warp_only = in.warp_only;
    hpi.frame_generation = in.frame_generation;
    hpi.trusted_hud_layers = in.trusted_hud_layers;
    hpi.viewmodel_enabled = in.viewmodel_enabled;
    hpi.has_exact_viewmodel = in.exact_viewmodel_mask != nullptr;
    hpi.has_standard_mask = in.source_masked && in.standard_no_warp_mask != nullptr;
    hpi.module_verified = in.module_verified;

    out.decision = decide_nvidia_hybrid(hpi);
    if (out.decision.active != log_state.last_active || out.decision.mask_mode != log_state.last_mode) {
        out.state_changed = true;
        log_state.last_active = out.decision.active;
        log_state.last_mode = out.decision.mask_mode;
    }
    if (out.decision.active) {
        inputs.ui_premultiplied = in.hybrid_ui_premul >= 0 ? (in.hybrid_ui_premul != 0) : in.source_ui_from_hudless;
        if (out.decision.mask_mode == HybridMaskMode::kExactViewmodel) {
            inputs.no_warp_mask = in.exact_viewmodel_mask;
            inputs.mask_rect = in.color_rect;
            out.hybrid_vm_used = true;
        } else if (out.decision.mask_mode == HybridMaskMode::kTrustedHudOnly) {
            inputs.no_warp_mask = nullptr;
        }
    }
    return out;
}

struct NvidiaSubmitInput {
    ID3D12GraphicsCommandList* list = nullptr;
    const LatewarpInputs* inputs = nullptr;
    bool first_eval = false;
    Latewarp12::Mat4 target_view{};
    Latewarp12::Mat4 source_view{};
    Latewarp12::Mat4 projection{};
    bool verify_module = false;
    bool module_logged = false;
    const ModuleExpectation* module_expect = nullptr;
    const std::filesystem::path* presenter_dir = nullptr;
};

struct NvidiaSubmitResult {
    bool warped = false;
    bool eval_ok = false;
    bool module_inspected = false;
    bool module_logged = false;
    bool module_rejected = false;
    LatewarpModuleInfo module_info{};
    std::string reject_reason;
};

// Evaluates NVIDIA Latewarp and performs one-time first-loaded-module verification/rejection.
// Template callables avoid virtual dispatch while allowing pure CPU unit tests without D3D12.
template <typename EvalFn, typename InspectFn>
inline NvidiaSubmitResult submit_nvidia_frame_with(const NvidiaSubmitInput& in,
                                                   EvalFn&& eval_fn,
                                                   InspectFn&& inspect_fn) {
    NvidiaSubmitResult out{};
    out.module_logged = in.module_logged;
    if (!in.inputs) return out;

    // Preserve target_view then source_view matrix order required by Latewarp12::evaluate.
    out.eval_ok = eval_fn(in.list, *in.inputs, in.first_eval, in.target_view, in.source_view, in.projection);
    out.warped = out.eval_ok;

    if (!in.module_logged) {
        out.module_inspected = true;
        out.module_info = inspect_fn();
        if (out.module_info.loaded || out.eval_ok) out.module_logged = true;
        if (in.verify_module && in.module_expect) {
            const auto chk = verify_latewarp_module(out.module_info, *in.module_expect, true);
            if (!chk.ok) {
                const bool shadowed = in.presenter_dir &&
                    is_shadowed_by_adjacent_dll(out.module_info, *in.presenter_dir, in.module_expect->expected_dll);
                out.module_rejected = true;
                out.reject_reason = (shadowed ? "shadowed by presenter-adjacent nvngx_latewarp.dll: " : "") + chk.reason;
                out.warped = false;
            }
        }
    }
    return out;
}

inline NvidiaSubmitResult submit_nvidia_frame(Latewarp12& latewarp, const NvidiaSubmitInput& in) {
    return submit_nvidia_frame_with(
        in,
        [&](ID3D12GraphicsCommandList* list, const LatewarpInputs& inputs, bool first_eval,
            const Latewarp12::Mat4& target_view, const Latewarp12::Mat4& source_view,
            const Latewarp12::Mat4& projection) {
            return latewarp.evaluate(list, inputs, first_eval, target_view, source_view, projection);
        },
        []() { return Latewarp12::inspect_loaded_module(); });
}

}  // namespace fw
