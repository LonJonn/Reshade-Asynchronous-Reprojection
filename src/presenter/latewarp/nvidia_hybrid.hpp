#pragma once
// E033/E038: NVIDIA Reflex 2 Frame Warp (the only warp): which mask it gets, and finding and verifying its runtime.
// Pure logic (no D3D12 device calls) so CPU unit tests can verify every safeguard directly.
#include "presenter/latewarp/latewarp12.hpp"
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
// (The presenter is started through Explorer: no filesystem path can be passed on the command line.)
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

// Which nvngx_latewarp.dll to use (E038): only one that passes verification - version, SHA-256 - is ever loaded.
struct LatewarpChoice {
    std::filesystem::path dir;
    const char* source = "";
    ModuleExpectation expect{};
    LatewarpModuleInfo info{};
    ModuleCheckResult check{};
};

// In turn: `env_dir` (FW_LATEWARP_DIR) - set, it alone counts; next to the presenter, if it verifies (another version there is passed
// over); Data/dependencies/latewarp/310.7 above it. `inspect(dll)` reads a file's version and digest (LatewarpModuleInfo, not loaded
// if there is no such file) - passed in for the tests. check.ok false: check.reason says why, for the log and the panel.
template <typename InspectFn>
inline LatewarpChoice choose_latewarp(const std::filesystem::path& env_dir, const std::filesystem::path& presenter_dir,
                                      const std::string& sha256, InspectFn&& inspect) {
    auto look = [&](const std::filesystem::path& dir, const char* source) {
        LatewarpChoice c;
        std::error_code ec;
        c.dir = dir;
        c.source = source;
        c.expect.expected_dll = std::filesystem::absolute(dir, ec) / L"nvngx_latewarp.dll";
        c.expect.min_major = 310;
        c.expect.min_minor = 7;
        c.expect.expected_sha256 = sha256;
        c.info = inspect(c.expect.expected_dll);
        c.check = c.info.loaded ? verify_latewarp_module(c.info, c.expect, true)
                                : ModuleCheckResult{false, "no nvngx_latewarp.dll in " + dir.u8string()};
        return c;
    };
    if (!env_dir.empty()) return look(env_dir, "FW_LATEWARP_DIR");
    LatewarpChoice beside = look(presenter_dir, "presenter-folder");
    if (beside.check.ok) return beside;
    const auto permanent = find_permanent_latewarp_310_7_dir(presenter_dir);
    if (!permanent.empty()) return look(permanent, "permanent-310.7-discovery");
    return beside;
}

// Reads the file on disk, as choose_latewarp's `inspect`.
inline LatewarpModuleInfo inspect_latewarp_file(const std::filesystem::path& dll) {
    LatewarpModuleInfo info{};
    std::error_code ec;
    if (!std::filesystem::is_regular_file(dll, ec) || ec) return info;
    info.loaded = true;
    info.module_count = 1;
    info.path = dll;
    file_version_info(dll, info.version, info.version_string);
    sha256_file(dll, info.sha256);
    return info;
}

enum class HybridMaskMode {
    kStandard,              // no mask at all (no trusted HUD layers, no generic mask built)
    kExactViewmodel,        // the game adapter's exact R8 viewmodel coverage as NoWarpMask + trusted HUD
    kTrustedHudOnly,        // trusted HUD layers, no viewmodel out this frame -> null NoWarpMask
    kFallbackStandardMask,  // no trusted HUD layers (or hands_by_motion) -> the generic no_warp_mask
};

struct HybridPolicyInput {
    bool frame_generation = false;
    bool trusted_hud_layers = false;
    bool viewmodel_enabled = false;
    bool has_exact_viewmodel = false;
    bool has_standard_mask = false;
    bool hands_by_motion = false;  // (Settings::hands_by_motion: the generic mask, hands only, beside trusted HUD layers)
};

struct HybridDecision {
    bool active = false;
    HybridMaskMode mask_mode = HybridMaskMode::kStandard;
    const char* reason = "off";
};

inline HybridDecision decide_nvidia_hybrid(const HybridPolicyInput& in) {
    if (in.frame_generation) return {false, HybridMaskMode::kStandard, "not with the game's frame generation"};
    if (in.trusted_hud_layers && in.viewmodel_enabled && in.has_exact_viewmodel) {
        return {true, HybridMaskMode::kExactViewmodel, "exact viewmodel mask + trusted HUD layers"};
    }
    if (in.trusted_hud_layers && !in.viewmodel_enabled && in.hands_by_motion && in.has_standard_mask) {
        return {true, HybridMaskMode::kFallbackStandardMask, "trusted HUD layers, the weapon by its motion"};
    }
    if (in.trusted_hud_layers) {
        return {true, HybridMaskMode::kTrustedHudOnly, "trusted HUD layers only (no viewmodel this frame)"};
    }
    return {true, in.has_standard_mask ? HybridMaskMode::kFallbackStandardMask : HybridMaskMode::kStandard,
            "no trusted HUD layers; falling back to standard mask"};
}

}  // namespace fw
