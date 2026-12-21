#pragma once
// E033: Opt-in NVIDIA Reflex 2 Frame Warp hybrid policy and runtime verification helpers.
// Pure logic (no D3D12 device calls) so CPU unit tests can verify every safeguard directly.
#include "presenter/latewarp12.hpp"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <string>

namespace fw {

// Known local 310.7 runtime digest (Data/dependencies/latewarp/310.7/nvngx_latewarp.dll).
inline constexpr const char* kLatewarp310_7Sha256 =
    "4CD075C1602458F731480DB39C8C84965FB15C36E77C5ECC3304A6C199A893D2";

inline std::string ascii_upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

struct ModuleExpectation {
    std::filesystem::path expected_dll;   // if non-empty, loaded path must be equivalent to this file
    std::uint16_t min_major = 0;          // if > 0, loaded version must be >= (min_major, min_minor)
    std::uint16_t min_minor = 0;
    std::string expected_sha256;          // if non-empty, case-insensitive SHA-256 must match
};

struct ModuleCheckResult {
    bool ok = false;
    std::string reason;
};

inline ModuleCheckResult verify_latewarp_module(const LatewarpModuleInfo& info, const ModuleExpectation& expect,
                                                bool require_loaded = true) {
    if (!info.loaded) {
        if (!require_loaded) return {true, "not loaded (expected)"};
        return {false, "nvngx_latewarp.dll is not loaded in process"};
    }
    if (info.module_count != 1) {
        return {false, "ambiguous nvngx_latewarp.dll module count (" + std::to_string(info.module_count) + ")"};
    }
    if (!expect.expected_dll.empty()) {
        std::error_code ec;
        if (!std::filesystem::equivalent(info.path, expect.expected_dll, ec) || ec) {
            return {false, "loaded module path mismatch: got " + info.path.u8string() + ", expected " + expect.expected_dll.u8string()};
        }
    }
    if (expect.min_major > 0) {
        const bool ver_ok = info.version[0] > expect.min_major ||
                            (info.version[0] == expect.min_major && info.version[1] >= expect.min_minor);
        if (!ver_ok) {
            return {false, "loaded module version " + (info.version_string.empty() ? std::string("unknown") : info.version_string) +
                           " is below required " + std::to_string(expect.min_major) + "." + std::to_string(expect.min_minor)};
        }
    }
    if (!expect.expected_sha256.empty()) {
        const std::string want = ascii_upper(expect.expected_sha256);
        const std::string got = ascii_upper(info.sha256);
        if (got.empty() || got != want) {
            return {false, "loaded module SHA-256 mismatch: got " + (got.empty() ? std::string("unknown") : got) + ", expected " + want};
        }
    }
    return {true, "verified"};
}

// Bounded ancestor search from the presenter's directory for permanent Data/dependencies/latewarp/310.7.
// Used when opt-in NVIDIA hybrid runs under Explorer launch without passing filesystem paths on the command line.
inline std::filesystem::path find_permanent_latewarp_310_7_dir(const std::filesystem::path& start_dir) {
    if (start_dir.empty()) return {};
    std::error_code ec;
    std::filesystem::path cur = std::filesystem::weakly_canonical(start_dir, ec);
    if (ec || cur.empty()) {
        ec.clear();
        cur = std::filesystem::absolute(start_dir, ec);
    }
    for (int depth = 0; depth <= 6 && !cur.empty(); ++depth) {
        const std::filesystem::path cand_dir = cur / L"Data" / L"dependencies" / L"latewarp" / L"310.7";
        const std::filesystem::path cand_dll = cand_dir / L"nvngx_latewarp.dll";
        ec.clear();
        if (std::filesystem::is_regular_file(cand_dll, ec) && !ec) return cand_dir;
        const std::filesystem::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return {};
}

// Returns true when NGX loaded the default nvngx_latewarp.dll sitting next to FrameWarpPresenter.exe (e.g. 310.2)
// instead of the expected 310.7 runtime path.
inline bool is_shadowed_by_adjacent_dll(const LatewarpModuleInfo& loaded, const std::filesystem::path& presenter_dir,
                                        const std::filesystem::path& expected_dll) {
    if (!loaded.loaded || presenter_dir.empty()) return false;
    std::error_code ec;
    const std::filesystem::path adjacent = presenter_dir / L"nvngx_latewarp.dll";
    if (!std::filesystem::is_regular_file(adjacent, ec) || ec) return false;
    if (!expected_dll.empty() && std::filesystem::equivalent(adjacent, expected_dll, ec) && !ec) return false;
    ec.clear();
    return std::filesystem::equivalent(loaded.path, adjacent, ec) && !ec;
}

enum class HybridMaskMode {
    kStandard,              // hybrid off: preserve ordinary XPAR or ordinary NVIDIA Latewarp
    kExactViewmodel,        // hybrid on: route same-source Anomaly exact R8 viewmodel coverage to NoWarpMask + trusted HUD
    kTrustedHudOnly,        // hybrid on: trusted HUD layers active, no viewmodel out this frame -> null NoWarpMask
    kFallbackStandardMask,  // hybrid on, no trusted HUD layers -> fall back to standard no_warp_mask
};

struct HybridPolicyInput {
    bool opt_in = false;
    bool own_engine = true;
    bool latewarp_ready = false;
    bool in_process = false;
    bool split_queues = false;
    bool warp_only = false;
    bool frame_generation = false;
    bool trusted_hud_layers = false;
    bool viewmodel_enabled = false;
    bool has_exact_viewmodel = false;
    bool has_standard_mask = false;
    bool module_verified = true;
};

struct HybridDecision {
    bool active = false;
    bool force_xpar_fallback = false;
    bool skip_generic_mask_build = false;
    HybridMaskMode mask_mode = HybridMaskMode::kStandard;
    const char* reason = "off";
};

inline HybridDecision decide_nvidia_hybrid(const HybridPolicyInput& in) {
    if (!in.opt_in) return {false, false, false, HybridMaskMode::kStandard, "opt-in off"};
    if (in.own_engine || !in.latewarp_ready) {
        return {false, false, false, HybridMaskMode::kStandard, "xpar selected or latewarp unavailable"};
    }
    if (in.in_process || in.split_queues || in.warp_only || in.frame_generation) {
        return {false, false, false, HybridMaskMode::kStandard, "requires single-queue out-of-process without frame generation"};
    }
    if (!in.module_verified) {
        return {false, true, false, HybridMaskMode::kStandard, "latewarp runtime verification failed; falling back to XPAR"};
    }
    if (in.trusted_hud_layers && in.viewmodel_enabled && in.has_exact_viewmodel) {
        return {true, false, true, HybridMaskMode::kExactViewmodel, "exact viewmodel mask + trusted HUD layers"};
    }
    if (in.trusted_hud_layers) {
        return {true, false, true, HybridMaskMode::kTrustedHudOnly, "trusted HUD layers only (no viewmodel this frame)"};
    }
    return {true, false, false, in.has_standard_mask ? HybridMaskMode::kFallbackStandardMask : HybridMaskMode::kStandard,
            "no trusted HUD layers; falling back to standard mask"};
}

}  // namespace fw
