// E033 decisive GPU test: NVIDIA Reflex 2 Frame Warp (310.7) NoWarpMask and trusted HUD semantics.
// Exercises:
//   1. Strict runtime module verification (path, file version, SHA-256, single loaded DLL - no silent 310.2 or XPAR fallback).
//   2. Unmasked 310.7 control (rotation + full depth-dependent translation parallax + weapon displacement).
//   3. Zero-coverage (all 0) and full-coverage (all 1) NoWarpMask polarity & activity checks.
//   4. Realistic first-person weapon silhouette (angled barrel/receiver/grip + hollow optic window + 1/8-step antialiased rim)
//      with high-contrast world motion across yaw, pitch, lateral strafe, and combined yaw+strafe:
//      measures retained interior coverage, hollow window passthrough, displaced weapon ghosts, reveal-band quality, and world motion.
//   5. Dedicated 9-band fractional coverage calibration ladder (0/8..8/8) classifying binary threshold vs continuous blend behavior.
//   6. Trusted HUD (HudlessColor + UIColorAlpha): opaque retention, zero displaced HUD ghosts, HUD-once verification, and
//      UsePremultiplyUIAlpha=0 vs 1 discrimination on 50% translucent HUD (straight vs premultiplied).
//   7. Fixed-pose reuse stability (fresh registration + 3 reuses) and clean NoWarpMask -> null transition.
//   8. End-to-end Producer -> Renderer::ingest (kViewmodel + kHudless -> cs_hudless_ui) -> Latewarp12 hybrid roundtrip.
#include "addon/producer.hpp"
#include "presenter/latewarp12.hpp"
#include "presenter/nvidia_hybrid.hpp"
#include "presenter/pose.hpp"
#include "presenter/renderer.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace fw;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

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

float half_to_float(std::uint16_t h) {
    const std::uint32_t sign = (h >> 15) & 1u, exp = (h >> 10) & 31u, mant = h & 1023u;
    if (exp == 0) return (sign ? -1.0f : 1.0f) * std::ldexp(static_cast<float>(mant), -24);
    if (exp == 31) return 0.0f;
    return (sign ? -1.0f : 1.0f) * std::ldexp(static_cast<float>(mant + 1024u), static_cast<int>(exp) - 25);
}

std::uint8_t to_u8(float v) {
    const float c = std::clamp(v, 0.0f, 1.0f);
    return static_cast<std::uint8_t>(std::lround(c * 255.0f));
}

struct Rgb {
    float r = 0, g = 0, b = 0;
};

Rgb sample_half4(const std::vector<std::uint16_t>& px, std::uint32_t w, std::uint32_t x, std::uint32_t y) {
    const std::size_t idx = (static_cast<std::size_t>(y) * w + x) * 4u;
    return {half_to_float(px[idx + 0]), half_to_float(px[idx + 1]), half_to_float(px[idx + 2])};
}

Rgb sample_u8_4(const std::vector<std::uint8_t>& px, std::uint32_t w, std::uint32_t x, std::uint32_t y) {
    const std::size_t idx = (static_cast<std::size_t>(y) * w + x) * 4u;
    return {px[idx + 0] / 255.0f, px[idx + 1] / 255.0f, px[idx + 2] / 255.0f};
}

float rgb_l1(const Rgb& a, const Rgb& b) {
    return (std::fabs(a.r - b.r) + std::fabs(a.g - b.g) + std::fabs(a.b - b.b)) / 3.0f;
}

float weapon_chroma(const Rgb& c) { return c.g - std::max(c.r, c.b); }
float hud_chroma(const Rgb& c) { return c.r - std::max(c.g, c.b); }

struct RectI {
    std::uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool contains(std::uint32_t x, std::uint32_t y) const { return x >= x0 && x < x1 && y >= y0 && y < y1; }
};

// Analytical first-person weapon silhouette in normalized screen coordinates [0, 1]^2.
// Placed in lower-right quadrant with angled barrel, receiver, grip, iron sight, and a hollow optic window.
bool inside_weapon_point(float u, float v) {
    // Receiver + angled barrel going up-left toward screen center-right.
    const float bx = u - 0.68f, by = v - 0.72f;
    // Rotate by -26 deg so the barrel has diagonal antialiased edges across many scanlines.
    constexpr float kCos = 0.898794f, kSin = 0.438371f;
    const float rx = bx * kCos + by * kSin;
    const float ry = -bx * kSin + by * kCos;
    const bool barrel = (rx >= -0.22f && rx <= 0.24f && ry >= -0.045f && ry <= 0.055f);
    // Lower receiver & forearm block touching bottom-right edge.
    const bool grip = (u >= 0.64f && u <= 0.90f && v >= 0.72f && v <= 0.99f);
    // Angled stock / hand support.
    const bool hand = (u >= 0.56f && u <= 0.72f && v >= 0.80f && v <= 0.98f && (v - 0.80f) >= 0.45f * (0.64f - u));
    // Front iron sight post (triangular spike on top of barrel).
    const bool sight = (rx >= -0.18f && rx <= -0.12f && ry >= -0.10f && ry <= -0.045f &&
                        std::fabs(rx + 0.15f) <= 0.03f * ((ry + 0.10f) / 0.055f));
    // Hollow optic ring mounted on receiver: outer radius 0.068, inner clear window radius 0.038 (world must warp inside!).
    const float ox = (u - 0.67f) * (16.0f / 9.0f);
    const float oy = (v - 0.57f);
    const float od2 = ox * ox + oy * oy;
    const bool optic_ring = (od2 <= 0.068f * 0.068f) && (od2 >= 0.038f * 0.038f);
    const bool optic_mount = (u >= 0.65f && u <= 0.69f && v >= 0.62f && v <= 0.69f);
    return barrel || grip || hand || sight || optic_ring || optic_mount;
}

bool inside_optic_window(float u, float v) {
    const float ox = (u - 0.67f) * (16.0f / 9.0f);
    const float oy = (v - 0.57f);
    return (ox * ox + oy * oy) <= 0.028f * 0.028f;
}

// 8-sample MSAA-like coverage matching Anomaly's 1/8-step R8 viewmodel coverage.
int weapon_coverage_8(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h) {
    static constexpr float kOff[8][2] = {
        {0.0625f, 0.1875f}, {0.3125f, 0.0625f}, {0.5625f, 0.3125f}, {0.8125f, 0.1875f},
        {0.1875f, 0.5625f}, {0.4375f, 0.8125f}, {0.6875f, 0.6875f}, {0.9375f, 0.9375f},
    };
    int hits = 0;
    for (const auto& o : kOff) {
        const float u = (static_cast<float>(x) + o[0]) / static_cast<float>(w);
        const float v = (static_cast<float>(y) + o[1]) / static_cast<float>(h);
        if (inside_weapon_point(u, v)) ++hits;
    }
    return hits;
}

struct SceneData {
    std::uint32_t w = 0, h = 0, dw = 0, dh = 0;
    std::vector<std::uint8_t> hudless_rgba;
    std::vector<std::uint8_t> backbuffer_rgba;
    std::vector<std::uint8_t> ui_straight_rgba;
    std::vector<std::uint8_t> ui_premul_rgba;
    std::vector<std::uint8_t> ui_zero_rgba;
    std::vector<std::uint8_t> mask_zero_r8;
    std::vector<std::uint8_t> mask_full_r8;
    std::vector<std::uint8_t> mask_weapon_r8;     // pure weapon silhouette only (no ladder contamination)
    std::vector<std::uint8_t> ladder_color_rgba;  // dedicated 9-band fractional calibration ladder over moving world
    std::vector<std::uint8_t> mask_ladder_r8;     // R8 0/8..8/8 on ladder bands, 0 elsewhere
    std::vector<float> depth_r32;
    std::vector<std::uint16_t> motion_rg16f;      // zeros

    RectI post_rect;          // mid-depth landmark post (Z=250)
    RectI hud_opaque_tl;      // opaque top-left HUD badge
    RectI hud_opaque_bl;      // opaque bottom-left health bar
    RectI hud_trans_tr;       // 50% translucent top-right HUD panel
    std::array<RectI, 9> ladder_bands;  // 9 fractional coverage bands: 0/8 .. 8/8
    std::vector<std::uint8_t> weapon_near_exclusion;  // 1 within 3 px of any weapon silhouette pixel
};

