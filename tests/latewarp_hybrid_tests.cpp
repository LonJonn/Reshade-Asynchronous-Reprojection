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

    // 4. Mask routing: always on; the exact viewmodel mask only with trusted HUD layers, the generic mask without them.
    {
        HybridPolicyInput exact{};
        exact.trusted_hud_layers = true;
        exact.viewmodel_enabled = true;
        exact.has_exact_viewmodel = true;
        auto d = decide_nvidia_hybrid(exact);
        EXPECT(d.active && d.mask_mode == HybridMaskMode::kExactViewmodel,
               "exact viewmodel mask with trusted HUD");

        // Trusted HUD without weapon out -> kTrustedHudOnly (null mask, HUD once).
        HybridPolicyInput hud_only = exact;
        hud_only.has_exact_viewmodel = false;
        d = decide_nvidia_hybrid(hud_only);
        EXPECT(d.active && d.mask_mode == HybridMaskMode::kTrustedHudOnly,
               "trusted HUD without weapon uses kTrustedHudOnly");

        // Missing trusted HUD -> falls back to standard mask without double-masking.
        HybridPolicyInput no_hud = exact;
        no_hud.trusted_hud_layers = false;
        no_hud.has_standard_mask = true;
        d = decide_nvidia_hybrid(no_hud);
        EXPECT(d.active && d.mask_mode == HybridMaskMode::kFallbackStandardMask,
               "missing trusted HUD falls back to standard mask");

        // Frame generation (the presenter steps aside before it gets here): inactive.
        HybridPolicyInput gen = exact;
        gen.frame_generation = true;
        d = decide_nvidia_hybrid(gen);
        EXPECT(!d.active && d.mask_mode == HybridMaskMode::kStandard, "not with the game's frame generation");
    }

    // 5. Explorer-safe single-digit dev keys reject arbitrary strings and survive Explorer forwarding.
    {
        const DevKey* premul_key = nullptr;
        for (const auto& k : kDevKeys) {
            if (std::strcmp(k.ini, "NvidiaHybridUiPremul") == 0) premul_key = &k;
        }
        for (const char* gone : {"NvidiaHybrid", "AlwaysWarp", "FlowLight", "MaskSmooth", "MotionReference", "AttachedEstimated", "AttachedAbsolute", "LayerCheckMotion", "CameraDump"})
            for (const auto& k : kDevKeys) EXPECT(std::strcmp(k.ini, gone) != 0, "%s is no key any more", gone);
        EXPECT(premul_key != nullptr && std::strcmp(premul_key->env, "FW_NVIDIA_HYBRID_UI_PREMUL") == 0,
               "NvidiaHybridUiPremul present in kDevKeys");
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

    // 7. E038: which nvngx_latewarp.dll is used - whatever the ini says of NvidiaHybrid.
    {
        const auto root = std::filesystem::temp_directory_path() / L"fw_e038_choice_test";
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        const auto pres_dir = root / L"Games" / L"Anomaly" / L"bin" / L"FrameWarp";
        const auto perm_dir = root / L"Data" / L"dependencies" / L"latewarp" / L"310.7";
        const auto env_dir = root / L"elsewhere";
        for (const auto& d : {pres_dir, perm_dir, env_dir}) std::filesystem::create_directories(d, ec);
        auto put = [](const std::filesystem::path& dir, const char* text) { std::ofstream f(dir / L"nvngx_latewarp.dll", std::ios::binary); f << text; };
        // (a file reading "310.7" stands for the runtime wanted, anything else for 310.2)
        auto inspect = [](const std::filesystem::path& dll) {
            LatewarpModuleInfo mi{};
            std::ifstream f(dll, std::ios::binary);
            std::string text;
            if (!(f >> text)) return mi;
            const bool good = text == "310.7";
            mi.loaded = true;
            mi.module_count = 1;
            mi.path = dll;
            mi.version = {310, static_cast<std::uint16_t>(good ? 7 : 2), 0, 0};
            mi.version_string = good ? "310.7.0.0" : "310.2.0.0";
            mi.sha256 = good ? kLatewarp310_7Sha256 : "00";
            return mi;
        };
        auto choose = [&](const std::filesystem::path& env) { return choose_latewarp(env, pres_dir, kLatewarp310_7Sha256, inspect); };

        auto c = choose({});
        EXPECT(!c.check.ok && c.check.reason.find("no nvngx_latewarp.dll in ") == 0, "nothing anywhere: %s", c.check.reason.c_str());

        put(pres_dir, "310.2");
        c = choose({});
        EXPECT(!c.check.ok && c.check.reason.find("310.2.0.0 is below required 310.7") != std::string::npos, "only 310.2: %s", c.check.reason.c_str());

        put(perm_dir, "310.7");  // (the Lab: 310.2 packaged beside the presenter, 310.7 in Data)
        c = choose({});
        EXPECT(c.check.ok && std::filesystem::equivalent(c.dir, perm_dir, ec) && std::strcmp(c.source, "permanent-310.7-discovery") == 0,
               "310.2 beside the presenter is passed over for the permanent 310.7");
        EXPECT(std::filesystem::equivalent(c.expect.expected_dll, perm_dir / L"nvngx_latewarp.dll", ec), "the loaded module must be that file");

        put(pres_dir, "310.7");
        c = choose({});
        EXPECT(c.check.ok && std::filesystem::equivalent(c.dir, pres_dir, ec), "a verified one beside the presenter comes first");

        c = choose(env_dir);
        EXPECT(!c.check.ok && std::strcmp(c.source, "FW_LATEWARP_DIR") == 0, "FW_LATEWARP_DIR set: it alone counts");
        put(env_dir, "310.7");
        c = choose(env_dir);
        EXPECT(c.check.ok && std::filesystem::equivalent(c.dir, env_dir, ec), "FW_LATEWARP_DIR used");

        put(perm_dir, "310.2");
        std::filesystem::remove(pres_dir / L"nvngx_latewarp.dll", ec);
        EXPECT(!choose({}).check.ok, "a wrong file in the permanent folder is refused");
        EXPECT(!inspect_latewarp_file(root / L"none.dll").loaded, "a missing file is not there");
        std::filesystem::remove_all(root, ec);
    }

    // 8. E035 NVIDIA frame preparation: no coverage, HUD-only, exact mask, fallback mask, unsupported, premul HUD.
    {
        auto* const kStdMask = reinterpret_cast<ID3D12Resource*>(static_cast<std::uintptr_t>(0x1000));
        auto* const kVmMask = reinterpret_cast<ID3D12Resource*>(static_cast<std::uintptr_t>(0x2000));
        const Rect2 kColorRect{4, 8, 3440, 1440};

        NvidiaFramePrepInput base{};
        base.trusted_hud_layers = true;
        base.viewmodel_enabled = true;
        base.source_masked = true;
        base.source_ui_from_hudless = true;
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

        // The game's frame generation: inputs untouched, inactive.
        {
            LatewarpInputs inputs{};
            inputs.no_warp_mask = kStdMask;
            inputs.ui_premultiplied = false;
            NvidiaFramePrepInput unsup = base;
            unsup.frame_generation = true;
            NvidiaHybridLogState log_state{};
            const auto r = prepare_nvidia_frame(inputs, unsup, log_state);
            EXPECT(!r.decision.active && !r.hybrid_vm_used && inputs.no_warp_mask == kStdMask && !inputs.ui_premultiplied,
                   "prep with frame generation leaves inputs untouched");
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
        auto* const kTex = reinterpret_cast<ID3D12Resource*>(static_cast<std::uintptr_t>(0x7000));
        inputs.backbuffer = inputs.hudless = inputs.ui = inputs.depth = inputs.motion = inputs.output = kTex;
        Latewarp12::Mat4 target_m{}; target_m[0] = 11.0f; target_m[15] = 1.0f;
        Latewarp12::Mat4 source_m{}; source_m[0] = 22.0f; source_m[15] = 1.0f;
        Latewarp12::Mat4 proj_m{}; proj_m[0] = 33.0f; proj_m[15] = 1.0f;

        NvidiaSubmitInput sub_in{};
        sub_in.inputs = &inputs;
        sub_in.first_eval = true;
        sub_in.target_view = target_m;
        sub_in.source_view = source_m;
        sub_in.projection = proj_m;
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

        // Shadowed 310.2 module failure discards frame (warped=false) and reports the shadowed reason.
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

        // An evaluation failing before the runtime loaded says nothing about the runtime: a failure, not a rejection (E038).
        {
            const auto res = submit_nvidia_frame_with(
                sub_in,
                [](ID3D12GraphicsCommandList*, const LatewarpInputs&, bool,
                   const Latewarp12::Mat4&, const Latewarp12::Mat4&, const Latewarp12::Mat4&) { return false; },
                []() { return LatewarpModuleInfo{}; });
            EXPECT(!res.eval_ok && !res.warped && res.evaluated && res.module_inspected && !res.module_logged && !res.module_rejected,
                   "submit: eval failure + unloaded module is a failure, not a rejection");
        }

        // An evaluation that fails with the wrong module loaded is a rejection.
        {
            const auto res = submit_nvidia_frame_with(
                sub_in,
                [](ID3D12GraphicsCommandList*, const LatewarpInputs&, bool,
                   const Latewarp12::Mat4&, const Latewarp12::Mat4&, const Latewarp12::Mat4&) { return false; },
                [&]() { LatewarpModuleInfo mi{}; mi.loaded = true; mi.module_count = 1; mi.path = dll_adj; mi.version = {310, 2, 0, 0}; return mi; });
            EXPECT(!res.warped && res.module_rejected, "submit rejects a wrong module whether or not it drew");
        }

        // Drawn with no module found: rejected, as nothing can be said of what drew.
        {
            const auto res = submit_nvidia_frame_with(
                sub_in,
                [](ID3D12GraphicsCommandList*, const LatewarpInputs&, bool,
                   const Latewarp12::Mat4&, const Latewarp12::Mat4&, const Latewarp12::Mat4&) { return true; },
                []() { return LatewarpModuleInfo{}; });
            EXPECT(res.eval_ok && !res.warped && res.module_rejected, "submit rejects a warp by an unknown module");
        }

        // Inputs missing (a frame without one of its textures): Latewarp is not called, and it is no failure of its.
        {
            LatewarpInputs missing = inputs;
            missing.depth = nullptr;
            NvidiaSubmitInput in = sub_in;
            in.inputs = &missing;
            int calls = 0;
            const auto res = submit_nvidia_frame_with(
                in,
                [&](ID3D12GraphicsCommandList*, const LatewarpInputs&, bool,
                    const Latewarp12::Mat4&, const Latewarp12::Mat4&, const Latewarp12::Mat4&) { ++calls; return true; },
                [&]() { ++calls; return LatewarpModuleInfo{}; });
            EXPECT(!calls && !res.evaluated && !res.warped && !res.module_rejected && !res.module_logged, "missing inputs: not called, no verdict");
            LatewarpInputs no_rect = inputs;
            no_rect.no_warp_mask = kTex;
            EXPECT(!latewarp_inputs_complete(no_rect) && latewarp_inputs_complete(inputs), "a mask without its rectangle is incomplete");
        }

        std::filesystem::remove_all(root, ec);
    }

    // 10. E035 diagnostic engine labels preserved verbatim.
    {
        HybridDecision off{};
        HybridDecision exact{true, HybridMaskMode::kExactViewmodel, "exact"};
        HybridDecision hud{true, HybridMaskMode::kTrustedHudOnly, "hud"};
        HybridDecision fallback{true, HybridMaskMode::kFallbackStandardMask, "fallback"};
        EXPECT(std::strcmp(presenter_engine_label(false, exact), "none") == 0, "label none");
        EXPECT(std::strcmp(presenter_engine_label(true, off), "latewarp") == 0, "label latewarp");
        EXPECT(std::strcmp(presenter_engine_label(true, exact), "latewarp-hybrid-vm") == 0, "label latewarp-hybrid-vm");
        EXPECT(std::strcmp(presenter_engine_label(true, hud), "latewarp-hybrid-hud") == 0, "label latewarp-hybrid-hud");
        EXPECT(std::strcmp(presenter_engine_label(true, fallback), "latewarp-hybrid") == 0, "label latewarp-hybrid");
    }

    // 11. E036D: Adapter-free startup and partial capability independence (no Anomaly-specific requirements).
    {
        auto* const kStdMask = reinterpret_cast<ID3D12Resource*>(static_cast<std::uintptr_t>(0x3000));
        auto* const kVmMask = reinterpret_cast<ID3D12Resource*>(static_cast<std::uintptr_t>(0x4000));
        const Rect2 kRect{0, 0, 2560, 1440};

        // Adapter-free (no trusted HUD, no weapon coverage): falls back cleanly to generic mask.
        {
            LatewarpInputs inputs{};
            inputs.no_warp_mask = kStdMask;
            inputs.mask_rect = kRect;
            NvidiaFramePrepInput in{};
            in.trusted_hud_layers = false;
            in.viewmodel_enabled = false;
            in.source_masked = true;
            in.source_ui_from_hudless = false;
            in.exact_viewmodel_mask = nullptr;
            in.standard_no_warp_mask = kStdMask;
            in.color_rect = kRect;
            NvidiaHybridLogState log_state{};
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(r.decision.active &&
                       r.decision.mask_mode == HybridMaskMode::kFallbackStandardMask && !r.hybrid_vm_used &&
                       inputs.no_warp_mask == kStdMask && !inputs.ui_premultiplied &&
                       std::strcmp(presenter_engine_label(true, r.decision), "latewarp-hybrid") == 0,
                   "adapter-free falls back cleanly to generic standard mask");
        }

        // Partial capability: trusted HUD with viewmodel disabled (even if an exact mask pointer exists).
        {
            LatewarpInputs inputs{};
            inputs.no_warp_mask = kStdMask;
            NvidiaFramePrepInput in{};
            in.trusted_hud_layers = true;
            in.viewmodel_enabled = false;
            in.source_masked = true;
            in.source_ui_from_hudless = true;
            in.exact_viewmodel_mask = kVmMask;
            in.standard_no_warp_mask = kStdMask;
            in.color_rect = kRect;
            NvidiaHybridLogState log_state{};
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(r.decision.active &&
                       r.decision.mask_mode == HybridMaskMode::kTrustedHudOnly && !r.hybrid_vm_used &&
                       inputs.no_warp_mask == nullptr && inputs.ui_premultiplied &&
                       std::strcmp(presenter_engine_label(true, r.decision), "latewarp-hybrid-hud") == 0,
                   "trusted HUD with viewmodel disabled routes kTrustedHudOnly with null mask");
        }

        // E082: the same with the hands found by their motion (Settings::hands_by_motion): the generic mask, the HUD from its layers.
        // An adapter's word comes before it, also when it says there are none this frame.
        for (const bool adapter : {false, true}) {
            LatewarpInputs inputs{};
            inputs.no_warp_mask = kStdMask;
            inputs.mask_rect = kRect;
            NvidiaFramePrepInput in{};
            in.trusted_hud_layers = in.source_masked = in.source_ui_from_hudless = in.hands_by_motion = true;
            in.viewmodel_enabled = adapter;
            in.standard_no_warp_mask = kStdMask;
            in.color_rect = kRect;
            NvidiaHybridLogState log_state{};
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(r.decision.active && !r.hybrid_vm_used && inputs.ui_premultiplied &&
                       r.decision.mask_mode == (adapter ? HybridMaskMode::kTrustedHudOnly : HybridMaskMode::kFallbackStandardMask) &&
                       inputs.no_warp_mask == (adapter ? nullptr : kStdMask),
                   "hands by motion beside trusted HUD layers, adapter %d", int(adapter));
        }

        // Partial capability: exact weapon coverage without trusted HUD must NOT use kExactViewmodel.
        {
            LatewarpInputs inputs{};
            inputs.no_warp_mask = kStdMask;
            NvidiaFramePrepInput in{};
            in.trusted_hud_layers = false;
            in.viewmodel_enabled = true;
            in.source_masked = true;
            in.source_ui_from_hudless = false;
            in.exact_viewmodel_mask = kVmMask;
            in.standard_no_warp_mask = kStdMask;
            in.color_rect = kRect;
            NvidiaHybridLogState log_state{};
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(r.decision.active &&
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
                       std::strcmp(presenter_engine_label(true, r.decision), "latewarp-hybrid-vm") == 0,
                   "transition step 1 (exact): exact mask, rect, premul, and label active");
        }

        // Step 2: HUD-only (weapon holstered / exact mask absent, even if standard mask was pre-loaded).
        {
            auto inputs = make_inputs(true, kRect1);
            NvidiaFramePrepInput in{};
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
                       std::strcmp(presenter_engine_label(true, r.decision), "latewarp-hybrid-hud") == 0,
                   "transition step 2 (HUD-only): clears mask to null (no stale exact or standard mask)");
        }

        // Step 3: generic with standard mask (trusted HUD lost; even if a stale exact_viewmodel_mask pointer is passed).
        {
            auto inputs = make_inputs(true, kRect1);
            NvidiaFramePrepInput in{};
            in.trusted_hud_layers = false;
            in.viewmodel_enabled = true;
            in.source_masked = true;
            in.source_ui_from_hudless = false;
            in.exact_viewmodel_mask = kVmMask1;  // stale pointer must not be used without trusted HUD
            in.standard_no_warp_mask = kStdMask;
            in.color_rect = kRect1;
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(r.decision.mask_mode == HybridMaskMode::kFallbackStandardMask &&
                       !r.hybrid_vm_used && r.state_changed && inputs.no_warp_mask == kStdMask && !inputs.ui_premultiplied &&
                       std::strcmp(presenter_engine_label(true, r.decision), "latewarp-hybrid") == 0,
                   "transition step 3 (generic masked): uses generic standard mask, never stale exact mask");
        }

        // Step 4: generic without standard mask (unmasked generic fallback).
        {
            auto inputs = make_inputs(false, kRect1);
            NvidiaFramePrepInput in{};
            in.trusted_hud_layers = false;
            in.viewmodel_enabled = false;
            in.source_masked = false;
            in.source_ui_from_hudless = false;
            in.exact_viewmodel_mask = nullptr;
            in.standard_no_warp_mask = nullptr;
            in.color_rect = kRect1;
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(r.decision.mask_mode == HybridMaskMode::kStandard &&
                       !r.hybrid_vm_used && r.state_changed && inputs.no_warp_mask == nullptr && !inputs.ui_premultiplied,
                   "transition step 4 (generic unmasked): null mask and generic build enabled");
        }

        // Step 5: exact again (capabilities returned with new mask and rect).
        {
            auto inputs = make_inputs(false, kRect2);
            NvidiaFramePrepInput in{};
            in.trusted_hud_layers = true;
            in.viewmodel_enabled = true;
            in.source_masked = false;
            in.source_ui_from_hudless = true;
            in.exact_viewmodel_mask = kVmMask2;
            in.color_rect = kRect2;
            const auto r = prepare_nvidia_frame(inputs, in, log_state);
            EXPECT(r.decision.mask_mode == HybridMaskMode::kExactViewmodel &&
                       r.hybrid_vm_used && r.state_changed && inputs.no_warp_mask == kVmMask2 &&
                       inputs.mask_rect.x == kRect2.x && inputs.mask_rect.y == kRect2.y &&
                       inputs.mask_rect.w == kRect2.w && inputs.mask_rect.h == kRect2.h && inputs.ui_premultiplied &&
                       std::strcmp(presenter_engine_label(true, r.decision), "latewarp-hybrid-vm") == 0,
                   "transition step 5 (exact return): switches cleanly to new exact mask and rect");
        }

        // Step 6: exact -> HUD-only -> generic unmasked -> exact on a reused LatewarpInputs struct.
        {
            LatewarpInputs reused{};
            NvidiaHybridLogState reused_log{};
            NvidiaFramePrepInput in{};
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
