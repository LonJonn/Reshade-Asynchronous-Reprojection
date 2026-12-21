// Pure CPU unit tests for E033 NVIDIA hybrid runtime verification and routing safeguards.
#include "presenter/nvidia_hybrid.hpp"
#include <cstdio>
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

    if (g_failures) {
        std::printf("latewarp_hybrid_tests FAILED (%d failure(s))\n", g_failures);
        return 1;
    }
    std::printf("latewarp_hybrid_tests passed\n");
    return 0;
}