SceneData build_scene(std::uint32_t w, std::uint32_t h, std::uint32_t dw, std::uint32_t dh) {
    SceneData s{};
    s.w = w;
    s.h = h;
    s.dw = dw;
    s.dh = dh;
    const std::size_t n = static_cast<std::size_t>(w) * h;
    s.hudless_rgba.resize(n * 4u, 0);
    s.backbuffer_rgba.resize(n * 4u, 0);
    s.ui_straight_rgba.resize(n * 4u, 0);
    s.ui_premul_rgba.resize(n * 4u, 0);
    s.ui_zero_rgba.resize(n * 4u, 0);
    s.mask_zero_r8.resize(n, 0);
    s.mask_full_r8.resize(n, 255);
    s.mask_weapon_r8.resize(n, 0);
    s.ladder_color_rgba.resize(n * 4u, 0);
    s.mask_ladder_r8.resize(n, 0);
    s.depth_r32.resize(static_cast<std::size_t>(dw) * dh, 0.01f);
    s.motion_rg16f.resize(static_cast<std::size_t>(dw) * dh * 2u, 0);
    s.weapon_near_exclusion.resize(n, 0);

    // Mid-depth world landmark post at Z = 250 (reversed-Z depth 0.04, near = 10) on the left side.
    s.post_rect = {w * 20u / 100u, h * 30u / 100u, w * 28u / 100u, h * 76u / 100u};
    // Trusted HUD regions.
    s.hud_opaque_tl = {w * 4u / 100u, h * 5u / 100u, w * 14u / 100u, h * 14u / 100u};
    s.hud_opaque_bl = {w * 4u / 100u, h * 86u / 100u, w * 24u / 100u, h * 92u / 100u};
    s.hud_trans_tr = {w * 74u / 100u, h * 6u / 100u, w * 92u / 100u, h * 20u / 100u};

    // 9-band fractional coverage calibration ladder (0/8..8/8) stacked vertically at x = 38% W, narrow enough
    // (< half the +5 deg yaw shift = 0.0437*H) that any warped pixel inside a band samples 100% pure world to its right.
    const std::uint32_t band_w = std::max(12u, static_cast<std::uint32_t>(std::lround(0.020 * h)));
    const std::uint32_t band_h = std::max(14u, h * 32u / 1000u);
    const std::uint32_t band_gap = std::max(4u, h * 8u / 1000u);
    const std::uint32_t ladder_x0 = w * 38u / 100u;
    const std::uint32_t ladder_y0 = h * 6u / 100u;
    for (std::uint32_t k = 0; k < 9u; ++k) {
        const std::uint32_t by0 = ladder_y0 + k * (band_h + band_gap);
        s.ladder_bands[k] = {ladder_x0, by0, std::min(w, ladder_x0 + band_w), std::min(h, by0 + band_h)};
    }

    const Rgb weapon_rgb{0.08f, 0.96f, 0.14f};
    const Rgb hud_rgb{0.98f, 0.36f, 0.04f};
    const Rgb post_rgb{0.76f, 0.14f, 0.90f};
    const std::uint32_t cx = w / 2u, cy = h / 2u;

    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w; ++x) {
            // High-contrast world stripes + world reference bars.
            const bool stripe_x = ((x / 16u) & 1u) != 0;
            const bool stripe_y = ((y / 48u) & 1u) != 0;
            Rgb world = stripe_x ? Rgb{0.10f, 0.38f, 0.88f} : Rgb{0.08f, 0.10f, 0.14f};
            if (stripe_y) {
                world.r += 0.04f;
                world.b += 0.06f;
            }
            if (s.post_rect.contains(x, y)) world = post_rgb;
            // White vertical reference bar at center column (x = W/2, +/- 4 px) and blue-white horizontal bar (y = H/2).
            if (x >= cx - 4u && x < cx + 4u) world = {0.95f, 0.95f, 0.98f};
            if (y >= cy - 4u && y < cy + 4u && (x < cx - 32u || x > cx + 32u)) world = {0.20f, 0.62f, 0.98f};

            // Weapon silhouette coverage (8-step MSAA), pure without ladder contamination.
            const int cov8 = weapon_coverage_8(x, y, w, h);
            const float alpha_vm = cov8 / 8.0f;
            const std::uint8_t sil_u8 = static_cast<std::uint8_t>(std::lround(alpha_vm * 255.0f));

            // Composite pure weapon onto world for hudless frame.
            const Rgb hudless{
                alpha_vm * weapon_rgb.r + (1.0f - alpha_vm) * world.r,
                alpha_vm * weapon_rgb.g + (1.0f - alpha_vm) * world.g,
                alpha_vm * weapon_rgb.b + (1.0f - alpha_vm) * world.b,
            };

            // Dedicated 9-band fractional calibration ladder (0/8..8/8) for Phase 5 only.
            int ladder_k = -1;
            for (int k = 0; k < 9; ++k) {
                if (s.ladder_bands[k].contains(x, y)) {
                    ladder_k = k;
                    break;
                }
            }
            const float alpha_lad = ladder_k >= 0 ? (ladder_k / 8.0f) : 0.0f;
            const Rgb lad_rgb{
                alpha_lad * weapon_rgb.r + (1.0f - alpha_lad) * world.r,
                alpha_lad * weapon_rgb.g + (1.0f - alpha_lad) * world.g,
                alpha_lad * weapon_rgb.b + (1.0f - alpha_lad) * world.b,
            };

            // Trusted HUD layer (opaque elements + center crosshair + 50% translucent panel).
            float hud_a = 0.0f;
            const bool crosshair =
                ((y >= cy - 1u && y <= cy + 1u && ((x >= cx - 18u && x <= cx - 6u) || (x >= cx + 6u && x <= cx + 18u))) ||
                 (x >= cx - 1u && x <= cx + 1u && ((y >= cy - 18u && y <= cy - 6u) || (y >= cy + 6u && y <= cy + 18u))));
            if (s.hud_opaque_tl.contains(x, y) || s.hud_opaque_bl.contains(x, y) || crosshair) {
                hud_a = 1.0f;
            } else if (s.hud_trans_tr.contains(x, y)) {
                hud_a = 0.5f;
            }
            const Rgb bb{
                hud_a * hud_rgb.r + (1.0f - hud_a) * hudless.r,
                hud_a * hud_rgb.g + (1.0f - hud_a) * hudless.g,
                hud_a * hud_rgb.b + (1.0f - hud_a) * hudless.b,
            };

            const std::size_t p = static_cast<std::size_t>(y) * w + x;
            const std::size_t p4 = p * 4u;
            s.hudless_rgba[p4 + 0] = to_u8(hudless.r);
            s.hudless_rgba[p4 + 1] = to_u8(hudless.g);
            s.hudless_rgba[p4 + 2] = to_u8(hudless.b);
            s.hudless_rgba[p4 + 3] = 255;

            s.ladder_color_rgba[p4 + 0] = to_u8(lad_rgb.r);
            s.ladder_color_rgba[p4 + 1] = to_u8(lad_rgb.g);
            s.ladder_color_rgba[p4 + 2] = to_u8(lad_rgb.b);
            s.ladder_color_rgba[p4 + 3] = 255;

            s.backbuffer_rgba[p4 + 0] = to_u8(bb.r);
            s.backbuffer_rgba[p4 + 1] = to_u8(bb.g);
            s.backbuffer_rgba[p4 + 2] = to_u8(bb.b);
            s.backbuffer_rgba[p4 + 3] = 255;

            if (hud_a > 0.0f) {
                s.ui_straight_rgba[p4 + 0] = to_u8(hud_rgb.r);
                s.ui_straight_rgba[p4 + 1] = to_u8(hud_rgb.g);
                s.ui_straight_rgba[p4 + 2] = to_u8(hud_rgb.b);
                s.ui_straight_rgba[p4 + 3] = to_u8(hud_a);

                s.ui_premul_rgba[p4 + 0] = to_u8(hud_rgb.r * hud_a);
                s.ui_premul_rgba[p4 + 1] = to_u8(hud_rgb.g * hud_a);
                s.ui_premul_rgba[p4 + 2] = to_u8(hud_rgb.b * hud_a);
                s.ui_premul_rgba[p4 + 3] = to_u8(hud_a);
            }
            s.mask_weapon_r8[p] = sil_u8;
            s.mask_ladder_r8[p] = static_cast<std::uint8_t>(std::lround(alpha_lad * 255.0f));
        }
    }

    // Build 3 px dilation exclusion mask around weapon + ladder so ghost counting only inspects true exterior pixels.
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w; ++x) {
            if (s.mask_weapon_r8[static_cast<std::size_t>(y) * w + x] == 0) continue;
            const std::uint32_t y0 = y > 3u ? y - 3u : 0u;
            const std::uint32_t y1 = std::min(h, y + 4u);
            const std::uint32_t x0 = x > 3u ? x - 3u : 0u;
            const std::uint32_t x1 = std::min(w, x + 4u);
            for (std::uint32_t yy = y0; yy < y1; ++yy) {
                for (std::uint32_t xx = x0; xx < x1; ++xx) {
                    s.weapon_near_exclusion[static_cast<std::size_t>(yy) * w + xx] = 1;
                }
            }
        }
    }

    // Depth at render resolution (DW x DH), reversed-Z (near = 10):
    //   world wall Z=1000 -> 0.01
    //   mid-depth post Z=250 -> 0.04
    //   weapon interior -> 0.50 (first-person near slice [0.4, 0.6])
    for (std::uint32_t dy = 0; dy < dh; ++dy) {
        for (std::uint32_t dx = 0; dx < dw; ++dx) {
            const std::uint32_t ox = std::min(w - 1u, static_cast<std::uint32_t>((static_cast<double>(dx) + 0.5) * w / dw));
            const std::uint32_t oy = std::min(h - 1u, static_cast<std::uint32_t>((static_cast<double>(dy) + 0.5) * h / dh));
            float z = 0.01f;
            if (s.post_rect.contains(ox, oy)) z = 0.04f;
            if (s.mask_weapon_r8[static_cast<std::size_t>(oy) * w + ox] >= 128u) z = 0.50f;
            s.depth_r32[static_cast<std::size_t>(dy) * dw + dx] = z;
        }
    }
    return s;
}

bool upload_texture_2d(ID3D12Device* dev, ID3D12GraphicsCommandList* list, std::vector<ComPtr<ID3D12Resource>>& keep_uploads,
                       std::uint32_t w, std::uint32_t h, DXGI_FORMAT fmt, std::uint32_t bpp, const void* src_bytes,
                       D3D12_RESOURCE_STATES final_state, ComPtr<ID3D12Resource>& out_tex) {
    D3D12_HEAP_PROPERTIES def_heap{};
    def_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC td{};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = w;
    td.Height = h;
    td.DepthOrArraySize = 1;
    td.MipLevels = 1;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    if (FAILED(dev->CreateCommittedResource(&def_heap, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                            IID_PPV_ARGS(&out_tex)))) {
        return false;
    }

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT num_rows = 0;
    UINT64 row_bytes = 0, total_bytes = 0;
    dev->GetCopyableFootprints(&td, 0, 1, 0, &fp, &num_rows, &row_bytes, &total_bytes);

    D3D12_HEAP_PROPERTIES up_heap{};
    up_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = total_bytes;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> upload;
    if (FAILED(dev->CreateCommittedResource(&up_heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                            IID_PPV_ARGS(&upload)))) {
        return false;
    }
    std::uint8_t* mapped = nullptr;
    if (FAILED(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) return false;
    const auto* src = static_cast<const std::uint8_t*>(src_bytes);
    const std::size_t src_pitch = static_cast<std::size_t>(w) * bpp;
    for (std::uint32_t row = 0; row < h; ++row) {
        std::memcpy(mapped + fp.Offset + static_cast<std::size_t>(row) * fp.Footprint.RowPitch, src + static_cast<std::size_t>(row) * src_pitch,
                    src_pitch);
    }
    upload->Unmap(0, nullptr);

    D3D12_TEXTURE_COPY_LOCATION dst_loc{};
    dst_loc.pResource = out_tex.Get();
    dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst_loc.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION src_loc{};
    src_loc.pResource = upload.Get();
    src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src_loc.PlacedFootprint = fp;
    list->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);

    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {out_tex.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COPY_DEST, final_state};
    list->ResourceBarrier(1, &b);
    keep_uploads.push_back(upload);
    return true;
}

double find_white_bar_x(const std::vector<std::uint16_t>& px, std::uint32_t w, std::uint32_t h) {
    // Sample central band away from HUD and ladder (y in [0.32*H, 0.46*H]).
    const std::uint32_t y0 = h * 32u / 100u, y1 = h * 46u / 100u;
    double best = -1.0, pos = -1.0;
    for (std::uint32_t x = 0; x < w; ++x) {
        double sum = 0.0;
        for (std::uint32_t y = y0; y < y1; ++y) {
            const Rgb c = sample_half4(px, w, x, y);
            sum += (c.r + c.g + c.b) / 3.0;
        }
        if (sum > best) {
            best = sum;
            pos = static_cast<double>(x);
        }
    }
    return pos;
}

double find_post_centroid_x(const std::vector<std::uint16_t>& px, std::uint32_t w, std::uint32_t h) {
    const std::uint32_t y0 = h * 35u / 100u, y1 = h * 70u / 100u;
    double sum_x = 0.0, weight = 0.0;
    for (std::uint32_t y = y0; y < y1; ++y) {
        for (std::uint32_t x = 0; x < w / 2u; ++x) {
            const Rgb c = sample_half4(px, w, x, y);
            // Post is magenta-purple: R > 0.55, B > 0.65, G < 0.30.
            const double m = std::min(c.r, c.b) - c.g;
            if (m > 0.35) {
                sum_x += static_cast<double>(x) * m;
                weight += m;
            }
        }
    }
    return weight > 0.0 ? sum_x / weight : -1.0;
}

struct PoseMetrics {
    std::string name;
    double yaw_deg = 0, pitch_deg = 0, side = 0;
    double world_bar_shift_px = 0;
    double post_shift_px = 0;
    double weapon_retained_frac = 0;
    double weapon_interior_mae = 0;
    std::uint64_t weapon_interior_px = 0;
    std::uint64_t weapon_ghost_px = 0;
    double weapon_ghost_pct_of_sil = 0;
    double optic_window_diff_vs_source = 0;
    double hud_opaque_retained_frac = 0;
    double hud_opaque_mae = 0;
    std::uint64_t hud_ghost_px = 0;
    double reveal_band_green_frac = 0;
};

PoseMetrics evaluate_metrics(const std::string& name, double yaw_deg, double pitch_deg, double side, const SceneData& sc,
                             const std::vector<std::uint16_t>& out_px, double ref_bar_x, double ref_post_x,
                             bool expect_hud_present) {
    PoseMetrics m{};
    m.name = name;
    m.yaw_deg = yaw_deg;
    m.pitch_deg = pitch_deg;
    m.side = side;
    m.world_bar_shift_px = find_white_bar_x(out_px, sc.w, sc.h) - ref_bar_x;
    m.post_shift_px = find_post_centroid_x(out_px, sc.w, sc.h) - ref_post_x;

    std::uint64_t wp_total = 0, wp_retained = 0, wp_ghosts = 0;
    double wp_mae_sum = 0.0;
    std::uint64_t optic_n = 0;
    double optic_diff_sum = 0.0;
    std::uint64_t hud_total = 0, hud_retained = 0, hud_ghosts = 0;
    double hud_mae_sum = 0.0;
    std::uint64_t reveal_n = 0, reveal_green = 0;

    for (std::uint32_t y = 0; y < sc.h; ++y) {
        for (std::uint32_t x = 0; x < sc.w; ++x) {
            const std::size_t idx = static_cast<std::size_t>(y) * sc.w + x;
            const Rgb out_c = sample_half4(out_px, sc.w, x, y);
            const Rgb src_c = sample_u8_4(expect_hud_present ? sc.backbuffer_rgba : sc.hudless_rgba, sc.w, x, y);
            const std::uint8_t sil = sc.mask_weapon_r8[idx];
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(sc.w);
            const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(sc.h);

            // Weapon interior (full coverage == 255).
            if (sil == 255u) {
                ++wp_total;
                const float d = rgb_l1(out_c, src_c);
                wp_mae_sum += d;
                if (d < 0.05f && weapon_chroma(out_c) > 0.35f) ++wp_retained;
            } else if (sc.weapon_near_exclusion[idx] == 0u) {
                // Exterior pixel far from weapon silhouette: any strong weapon green is a displaced ghost.
                if (weapon_chroma(out_c) > 0.30f) ++wp_ghosts;
            }

            // Reveal band: exterior pixels 4..20 px left or right of weapon silhouette (excluding weapon itself).
            if (sil == 0u && sc.weapon_near_exclusion[idx] == 0u && y >= sc.h * 50u / 100u && x >= sc.w * 40u / 100u && x < sc.w * 96u / 100u) {
                const bool near_wp_x =
                    (x + 18u < sc.w && sc.mask_weapon_r8[static_cast<std::size_t>(y) * sc.w + (x + 18u)] == 255u) ||
                    (x >= 18u && sc.mask_weapon_r8[static_cast<std::size_t>(y) * sc.w + (x - 18u)] == 255u);
                if (near_wp_x) {
                    ++reveal_n;
                    if (weapon_chroma(out_c) > 0.25f) ++reveal_green;
                }
            }

            // Hollow optic window (should warp, not stay frozen!).
            if (inside_optic_window(u, v) && sil == 0u) {
                ++optic_n;
                optic_diff_sum += rgb_l1(out_c, src_c);
            }

            // Opaque HUD elements.
            const bool in_opaque_hud = sc.hud_opaque_tl.contains(x, y) || sc.hud_opaque_bl.contains(x, y);
            const bool in_any_hud = in_opaque_hud || sc.hud_trans_tr.contains(x, y) ||
                                    (x >= sc.w / 2u - 22u && x <= sc.w / 2u + 22u && y >= sc.h / 2u - 22u && y <= sc.h / 2u + 22u);
            if (in_opaque_hud) {
                ++hud_total;
                const float d = rgb_l1(out_c, src_c);
                hud_mae_sum += d;
                if (d < 0.05f && hud_chroma(out_c) > 0.35f) ++hud_retained;
            } else if (!in_any_hud && expect_hud_present) {
                // Exclude 3 px padding around HUD boxes to ignore bilinear/filtering fringe.
                auto pad_in = [](const RectI& r, std::uint32_t px_, std::uint32_t py_) {
                    return px_ + 3u >= r.x0 && px_ < r.x1 + 3u && py_ + 3u >= r.y0 && py_ < r.y1 + 3u;
                };
                if (!pad_in(sc.hud_opaque_tl, x, y) && !pad_in(sc.hud_opaque_bl, x, y) && !pad_in(sc.hud_trans_tr, x, y)) {
                    if (hud_chroma(out_c) > 0.35f) ++hud_ghosts;
                }
            }
        }
    }

    m.weapon_interior_px = wp_total;
    m.weapon_retained_frac = wp_total ? static_cast<double>(wp_retained) / static_cast<double>(wp_total) : 0.0;
    m.weapon_interior_mae = wp_total ? wp_mae_sum / static_cast<double>(wp_total) : 0.0;
    m.weapon_ghost_px = wp_ghosts;
    m.weapon_ghost_pct_of_sil = wp_total ? 100.0 * static_cast<double>(wp_ghosts) / static_cast<double>(wp_total) : 0.0;
    m.optic_window_diff_vs_source = optic_n ? optic_diff_sum / static_cast<double>(optic_n) : 0.0;
    m.hud_opaque_retained_frac = hud_total ? static_cast<double>(hud_retained) / static_cast<double>(hud_total) : 0.0;
    m.hud_opaque_mae = hud_total ? hud_mae_sum / static_cast<double>(hud_total) : 0.0;
    m.hud_ghost_px = hud_ghosts;
    m.reveal_band_green_frac = reveal_n ? static_cast<double>(reveal_green) / static_cast<double>(reveal_n) : 0.0;
    return m;
}

