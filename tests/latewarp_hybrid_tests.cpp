// Pure CPU unit tests for E033/E035 NVIDIA hybrid runtime verification, presenter preparation/submission, and routing safeguards.
#include "presenter/nvidia_hybrid.hpp"
#include "presenter/nvidia_presenter.hpp"
#include "shared/dev_keys.hpp"
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

namespace {
using namespace fw;

int g_failures = 0;
#define EXPECT(cond, ...)                                                                         \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            ++g_failures;                                                                         \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                                      \
            std::printf(__VA_ARGS__);                                                             \
            std::printf("\n");                                                                    \
        }                                                                                         \
    } while (0)

}  // namespace

int main() {
    // 1. SHA-256 NIST test vectors.
    {
        std::string h_empty, h_abc;
        EXPECT(sha256_bytes("", 0, h_empty), "sha256 empty succeeded");
        EXPECT(h_empty == "E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855",
               "sha256 empty digest mismatch: %s", h_empty.c_str());
        EXPECT(sha256_bytes("abc", 3, h_abc), "sha256 abc succeeded");
        EXPECT(h_abc == "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD",
               "sha256 abc digest mismatch: %s", h_abc.c_str());
    }

    // 2. sha256_file on a temporary scratch file.
    {
        const auto tmp = std::filesystem::temp_directory_path() / L"fw_e033_sha_test.bin";
        {
            std::ofstream out(tmp, std::ios::binary);
            out.write("abc", 3);
        }
        std::string h_file;
        EXPECT(sha256_file(tmp, h_file), "sha256_file succeeded");
        EXPECT(h_file == "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD",
               "sha256_file digest mismatch: %s", h_file.c_str());
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }

    // 3. Module verification catches silent 310.2, wrong SHA-256, ambiguous modules, and unloaded DLL.
    {
        const auto tmp = std::filesystem::temp_directory_path() / L"fw_e033_fake_310_7.dll";
        {
            std::ofstream out(tmp, std::ios::binary);
            out << "stub";
        }
        ModuleExpectation exp{};
        exp.expected_dll = tmp;
        exp.min_major = 310;
        exp.min_minor = 7;
        exp.expected_sha256 = kLatewarp310_7Sha256;

        LatewarpModuleInfo good{};
        good.loaded = true;
        good.module_count = 1;
        good.path = tmp;
        good.version = {310, 7, 0, 0};
        good.version_string = "310.7.0.0";
        good.sha256 = kLatewarp310_7Sha256;
        EXPECT(verify_latewarp_module(good, exp, true).ok, "exact 310.7 passes verification");

        // Case-insensitive SHA-256 accepted.
        LatewarpModuleInfo lower = good;
        lower.sha256 = "4cd075c1602458f731480db39c8c84965fb15c36e77c5ecc3304a6c199a893d2";
        EXPECT(verify_latewarp_module(lower, exp, true).ok, "lowercase 310.7 hash passes");

        // Silent 310.2 rejected.
        LatewarpModuleInfo v310_2 = good;
        v310_2.version = {310, 2, 0, 0};
        v310_2.version_string = "310.2.0.0";
        EXPECT(!verify_latewarp_module(v310_2, exp, true).ok, "310.2 rejected when 310.7 required");

        // Wrong SHA-256 rejected.
        LatewarpModuleInfo bad_hash = good;
        bad_hash.sha256 = "0000000000000000000000000000000000000000000000000000000000000000";
        EXPECT(!verify_latewarp_module(bad_hash, exp, true).ok, "wrong SHA-256 rejected");

        // Ambiguous duplicate modules rejected.
        LatewarpModuleInfo dup = good;
        dup.module_count = 2;
        EXPECT(!verify_latewarp_module(dup, exp, true).ok, "duplicate loaded nvngx_latewarp.dll rejected");

        // Unloaded module rejected when required.
        LatewarpModuleInfo none{};
        EXPECT(!verify_latewarp_module(none, exp, true).ok, "unloaded module rejected when required");
        EXPECT(verify_latewarp_module(none, exp, false).ok, "unloaded module allowed when not required");

        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }

    // 4. Hybrid routing policy preserves E030 XPAR default, standard Latewarp, single-queue safety, and safe fallback.
    {
        HybridPolicyInput base{};
        base.opt_in = false;
        base.own_engine = false;
        base.latewarp_ready = true;
        base.trusted_hud_layers = true;
        base.viewmodel_enabled = true;
        base.has_exact_viewmodel = true;
        auto d = decide_nvidia_hybrid(base);
        EXPECT(!d.active && !d.force_xpar_fallback && d.mask_mode == HybridMaskMode::kStandard,
               "opt-in off preserves standard path");

        // XPAR default remains untouched even when opt-in is set.
        HybridPolicyInput xpar = base;
        xpar.opt_in = true;
        xpar.own_engine = true;
        d = decide_nvidia_hybrid(xpar);
        EXPECT(!d.active && !d.force_xpar_fallback && d.mask_mode == HybridMaskMode::kStandard,
               "XPAR default preserved when warp_engine==1");

        // Opt-in + Latewarp + trusted HUD + exact viewmodel routes kExactViewmodel and skips generic mask.
        HybridPolicyInput exact = base;
        exact.opt_in = true;
        exact.own_engine = false;
        d = decide_nvidia_hybrid(exact);
        EXPECT(d.active && !d.force_xpar_fallback && d.skip_generic_mask_build &&
                   d.mask_mode == HybridMaskMode::kExactViewmodel,
               "hybrid routes exact viewmodel mask with trusted HUD");

        // Trusted HUD without weapon out -> kTrustedHudOnly (null mask, HUD once).
        HybridPolicyInput hud_only = exact;
        hud_only.has_exact_viewmodel = false;
        d = decide_nvidia_hybrid(hud_only);
        EXPECT(d.active && d.skip_generic_mask_build && d.mask_mode == HybridMaskMode::kTrustedHudOnly,
               "trusted HUD without weapon uses kTrustedHudOnly");

        // Missing trusted HUD -> falls back to standard mask without double-masking.
        HybridPolicyInput no_hud = exact;
        no_hud.trusted_hud_layers = false;
        no_hud.has_standard_mask = true;
        d = decide_nvidia_hybrid(no_hud);
        EXPECT(d.active && !d.skip_generic_mask_build && d.mask_mode == HybridMaskMode::kFallbackStandardMask,
               "missing trusted HUD falls back to standard mask");

        // Unsafe states (split queues, in-process, warp_only, frame generation) disable hybrid safely.
        for (int s = 0; s < 4; ++s) {
            HybridPolicyInput unsafe = exact;
            if (s == 0) unsafe.split_queues = true;
            if (s == 1) unsafe.in_process = true;
            if (s == 2) unsafe.warp_only = true;
            if (s == 3) unsafe.frame_generation = true;
            d = decide_nvidia_hybrid(unsafe);
            EXPECT(!d.active && d.mask_mode == HybridMaskMode::kStandard, "unsafe state %d disables hybrid", s);
        }

        // Failed strict module verification forces XPAR fallback (no silent 310.2).
        HybridPolicyInput bad_mod = exact;
        bad_mod.module_verified = false;
        d = decide_nvidia_hybrid(bad_mod);
        EXPECT(!d.active && d.force_xpar_fallback, "failed module verification forces XPAR fallback");
    }

    // 5. Explorer-safe single-digit dev keys reject arbitrary strings and survive Explorer forwarding.
    {
        const DevKey* hybrid_key = nullptr;
        const DevKey* premul_key = nullptr;
        for (const auto& k : kDevKeys) {
            if (std::strcmp(k.ini, "NvidiaHybrid") == 0) hybrid_key = &k;
            if (std::strcmp(k.ini, "NvidiaHybridUiPremul") == 0) premul_key = &k;
        }
        EXPECT(hybrid_key != nullptr && std::strcmp(hybrid_key->env, "FW_NVIDIA_HYBRID") == 0,
               "NvidiaHybrid present in kDevKeys");
        EXPECT(premul_key != nullptr && std::strcmp(premul_key->env, "FW_NVIDIA_HYBRID_UI_PREMUL") == 0,
               "NvidiaHybridUiPremul present in kDevKeys");
        if (hybrid_key) {
            EXPECT(dev_key_value(*hybrid_key, '1') == '1', "NvidiaHybrid accepts 1");
            EXPECT(dev_key_value(*hybrid_key, '0') == 0, "NvidiaHybrid treats 0 as unset");
            EXPECT(dev_key_value(*hybrid_key, '2') == 0 && dev_key_value(*hybrid_key, '"') == 0,
                   "NvidiaHybrid rejects arbitrary chars");
        }
        if (premul_key) {
            EXPECT(dev_key_value(*premul_key, '0') == '0' && dev_key_value(*premul_key, '1') == '1',
                   "NvidiaHybridUiPremul accepts 0 and 1");
            EXPECT(dev_key_value(*premul_key, '2') == 0 && dev_key_value(*premul_key, ';') == 0,
                   "NvidiaHybridUiPremul rejects arbitrary chars");
        }
    }

    // 6. Bounded permanent 310.7 directory discovery and presenter-adjacent 310.2 shadowing detection.
    {
        const auto root = std::filesystem::temp_directory_path() / L"fw_e033_layout_test";
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        const auto pres_dir = root / L"Games" / L"Anomaly" / L"bin" / L"FrameWarp";
        const auto dir_310_7 = root / L"Data" / L"dependencies" / L"latewarp" / L"310.7";
        std::filesystem::create_directories(pres_dir, ec);
        std::filesystem::create_directories(dir_310_7, ec);
        {
            std::ofstream f1(pres_dir / L"nvngx_latewarp.dll", std::ios::binary);
            f1 << "310.2";
            std::ofstream f2(dir_310_7 / L"nvngx_latewarp.dll", std::ios::binary);
            f2 << "310.7";
        }
        const auto found = find_permanent_latewarp_310_7_dir(pres_dir);
        EXPECT(!found.empty() && std::filesystem::equivalent(found, dir_310_7, ec),
               "find_permanent_latewarp_310_7_dir resolves Lab 310.7 from Games/Anomaly/bin/FrameWarp");

        LatewarpModuleInfo shadowed_info{};
        shadowed_info.loaded = true;
        shadowed_info.module_count = 1;
        shadowed_info.path = pres_dir / L"nvngx_latewarp.dll";
        EXPECT(is_shadowed_by_adjacent_dll(shadowed_info, pres_dir, dir_310_7 / L"nvngx_latewarp.dll"),
               "detects shadowing by presenter-adjacent 310.2 DLL");

        LatewarpModuleInfo expected_info = shadowed_info;
        expected_info.path = dir_310_7 / L"nvngx_latewarp.dll";
        EXPECT(!is_shadowed_by_adjacent_dll(expected_info, pres_dir, dir_310_7 / L"nvngx_latewarp.dll"),
               "does not flag expected 310.7 DLL as shadowed");

        std::filesystem::remove_all(root, ec);
    }

    // 7. E035 shared static hybrid eligibility predicate.
    {
        NvidiaHybridEligibility e{};
        e.opt_in = true;
        e.own_engine = false;
        e.in_process = false;
        e.split_queues = false;
        e.warp_only = false;
        EXPECT(is_nvidia_hybrid_eligible(e), "eligible when opt-in single-queue out-of-process Latewarp");
        { auto x = e; x.opt_in = false; EXPECT(!is_nvidia_hybrid_eligible(x), "opt-in off ineligible"); }
        { auto x = e; x.own_engine = true; EXPECT(!is_nvidia_hybrid_eligible(x), "own_engine ineligible"); }
        { auto x = e; x.in_process = true; EXPECT(!is_nvidia_hybrid_eligible(x), "in_process ineligible"); }
        { auto x = e; x.split_queues = true; EXPECT(!is_nvidia_hybrid_eligible(x), "split_queues ineligible"); }
        { auto x = e; x.warp_only = true; EXPECT(!is_nvidia_hybrid_eligible(x), "warp_only ineligible"); }
    }

    // 8. E035 NVIDIA frame preparation: no coverage, HUD-only, exact mask, fallback mask, unsupported, premul HUD.
    {
        auto* const kStdMask = reinterpret_cast<ID3D12Resource*>(static_cast<std::uintptr_t>(0x1000));
        auto* const kVmMask = reinterpret_cast<ID3D12Resource*>(static_cast<std::uintptr_t>(0x2000));
        const Rect2 kColorRect{4, 8, 3440, 1440};

        NvidiaFramePrepInput base{};
        base.opt_in = true;
        base.own_engine = false;
        base.latewarp_ready = true;
        base.trusted_hud_layers = true;
        base.viewmodel_enabled = true;
        base.source_masked = true;
        base.source_ui_from_hudless = true;
        base.module_verified = true;
        base.hybrid_ui_premul = -1;
        base.exact_viewmodel_mask = kVmMask;
        base.standard_no_warp_mask = kStdMask;
        base.color_rect = kColorRect;

        // Exact viewmodel coverage overrides no_warp_mask + mask_rect and enables auto premul from source.
        {
            LatewarpInputs inputs{};
            inputs.no_warp_mask = kStdMask;
            NvidiaHybridLogState log_state{};
            const auto r = prepare_nvidia_frame(inputs, base, log_state);
            EXPECT(r.decision.active && r.decision.mask_mode == HybridMaskMode::kExactViewmodel,
                   "prep exact: kExactViewmodel active");
            EXPECT(r.hybrid_vm_used && r.state_changed, "prep exact: vm used and state_changed");
            EXPECT(inputs.no_warp_mask == kVmMask, "prep exact: overrides no_warp_mask with exact viewmodel mask");
            EXPECT(inputs.mask_rect.x == kColorRect.x && inputs.mask_rect.y == kColorRect.y &&
                       inputs.mask_rect.w == kColorRect.w && inputs.mask_rect.h == kColorRect.h,
                   "prep exact: preserves source color_rect as mask_rect");
            EXPECT(inputs.ui_premultiplied, "prep exact: auto premul follows source_ui_from_hudless=true");

            // Repeated identical frame does not re-trigger state_changed.
            const auto r2 = prepare_nvidia_frame(inputs, base, log_state);
            EXPECT(!r2.state_changed, "prep exact: steady state does not re-log");
        }

        // HUD-only (no viewmodel coverage): clears standard mask to null and respects explicit premul override 0.
        {
            LatewarpInputs inputs{};
            inputs.no_warp_mask = kStdMask;
            inputs.ui_premultiplied = true;
            NvidiaFramePrepInput hud_only = base;
            hud_only.exact_viewmodel_mask = nullptr;
            hud_only.hybrid_ui_premul = 0;
            NvidiaHybridLogState log_state{};
            const auto r = prepare_nvidia_frame(inputs, hud_only, log_state);
            EXPECT(r.decision.active && r.decision.mask_mode == HybridMaskMode::kTrustedHudOnly,
                   "prep hud-only: kTrustedHudOnly active");
            EXPECT(!r.hybrid_vm_used && inputs.no_warp_mask == nullptr, "prep hud-only: clears no_warp_mask to null");
            EXPECT(!inputs.ui_premultiplied, "prep hud-only: explicit hybrid_ui_premul=0 overrides auto");
        }

        // No coverage (no trusted HUD, no standard mask): keeps no_warp_mask null and applies explicit premul=1.
        {
            LatewarpInputs inputs{};
            NvidiaFramePrepInput no_cov = base;
            no_cov.trusted_hud_layers = false;
            no_cov.source_masked = false;
            no_cov.source_ui_from_hudless = false;
            no_cov.exact_viewmodel_mask = nullptr;
            no_cov.standard_no_warp_mask = nullptr;
            no_cov.hybrid_ui_premul = 1;
            NvidiaHybridLogState log_state{};
            const auto r = prepare_nvidia_frame(inputs, no_cov, log_state);
            EXPECT(r.decision.active && r.decision.mask_mode == HybridMaskMode::kStandard,
                   "prep no-coverage: active with kStandard");
            EXPECT(!r.hybrid_vm_used && inputs.no_warp_mask == nullptr, "prep no-coverage: no_warp_mask remains null");
            EXPECT(inputs.ui_premultiplied, "prep no-coverage: explicit hybrid_ui_premul=1 applied");
        }

        // Unsupported mode (e.g. split queues / frame generation / in-process / warp_only / latewarp not ready):
        // leaves inputs untouched and hybrid inactive.
        for (int s = 0; s < 5; ++s) {
            LatewarpInputs inputs{};
            inputs.no_warp_mask = kStdMask;
            inputs.ui_premultiplied = false;
            NvidiaFramePrepInput unsup = base;
            if (s == 0) unsup.split_queues = true;
            if (s == 1) unsup.frame_generation = true;
            if (s == 2) unsup.in_process = true;
            if (s == 3) unsup.warp_only = true;
            if (s == 4) unsup.latewarp_ready = false;
            NvidiaHybridLogState log_state{};
            const auto r = prepare_nvidia_frame(inputs, unsup, log_state);
            EXPECT(!r.decision.active && !r.hybrid_vm_used && inputs.no_warp_mask == kStdMask && !inputs.ui_premultiplied,
                   "prep unsupported %d leaves inputs untouched", s);
        }
    }

    // 9. E035 NVIDIA submission: matrix order, first loaded-module verification, steady state, and module failure/shadowing.
    {
        const auto root = std::filesystem::temp_directory_path() / L"fw_e035_submit_test";
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        const auto pres_dir = root / L"FrameWarp";
        const auto dir_310_7 = root / L"310.7";
        std::filesystem::create_directories(pres_dir, ec);
        std::filesystem::create_directories(dir_310_7, ec);
        const auto dll_310_7 = dir_310_7 / L"nvngx_latewarp.dll";
        const auto dll_adj = pres_dir / L"nvngx_latewarp.dll";
        { std::ofstream f(dll_310_7, std::ios::binary); f << "310.7"; }
        { std::ofstream f(dll_adj, std::ios::binary); f << "310.2"; }

        ModuleExpectation exp{};
        exp.expected_dll = dll_310_7;
        exp.min_major = 310;
        exp.min_minor = 7;
        exp.expected_sha256 = kLatewarp310_7Sha256;

        LatewarpInputs inputs{};
        inputs.color_rect = {0, 0, 2560, 1440};
        Latewarp12::Mat4 target_m{}; target_m[0] = 11.0f; target_m[15] = 1.0f;
        Latewarp12::Mat4 source_m{}; source_m[0] = 22.0f; source_m[15] = 1.0f;
        Latewarp12::Mat4 proj_m{}; proj_m[0] = 33.0f; proj_m[15] = 1.0f;

        NvidiaSubmitInput sub_in{};
        sub_in.inputs = &inputs;
        sub_in.first_eval = true;
        sub_in.target_view = target_m;
        sub_in.source_view = source_m;
        sub_in.projection = proj_m;
        sub_in.verify_module = true;
        sub_in.module_logged = false;
        sub_in.module_expect = &exp;
        sub_in.presenter_dir = &pres_dir;

        // Verified 310.7 module succeeds and preserves target_view then source_view order.
        {
            bool order_ok = false;
            bool first_eval_seen = false;
            int inspect_calls = 0;
            const auto res = submit_nvidia_frame_with(
                sub_in,
                [&](ID3D12GraphicsCommandList*, const LatewarpInputs& got_in, bool got_first,
                    const Latewarp12::Mat4& got_target, const Latewarp12::Mat4& got_source,
                    const Latewarp12::Mat4& got_proj) {
                    order_ok = (&got_in == &inputs) && got_target[0] == 11.0f && got_source[0] == 22.0f && got_proj[0] == 33.0f;
                    first_eval_seen = got_first;
                    return true;
                },
                [&]() {
                    ++inspect_calls;
                    LatewarpModuleInfo mi{};
                    mi.loaded = true;
                    mi.module_count = 1;
                    mi.path = dll_310_7;
                    mi.version = {310, 7, 0, 0};
                    mi.version_string = "310.7.0.0";
                    mi.sha256 = kLatewarp310_7Sha256;
                    return mi;
                });
            EXPECT(order_ok && first_eval_seen, "submit preserves target then source_basis matrix order and inputs ref");
            EXPECT(res.warped && res.eval_ok && res.module_inspected && res.module_logged && !res.module_rejected,
                   "submit accepts verified 310.7 module");
            EXPECT(inspect_calls == 1, "submit inspects loaded module once on first eval");

            // Steady-state frame with module_logged=true skips inspection.
            NvidiaSubmitInput steady = sub_in;
            steady.first_eval = false;
            steady.module_logged = res.module_logged;
            const auto res2 = submit_nvidia_frame_with(
                steady,
                [](ID3D12GraphicsCommandList*, const LatewarpInputs&, bool,
                   const Latewarp12::Mat4&, const Latewarp12::Mat4&, const Latewarp12::Mat4&) { return true; },
                [&]() { ++inspect_calls; return LatewarpModuleInfo{}; });
            EXPECT(res2.warped && !res2.module_inspected && res2.module_logged && !res2.module_rejected && inspect_calls == 1,
                   "submit skips module inspection once logged");
        }

        // Shadowed 310.2 module failure discards frame (warped=false) and reports shadowed reason for XPAR fallback.
        {
            const auto res = submit_nvidia_frame_with(
                sub_in,
                [](ID3D12GraphicsCommandList*, const LatewarpInputs&, bool,
                   const Latewarp12::Mat4&, const Latewarp12::Mat4&, const Latewarp12::Mat4&) { return true; },
                [&]() {
                    LatewarpModuleInfo mi{};
                    mi.loaded = true;
                    mi.module_count = 1;
                    mi.path = dll_adj;
                    mi.version = {310, 2, 0, 0};
                    mi.version_string = "310.2.0.0";
                    mi.sha256 = "0000000000000000000000000000000000000000000000000000000000000000";
                    return mi;
                });
            EXPECT(res.eval_ok && !res.warped && res.module_inspected && res.module_logged && res.module_rejected,
                   "submit discards frame and flags module_rejected on shadowed 310.2");
            EXPECT(res.reject_reason.find("shadowed by presenter-adjacent nvngx_latewarp.dll: ") == 0,
                   "submit includes adjacent-DLL shadowing prefix: %s", res.reject_reason.c_str());
        }

        // Eval failure with unloaded module keeps module_logged=false and still rejects under strict verify.
        {
            const auto res = submit_nvidia_frame_with(
                sub_in,
                [](ID3D12GraphicsCommandList*, const LatewarpInputs&, bool,
                   const Latewarp12::Mat4&, const Latewarp12::Mat4&, const Latewarp12::Mat4&) { return false; },
                []() { return LatewarpModuleInfo{}; });
            EXPECT(!res.eval_ok && !res.warped && res.module_inspected && !res.module_logged && res.module_rejected,
                   "submit handles eval failure + unloaded module safely");
        }

        std::filesystem::remove_all(root, ec);
    }

    // 10. E035 diagnostic engine labels preserved verbatim.
    {
        HybridDecision off{};
        HybridDecision exact{true, false, true, HybridMaskMode::kExactViewmodel, "exact"};
        HybridDecision hud{true, false, true, HybridMaskMode::kTrustedHudOnly, "hud"};
        HybridDecision fallback{true, false, false, HybridMaskMode::kFallbackStandardMask, "fallback"};
        EXPECT(std::strcmp(presenter_engine_label(false, false, exact), "none") == 0, "label none");
        EXPECT(std::strcmp(presenter_engine_label(true, true, off), "xpar") == 0, "label xpar");
        EXPECT(std::strcmp(presenter_engine_label(true, false, off), "latewarp") == 0, "label latewarp");
        EXPECT(std::strcmp(presenter_engine_label(true, false, exact), "latewarp-hybrid-vm") == 0, "label latewarp-hybrid-vm");
        EXPECT(std::strcmp(presenter_engine_label(true, false, hud), "latewarp-hybrid-hud") == 0, "label latewarp-hybrid-hud");
        EXPECT(std::strcmp(presenter_engine_label(true, false, fallback), "latewarp-hybrid") == 0, "label latewarp-hybrid");
    }

    // 11. E036D: Adapter-free startup and partial capability independence (no Anomaly-specific requirements).
    {
        auto* const kStdMask = reinterpret_cast<ID3D12Resource*>(static_cast<std::uintptr_t>(0x3000));
        auto* const kVmMask = reinterpret_cast<ID3D12Resource*>(static_cast<std::uintptr_t>(0x4000));
        const Rect2 kRect{0, 0, 2560, 1440};

        // Adapter-free plain Latewarp (opt_in=false, no adapter HUD, no weapon coverage): usable without XPAR fallback.
        {
            LatewarpInputs inputs{};
            inputs.no_warp_mask = kStdMask;
            inputs.mask_rect = kRect;
            NvidiaFramePrepInput in{};
            in.opt_in = false;
            in.own_engine = false;
            in.latewarp_ready = true;
            in.trusted_hud_layers = false;
            in.viewmodel_enabled = false;
            in.source_masked = true;
            in.standard_no_warp_mask = kStdMask;
            in.color_rect = kRect;
            NvidiaHybridLogState log_state{};
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(!r.decision.active && !r.decision.force_xpar_fallback && !r.hybrid_vm_used &&
                       inputs.no_warp_mask == kStdMask &&
                       std::strcmp(presenter_engine_label(true, false, r.decision), "latewarp") == 0,
                   "adapter-free plain Latewarp preserves generic standard mask without XPAR fallback");
        }

        // Adapter-free with hybrid opt-in (no trusted HUD, no weapon coverage): falls back cleanly to generic mask.
        {
            LatewarpInputs inputs{};
            inputs.no_warp_mask = kStdMask;
            inputs.mask_rect = kRect;
            NvidiaFramePrepInput in{};
            in.opt_in = true;
            in.own_engine = false;
            in.latewarp_ready = true;
            in.trusted_hud_layers = false;
            in.viewmodel_enabled = false;
            in.source_masked = true;
            in.source_ui_from_hudless = false;
            in.exact_viewmodel_mask = nullptr;
            in.standard_no_warp_mask = kStdMask;
            in.color_rect = kRect;
            NvidiaHybridLogState log_state{};
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(r.decision.active && !r.decision.force_xpar_fallback && !r.decision.skip_generic_mask_build &&
                       r.decision.mask_mode == HybridMaskMode::kFallbackStandardMask && !r.hybrid_vm_used &&
                       inputs.no_warp_mask == kStdMask && !inputs.ui_premultiplied &&
                       std::strcmp(presenter_engine_label(true, false, r.decision), "latewarp-hybrid") == 0,
                   "adapter-free hybrid opt-in falls back cleanly to generic standard mask");
        }

        // Partial capability: trusted HUD with viewmodel disabled (even if an exact mask pointer exists).
        {
            LatewarpInputs inputs{};
            inputs.no_warp_mask = kStdMask;
            NvidiaFramePrepInput in{};
            in.opt_in = true;
            in.own_engine = false;
            in.latewarp_ready = true;
            in.trusted_hud_layers = true;
            in.viewmodel_enabled = false;
            in.source_masked = true;
            in.source_ui_from_hudless = true;
            in.exact_viewmodel_mask = kVmMask;
            in.standard_no_warp_mask = kStdMask;
            in.color_rect = kRect;
            NvidiaHybridLogState log_state{};
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(r.decision.active && r.decision.skip_generic_mask_build &&
                       r.decision.mask_mode == HybridMaskMode::kTrustedHudOnly && !r.hybrid_vm_used &&
                       inputs.no_warp_mask == nullptr && inputs.ui_premultiplied &&
                       std::strcmp(presenter_engine_label(true, false, r.decision), "latewarp-hybrid-hud") == 0,
                   "trusted HUD with viewmodel disabled routes kTrustedHudOnly with null mask");
        }

        // Partial capability: exact weapon coverage without trusted HUD must NOT use kExactViewmodel.
        {
            LatewarpInputs inputs{};
            inputs.no_warp_mask = kStdMask;
            NvidiaFramePrepInput in{};
            in.opt_in = true;
            in.own_engine = false;
            in.latewarp_ready = true;
            in.trusted_hud_layers = false;
            in.viewmodel_enabled = true;
            in.source_masked = true;
            in.source_ui_from_hudless = false;
            in.exact_viewmodel_mask = kVmMask;
            in.standard_no_warp_mask = kStdMask;
            in.color_rect = kRect;
            NvidiaHybridLogState log_state{};
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(r.decision.active && !r.decision.skip_generic_mask_build &&
                       r.decision.mask_mode == HybridMaskMode::kFallbackStandardMask && !r.hybrid_vm_used &&
                       inputs.no_warp_mask == kStdMask && !inputs.ui_premultiplied,
                   "weapon coverage without trusted HUD falls back to standard mask");
        }
    }

    // 12. E036D: Multi-frame capability transition exact -> HUD-only -> generic -> exact with no stale mask, rect, or premul.
    {
        auto* const kStdMask = reinterpret_cast<ID3D12Resource*>(static_cast<std::uintptr_t>(0x5000));
        auto* const kVmMask1 = reinterpret_cast<ID3D12Resource*>(static_cast<std::uintptr_t>(0x6001));
        auto* const kVmMask2 = reinterpret_cast<ID3D12Resource*>(static_cast<std::uintptr_t>(0x6002));
        const Rect2 kRect1{0, 0, 3440, 1440};
        const Rect2 kRect2{16, 8, 2560, 1440};

        NvidiaHybridLogState log_state{};
        auto make_inputs = [&](bool source_masked, Rect2 rect) {
            LatewarpInputs inputs{};
            if (source_masked) {
                inputs.no_warp_mask = kStdMask;
                inputs.mask_rect = rect;
            }
            return inputs;
        };

        // Step 1: exact viewmodel + trusted HUD.
        {
            auto inputs = make_inputs(false, kRect1);
            NvidiaFramePrepInput in{};
            in.opt_in = true;
            in.own_engine = false;
            in.latewarp_ready = true;
            in.trusted_hud_layers = true;
            in.viewmodel_enabled = true;
            in.source_masked = false;
            in.source_ui_from_hudless = true;
            in.exact_viewmodel_mask = kVmMask1;
            in.color_rect = kRect1;
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(r.decision.mask_mode == HybridMaskMode::kExactViewmodel && r.hybrid_vm_used && r.state_changed &&
                       inputs.no_warp_mask == kVmMask1 && inputs.mask_rect.w == kRect1.w && inputs.mask_rect.h == kRect1.h &&
                       inputs.ui_premultiplied &&
                       std::strcmp(presenter_engine_label(true, false, r.decision), "latewarp-hybrid-vm") == 0,
                   "transition step 1 (exact): exact mask, rect, premul, and label active");
        }

        // Step 2: HUD-only (weapon holstered / exact mask absent, even if standard mask was pre-loaded).
        {
            auto inputs = make_inputs(true, kRect1);
            NvidiaFramePrepInput in{};
            in.opt_in = true;
            in.own_engine = false;
            in.latewarp_ready = true;
            in.trusted_hud_layers = true;
            in.viewmodel_enabled = true;
            in.source_masked = true;
            in.source_ui_from_hudless = true;
            in.exact_viewmodel_mask = nullptr;
            in.standard_no_warp_mask = kStdMask;
            in.color_rect = kRect1;
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(r.decision.mask_mode == HybridMaskMode::kTrustedHudOnly && !r.hybrid_vm_used && r.state_changed &&
                       inputs.no_warp_mask == nullptr && inputs.ui_premultiplied &&
                       std::strcmp(presenter_engine_label(true, false, r.decision), "latewarp-hybrid-hud") == 0,
                   "transition step 2 (HUD-only): clears mask to null (no stale exact or standard mask)");
        }

        // Step 3: generic with standard mask (trusted HUD lost; even if a stale exact_viewmodel_mask pointer is passed).
        {
            auto inputs = make_inputs(true, kRect1);
            NvidiaFramePrepInput in{};
            in.opt_in = true;
            in.own_engine = false;
            in.latewarp_ready = true;
            in.trusted_hud_layers = false;
            in.viewmodel_enabled = true;
            in.source_masked = true;
            in.source_ui_from_hudless = false;
            in.exact_viewmodel_mask = kVmMask1;  // stale pointer must not be used without trusted HUD
            in.standard_no_warp_mask = kStdMask;
            in.color_rect = kRect1;
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(r.decision.mask_mode == HybridMaskMode::kFallbackStandardMask && !r.decision.skip_generic_mask_build &&
                       !r.hybrid_vm_used && r.state_changed && inputs.no_warp_mask == kStdMask && !inputs.ui_premultiplied &&
                       std::strcmp(presenter_engine_label(true, false, r.decision), "latewarp-hybrid") == 0,
                   "transition step 3 (generic masked): uses generic standard mask, never stale exact mask");
        }

        // Step 4: generic without standard mask (unmasked generic fallback).
        {
            auto inputs = make_inputs(false, kRect1);
            NvidiaFramePrepInput in{};
            in.opt_in = true;
            in.own_engine = false;
            in.latewarp_ready = true;
            in.trusted_hud_layers = false;
            in.viewmodel_enabled = false;
            in.source_masked = false;
            in.source_ui_from_hudless = false;
            in.exact_viewmodel_mask = nullptr;
            in.standard_no_warp_mask = nullptr;
            in.color_rect = kRect1;
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(r.decision.mask_mode == HybridMaskMode::kStandard && !r.decision.skip_generic_mask_build &&
                       !r.hybrid_vm_used && r.state_changed && inputs.no_warp_mask == nullptr && !inputs.ui_premultiplied,
                   "transition step 4 (generic unmasked): null mask and generic build enabled");
        }

        // Step 5: exact again (capabilities returned with new mask and rect).
        {
            auto inputs = make_inputs(false, kRect2);
            NvidiaFramePrepInput in{};
            in.opt_in = true;
            in.own_engine = false;
            in.latewarp_ready = true;
            in.trusted_hud_layers = true;
            in.viewmodel_enabled = true;
            in.source_masked = false;
            in.source_ui_from_hudless = true;
            in.exact_viewmodel_mask = kVmMask2;
            in.color_rect = kRect2;
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(r.decision.mask_mode == HybridMaskMode::kExactViewmodel && r.decision.skip_generic_mask_build &&
                       r.hybrid_vm_used && r.state_changed && inputs.no_warp_mask == kVmMask2 &&
                       inputs.mask_rect.x == kRect2.x && inputs.mask_rect.y == kRect2.y &&
                       inputs.mask_rect.w == kRect2.w && inputs.mask_rect.h == kRect2.h && inputs.ui_premultiplied &&
                       std::strcmp(presenter_engine_label(true, false, r.decision), "latewarp-hybrid-vm") == 0,
                   "transition step 5 (exact return): switches cleanly to new exact mask and rect");
        }

        // Step 6: exact -> HUD-only -> generic unmasked -> exact on a reused LatewarpInputs struct.
        {
            LatewarpInputs reused{};
            NvidiaHybridLogState reused_log{};
            NvidiaFramePrepInput in{};
            in.opt_in = true;
            in.own_engine = false;
            in.latewarp_ready = true;
            in.trusted_hud_layers = true;
            in.viewmodel_enabled = true;
            in.source_ui_from_hudless = true;
            in.exact_viewmodel_mask = kVmMask1;
            in.color_rect = kRect1;
            prepare_nvidia_frame(reused, in, reused_log);
            EXPECT(reused.no_warp_mask == kVmMask1, "reused step 1 (exact): exact mask set");

            in.exact_viewmodel_mask = nullptr;
            prepare_nvidia_frame(reused, in, reused_log);
            EXPECT(reused.no_warp_mask == nullptr, "reused step 2 (HUD-only): clears exact mask");

            in.trusted_hud_layers = false;
            in.source_ui_from_hudless = false;
            prepare_nvidia_frame(reused, in, reused_log);
            EXPECT(reused.no_warp_mask == nullptr && !reused.ui_premultiplied,
                   "reused step 3 (generic): remains null with no stale mask or premul");

            in.trusted_hud_layers = true;
            in.source_ui_from_hudless = true;
            in.exact_viewmodel_mask = kVmMask2;
            in.color_rect = kRect2;
            prepare_nvidia_frame(reused, in, reused_log);
            EXPECT(reused.no_warp_mask == kVmMask2 && reused.mask_rect.w == kRect2.w && reused.ui_premultiplied,
                   "reused step 4 (exact return): binds new exact mask cleanly");
        }
    }

    if (g_failures) {
        std::printf("latewarp_hybrid_tests FAILED (%d failure(s))\n", g_failures);
        return 1;
    }
    std::printf("latewarp_hybrid_tests passed\n");
    return 0;
}
