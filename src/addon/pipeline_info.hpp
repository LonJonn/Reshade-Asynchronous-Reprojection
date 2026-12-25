#pragma once
// What the HUD paths, the probes and the adapter host read from a pipeline as the game makes it.
#include <reshade.hpp>
#include <cstdint>

namespace fw {
// How render target 0 is drawn into: 0 overwrite, 1 alpha blending (source alpha or premultiplied), 2 other.
inline std::uint8_t blend_kind(const reshade::api::blend_desc& b) {
    using reshade::api::blend_factor;
    if (!b.blend_enable[0]) return 0;
    const blend_factor s = b.source_color_blend_factor[0], d = b.dest_color_blend_factor[0];
    return (s == blend_factor::source_alpha || s == blend_factor::one) && d == blend_factor::one_minus_source_alpha ? 1 : 2;
}
// A fingerprint of a shader's bytecode, the same in every run (FNV-1a; 0: none).
inline std::uint32_t shader_hash(const reshade::api::shader_desc& s) {
    if (!s.code || !s.code_size) return 0;
    std::uint32_t h = 2166136261u;
    const auto* b = static_cast<const std::uint8_t*>(s.code);
    for (std::size_t i = 0; i < s.code_size; ++i) h = (h ^ b[i]) * 16777619u;
    return h ? h : 1;
}
}