struct LadderBucket {
    int k = 0;
    std::uint64_t pixels = 0;
    double mae_vs_source = 0;
    double mae_vs_unmasked_warp = 0;
    double mae_vs_ideal_blend = 0;
    double held_frac = 0;
    double warped_frac = 0;
};

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else out.push_back(c);
    }
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    fs::path latewarp_dir;
    std::string expect_sha256 = kLatewarp310_7Sha256;
    bool require_310_7 = true;
    std::uint32_t W = 1280, H = 720;
    double depth_scale = 0.75;
    fs::path json_out;
    fs::path probe_dir;

    if (const char* env_dir = std::getenv("FW_LATEWARP_DIR")) {
        if (*env_dir) latewarp_dir = fs::path(env_dir);
    }

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto need_val = [&](const char* opt) -> const char* {
            if (i + 1 >= argc) {
                std::printf("ERROR: missing value for %s\n", opt);
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "--latewarp-dir") latewarp_dir = fs::path(need_val("--latewarp-dir"));
        else if (arg == "--expect-sha256") expect_sha256 = need_val("--expect-sha256");
        else if (arg == "--allow-any-version") require_310_7 = false;
        else if (arg == "--width") W = static_cast<std::uint32_t>(std::atoi(need_val("--width")));
        else if (arg == "--height") H = static_cast<std::uint32_t>(std::atoi(need_val("--height")));
        else if (arg == "--depth-scale") depth_scale = std::atof(need_val("--depth-scale"));
        else if (arg == "--json") json_out = fs::path(need_val("--json"));
        else if (arg == "--probe") probe_dir = fs::path(need_val("--probe"));
        else if (arg == "--help" || arg == "-h") {
            std::printf("Usage: latewarp_mask_tests --latewarp-dir <dir> [--expect-sha256 <hex|none>] [--allow-any-version]\n"
                        "                           [--width W] [--height H] [--depth-scale F] [--json <file>]\n");
            return 0;
        } else {
            std::printf("ERROR: unknown argument: %s\n", arg.c_str());
            return 2;
        }
    }

    if (latewarp_dir.empty()) {
        std::printf("ERROR: --latewarp-dir (or FW_LATEWARP_DIR) is required. Refusing to silently fall back to 310.2 or XPAR.\n");
        return 2;
    }
    if (W < 320 || H < 240 || depth_scale <= 0.1 || depth_scale > 1.0) {
        std::printf("ERROR: invalid dimensions %ux%u or depth scale %.3f\n", W, H, depth_scale);
        return 2;
    }
    const std::uint32_t DW = std::max(64u, static_cast<std::uint32_t>(std::lround(W * depth_scale)));
    const std::uint32_t DH = std::max(64u, static_cast<std::uint32_t>(std::lround(H * depth_scale)));

    const fs::path expected_dll = fs::absolute(latewarp_dir) / L"nvngx_latewarp.dll";
    if (!fs::is_regular_file(expected_dll)) {
        std::printf("FAIL: expected Latewarp DLL not found: %s\n", expected_dll.u8string().c_str());
        return 1;
    }

    ModuleExpectation mod_expect{};
    mod_expect.expected_dll = expected_dll;
    if (require_310_7) {
        mod_expect.min_major = 310;
        mod_expect.min_minor = 7;
    }
    if (ascii_upper(expect_sha256) != "NONE" && !expect_sha256.empty()) {
        mod_expect.expected_sha256 = expect_sha256;
    }

    // Pre-check DLL on disk BEFORE NGX init so a misconfigured 310.2 directory fails immediately with clear diagnostics.
    {
        LatewarpModuleInfo disk_info{};
        disk_info.loaded = true;
        disk_info.module_count = 1;
        disk_info.path = expected_dll;
        file_version_info(expected_dll, disk_info.version, disk_info.version_string);
        sha256_file(expected_dll, disk_info.sha256);
        std::printf("DISK RUNTIME: path=%s version=%s sha256=%s\n",
                    disk_info.path.u8string().c_str(), disk_info.version_string.c_str(), disk_info.sha256.c_str());
        const auto pre = verify_latewarp_module(disk_info, mod_expect, true);
        if (!pre.ok) {
            std::printf("FAIL: pre-flight DLL check failed: %s\n", pre.reason.c_str());
            return 1;
        }
    }

    // Create NVIDIA D3D12 device (never silently pass if missing!).
    ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) {
        std::printf("FAIL: CreateDXGIFactory2 failed\n");
        return 1;
    }
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        adapter->GetDesc1(&d);
        if (d.VendorId == 0x10DE) break;
        adapter.Reset();
    }
    if (!adapter) {
        std::printf("FAIL: no NVIDIA adapter found (refusing false pass)\n");
        return 1;
    }
    DXGI_ADAPTER_DESC1 ad{};
    adapter->GetDesc1(&ad);
    std::printf("ADAPTER: %ls (size=%ux%u, depth=%ux%u)\n", ad.Description, W, H, DW, DH);

    ComPtr<ID3D12Device> game;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&game)))) {
        std::printf("FAIL: D3D12CreateDevice failed\n");
        return 1;
    }
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(game->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) ||
        FAILED(game->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))) ||
        FAILED(game->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list)))) {
        std::printf("FAIL: game queue/list setup failed\n");
        return 1;
    }

    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"FwLatewarpMaskTest";
    RegisterClassW(&wc);
    HWND window = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, wc.lpszClassName, L"E033 Latewarp Mask Test", WS_POPUP, 0, 0,
                                  static_cast<int>(W), static_cast<int>(H), nullptr, nullptr, wc.hInstance, nullptr);
    if (!window) {
        std::printf("FAIL: hidden test window creation failed\n");
        return 1;
    }

    const DXGI_FORMAT kColour = DXGI_FORMAT_R8G8B8A8_UNORM;
    Producer producer;
    if (!producer.attach(game.Get())) {
        std::printf("FAIL: producer.attach failed\n");
        return 1;
    }
    producer.set_swapchain(window, W, H, kColour, 0);

    // Build procedural high-contrast weapon + HUD + fractional ladder scene.
    const SceneData sc = build_scene(W, H, DW, DH);
    std::vector<ComPtr<ID3D12Resource>> game_uploads;
    ComPtr<ID3D12Resource> g_bb, g_hudless, g_depth, g_cover, g_motion;
    if (!upload_texture_2d(game.Get(), list.Get(), game_uploads, W, H, kColour, 4, sc.backbuffer_rgba.data(), D3D12_RESOURCE_STATE_PRESENT, g_bb) ||
        !upload_texture_2d(game.Get(), list.Get(), game_uploads, W, H, kColour, 4, sc.hudless_rgba.data(), D3D12_RESOURCE_STATE_COMMON, g_hudless) ||
        !upload_texture_2d(game.Get(), list.Get(), game_uploads, DW, DH, DXGI_FORMAT_R32_FLOAT, 4, sc.depth_r32.data(), D3D12_RESOURCE_STATE_COMMON, g_depth) ||
        !upload_texture_2d(game.Get(), list.Get(), game_uploads, DW, DH, DXGI_FORMAT_R16G16_FLOAT, 4, sc.motion_rg16f.data(), D3D12_RESOURCE_STATE_COMMON, g_motion) ||
        !upload_texture_2d(game.Get(), list.Get(), game_uploads, W, H, DXGI_FORMAT_R8_UNORM, 1, sc.mask_weapon_r8.data(), D3D12_RESOURCE_STATE_COMMON, g_cover)) {
        std::printf("FAIL: game scene texture upload failed\n");
        return 1;
    }

    const float aspect = static_cast<float>(W) / static_cast<float>(H);
    const float znear = 10.0f;
    Camera cam{};
    const float proj[16] = {1.0f / aspect, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, znear, 0};
    std::memcpy(cam.view_to_clip, proj, sizeof(proj));
    for (int i = 0; i < 16; i += 5) cam.clip_to_prev_clip[i] = 1.0f;
    cam.right[1] = 1;
    cam.up[2] = 1;
    cam.fwd[0] = 1;
    cam.near_plane = znear;
    cam.fov = 1.5708f;
    cam.aspect = aspect;
    cam.depth_inverted = 1;
    cam.valid = 1;

    const std::uint64_t kFrameId = 101;
    producer.on_constants(kFrameId, cam);
    producer.on_tag(kFrameId, kDepth, g_depth.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, DW, DH, list.Get());
    producer.on_tag(kFrameId, kMotion, g_motion.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, DW, DH, list.Get());
    producer.on_tag(kFrameId, kHudless, g_hudless.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, W, H, list.Get());
    producer.on_tag(kFrameId, kViewmodel, g_cover.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, W, H, list.Get());
    const auto token = producer.begin_present(g_bb.Get(), list.Get());
    EXPECT(token != 0, "producer begin_present succeeded");
    list->Close();
    ID3D12CommandList* game_lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, game_lists);
    producer.finish_present(queue.Get(), token);
    ComPtr<ID3D12Fence> gf;
    game->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gf));
    queue->Signal(gf.Get(), 1);
    while (gf->GetCompletedValue() < 1) Sleep(1);

    const Shared& sh = *producer.shared();
    int slot = -1;
    for (int i = 0; i < kSlots; ++i) {
        if (sh.slots[i].state == kReady && sh.slots[i].frame_id == kFrameId) slot = i;
    }
    if (slot < 0) {
        std::printf("FAIL: published slot not found\n");
        return 1;
    }
    // Set Anomaly-style first-person depth slice matching weapon interior depth (0.50 in [0.4, 0.6]).
    const_cast<SlotMeta&>(sh.slots[slot]).fp_depth[0] = 0.4f;
    const_cast<SlotMeta&>(sh.slots[slot]).fp_depth[1] = 0.6f;

    Renderer renderer;
    std::string err;
    if (!renderer.init(sh.adapter, window, W, H, kColour, 0, err)) {
        std::printf("FAIL: renderer.init: %s\n", err.c_str());
        return 1;
    }
    EXPECT(renderer.shader_report().find(" 0 from the cache, 0 compiled") != std::string::npos, "all presenter shaders built in");
    if (!renderer.open_session(sh.producer_pid, sh.session, err)) {
        std::printf("FAIL: renderer.open_session: %s\n", err.c_str());
        return 1;
    }

    Latewarp12 latewarp;
    const fs::path log_dir = fs::temp_directory_path() / L"framewarp_e033_mask_logs";
    if (!latewarp.initialize(renderer.device(), latewarp_dir, log_dir)) {
        std::printf("FAIL: Latewarp12::initialize failed: %s\n", latewarp.status().c_str());
        return 1;
    }

    // Upload deterministic direct test textures onto the presenter device for Phases 1..7.
    std::vector<ComPtr<ID3D12Resource>> pres_uploads;
    ComPtr<ID3D12Resource> t_bb, t_hudless, t_ladder_color, t_ui_straight, t_ui_premul, t_ui_zero, t_depth, t_motion;
    ComPtr<ID3D12Resource> t_mask_zero, t_mask_full, t_mask_weapon, t_mask_ladder;
    IngestedSource base_src{};
    {
        auto* l = renderer.begin_frame();
        renderer.set_viewmodel(true, 0);
        renderer.set_ui_from_hudless(true);
        base_src = renderer.ingest(sh, slot);
        const bool up_ok =
            upload_texture_2d(renderer.device(), l, pres_uploads, W, H, kColour, 4, sc.backbuffer_rgba.data(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, t_bb) &&
            upload_texture_2d(renderer.device(), l, pres_uploads, W, H, kColour, 4, sc.hudless_rgba.data(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, t_hudless) &&
            upload_texture_2d(renderer.device(), l, pres_uploads, W, H, kColour, 4, sc.ladder_color_rgba.data(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, t_ladder_color) &&
            upload_texture_2d(renderer.device(), l, pres_uploads, W, H, kColour, 4, sc.ui_straight_rgba.data(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, t_ui_straight) &&
            upload_texture_2d(renderer.device(), l, pres_uploads, W, H, kColour, 4, sc.ui_premul_rgba.data(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, t_ui_premul) &&
            upload_texture_2d(renderer.device(), l, pres_uploads, W, H, kColour, 4, sc.ui_zero_rgba.data(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, t_ui_zero) &&
            upload_texture_2d(renderer.device(), l, pres_uploads, DW, DH, DXGI_FORMAT_R32_FLOAT, 4, sc.depth_r32.data(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, t_depth) &&
            upload_texture_2d(renderer.device(), l, pres_uploads, DW, DH, DXGI_FORMAT_R16G16_FLOAT, 4, sc.motion_rg16f.data(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, t_motion) &&
            upload_texture_2d(renderer.device(), l, pres_uploads, W, H, DXGI_FORMAT_R8_UNORM, 1, sc.mask_zero_r8.data(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, t_mask_zero) &&
            upload_texture_2d(renderer.device(), l, pres_uploads, W, H, DXGI_FORMAT_R8_UNORM, 1, sc.mask_full_r8.data(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, t_mask_full) &&
            upload_texture_2d(renderer.device(), l, pres_uploads, W, H, DXGI_FORMAT_R8_UNORM, 1, sc.mask_weapon_r8.data(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, t_mask_weapon) &&
            upload_texture_2d(renderer.device(), l, pres_uploads, W, H, DXGI_FORMAT_R8_UNORM, 1, sc.mask_ladder_r8.data(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, t_mask_ladder);
        renderer.finish_frame(false, 0);
        renderer.wait_idle();
        if (!up_ok || !base_src.valid) {
            std::printf("FAIL: presenter texture upload or base ingest failed\n");
            return 1;
        }
    }
    pres_uploads.clear();

    const CameraBasis source_basis{{0, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 0}};
    Mat4 projection{};
    std::memcpy(projection.data(), proj, sizeof(proj));
    constexpr double kDeg = 3.14159265358979323846 / 180.0;

    auto run_eval = [&](ID3D12Resource* bb, ID3D12Resource* hudless, ID3D12Resource* ui, ID3D12Resource* mask,
                        bool ui_premul, bool rendered, double yaw_deg, double pitch_deg, double side,
                        std::vector<std::uint16_t>& out_px) {
        auto* l = renderer.begin_frame();
        LatewarpInputs in = renderer.latewarp_inputs(base_src, false, true);
        in.backbuffer = bb;
        in.hudless = hudless;
        in.ui = ui;
        in.depth = t_depth.Get();
        in.motion = t_motion.Get();
        in.no_warp_mask = mask;
        in.color_rect = {0, 0, W, H};
        in.depth_rect = {0, 0, DW, DH};
        in.mask_rect = mask ? Rect2{0, 0, W, H} : Rect2{};
        in.depth_inverted = true;
        in.ui_premultiplied = ui_premul;

        CameraBasis target = apply_rotation(source_basis, {0, 0, 1}, yaw_deg * kDeg, pitch_deg * kDeg, source_basis.pos);
        target.pos = target.pos + target.right * side;
        const bool ok = latewarp.evaluate(l, in, rendered, view_matrix(target, {}), view_matrix(source_basis, {}), projection);
        EXPECT(ok, "latewarp.evaluate failed: %s", latewarp.status().c_str());
        renderer.finish_frame(ok, 0);
        std::uint32_t rw = 0, rh = 0;
        const bool rb = renderer.read_back(1, out_px, rw, rh);
        EXPECT(rb && rw == W && rh == H, "read_back succeeded (%ux%u)", rw, rh);
    };

    // === E040 offline probe: recorded pictures through Latewarp, no pass/fail. --probe <dir> holds plan.txt, one evaluation a line:
    //   <colour rgba8> <depth r32> <mask r8 | -> <source yaw> <source pitch> <target yaw> <target pitch> <rendered 0|1> <output | -> [weapon fill softening 0-3] (degrees)
    // An output named "time" times the pass instead.
    // and projection.txt (16 floats). The depth is not inverted. Outputs are raw RGBA16F, WxH.
    if (!probe_dir.empty()) {
        auto raw = [&](const std::string& name, std::size_t size) {
            std::ifstream f(probe_dir / name, std::ios::binary);
            std::vector<std::uint8_t> v((std::istreambuf_iterator<char>(f)), {});
            if (v.size() != size) { std::printf("FAIL: probe input %s: %zu bytes, not %zu\n", name.c_str(), v.size(), size); std::exit(1); }
            return v;
        };
        Mat4 probe_proj{};
        { std::ifstream f(probe_dir / "projection.txt"); for (auto& v : probe_proj) f >> v; }
        std::ifstream plan(probe_dir / "plan.txt");
        std::string line;
        std::vector<ComPtr<ID3D12Resource>> hold;
        while (std::getline(plan, line)) {
            std::istringstream is(line);
            std::string c, d, m, o; double sy, sp, ty, tp; int rendered;
            if (!(is >> c >> d >> m >> sy >> sp >> ty >> tp >> rendered >> o)) continue;
            int soften = 0;
            is >> soften;
            const auto cb = raw(c, std::size_t(W) * H * 4), db = raw(d, std::size_t(DW) * DH * 4);
            const auto mb = m == "-" ? std::vector<std::uint8_t>(std::size_t(W) * H, 0) : raw(m, std::size_t(W) * H);
            ComPtr<ID3D12Resource> tc, td, tm;
            auto* l = renderer.begin_frame();
            const auto st = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            if (!upload_texture_2d(renderer.device(), l, hold, W, H, kColour, 4, cb.data(), st, tc) ||
                !upload_texture_2d(renderer.device(), l, hold, DW, DH, DXGI_FORMAT_R32_FLOAT, 4, db.data(), st, td) ||
                !upload_texture_2d(renderer.device(), l, hold, W, H, DXGI_FORMAT_R8_UNORM, 1, mb.data(), st, tm)) return 1;
            LatewarpInputs in = renderer.latewarp_inputs(base_src, false, true);
            in.backbuffer = tc.Get(); in.hudless = tc.Get(); in.ui = t_ui_zero.Get(); in.depth = td.Get(); in.motion = t_motion.Get();
            in.no_warp_mask = m == "-" ? nullptr : tm.Get();
            in.color_rect = {0, 0, W, H}; in.depth_rect = {0, 0, DW, DH}; in.mask_rect = in.no_warp_mask ? Rect2{0, 0, W, H} : Rect2{};
            in.depth_inverted = false; in.ui_premultiplied = true;
            if (soften != 0) {  // (the pass reads the renderer's own textures: the pictures copied into them)
                in = renderer.latewarp_inputs(base_src, true, true);
                in.no_warp_mask = renderer.viewmodel_cover_mask(base_src);
                in.motion = t_motion.Get();
                in.mask_rect = {0, 0, W, H}; in.depth_rect = {0, 0, DW, DH};
                in.depth_inverted = false; in.ui_premultiplied = true;
                auto put = [&](ID3D12Resource* to, ID3D12Resource* from) {
                    D3D12_RESOURCE_BARRIER b[2]{};
                    b[0].Type = b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    b[0].Transition = {to, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, st, D3D12_RESOURCE_STATE_COPY_DEST};
                    b[1].Transition = {from, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, st, D3D12_RESOURCE_STATE_COPY_SOURCE};
                    l->ResourceBarrier(2, b);
                    l->CopyResource(to, from);
                    for (auto& x : b) std::swap(x.Transition.StateBefore, x.Transition.StateAfter);
                    l->ResourceBarrier(2, b);
                };
                put(in.hudless, tc.Get()); put(in.backbuffer, tc.Get()); put(in.ui, t_ui_zero.Get()); put(in.no_warp_mask, tm.Get());
                in.depth = td.Get();
            }
            renderer.set_fill_soften(soften);
            const auto sb = apply_rotation(source_basis, {0, 0, 1}, sy * kDeg, sp * kDeg, source_basis.pos);
            const auto tb = apply_rotation(source_basis, {0, 0, 1}, ty * kDeg, tp * kDeg, source_basis.pos);
            const bool ok = latewarp.evaluate(l, in, rendered != 0, view_matrix(tb, {}), view_matrix(sb, {}), probe_proj);
            if (ok && soften > 0 && !renderer.apply_edge_bloom(base_src, in, view_matrix(tb, {}).data(), view_matrix(sb, {}).data(), probe_proj.data()))
                std::printf("PROBE: softening not applied (%s)\n", line.c_str());
            renderer.finish_frame(ok, 0);
            std::vector<std::uint16_t> px; std::uint32_t rw = 0, rh = 0;
            if (!ok || !renderer.read_back(1, px, rw, rh)) { std::printf("FAIL: probe evaluate: %s\n", latewarp.status().c_str()); return 1; }
            renderer.wait_idle();
            if (soften != 0 && o == "time") {  // (the warp alone, then with the pass: no uploads or copies in it)
                double med[2]{};
                for (int with = 0; with < 2; ++with) {
                    std::vector<double> ms;
                    for (int k = 0; k < 120; ++k) {
                        auto* tl = renderer.begin_frame();
                        if (k >= 20) ms.push_back(renderer.last_gpu_ms());
                        latewarp.evaluate(tl, in, false, view_matrix(tb, {}), view_matrix(sb, {}), probe_proj);
                        if (with) renderer.apply_edge_bloom(base_src, in, view_matrix(tb, {}).data(), view_matrix(sb, {}).data(), probe_proj.data());
                        renderer.finish_frame(true, 0);
                    }
                    renderer.wait_idle();
                    std::nth_element(ms.begin(), ms.begin() + ms.size() / 2, ms.end());
                    med[with] = ms[ms.size() / 2];
                }
                std::printf("PROBE time: turn %.1f, warp %.3f ms, with the pass %.3f ms (median of 100)\n", ty - sy, med[0], med[1]);
            }
            hold.clear();
            hold.push_back(tc); hold.push_back(td); hold.push_back(tm);  // (the last ones kept: Latewarp may still read them)
            if (o != "-" && o != "time") std::ofstream(probe_dir / o, std::ios::binary).write(reinterpret_cast<const char*>(px.data()), std::streamsize(px.size() * 2));
        }
        const auto info = Latewarp12::inspect_loaded_module();
        std::printf("PROBE done, runtime %s\n", info.version_string.c_str());
        latewarp.shutdown();
        return verify_latewarp_module(info, mod_expect, true).ok ? 0 : 1;
    }

    // === PHASE 1: Identity + Strict Loaded Module Verification ===
    std::vector<std::uint16_t> px_id;
    run_eval(t_hudless.Get(), t_hudless.Get(), t_ui_zero.Get(), nullptr, false, true, 0.0, 0.0, 0.0, px_id);

    const LatewarpModuleInfo loaded_start = Latewarp12::inspect_loaded_module();
    std::printf("LOADED RUNTIME (after eval): loaded=%d count=%u path=%s version=%s sha256=%s\n",
                int(loaded_start.loaded), loaded_start.module_count, loaded_start.path.u8string().c_str(),
                loaded_start.version_string.c_str(), loaded_start.sha256.c_str());
    const auto mod_chk_start = verify_latewarp_module(loaded_start, mod_expect, true);
    EXPECT(mod_chk_start.ok, "loaded module verification: %s", mod_chk_start.reason.c_str());
    if (!mod_chk_start.ok) {
        std::printf("ABORT: loaded nvngx_latewarp.dll failed verification; refusing to continue.\n");
        latewarp.shutdown();
        return 1;
    }

    double id_mae = 0.0;
    for (std::uint32_t y = 0; y < H; ++y)
        for (std::uint32_t x = 0; x < W; ++x)
            id_mae += rgb_l1(sample_half4(px_id, W, x, y), sample_u8_4(sc.hudless_rgba, W, x, y));
    id_mae /= static_cast<double>(W) * H;
    const double ref_bar_x = find_white_bar_x(px_id, W, H);
    const double ref_post_x = find_post_centroid_x(px_id, W, H);
    std::printf("PHASE 1 (Identity): whole_mae=%.5f ref_bar_x=%.1f ref_post_x=%.1f\n", id_mae, ref_bar_x, ref_post_x);
    EXPECT(id_mae < 0.01, "identity output matches source (mae=%.5f)", id_mae);

    // === PHASE 2: Unmasked Control (null NoWarpMask, hudless + empty UI) ===
    struct PoseSpec { const char* name; double yaw, pitch, side; };
    const PoseSpec poses[] = {
        {"yaw_+5", 5.0, 0.0, 0.0},
        {"yaw_-5", -5.0, 0.0, 0.0},
        {"pitch_+4", 0.0, 4.0, 0.0},
        {"strafe_+30", 0.0, 0.0, 30.0},
        {"yaw_+5_strafe_+25", 5.0, 0.0, 25.0},
    };
    const double exp_yaw5 = -std::tan(5.0 * kDeg) / aspect * (W / 2.0);
    const double exp_strafe30_wall = -(30.0 / 1000.0) / aspect * (W / 2.0);
    const double exp_strafe30_post = -(30.0 / 250.0) / aspect * (W / 2.0);

    std::vector<PoseMetrics> unmasked_results;
    std::vector<std::uint16_t> px_unmasked_yaw5;
    std::printf("\n=== PHASE 2: Unmasked 310.7 Control (null NoWarpMask, no HUD) ===\n");
    for (const auto& ps : poses) {
        std::vector<std::uint16_t> px;
        run_eval(t_hudless.Get(), t_hudless.Get(), t_ui_zero.Get(), nullptr, false, true, ps.yaw, ps.pitch, ps.side, px);
        if (std::strcmp(ps.name, "yaw_+5") == 0) px_unmasked_yaw5 = px;
        const PoseMetrics pm = evaluate_metrics(ps.name, ps.yaw, ps.pitch, ps.side, sc, px, ref_bar_x, ref_post_x, false);
        unmasked_results.push_back(pm);
        std::printf("  %-18s bar_dx=%+6.1f post_dx=%+6.1f | wp_ret=%5.1f%% wp_mae=%.4f ghosts=%6llu (%5.1f%%)\n",
                    pm.name.c_str(), pm.world_bar_shift_px, pm.post_shift_px, pm.weapon_retained_frac * 100.0,
                    pm.weapon_interior_mae, static_cast<unsigned long long>(pm.weapon_ghost_px), pm.weapon_ghost_pct_of_sil);
    }
    EXPECT(std::fabs(unmasked_results[0].world_bar_shift_px - exp_yaw5) < 4.0,
           "unmasked yaw +5 world bar shift %.1f vs expected %.1f", unmasked_results[0].world_bar_shift_px, exp_yaw5);
    EXPECT(std::fabs(unmasked_results[3].world_bar_shift_px - exp_strafe30_wall) < 4.0,
           "unmasked strafe +30 wall shift %.1f vs expected %.1f", unmasked_results[3].world_bar_shift_px, exp_strafe30_wall);
    EXPECT(unmasked_results[3].post_shift_px < unmasked_results[3].world_bar_shift_px - 10.0,
           "unmasked strafe +30 mid-depth post (%.1f) shifts further than wall (%.1f) [analytic post %.1f]",
           unmasked_results[3].post_shift_px, unmasked_results[3].world_bar_shift_px, exp_strafe30_post);
    EXPECT(unmasked_results[0].weapon_ghost_px > 5000, "control confirms unmasked weapon displaces into exterior (%llu px)",
           static_cast<unsigned long long>(unmasked_results[0].weapon_ghost_px));

    // === PHASE 3: Zero Coverage (all 0) & Full Coverage (all 1) NoWarpMask Sanity ===
    std::printf("\n=== PHASE 3: Zero / Full Coverage NoWarpMask Sanity ===\n");
    std::vector<std::uint16_t> px_zero_mask, px_full_mask_yaw, px_full_mask_strafe;
    run_eval(t_hudless.Get(), t_hudless.Get(), t_ui_zero.Get(), t_mask_zero.Get(), false, true, 5.0, 0.0, 0.0, px_zero_mask);
    run_eval(t_hudless.Get(), t_hudless.Get(), t_ui_zero.Get(), t_mask_full.Get(), false, true, 5.0, 0.0, 0.0, px_full_mask_yaw);
    run_eval(t_hudless.Get(), t_hudless.Get(), t_ui_zero.Get(), t_mask_full.Get(), false, true, 0.0, 0.0, 30.0, px_full_mask_strafe);

    const double zero_bar_dx = find_white_bar_x(px_zero_mask, W, H) - ref_bar_x;
    const double full_bar_dx = find_white_bar_x(px_full_mask_yaw, W, H) - ref_bar_x;
    double zero_vs_unmasked_mae = 0.0, full_yaw_vs_src_mae = 0.0, full_strafe_vs_src_mae = 0.0;
    for (std::uint32_t y = 0; y < H; ++y) {
        for (std::uint32_t x = 0; x < W; ++x) {
            const Rgb src_c = sample_u8_4(sc.hudless_rgba, W, x, y);
            zero_vs_unmasked_mae += rgb_l1(sample_half4(px_zero_mask, W, x, y), sample_half4(px_unmasked_yaw5, W, x, y));
            full_yaw_vs_src_mae += rgb_l1(sample_half4(px_full_mask_yaw, W, x, y), src_c);
            full_strafe_vs_src_mae += rgb_l1(sample_half4(px_full_mask_strafe, W, x, y), src_c);
        }
    }
    const double inv_n = 1.0 / (static_cast<double>(W) * H);
    zero_vs_unmasked_mae *= inv_n;
    full_yaw_vs_src_mae *= inv_n;
    full_strafe_vs_src_mae *= inv_n;
    std::printf("  all-zero mask (yaw +5):   bar_dx=%+6.1f  mae_vs_unmasked=%.5f\n", zero_bar_dx, zero_vs_unmasked_mae);
    std::printf("  all-one  mask (yaw +5):   bar_dx=%+6.1f  mae_vs_source  =%.5f\n", full_bar_dx, full_yaw_vs_src_mae);
    std::printf("  all-one  mask (strafe 30):               mae_vs_source  =%.5f\n", full_strafe_vs_src_mae);
    EXPECT(std::fabs(zero_bar_dx - exp_yaw5) < 4.0, "all-zero NoWarpMask still warps world (dx=%.1f)", zero_bar_dx);
    EXPECT(std::fabs(full_bar_dx) <= 2.0 && full_yaw_vs_src_mae < 0.02,
           "all-one NoWarpMask holds entire frame on yaw (dx=%.1f, mae=%.5f)", full_bar_dx, full_yaw_vs_src_mae);
    EXPECT(full_strafe_vs_src_mae < 0.02, "all-one NoWarpMask holds entire frame on strafe (mae=%.5f)", full_strafe_vs_src_mae);

    // === PHASE 4: Realistic Weapon Silhouette (NoWarpMask) + Trusted HUD (HudlessColor + UIColorAlpha) ===
    std::printf("\n=== PHASE 4: Masked Weapon Silhouette + Trusted HUD (Hudless + Premul UI) ===\n");
    std::vector<PoseMetrics> masked_results;
    std::vector<std::uint16_t> px_masked_yaw5;
    for (const auto& ps : poses) {
        std::vector<std::uint16_t> px;
        run_eval(t_bb.Get(), t_hudless.Get(), t_ui_premul.Get(), t_mask_weapon.Get(), true, true, ps.yaw, ps.pitch, ps.side, px);
        if (std::strcmp(ps.name, "yaw_+5") == 0) px_masked_yaw5 = px;
        const PoseMetrics pm = evaluate_metrics(ps.name, ps.yaw, ps.pitch, ps.side, sc, px, ref_bar_x, ref_post_x, true);
        masked_results.push_back(pm);
        std::printf("  %-18s bar_dx=%+6.1f post_dx=%+6.1f | wp_ret=%5.1f%% wp_mae=%.4f ghosts=%6llu (%5.1f%%) reveal_g=%5.1f%% optic_d=%.3f | hud_ret=%5.1f%% hud_ghost=%llu\n",
                    pm.name.c_str(), pm.world_bar_shift_px, pm.post_shift_px, pm.weapon_retained_frac * 100.0,
                    pm.weapon_interior_mae, static_cast<unsigned long long>(pm.weapon_ghost_px), pm.weapon_ghost_pct_of_sil,
                    pm.reveal_band_green_frac * 100.0, pm.optic_window_diff_vs_source,
                    pm.hud_opaque_retained_frac * 100.0, static_cast<unsigned long long>(pm.hud_ghost_px));
    }
    EXPECT(std::fabs(masked_results[0].world_bar_shift_px - exp_yaw5) < 4.0,
           "masked yaw +5 preserves world rotation (dx=%.1f vs %.1f)", masked_results[0].world_bar_shift_px, exp_yaw5);
    EXPECT(masked_results[3].post_shift_px < masked_results[3].world_bar_shift_px - 10.0,
           "masked strafe +30 preserves depth-dependent world translation parallax (post %.1f vs wall %.1f)",
           masked_results[3].post_shift_px, masked_results[3].world_bar_shift_px);
    for (const auto& pm : masked_results) {
        EXPECT(pm.weapon_retained_frac >= 0.90, "%s: weapon interior retained >= 90%% (got %.1f%%)", pm.name.c_str(),
               pm.weapon_retained_frac * 100.0);
        EXPECT(pm.hud_opaque_retained_frac >= 0.95, "%s: opaque HUD retained >= 95%% (got %.1f%%)", pm.name.c_str(),
               pm.hud_opaque_retained_frac * 100.0);
        EXPECT(pm.hud_ghost_px == 0, "%s: zero displaced HUD ghosts outside HUD rects (got %llu)", pm.name.c_str(),
               static_cast<unsigned long long>(pm.hud_ghost_px));
        // Report displaced weapon ghosts prominently: fail if > 2% of weapon area ghosts into the exterior!
        EXPECT(pm.weapon_ghost_pct_of_sil <= 2.0, "%s: displaced weapon ghosts <= 2%% of silhouette (got %llu px = %.2f%%)",
               pm.name.c_str(), static_cast<unsigned long long>(pm.weapon_ghost_px), pm.weapon_ghost_pct_of_sil);
    }

    // === PHASE 5: 9-Band Fractional Coverage Ladder (0/8 .. 8/8) Semantics Classification ===
    std::printf("\n=== PHASE 5: Fractional NoWarpMask Calibration Ladder (0/8 .. 8/8 at yaw +5) ===\n");
    std::vector<std::uint16_t> px_ladder_yaw5;
    run_eval(t_ladder_color.Get(), t_ladder_color.Get(), t_ui_zero.Get(), t_mask_ladder.Get(), false, true, 5.0, 0.0, 0.0, px_ladder_yaw5);
    std::array<LadderBucket, 9> ladder{};
    const Rgb weapon_rgb{0.08f, 0.96f, 0.14f};
    int first_held_k = -1;
    int continuous_mid_hits = 0;
    for (int k = 0; k < 9; ++k) {
        LadderBucket& b = ladder[k];
        b.k = k;
        const RectI& r = sc.ladder_bands[k];
        const float alpha = k / 8.0f;
        // Trim 2 px inside each band to avoid horizontal edge filtering between bands.
        const std::uint32_t x0 = r.x0 + 2u, x1 = r.x1 > 2u ? r.x1 - 2u : r.x1;
        const std::uint32_t y0 = r.y0 + 2u, y1 = r.y1 > 2u ? r.y1 - 2u : r.y1;
        std::uint64_t n_held = 0, n_warped = 0;
        for (std::uint32_t y = y0; y < y1; ++y) {
            for (std::uint32_t x = x0; x < x1; ++x) {
                const Rgb got = sample_half4(px_ladder_yaw5, W, x, y);
                const Rgb src_c = sample_u8_4(sc.ladder_color_rgba, W, x, y);
                const Rgb unm_c = sample_half4(px_unmasked_yaw5, W, x, y);
                const Rgb ideal{
                    alpha * weapon_rgb.r + (1.0f - alpha) * unm_c.r,
                    alpha * weapon_rgb.g + (1.0f - alpha) * unm_c.g,
                    alpha * weapon_rgb.b + (1.0f - alpha) * unm_c.b,
                };
                const float ds = rgb_l1(got, src_c);
                const float dw_ = rgb_l1(got, unm_c);
                const float di = rgb_l1(got, ideal);
                b.mae_vs_source += ds;
                b.mae_vs_unmasked_warp += dw_;
                b.mae_vs_ideal_blend += di;
                if (ds + 0.02f < dw_) ++n_held;
                else if (dw_ + 0.02f < ds) ++n_warped;
                ++b.pixels;
            }
        }
        if (b.pixels) {
            b.mae_vs_source /= static_cast<double>(b.pixels);
            b.mae_vs_unmasked_warp /= static_cast<double>(b.pixels);
            b.mae_vs_ideal_blend /= static_cast<double>(b.pixels);
            b.held_frac = static_cast<double>(n_held) / static_cast<double>(b.pixels);
            b.warped_frac = static_cast<double>(n_warped) / static_cast<double>(b.pixels);
        }
        if (first_held_k < 0 && b.held_frac > 0.5) first_held_k = k;
        if (k >= 2 && k <= 6 && b.mae_vs_ideal_blend + 0.03 < std::min(b.mae_vs_source, b.mae_vs_unmasked_warp)) {
            ++continuous_mid_hits;
        }
        std::printf("  mask=%d/8 (%.3f) | mae_src=%.4f mae_warp=%.4f mae_ideal=%.4f | held=%5.1f%% warped=%5.1f%%\n",
                    k, alpha, b.mae_vs_source, b.mae_vs_unmasked_warp, b.mae_vs_ideal_blend,
                    b.held_frac * 100.0, b.warped_frac * 100.0);
    }
    const char* mask_semantics = continuous_mid_hits >= 3 ? "continuous_alpha_blend"
        : first_held_k >= 0 ? "binary_threshold" : "unexpected_or_inactive";
    std::printf("  CLASSIFICATION: %s (first_held_bucket=%d/8, continuous_mid_hits=%d/5)\n",
                mask_semantics, first_held_k, continuous_mid_hits);

    // === PHASE 6: UsePremultiplyUIAlpha (0 vs 1) on 50% Translucent HUD ===
    std::printf("\n=== PHASE 6: Translucent 50%% HUD Alpha Mode Discrimination (yaw +5) ===\n");
    struct UiModeScore { const char* label; double mae; };
    std::vector<UiModeScore> ui_scores;
    const Rgb hud_rgb{0.98f, 0.36f, 0.04f};
    const struct { const char* label; ID3D12Resource* ui; bool premul_flag; } ui_cases[] = {
        {"straight_ui + UsePremultiplyUIAlpha=0", t_ui_straight.Get(), false},
        {"straight_ui + UsePremultiplyUIAlpha=1", t_ui_straight.Get(), true},
        {"premul_ui   + UsePremultiplyUIAlpha=0", t_ui_premul.Get(), false},
        {"premul_ui   + UsePremultiplyUIAlpha=1", t_ui_premul.Get(), true},
    };
    for (const auto& uc : ui_cases) {
        std::vector<std::uint16_t> px;
        run_eval(t_bb.Get(), t_hudless.Get(), uc.ui, t_mask_weapon.Get(), uc.premul_flag, true, 5.0, 0.0, 0.0, px);
        double mae = 0.0;
        std::uint64_t cnt = 0;
        for (std::uint32_t y = sc.hud_trans_tr.y0 + 2u; y + 2u < sc.hud_trans_tr.y1; ++y) {
            for (std::uint32_t x = sc.hud_trans_tr.x0 + 2u; x + 2u < sc.hud_trans_tr.x1; ++x) {
                const Rgb got = sample_half4(px, W, x, y);
                const Rgb world_w = sample_half4(px_unmasked_yaw5, W, x, y);
                const Rgb expected{
                    0.5f * hud_rgb.r + 0.5f * world_w.r,
                    0.5f * hud_rgb.g + 0.5f * world_w.g,
                    0.5f * hud_rgb.b + 0.5f * world_w.b,
                };
                mae += rgb_l1(got, expected);
                ++cnt;
            }
        }
        mae = cnt ? mae / static_cast<double>(cnt) : 1.0;
        ui_scores.push_back({uc.label, mae});
        std::printf("  %-40s translucent_50_mae=%.5f\n", uc.label, mae);
    }

    // === PHASE 7: Fixed-Pose Reuse Stability & Mask->Null Transition ===
    std::printf("\n=== PHASE 7: Fixed-Pose Reuse Drift (yaw +5 with NoWarpMask) & Holster Transition ===\n");
    std::vector<std::uint16_t> reuse_prev, reuse_cur;
    run_eval(t_bb.Get(), t_hudless.Get(), t_ui_premul.Get(), t_mask_weapon.Get(), true, true, 5.0, 0.0, 0.0, reuse_prev);
    for (int step = 1; step <= 3; ++step) {
        run_eval(t_bb.Get(), t_hudless.Get(), t_ui_premul.Get(), t_mask_weapon.Get(), true, false, 5.0, 0.0, 0.0, reuse_cur);
        std::uint64_t ch_wp = 0, ch_hud = 0, ch_world = 0;
        for (std::uint32_t y = 0; y < H; ++y) {
            for (std::uint32_t x = 0; x < W; ++x) {
                const float d = rgb_l1(sample_half4(reuse_cur, W, x, y), sample_half4(reuse_prev, W, x, y));
                if (d <= 0.01f) continue;
                const std::size_t idx = static_cast<std::size_t>(y) * W + x;
                if (sc.mask_weapon_r8[idx] == 255u) ++ch_wp;
                else if (sc.hud_opaque_tl.contains(x, y) || sc.hud_opaque_bl.contains(x, y)) ++ch_hud;
                else ++ch_world;
            }
        }
        std::printf("  reuse %d->%d changed (>0.01 RGB): weapon=%llu hud=%llu world=%llu\n",
                    step - 1, step, static_cast<unsigned long long>(ch_wp),
                    static_cast<unsigned long long>(ch_hud), static_cast<unsigned long long>(ch_world));
        reuse_prev.swap(reuse_cur);
    }
    // Transition back to null NoWarpMask (weapon holstered) on a new registered frame: must warp freely again.
    std::vector<std::uint16_t> px_holster;
    run_eval(t_hudless.Get(), t_hudless.Get(), t_ui_zero.Get(), nullptr, false, true, 5.0, 0.0, 0.0, px_holster);
    const PoseMetrics pm_holster = evaluate_metrics("holster_null_mask", 5.0, 0.0, 0.0, sc, px_holster, ref_bar_x, ref_post_x, false);
    std::printf("  holster transition (mask->null): bar_dx=%+6.1f wp_ghosts=%llu\n",
                pm_holster.world_bar_shift_px, static_cast<unsigned long long>(pm_holster.weapon_ghost_px));
    EXPECT(std::fabs(pm_holster.world_bar_shift_px - exp_yaw5) < 4.0 && pm_holster.weapon_ghost_px > 5000,
           "mask->null holster transition clears NoWarpMask cleanly");

    // === PHASE 8: Real Producer -> Renderer::ingest (kViewmodel + kHudless -> cs_hudless_ui) -> Latewarp12 ===
    std::printf("\n=== PHASE 8: Producer -> Renderer::ingest (Anomaly exact kViewmodel + kHudless) -> Latewarp12 ===\n");
    {
        auto* l = renderer.begin_frame();
        renderer.set_viewmodel(true, 0);
        renderer.set_ui_from_hudless(true);
        const IngestedSource src = renderer.ingest(sh, slot);
        EXPECT(src.valid && src.has_depth && src.has_hudless && src.has_ui && src.ui_from_hudless && src.has_viewmodel,
               "ingested Anomaly-style frame: valid=%d depth=%d hudless=%d ui=%d ui_from_hudless=%d vm=%d",
               int(src.valid), int(src.has_depth), int(src.has_hudless), int(src.has_ui), int(src.ui_from_hudless), int(src.has_viewmodel));
        ID3D12Resource* vm_mask = renderer.viewmodel_cover_mask(src);
        EXPECT(vm_mask != nullptr, "renderer.viewmodel_cover_mask(src) returned non-null same-source R8 mask");
        LatewarpInputs in = renderer.latewarp_inputs(src, true, true);
        in.depth_inverted = true;
        in.no_warp_mask = vm_mask;
        in.mask_rect = src.color_rect;
        in.ui_premultiplied = src.ui_from_hudless;
        const CameraBasis target = apply_rotation(source_basis, {0, 0, 1}, 5.0 * kDeg, 0.0, source_basis.pos);
        const bool ok = latewarp.evaluate(l, in, true, view_matrix(target, {}), view_matrix(source_basis, {}), projection);
        EXPECT(ok, "Phase 8 hybrid evaluate failed: %s", latewarp.status().c_str());
        renderer.finish_frame(ok, 0);
        std::vector<std::uint16_t> px_e2e;
        std::uint32_t rw = 0, rh = 0;
        EXPECT(renderer.read_back(1, px_e2e, rw, rh) && rw == W && rh == H, "Phase 8 read_back succeeded");
        const PoseMetrics pm_e2e = evaluate_metrics("e2e_anomaly_hybrid_yaw_+5", 5.0, 0.0, 0.0, sc, px_e2e, ref_bar_x, ref_post_x, true);
        std::printf("  e2e_hybrid yaw_+5: bar_dx=%+6.1f wp_ret=%5.1f%% ghosts=%llu (%.2f%%) hud_ret=%5.1f%% hud_ghost=%llu\n",
                    pm_e2e.world_bar_shift_px, pm_e2e.weapon_retained_frac * 100.0,
                    static_cast<unsigned long long>(pm_e2e.weapon_ghost_px), pm_e2e.weapon_ghost_pct_of_sil,
                    pm_e2e.hud_opaque_retained_frac * 100.0, static_cast<unsigned long long>(pm_e2e.hud_ghost_px));
        EXPECT(std::fabs(pm_e2e.world_bar_shift_px - exp_yaw5) < 4.0, "Phase 8 world rotation shift accurate (%.1f)", pm_e2e.world_bar_shift_px);
        EXPECT(pm_e2e.weapon_retained_frac >= 0.90, "Phase 8 exact viewmodel interior retained (%.1f%%)", pm_e2e.weapon_retained_frac * 100.0);
        EXPECT(pm_e2e.hud_opaque_retained_frac >= 0.95, "Phase 8 trusted HUD retained (%.1f%%)", pm_e2e.hud_opaque_retained_frac * 100.0);
        EXPECT(pm_e2e.hud_ghost_px == 0, "Phase 8 zero HUD ghosts (%llu)", static_cast<unsigned long long>(pm_e2e.hud_ghost_px));
        EXPECT(pm_e2e.weapon_ghost_pct_of_sil <= 2.0, "Phase 8 displaced weapon ghosts <= 2%% (%.2f%%)", pm_e2e.weapon_ghost_pct_of_sil);
    }

    // === PHASE 9: E039 Paired Soft Bloom Halo Edge Continuation (Glow ON vs OFF, real Renderer::ingest) ===
    // Measures whether NVIDIA 310.7 border infill retains bright soft screen-edge bloom/SSS halo energy
    // on pure +/- yaw, separating newly revealed border deficit from supported interior retention and HUD extraction.
    struct BloomPoseMetrics {
        std::string name;
        bool edge_bloom = false;
        double yaw_deg = 0;
        std::uint64_t border_px = 0, interior_px = 0, dark_border_px = 0, hud_px = 0, wp_px = 0;
        double border_target_mean = 0, border_actual_mean = 0, border_deficit_mean = 0, border_mae = 0, border_retention = 0;
        double interior_target_mean = 0, interior_actual_mean = 0, interior_mae = 0, interior_retention = 0;
        double dark_border_abs_diff = 0;
        double hud_opaque_abs_diff = 0;
        double wp_retained_frac = 0;
        double hud_opaque_retained_frac = 0;
        std::uint64_t hud_ghost_px = 0;
    };
    std::vector<BloomPoseMetrics> bloom_results;
    std::printf("\n=== PHASE 9: Paired Soft Bloom Halo Edge Test (Glow ON vs OFF, real Renderer::ingest) ===\n");
    {
        auto analytic_halo = [](double nx, double ny) -> Rgb {
            // Three warm soft Gaussian halos in source NDC space (sx=0.085, sy=0.22):
            //   left edge (-0.96, 0.00), right edge (+0.96, -0.05), supported interior (-0.30, 0.00).
            constexpr double kSx = 0.085, kSy = 0.22;
            auto g = [&](double cx, double cy) {
                const double dx = (nx - cx) / kSx;
                const double dy = (ny - cy) / kSy;
                return std::exp(-0.5 * (dx * dx + dy * dy));
            };
            const double w_tot = std::min(1.0, g(-0.96, 0.0) + g(0.96, -0.05) + g(-0.30, 0.0));
            return {static_cast<float>(0.58 * w_tot), static_cast<float>(0.36 * w_tot), static_cast<float>(0.14 * w_tot)};
        };

        const std::size_t npix = static_cast<std::size_t>(W) * H;
        std::vector<std::uint8_t> off_hudless(npix * 4u, 0), off_bb(npix * 4u, 0);
        std::vector<std::uint8_t> on_hudless(npix * 4u, 0), on_bb(npix * 4u, 0);
        const Rgb weapon_rgb_b{0.08f, 0.96f, 0.14f};
        const Rgb hud_rgb_b{0.98f, 0.36f, 0.04f};
        const std::uint32_t cx_b = W / 2u, cy_b = H / 2u;

        for (std::uint32_t y = 0; y < H; ++y) {
            const double ny = 1.0 - 2.0 * (static_cast<double>(y) + 0.5) / static_cast<double>(H);
            for (std::uint32_t x = 0; x < W; ++x) {
                const double nx = 2.0 * (static_cast<double>(x) + 0.5) / static_cast<double>(W) - 1.0;
                const bool sx = ((x / 16u) & 1u) != 0;
                const bool sy = ((y / 48u) & 1u) != 0;
                // Dark structured world (<= 0.18) so adding halo (<= 0.58) never saturates 8-bit channels.
                Rgb world_off = sx ? Rgb{0.09f, 0.12f, 0.16f} : Rgb{0.05f, 0.06f, 0.08f};
                if (sy) { world_off.r += 0.015f; world_off.b += 0.02f; }
                const Rgb halo = analytic_halo(nx, ny);
                const Rgb world_on{world_off.r + halo.r, world_off.g + halo.g, world_off.b + halo.b};

                const std::size_t p = static_cast<std::size_t>(y) * W + x;
                const float alpha_vm = sc.mask_weapon_r8[p] / 255.0f;
                auto comp_vm = [&](const Rgb& wcol) -> Rgb {
                    return {alpha_vm * weapon_rgb_b.r + (1.0f - alpha_vm) * wcol.r,
                            alpha_vm * weapon_rgb_b.g + (1.0f - alpha_vm) * wcol.g,
                            alpha_vm * weapon_rgb_b.b + (1.0f - alpha_vm) * wcol.b};
                };
                const Rgb h_off = comp_vm(world_off);
                const Rgb h_on = comp_vm(world_on);

                float hud_a = 0.0f;
                const bool ch =
                    ((y >= cy_b - 1u && y <= cy_b + 1u && ((x >= cx_b - 18u && x <= cx_b - 6u) || (x >= cx_b + 6u && x <= cx_b + 18u))) ||
                     (x >= cx_b - 1u && x <= cx_b + 1u && ((y >= cy_b - 18u && y <= cy_b - 6u) || (y >= cy_b + 6u && y <= cy_b + 18u))));
                if (sc.hud_opaque_tl.contains(x, y) || sc.hud_opaque_bl.contains(x, y) || ch) hud_a = 1.0f;
                else if (sc.hud_trans_tr.contains(x, y)) hud_a = 0.5f;
                auto comp_hud = [&](const Rgb& hcol) -> Rgb {
                    return {hud_a * hud_rgb_b.r + (1.0f - hud_a) * hcol.r,
                            hud_a * hud_rgb_b.g + (1.0f - hud_a) * hcol.g,
                            hud_a * hud_rgb_b.b + (1.0f - hud_a) * hcol.b};
                };
                const Rgb b_off = comp_hud(h_off);
                const Rgb b_on = comp_hud(h_on);

                const std::size_t p4 = p * 4u;
                off_hudless[p4 + 0] = to_u8(h_off.r); off_hudless[p4 + 1] = to_u8(h_off.g); off_hudless[p4 + 2] = to_u8(h_off.b); off_hudless[p4 + 3] = 255;
                off_bb[p4 + 0] = to_u8(b_off.r);      off_bb[p4 + 1] = to_u8(b_off.g);      off_bb[p4 + 2] = to_u8(b_off.b);      off_bb[p4 + 3] = 255;
                on_hudless[p4 + 0] = to_u8(h_on.r);   on_hudless[p4 + 1] = to_u8(h_on.g);   on_hudless[p4 + 2] = to_u8(h_on.b);   on_hudless[p4 + 3] = 255;
                on_bb[p4 + 0] = to_u8(b_on.r);        on_bb[p4 + 1] = to_u8(b_on.g);        on_bb[p4 + 2] = to_u8(b_on.b);        on_bb[p4 + 3] = 255;
            }
        }

        // Publish both glow_off and glow_on through the real Producer so Renderer::ingest + cs_hudless_ui run on each.
        auto publish_frame = [&](std::uint64_t fid, const std::vector<std::uint8_t>& bb_bytes,
                                 const std::vector<std::uint8_t>& hl_bytes, UINT64 fence_val) -> int {
            alloc->Reset();
            list->Reset(alloc.Get(), nullptr);
            std::vector<ComPtr<ID3D12Resource>> ups;
            ComPtr<ID3D12Resource> r_bb, r_hl;
            const bool ok_up =
                upload_texture_2d(game.Get(), list.Get(), ups, W, H, kColour, 4, bb_bytes.data(), D3D12_RESOURCE_STATE_PRESENT, r_bb) &&
                upload_texture_2d(game.Get(), list.Get(), ups, W, H, kColour, 4, hl_bytes.data(), D3D12_RESOURCE_STATE_COMMON, r_hl);
            EXPECT(ok_up, "Phase 9 producer texture upload succeeded");
            producer.on_constants(fid, cam);
            producer.on_tag(fid, kDepth, g_depth.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, DW, DH, list.Get());
            producer.on_tag(fid, kMotion, g_motion.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, DW, DH, list.Get());
            producer.on_tag(fid, kHudless, r_hl.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, W, H, list.Get());
            producer.on_tag(fid, kViewmodel, g_cover.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, W, H, list.Get());
            const auto tok = producer.begin_present(r_bb.Get(), list.Get());
            EXPECT(tok != 0, "Phase 9 producer begin_present succeeded");
            list->Close();
            ID3D12CommandList* gl[] = {list.Get()};
            queue->ExecuteCommandLists(1, gl);
            producer.finish_present(queue.Get(), tok);
            queue->Signal(gf.Get(), fence_val);
            while (gf->GetCompletedValue() < fence_val) Sleep(1);
            int s_idx = -1;
            for (int i = 0; i < kSlots; ++i) {
                if (sh.slots[i].state == kReady && sh.slots[i].frame_id == fid) s_idx = i;
            }
            if (s_idx >= 0) {
                const_cast<SlotMeta&>(sh.slots[s_idx]).fp_depth[0] = 0.4f;
                const_cast<SlotMeta&>(sh.slots[s_idx]).fp_depth[1] = 0.6f;
            }
            return s_idx;
        };

        const int slot_off = publish_frame(201, off_bb, off_hudless, 2);
        const int slot_on = publish_frame(202, on_bb, on_hudless, 3);
        EXPECT(slot_off >= 0 && slot_on >= 0, "Phase 9 slots published (off=%d on=%d)", slot_off, slot_on);

        EXPECT(!renderer.edge_bloom_ready(), "edge_bloom pipeline not created while disabled by default");
        auto eval_ingested = [&](int s_idx, double yaw_deg, bool edge_bloom_on, std::vector<std::uint16_t>& out_px) {
            auto* l = renderer.begin_frame();
            renderer.set_viewmodel(true, 0);
            renderer.set_ui_from_hudless(true);
            const IngestedSource src = renderer.ingest(sh, s_idx);
            EXPECT(src.valid && src.has_hudless && src.has_ui && src.ui_from_hudless && src.has_viewmodel,
                   "Phase 9 ingest valid=%d hudless=%d ui=%d from_hl=%d vm=%d",
                   int(src.valid), int(src.has_hudless), int(src.has_ui), int(src.ui_from_hudless), int(src.has_viewmodel));
            ID3D12Resource* vm_mask = renderer.viewmodel_cover_mask(src);
            LatewarpInputs in = renderer.latewarp_inputs(src, true, true);
            in.depth_inverted = true;
            in.no_warp_mask = vm_mask;
            in.mask_rect = src.color_rect;
            in.ui_premultiplied = src.ui_from_hudless;
            const CameraBasis target = apply_rotation(source_basis, {0, 0, 1}, yaw_deg * kDeg, 0.0, source_basis.pos);
            const Mat4 tv = view_matrix(target, {});
            const Mat4 sv = view_matrix(source_basis, {});
            const bool ok = latewarp.evaluate(l, in, true, tv, sv, projection);
            EXPECT(ok, "Phase 9 latewarp.evaluate failed: %s", latewarp.status().c_str());
            if (ok && edge_bloom_on) {
                const bool applied = renderer.apply_edge_bloom(src, in, tv.data(), sv.data(), projection.data());
                EXPECT(applied == (std::fabs(yaw_deg) > 1e-3), "Phase 9 apply_edge_bloom yaw=%.1f applied=%d", yaw_deg, int(applied));
            }
            renderer.finish_frame(ok, 0);
            std::uint32_t rw = 0, rh = 0;
            EXPECT(renderer.read_back(1, out_px, rw, rh) && rw == W && rh == H, "Phase 9 read_back succeeded");
        };

        const struct { const char* name; double yaw; } bloom_poses[] = {
            {"identity", 0.0},
            {"yaw_+6", 6.0},
            {"yaw_-6", -6.0},
        };
        for (const bool eb_on : {false, true}) {
            if (eb_on) {
                renderer.set_edge_bloom(true);
                EXPECT(renderer.edge_bloom_ready(), "edge_bloom pipeline created on explicit opt-in (%s)",
                       renderer.edge_bloom_error().c_str());
            }
            std::printf("  --- edge_bloom=%s ---\n", eb_on ? "ON" : "OFF (E037 control)");
            for (const auto& bp : bloom_poses) {
                std::vector<std::uint16_t> px_off, px_on;
                eval_ingested(slot_off, bp.yaw, eb_on, px_off);
                eval_ingested(slot_on, bp.yaw, eb_on, px_on);

                const CameraBasis target = apply_rotation(source_basis, {0, 0, 1}, bp.yaw * kDeg, 0.0, source_basis.pos);
                const Mat4 rot_t2s = clip_to_source_rotation(projection, view_matrix(target, {}), view_matrix(source_basis, {}));

                BloomPoseMetrics bm{};
                bm.name = std::string(bp.name) + (eb_on ? "_eb_on" : "_eb_off");
                bm.edge_bloom = eb_on;
                bm.yaw_deg = bp.yaw;
                double b_t_sum = 0, b_a_sum = 0, b_def_sum = 0, b_mae_sum = 0;
                double i_t_sum = 0, i_a_sum = 0, i_mae_sum = 0;
                double dk_sum = 0, hud_diff_sum = 0;
                std::uint64_t wp_ret = 0, hud_ret = 0, hud_ghost = 0;

                for (std::uint32_t y = 0; y < H; ++y) {
                    const double t_ny = 1.0 - 2.0 * (static_cast<double>(y) + 0.5) / static_cast<double>(H);
                    for (std::uint32_t x = 0; x < W; ++x) {
                        const double t_nx = 2.0 * (static_cast<double>(x) + 0.5) / static_cast<double>(W) - 1.0;
                        const double sx = t_nx * rot_t2s[0] + t_ny * rot_t2s[4] + 0.5 * rot_t2s[8] + rot_t2s[12];
                        const double sy = t_nx * rot_t2s[1] + t_ny * rot_t2s[5] + 0.5 * rot_t2s[9] + rot_t2s[13];
                        const double sw = t_nx * rot_t2s[3] + t_ny * rot_t2s[7] + 0.5 * rot_t2s[11] + rot_t2s[15];
                        const double src_nx = sw > 1e-6 ? sx / sw : 0.0;
                        const double src_ny = sw > 1e-6 ? sy / sw : 0.0;
                        const double src_u = 0.5 * src_nx + 0.5;
                        const double src_v = 0.5 - 0.5 * src_ny;

                        const Rgb c_off = sample_half4(px_off, W, x, y);
                        const Rgb c_on = sample_half4(px_on, W, x, y);
                        const Rgb diff{c_on.r - c_off.r, c_on.g - c_off.g, c_on.b - c_off.b};
                        const Rgb tgt = analytic_halo(src_nx, src_ny);
                        const double tgt_m = (tgt.r + tgt.g + tgt.b) / 3.0;
                        const double act_m = (diff.r + diff.g + diff.b) / 3.0;

                        const std::size_t idx = static_cast<std::size_t>(y) * W + x;
                        const std::uint8_t sil = sc.mask_weapon_r8[idx];
                        const bool in_opaque_hud = sc.hud_opaque_tl.contains(x, y) || sc.hud_opaque_bl.contains(x, y);
                        const bool in_any_hud = in_opaque_hud || sc.hud_trans_tr.contains(x, y) ||
                                                (x >= W / 2u - 22u && x <= W / 2u + 22u && y >= H / 2u - 22u && y <= H / 2u + 22u);

                        if (sil == 255u) {
                            ++bm.wp_px;
                            const Rgb src_on_c = sample_u8_4(on_bb, W, x, y);
                            if (rgb_l1(c_on, src_on_c) < 0.05f && weapon_chroma(c_on) > 0.35f) ++wp_ret;
                            continue;
                        }
                        if (in_opaque_hud) {
                            ++bm.hud_px;
                            hud_diff_sum += (std::fabs(diff.r) + std::fabs(diff.g) + std::fabs(diff.b)) / 3.0;
                            const Rgb src_on_c = sample_u8_4(on_bb, W, x, y);
                            if (rgb_l1(c_on, src_on_c) < 0.05f && hud_chroma(c_on) > 0.35f) ++hud_ret;
                            continue;
                        }
                        if (in_any_hud || sc.weapon_near_exclusion[idx] != 0u) continue;
                        auto pad_in = [](const RectI& r, std::uint32_t px_, std::uint32_t py_) {
                            return px_ + 3u >= r.x0 && px_ < r.x1 + 3u && py_ + 3u >= r.y0 && py_ < r.y1 + 3u;
                        };
                        if (!pad_in(sc.hud_opaque_tl, x, y) && !pad_in(sc.hud_opaque_bl, x, y) && !pad_in(sc.hud_trans_tr, x, y)) {
                            if (hud_chroma(c_on) > 0.35f) ++hud_ghost;
                        }

                        const bool revealed_border = (src_u < 0.0 || src_u > 1.0) && (src_v >= 0.02 && src_v <= 0.98);
                        const bool supported_interior = (src_u >= 0.05 && src_u <= 0.95 && src_v >= 0.05 && src_v <= 0.95);
                        if (revealed_border && tgt_m > 0.04) {
                            ++bm.border_px;
                            b_t_sum += tgt_m;
                            b_a_sum += act_m;
                            b_def_sum += (tgt_m - act_m);
                            b_mae_sum += rgb_l1(diff, tgt);
                        } else if (revealed_border && tgt_m < 0.005) {
                            ++bm.dark_border_px;
                            dk_sum += (std::fabs(diff.r) + std::fabs(diff.g) + std::fabs(diff.b)) / 3.0;
                        } else if (supported_interior && tgt_m > 0.04) {
                            ++bm.interior_px;
                            i_t_sum += tgt_m;
                            i_a_sum += act_m;
                            i_mae_sum += rgb_l1(diff, tgt);
                        }
                    }
                }
                if (bm.border_px) {
                    bm.border_target_mean = b_t_sum / static_cast<double>(bm.border_px);
                    bm.border_actual_mean = b_a_sum / static_cast<double>(bm.border_px);
                    bm.border_deficit_mean = b_def_sum / static_cast<double>(bm.border_px);
                    bm.border_mae = b_mae_sum / static_cast<double>(bm.border_px);
                    bm.border_retention = bm.border_target_mean > 1e-6 ? bm.border_actual_mean / bm.border_target_mean : 0.0;
                }
                if (bm.interior_px) {
                    bm.interior_target_mean = i_t_sum / static_cast<double>(bm.interior_px);
                    bm.interior_actual_mean = i_a_sum / static_cast<double>(bm.interior_px);
                    bm.interior_mae = i_mae_sum / static_cast<double>(bm.interior_px);
                    bm.interior_retention = bm.interior_target_mean > 1e-6 ? bm.interior_actual_mean / bm.interior_target_mean : 0.0;
                }
                if (bm.dark_border_px) bm.dark_border_abs_diff = dk_sum / static_cast<double>(bm.dark_border_px);
                if (bm.hud_px) {
                    bm.hud_opaque_abs_diff = hud_diff_sum / static_cast<double>(bm.hud_px);
                    bm.hud_opaque_retained_frac = static_cast<double>(hud_ret) / static_cast<double>(bm.hud_px);
                }
                if (bm.wp_px) bm.wp_retained_frac = static_cast<double>(wp_ret) / static_cast<double>(bm.wp_px);
                bm.hud_ghost_px = hud_ghost;
                bloom_results.push_back(bm);

                std::printf("  %-16s | border(n=%6llu): tgt=%.4f act=%.4f def=%+.4f mae=%.4f ret=%5.1f%% | "
                            "interior(n=%6llu): tgt=%.4f act=%.4f mae=%.4f ret=%5.1f%% | "
                            "dark_b=%.4f hud_d=%.4f wp_ret=%5.1f%% hud_ret=%5.1f%% hud_g=%llu\n",
                            bm.name.c_str(), static_cast<unsigned long long>(bm.border_px),
                            bm.border_target_mean, bm.border_actual_mean, bm.border_deficit_mean, bm.border_mae, bm.border_retention * 100.0,
                            static_cast<unsigned long long>(bm.interior_px),
                            bm.interior_target_mean, bm.interior_actual_mean, bm.interior_mae, bm.interior_retention * 100.0,
                            bm.dark_border_abs_diff, bm.hud_opaque_abs_diff,
                            bm.wp_retained_frac * 100.0, bm.hud_opaque_retained_frac * 100.0,
                            static_cast<unsigned long long>(bm.hud_ghost_px));
                EXPECT(bm.interior_mae < 0.03, "Phase 9 %s interior halo matches analytic target (mae=%.4f)", bm.name.c_str(), bm.interior_mae);
                EXPECT(bm.wp_retained_frac >= 0.90, "Phase 9 %s exact weapon retained (%.1f%%)", bm.name.c_str(), bm.wp_retained_frac * 100.0);
                EXPECT(bm.hud_opaque_retained_frac >= 0.95, "Phase 9 %s opaque HUD retained (%.1f%%)", bm.name.c_str(), bm.hud_opaque_retained_frac * 100.0);
                EXPECT(bm.hud_opaque_abs_diff < 0.02, "Phase 9 %s opaque HUD unaffected by bloom (diff=%.4f)", bm.name.c_str(), bm.hud_opaque_abs_diff);
                EXPECT(bm.hud_ghost_px == 0, "Phase 9 %s zero HUD ghosts (got %llu)", bm.name.c_str(), static_cast<unsigned long long>(bm.hud_ghost_px));
            }
        }
        renderer.set_edge_bloom(false);
        // Compare ON vs OFF on yaw_+6 (idx 4 vs 1) and yaw_-6 (idx 5 vs 2):
        if (bloom_results.size() == 6) {
            for (const std::size_t off_i : {1u, 2u}) {
                const auto& off_m = bloom_results[off_i];
                const auto& on_m = bloom_results[off_i + 3u];
                EXPECT(on_m.border_mae < off_m.border_mae - 0.02,
                       "Phase 9 %s edge_bloom reduces border MAE (%.4f -> %.4f)", on_m.name.c_str(), off_m.border_mae, on_m.border_mae);
                EXPECT(on_m.border_retention > off_m.border_retention + 0.15,
                       "Phase 9 %s edge_bloom improves border retention (%.1f%% -> %.1f%%)",
                       on_m.name.c_str(), off_m.border_retention * 100.0, on_m.border_retention * 100.0);
                EXPECT(on_m.dark_border_abs_diff <= off_m.dark_border_abs_diff + 0.01,
                       "Phase 9 %s edge_bloom does not inflate dark border diff (%.4f -> %.4f)",
                       on_m.name.c_str(), off_m.dark_border_abs_diff, on_m.dark_border_abs_diff);
            }
        }
    }

    // Final GPU health, D3D12 debug check, and module re-verification before shutdown.
    renderer.wait_idle();
    EXPECT(renderer.device_removed_reason() == S_OK, "presenter device survived all phases");
    if (std::getenv("FW_D3D_DEBUG")) EXPECT(renderer.print_debug_messages() == 0, "no D3D12 debug layer errors");
    const LatewarpModuleInfo loaded_end = Latewarp12::inspect_loaded_module();
    const auto mod_chk_end = verify_latewarp_module(loaded_end, mod_expect, true);
    EXPECT(mod_chk_end.ok, "exit loaded module re-verification: %s", mod_chk_end.reason.c_str());

    if (!json_out.empty()) {
        std::ofstream jf(json_out, std::ios::binary);
        if (jf) {
            jf << "{\n";
            jf << "  \"width\": " << W << ", \"height\": " << H << ", \"depth_width\": " << DW << ", \"depth_height\": " << DH << ",\n";
            jf << "  \"runtime\": {\"path\": \"" << json_escape(loaded_end.path.u8string()) << "\", \"version\": \""
               << json_escape(loaded_end.version_string) << "\", \"sha256\": \"" << json_escape(loaded_end.sha256)
               << "\", \"module_count\": " << loaded_end.module_count << "},\n";
            jf << "  \"identity_mae\": " << id_mae << ",\n";
            jf << "  \"zero_mask_bar_dx\": " << zero_bar_dx << ", \"zero_mask_mae_vs_unmasked\": " << zero_vs_unmasked_mae << ",\n";
            jf << "  \"full_mask_yaw_bar_dx\": " << full_bar_dx << ", \"full_mask_yaw_mae_vs_source\": " << full_yaw_vs_src_mae
               << ", \"full_mask_strafe_mae_vs_source\": " << full_strafe_vs_src_mae << ",\n";
            jf << "  \"mask_classification\": \"" << mask_semantics << "\", \"first_held_bucket_8\": " << first_held_k << ",\n";
            jf << "  \"ladder\": [\n";
            for (int k = 0; k < 9; ++k) {
                const auto& b = ladder[k];
                jf << "    {\"k\": " << b.k << ", \"alpha\": " << (b.k / 8.0) << ", \"mae_source\": " << b.mae_vs_source
                   << ", \"mae_warp\": " << b.mae_vs_unmasked_warp << ", \"mae_ideal\": " << b.mae_vs_ideal_blend
                   << ", \"held_frac\": " << b.held_frac << ", \"warped_frac\": " << b.warped_frac << "}" << (k + 1 < 9 ? "," : "") << "\n";
            }
            jf << "  ],\n";
            jf << "  \"ui_alpha_modes\": [\n";
            for (std::size_t i = 0; i < ui_scores.size(); ++i) {
                jf << "    {\"label\": \"" << json_escape(ui_scores[i].label) << "\", \"translucent_mae\": " << ui_scores[i].mae << "}"
                   << (i + 1 < ui_scores.size() ? "," : "") << "\n";
            }
            jf << "  ],\n";
            jf << "  \"masked_poses\": [\n";
            for (std::size_t i = 0; i < masked_results.size(); ++i) {
                const auto& p = masked_results[i];
                jf << "    {\"name\": \"" << p.name << "\", \"bar_dx\": " << p.world_bar_shift_px << ", \"post_dx\": " << p.post_shift_px
                   << ", \"wp_retained_frac\": " << p.weapon_retained_frac << ", \"wp_mae\": " << p.weapon_interior_mae
                   << ", \"wp_ghost_px\": " << p.weapon_ghost_px << ", \"wp_ghost_pct\": " << p.weapon_ghost_pct_of_sil
                   << ", \"reveal_green_frac\": " << p.reveal_band_green_frac << ", \"optic_diff\": " << p.optic_window_diff_vs_source
                   << ", \"hud_retained_frac\": " << p.hud_opaque_retained_frac << ", \"hud_ghost_px\": " << p.hud_ghost_px << "}"
                   << (i + 1 < masked_results.size() ? "," : "") << "\n";
            }
            jf << "  ],\n";
            jf << "  \"bloom_edge\": [\n";
            for (std::size_t i = 0; i < bloom_results.size(); ++i) {
                const auto& b = bloom_results[i];
                jf << "    {\"name\": \"" << b.name << "\", \"edge_bloom\": " << (b.edge_bloom ? "true" : "false")
                   << ", \"yaw_deg\": " << b.yaw_deg
                   << ", \"border_px\": " << b.border_px
                   << ", \"border_target_mean\": " << b.border_target_mean
                   << ", \"border_actual_mean\": " << b.border_actual_mean
                   << ", \"border_deficit_mean\": " << b.border_deficit_mean
                   << ", \"border_mae\": " << b.border_mae
                   << ", \"border_retention\": " << b.border_retention
                   << ", \"interior_px\": " << b.interior_px
                   << ", \"interior_target_mean\": " << b.interior_target_mean
                   << ", \"interior_actual_mean\": " << b.interior_actual_mean
                   << ", \"interior_mae\": " << b.interior_mae
                   << ", \"interior_retention\": " << b.interior_retention
                   << ", \"dark_border_abs_diff\": " << b.dark_border_abs_diff
                   << ", \"hud_opaque_abs_diff\": " << b.hud_opaque_abs_diff
                   << ", \"wp_retained_frac\": " << b.wp_retained_frac
                   << ", \"hud_opaque_retained_frac\": " << b.hud_opaque_retained_frac
                   << ", \"hud_ghost_px\": " << b.hud_ghost_px << "}"
                   << (i + 1 < bloom_results.size() ? "," : "") << "\n";
            }
            jf << "  ],\n";
            jf << "  \"failures\": " << g_failures << "\n";
            jf << "}\n";
            std::printf("Wrote JSON report: %s\n", json_out.u8string().c_str());
        }
    }

    latewarp.shutdown();
    if (g_failures) {
        std::printf("\nlatewarp_mask_tests FAILED (%d failure(s))\n", g_failures);
        return 1;
    }
    std::printf("\nlatewarp_mask_tests PASSED\n");
    return 0;
}
