#pragma once
// The first-person models' exact coverage at the picture's own size (the viewmodel mask; Direct3D 11, the immediate context).
//
// Why: the first-person side the presenter finds from the game's depth is per rendered pixel (DLSS Performance: a 2x2 block on
// screen), and the upscaler's soft edge mixes the background into the gun's outer pixels. Held by that alone, they keep the old
// frame's background while the warped world moves on behind them: a rim round the gun on a quick pan.
//
// How: each draw a game adapter calls first-person (kCapFirstPerson) at the back buffer's size is drawn once more, just before the
// game's, into an 8x multisampled R8 target (4x or 2x where 8x is not supported): the game's geometry, vertex stages, viewport and
// rasterizer, a pixel shader returning 1, no depth test, no blending. The game's render targets, pixel shader, blend and
// depth-stencil state are put back. At the present the samples are averaged (ResolveSubresource) into a plain R8 texture: how much
// of each pixel the models cover, in 1/samples steps. The host hands it to the producer with the frame (Tex kViewmodel).
//
// Light on them (E118): a laser's beam and dot, a muzzle flash are blended into the scene at the rendered resolution, before the upscaler,
// and are in no draw at the picture's size. A blended first-person draw into the scene (8-bit or floating-point) that writes no depth is drawn once more
// too, with the game's own shader, blending and depth test, into an empty target: what it adds. Where that is a good part of the light there,
// the pixel counts as the models' (the larger of the two coverages). Only while the models themselves are drawn at the picture's size.
//
// Fail-safe: a frame whose coverage would not be whole - more than 256 first-person draws (the adapter's word not trusted for it),
// or one with stream output bound (drawn again, the game's buffers would be written twice: not drawn) - hands nothing over, so the
// warp runs as without the mask; a target that cannot be made is tried again only at another size or 300 frames later.
//
// Generic Direct3D 11: which draws are first-person is the adapter's word (adapters/), this only draws them again.
// No ReShade here (the D3D11 tests run it on their own device).
#include <cstdint>

namespace fw::viewmodel_cover {

struct Draw {
    bool indexed = false;
    std::uint32_t count = 0, instances = 1, first = 0, first_instance = 0;
    std::int32_t vertex_offset = 0;
    bool blended = false;
};
// A first-person draw about to happen on the immediate context `ctx` (ID3D11DeviceContext*). Taken only when render target 0 is
// the size the last present() gave.
void before_draw(std::uint64_t ctx, const Draw& draw);
// The game's present: the frame's coverage finished. Returns it (ID3D11Texture2D*, R8_UNORM, the back buffer's size; valid until
// the next frame's first draw) when the frame had first-person draws and nothing stood in the way, else 0. why_not: the host's
// reason the frame is not wanted (nullptr: wanted). width x height: the back buffer's size, for the next frame's draws.
std::uint64_t present(std::uint64_t ctx, std::uint32_t width, std::uint32_t height, const char* why_not);
void reset();  // (a new swap chain or device: everything made again)

struct Stats {
    bool in_use = false;      // the last frame's coverage handed over
    const char* reason = "";  // why not, when not in use
    std::uint32_t timing_pairs = 0;  // timestamp pairs issued for a complete frame, including resolve
    std::uint32_t draws = 0;    // the last frame's first-person draws drawn again
    std::uint32_t lights = 0;   // ...and blended ones at the rendered resolution, for the light they add
    std::uint32_t lights_refused = 0;  // ...blended ones left out of it, and why the last of them was
    const char* light_refused = "";
    std::uint32_t skipped = 0;  // ...first-person draws at another size (the rendered resolution's): not taken
    std::uint32_t width = 0, height = 0, samples = 0;
    std::uint32_t handed = 0;               // frames handed over with it (counting up)
    float gpu_ms_med = 0, gpu_ms_p95 = 0;   // GPU time per frame (the last 120 timed)
};
Stats stats();

}  // namespace fw::viewmodel_cover
