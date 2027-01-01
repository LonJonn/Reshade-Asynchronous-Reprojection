#include "presenter/render/fill_behind.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace fw {
namespace {
const char kShaderFill[] = R"(
cbuffer C : register(b0) {
    row_major float4x4 to_prev;    // this frame's clip space -> the one before's (row vectors)
    row_major float4x4 from_prev;
    uint2 size;                    // the picture's
    uint flags;                    // 1 depth inverted, 2 a frame before to read, 4 the HUD layer is a coverage alone, 8 it is the game's own
    uint slot;                     // cs_fill_keep: the strip to write
    uint4 ext;                     // the frame's area in the depth
};
// E151: what left the picture at its bottom edge, in strips: each the lowest rows of a frame, kept as it left. The hands reach down to that edge,
// so what a turn down brings in comes in behind them, unseen - though half of it was in the picture a moment ago.
static const uint kStrips = 5;
cbuffer Strips : register(b1) {
    row_major float4x4 to_strip[kStrips];    // this frame's clip space -> that of the frame a strip is from
    row_major float4x4 back_from[kStrips];
    uint strips, order;                      // how many there are; which, newest first, four bits each
    uint2 rows;                              // a strip's height, in the picture and in the depth
};
Texture2D<float4> frame_t : register(t0);
Texture2D<float4> ui_t : register(t1);             // (the game's own layer, cs_fill_layer alone; ui_u starts as the layer)
Texture2D<float> cover_t : register(t2);           // the hands' coverage, and the smear round them
Texture2D<float4> was_t : register(t3);            // what was remembered in the frame before, only there (was)
Texture2D<float> was_unseen_t : register(t4);
Texture2D<float> was_depth_t : register(t5);
Texture2D<float> depth_t : register(t6);           // this frame's, as rendered
Texture2D<float> was_hidden_t : register(t7);      // the hands' coverage in the frame before (kSmear: only their smear, nothing known behind it)
Texture2D<float> own_cover_t : register(t8);       // the hands' coverage as it came
Texture2D<float4> was_shown_t : register(t9);      // shown_u of the frame before: its own picture wherever nothing was remembered
Texture2D<float4> strip_t : register(t10);         // the strips, one below the other
Texture2D<float> strip_known_t : register(t11);
Texture2D<float> strip_depth_t : register(t12);
RWTexture2D<float4> colour_u : register(u0);
RWTexture2D<unorm float> unseen_u : register(u1);  // the hands' coverage where nothing is known of what is behind them, else 0
RWTexture2D<float> depth_u : register(u2);
RWTexture2D<float4> ui_u : register(u3);
RWTexture2D<unorm float> hidden_u : register(u4);
RWTexture2D<float4> shown_u : register(u5);        // the picture for the warp: what is remembered, in today's light
RWTexture2D<float4> light_u : register(u6);        // a tile: log(now / the frame before) * samples, samples
RWTexture2D<float4> gain_u : register(u7);         // a tile: the same for what is behind the hands there
                                                   // (both twice as wide: on the right the same against the strips, not the frame before)
RWTexture2D<unorm float> grown_u : register(u8);
RWTexture2D<float4> strip_u : register(u9);
RWTexture2D<unorm float> strip_known_u : register(u10);
RWTexture2D<float> strip_depth_u : register(u11);

static const float kSmear = 1.0 / 255;
// Whether a pixel of the frame before was scenery: seen then or remembered.
bool seen(int3 q) { return was_unseen_t.Load(q) == 0 && abs(was_hidden_t.Load(q) - kSmear) > 0.5 / 255; }
// The frame before without its hands, as far as that is known: remembered, or its own picture (E072: not copied into one texture any more).
float3 was(int3 q) { return was_hidden_t.Load(q) > 1.5 * kSmear && was_unseen_t.Load(q) == 0 ? was_t.Load(q).rgb : was_shown_t.Load(q).rgb; }

// The lowest rows of the frame before, as a strip.
[numthreads(8, 8, 1)] void cs_fill_keep(uint3 id : SV_DispatchThreadID) {
    if (id.x >= size.x || id.y >= rows.x) return;
    const int3 q = int3(id.x, size.y - rows.x + id.y, 0);
    const uint2 to = uint2(id.x, slot * rows.x + id.y);
    strip_u[to] = float4(was(q), 1);
    strip_known_u[to] = seen(q) ? 1 : 0;
}
[numthreads(8, 8, 1)] void cs_fill_keep_depth(uint3 id : SV_DispatchThreadID) {
    if (id.x >= ext.z || id.y >= rows.y) return;
    strip_depth_u[uint2(id.x, slot * rows.y + id.y)] = was_depth_t.Load(int3(ext.x + id.x, ext.y + ext.w - rows.y + id.y, 0));
}

groupshared uint g_any;

// A coverage that ends at the hands' own edge, grown by two pixels: an upscaler spreads their colour that far (E064, Anomaly's captures: an
// eighth to a quarter of it in the first pixel outside, a twentieth to a seventh in the second). Remembered, it came back as thin lines.
groupshared float g_cover[144];  // (12x12: the group's pixels and two more either side)
[numthreads(8, 8, 1)] void cs_fill_grow(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 at : SV_GroupThreadID, uint gi : SV_GroupIndex) {
    const int2 from = int2(group.xy * 8) - 2;
    [loop] for (uint k = gi; k < 144; k += 64) g_cover[k] = own_cover_t.Load(int3(clamp(from + int2(k % 12, k / 12), 0, int2(size) - 1), 0));
    GroupMemoryBarrierWithGroupSync();
    if (any(id.xy >= size)) return;
    float m = 0;
    [loop] for (int y = -2; y <= 2; ++y)
        [loop] for (int x = -2; x <= 2; ++x)
            m = max(m, g_cover[(int(at.y) + 2 + y) * 12 + int(at.x) + 2 + x] * saturate(3 - length(float2(x, y))));
    grown_u[id.xy] = m;
}

// The HUD as a premultiplied layer over the picture without it, from the game's own layer: where that draws, and how much it covers there. Its
// colour is what the frame has more than the picture showing through, so the two add up to the frame whatever way the game blends (straight or
// premultiplied, in linear light); where the frame is darker than that allows, the layer covers more.
[numthreads(8, 8, 1)] void cs_fill_layer(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    float4 ui = ui_t.Load(int3(id.xy, 0));
    if (flags & 4) ui = float4(0, 0, 0, ui.r);
    if (ui.a <= 0 && !any(ui.rgb > 0)) { ui_u[id.xy] = 0; return; }
    const float3 f = frame_t.Load(int3(id.xy, 0)).rgb, h = max(shown_u[id.xy].rgb, 0);
    const float3 darker = saturate((h - f) / max(h, 1e-4));
    const float a = max(saturate(ui.a), max(darker.r, max(darker.g, darker.b)));
    ui_u[id.xy] = float4(max(f - h * (1 - a), 0), a);
}

float2 clip_of(float2 uv) { return float2(uv.x * 2 - 1, 1 - uv.y * 2); }
// Where a point of this frame was in the one before (uv there). false: not in it.
bool before(float2 uv, float d, out float2 there) {
    const float4 p = mul(float4(clip_of(uv), d, 1), to_prev);
    there = float2(p.x / p.w * 0.5 + 0.5, 0.5 - p.y / p.w * 0.5);
    return p.w > 0 && all(there >= 0) && all(there < 1);
}

// Where a point of this frame is in strip k: the picture's pixel of that frame (at). false: not in the strip.
bool in_strip(uint k, float2 uv, float d, out float2 at) {
    const float4 p = mul(float4(clip_of(uv), d, 1), to_strip[k]);
    at = float2(p.x / p.w * 0.5 + 0.5, 0.5 - p.y / p.w * 0.5) * float2(size);
    return p.w > 0 && at.x >= 0 && at.x < size.x && at.y >= size.y - rows.x && at.y < size.y;
}
int3 strip_texel(uint k, int2 p) { return int3(clamp(p.x, 0, int(size.x) - 1), int(k * rows.x) + clamp(p.y - int(size.y - rows.x), 0, int(rows.x) - 1), 0); }
// The depth of what a strip knows of this point, as if far away first. false: nothing.
bool strip_depth(uint k, float2 uv, inout float d) {
    float z = (flags & 1) ? 0 : 1;
    float2 at;
    [loop] for (int i = 0; i < 3; ++i) {
        in_strip(k, uv, z, at);  // (beside it at first: what is nearer may still be in it)
        if (any(abs(at - float2(size) * 0.5) > float2(size) * 2)) return false;
        const int3 q = strip_texel(k, int2(at));
        if (strip_known_t.Load(q) == 0) return false;
        const float2 in_depth = float2(clamp(at.x, 0, size.x - 1), clamp(at.y, size.y - rows.x, size.y - 1)) / float2(size) * float2(ext.zw);
        const float then = strip_depth_t.Load(int3(min(uint(in_depth.x), ext.z - 1), k * rows.y + clamp(int(in_depth.y) - int(ext.w - rows.y), 0, int(rows.y) - 1), 0));
        const float4 p = mul(float4(clip_of((floor(at) + 0.5) / float2(size)), then, 1), back_from[k]);
        if (p.w <= 0) return false;
        z = saturate(p.z / p.w);
    }
    if (!in_strip(k, uv, z, at)) return false;
    d = z;
    return true;
}
// Its colour there, the newest strip first.
bool from_strips(float2 uv, float d, out float3 colour) {
    colour = 0;
    [loop] for (uint i = 0; i < strips; ++i) {
        const uint k = (order >> (4 * i)) & 15;
        float2 at;
        if (!in_strip(k, uv, d, at)) continue;
        const float2 base = floor(at - 0.5), f = at - 0.5 - base;
        float4 sum = 0;
        [unroll] for (int j = 0; j < 4; ++j) {
            const int2 o = int2(j & 1, j >> 1);
            const int3 q = strip_texel(k, int2(base) + o);
            if (strip_known_t.Load(q) > 0) sum += float4(strip_t.Load(q).rgb, 1) * ((o.x ? f.x : 1 - f.x) * (o.y ? f.y : 1 - f.y));
        }
        if (sum.a >= 0.5) { colour = sum.rgb / sum.a; return true; }
    }
    return false;
}

// The depth behind the hands. A rendered pixel is behind them where any of the picture's pixels over it, or next to those, is covered.
[numthreads(8, 8, 1)] void cs_fill_depth(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 at : SV_GroupThreadID, uint gi : SV_GroupIndex) {
    const float2 scale = float2(size) / float2(ext.zw);
    if (gi == 0) g_any = 0;
    GroupMemoryBarrierWithGroupSync();
    {
        const int2 lo = int2(floor(float2(group.xy * 8) * scale)) - 1, hi = int2(ceil(float2(group.xy * 8 + 8) * scale)) + 1;
        const int2 step = max((hi - lo + 7) / 8, 1);
        bool any_here = false;
        [loop] for (int y = 0; y < step.y; ++y)
            [loop] for (int x = 0; x < step.x; ++x)
                if (cover_t.Load(int3(lo + int2(at.xy) * step + int2(x, y), 0)) > 0) any_here = true;
        uint ignored;
        if (any_here) InterlockedOr(g_any, 1, ignored);
    }
    GroupMemoryBarrierWithGroupSync();
    if (!g_any || any(id.xy >= ext.zw)) return;
    const int2 lo = int2(floor(float2(id.xy) * scale)) - 1, hi = int2(ceil(float2(id.xy + 1) * scale)) + 1;
    bool behind = false;
    [loop] for (int y = lo.y; y < hi.y && !behind; ++y)
        [loop] for (int x = lo.x; x < hi.x; ++x) if (cover_t.Load(int3(x, y, 0)) > 0) { behind = true; break; }
    if (!behind) return;
    // As if far away first, then with the depth found there: three looks settle it.
    const float2 uv = (float2(id.xy) + 0.5) / float2(ext.zw);
    float d = (flags & 1) ? 0 : 1;
    bool found = (flags & 2) != 0;
    [loop] for (int k = 0; k < 3 && found; ++k) {
        float2 there;
        found = before(uv, d, there);
        if (!found) break;
        // (the depth of the nearest of the picture's four pixels there that was seen: an unseen one's is the hands')
        const float2 at_px = there * float2(size) - 0.5;
        const int2 c = int2(floor(at_px));
        float nearest = 9;
        int2 from = 0;
        [unroll] for (int i = 0; i < 4; ++i) {
            const int2 n = clamp(c + int2(i & 1, i >> 1), 0, int2(size) - 1);
            const float2 off = float2(n) - at_px;
            if (dot(off, off) < nearest && seen(int3(n, 0))) { nearest = dot(off, off); from = n; }
        }
        found = nearest < 9;
        const float then = was_depth_t.Load(int3(ext.xy + min(uint2((float2(from) + 0.5) / float2(size) * float2(ext.zw)), ext.zw - 1), 0));
        const float4 p = mul(float4(clip_of(there), then, 1), from_prev);
        d = p.w > 0 ? saturate(p.z / p.w) : d;
    }
    if (!found) {
        [loop] for (uint i = 0; i < strips && !found; ++i) found = strip_depth((order >> (4 * i)) & 15, uv, d);
    }
    // (left as rendered where nothing is known - which is how cs_fill_colour tells: a found one is never the very same)
    if (found) depth_u[id.xy + ext.xy] = d == depth_t[id.xy + ext.xy] ? (d > 0.5 ? d - 1e-7 : d + 1e-9) : d;
}

// The frame before at a point between its pixels: Catmull-Rom, kept within the four nearest (it is read from again every frame). At the
// edge of what was seen the seen ones of those four alone, when they are the better half - so the edge does not creep in every frame.
bool was_at(float2 uv, out float3 colour) {
    const float2 p = uv * float2(size) - 0.5, base = floor(p), f = p - base;
    const float4 wx = float4(((-0.5 * f.x + 1) * f.x - 0.5) * f.x, (1.5 * f.x - 2.5) * f.x * f.x + 1, ((-1.5 * f.x + 2) * f.x + 0.5) * f.x, (0.5 * f.x - 0.5) * f.x * f.x);
    const float4 wy = float4(((-0.5 * f.y + 1) * f.y - 0.5) * f.y, (1.5 * f.y - 2.5) * f.y * f.y + 1, ((-1.5 * f.y + 2) * f.y + 0.5) * f.y, (0.5 * f.y - 0.5) * f.y * f.y);
    float3 sum = 0, lo = 1e9, hi = -1e9;
    float4 near = 0;
    bool all_seen = true;
    [unroll] for (int y = 0; y < 4; ++y)
        [unroll] for (int x = 0; x < 4; ++x) {
            const int3 q = int3(clamp(int2(base) + int2(x, y) - 1, 0, int2(size) - 1), 0);
            const float3 c = was(q);
            const bool known = seen(q);
            all_seen = all_seen && known;
            sum += c * (wx[x] * wy[y]);
            if ((x == 1 || x == 2) && (y == 1 || y == 2)) {
                lo = min(lo, c); hi = max(hi, c);
                if (known) near += float4(c, 1) * ((x == 1 ? 1 - f.x : f.x) * (y == 1 ? 1 - f.y : f.y));
            }
        }
    colour = all_seen ? clamp(sum, lo, hi) : near.rgb / max(near.a, 1e-4);
    return near.a >= 0.5;
}
// The colour behind the hands from the frame before - only what was seen, now or earlier: made-up scenery looked worse than Latewarp's
// own fill on real frames (E049). Its light is still the frame before's here.
// from_strip: it comes back from below.
bool remembered(uint2 p, out float3 c, out bool from_strip) {
    c = 0;
    from_strip = false;
    if (!(flags & 2)) return false;
    const float2 uv = (float2(p) + 0.5) / float2(size);
    const uint2 q = ext.xy + min(uint2(uv * float2(ext.zw)), ext.zw - 1);
    float2 there;
    if (depth_u[q] == depth_t[q]) return false;
    if (before(uv, depth_u[q], there) && was_at(there, c)) return true;
    from_strip = true;
    return from_strips(uv, depth_u[q], c);
}

// What is remembered goes on in the light of the day: a flashlight and the darker rim of the picture go with the camera, so a turn changes the
// light on everything a little at every frame, one side of the screen up and the other down (15% a frame in S.T.A.L.K.E.R. 2's captures, E148).
// That change is measured on the scenery seen in both frames round the hands and handed on to what is behind them, every frame. Measured only
// where scenery came out, as before E148, it was one correction for things that went in at different times: each frame's strip stood out.
static const uint kTile = 32;
// Whether the hands come within this many tiles of a tile (looked up every 16 pixels: they are larger).
bool hands_near(int2 tile, int reach) {
    const int2 lo = max((tile - reach) * int(kTile), 0), hi = min((tile + reach + 1) * int(kTile), int2(size) - 1);
    [loop] for (int y = lo.y; y <= hi.y; y += 16)
        [loop] for (int x = lo.x; x <= hi.x; x += 16) if (cover_t.Load(int3(x, y, 0)) > 0) return true;
    return false;
}
int2 tiles() { return int2((size + kTile - 1) / kTile); }
float4 change_of(float4 now, float3 then) {
    const float n = now.a;
    return n > 0 ? float4(clamp(log((max(now.rgb, 0) / n + 0.004) / (max(then, 0) / n + 0.004)), -1, 1), 1) * n : 0;
}
groupshared float4 g_now[64];
groupshared float3 g_was[64];
groupshared float4 g_now_strip[64];
groupshared float3 g_was_strip[64];
groupshared uint g_near;
[numthreads(8, 8, 1)] void cs_fill_light(uint3 tile : SV_GroupID, uint3 at : SV_GroupThreadID, uint gi : SV_GroupIndex) {  // (a group a tile)
    if (gi == 0) g_near = 0;
    GroupMemoryBarrierWithGroupSync();
    if (flags & 2) {  // (nothing to measure further than four tiles from the hands: 16x16 looks over 9x9 tiles, a thread four of them)
        bool here = false;
        [unroll] for (uint j = 0; j < 4; ++j) {
            const int2 p = (int2(tile.xy) - 4) * int(kTile) + int2(at.xy * 2 + uint2(j & 1, j >> 1)) * 18 + 9;
            here = here || cover_t.Load(int3(clamp(p, 0, int2(size) - 1), 0)) > 0;
        }
        uint was_near;
        if (here) InterlockedOr(g_near, 1, was_near);
    }
    GroupMemoryBarrierWithGroupSync();
    float4 now = 0, now_strip = 0;
    float3 then = 0, then_strip = 0;
    [loop] for (uint k = 0; k < 2 && g_near; ++k) {  // (every fourth pixel of every fourth row, twice, staggered)
        const uint2 p = tile.xy * kTile + uint2(at.x * 4 + k * 2, at.y * 4 + k * 2);
        if (any(p >= size) || cover_t.Load(int3(p, 0)) > 0) continue;
        const float2 uv = (float2(p) + 0.5) / float2(size);
        const float d = depth_t[ext.xy + min(uint2(uv * float2(ext.zw)), ext.zw - 1)];
        float2 there;
        if (!before(uv, d, there)) {
            // (what comes back beside the hands says how the light is now on what comes back behind them, in the same rows)
            float3 kept;
            if (from_strips(uv, d, kept)) { now_strip += float4(shown_u[p].rgb, 1); then_strip += kept; }
            continue;
        }
        const int3 q = int3(there * float2(size), 0);
        if (!seen(q)) continue;
        // What has just come out says how far off the memory itself is, all errors so far: it counts most, few pixels as it is of a tile.
        const float count = was_hidden_t.Load(q) > 0 ? 8 : 1;
        now += count * float4(shown_u[p].rgb, 1);  // (the picture without the HUD, as remembered: a HUD beside the weapon is no light of the scenery's - E074)
        then += count * was(q);
    }
    g_now[gi] = now;
    g_was[gi] = then;
    g_now_strip[gi] = now_strip;
    g_was_strip[gi] = then_strip;
    GroupMemoryBarrierWithGroupSync();
    if (gi) return;
    [loop] for (uint i = 1; i < 64; ++i) { now += g_now[i]; then += g_was[i]; now_strip += g_now_strip[i]; then_strip += g_was_strip[i]; }
    light_u[tile.xy] = change_of(now, then);
    light_u[tile.xy + uint2(tiles().x, 0)] = change_of(now_strip, then_strip);
}
[numthreads(8, 8, 1)] void cs_fill_spread(uint3 id : SV_DispatchThreadID) {
    const int2 all = tiles(), from = int2(int(id.x) >= all.x ? all.x : 0, 0), at = int2(id.xy) - from;
    if (any(at >= all)) return;
    if (!hands_near(at, 1)) { gain_u[id.xy] = 0; return; }
    // A plane laid through what is measured round about, the nearest counting most: the change runs on across the hands, through nothing in the
    // middle and to the other side. (The last terms: little measured, little changed, and no steep plane from a few tiles.)
    float3 z = 0, zx = 0, zy = 0;
    float n = 0, x1 = 0, y1 = 0, xx = 0, yy = 0, xy = 0;
    const int2 lo = max(at - 12, 0), hi = min(at + 12, all - 1);
    [loop] for (int y = lo.y; y <= hi.y; ++y)
        [loop] for (int x = lo.x; x <= hi.x; ++x) {
            const float4 l = light_u[from + int2(x, y)];
            if (l.a <= 0) continue;
            const float2 d = float2(int2(x, y) - at);
            const float w = 1 / ((dot(d, d) + 0.5) * (dot(d, d) + 0.5));
            const float k = l.a * w;
            z += l.rgb * w; zx += l.rgb * w * d.x; zy += l.rgb * w * d.y;
            n += k; x1 += k * d.x; y1 += k * d.y; xx += k * d.x * d.x; yy += k * d.y * d.y; xy += k * d.x * d.y;
        }
    n += 1; xx += n; yy += n;
    const float a = xx * yy - xy * xy, b = x1 * yy - xy * y1, c = x1 * xy - xx * y1;
    const float det = n * a - x1 * b + y1 * c;
    gain_u[id.xy] = det > 0 ? float4(clamp((z * a - zx * b + zy * c) / det, -0.5, 0.5), 0) : 0;
}
float3 gain_at(uint2 p, bool strip) {
    const float2 t = (float2(p) + 0.5) / kTile - 0.5;
    const int2 b = int2(floor(t)), top = tiles() - 1, from = int2(strip ? tiles().x : 0, 0);
    const float2 f = t - b;
    const float3 up = lerp(gain_u[from + clamp(b, 0, top)].rgb, gain_u[from + clamp(b + int2(1, 0), 0, top)].rgb, f.x);
    const float3 down = lerp(gain_u[from + clamp(b + int2(0, 1), 0, top)].rgb, gain_u[from + clamp(b + 1, 0, top)].rgb, f.x);
    return exp(lerp(up, down, f.y));
}
// The picture and the UI layer for the warp. The hands' coverage reaches a few pixels past them (an upscaler spreads their edge), and what
// is scenery there moved along with them as a thin halo: with the scenery behind it known, only the hands' own share of a pixel is kept.
[numthreads(8, 8, 1)] void cs_fill_show(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    const float m = cover_t.Load(int3(id.xy, 0));
    if (m <= 0) { hidden_u[id.xy] = 0; unseen_u[id.xy] = 0; return; }
    const float own = own_cover_t.Load(int3(id.xy, 0));
    const float3 c = frame_t.Load(int3(id.xy, 0)).rgb;
    const float4 ui = ui_u[id.xy];
    float3 kept;
    bool from_strip;
    if (!remembered(id.xy, kept, from_strip)) {
        // (the smear alone, nothing known behind it: it moves with the scenery as without all this, but is not remembered)
        hidden_u[id.xy] = own > 0 ? max(m, 2 * kSmear) : kSmear;
        unseen_u[id.xy] = own;
        if (own > 0) ui_u[id.xy] = lerp(ui, float4(c, 1), own);
        return;
    }
    const float3 behind = kept * gain_at(id.xy, from_strip);
    colour_u[id.xy] = float4(behind, 1);
    hidden_u[id.xy] = max(m, 2 * kSmear);
    unseen_u[id.xy] = 0;
    shown_u[id.xy] = float4(behind, 1);
    float a = m;
    const int2 p = int2(id.xy), top = int2(size) - 1;
    // (only near the edge, and not under the HUD)
    bool edge = false;
    [unroll] for (int k = 0; k < 8; ++k) {
        static const int2 ring[8] = {int2(5, 0), int2(-5, 0), int2(0, 5), int2(0, -5), int2(4, 4), int2(-4, 4), int2(4, -4), int2(-4, -4)};
        if (cover_t.Load(int3(clamp(p + ring[k], 0, top), 0)) < 0.5) edge = true;
    }
    if (edge && ui.a == 0) {
        float nearest = 36;
        float2 away = 0;
        [loop] for (int y = -5; y <= 5; ++y)
            [loop] for (int x = -5; x <= 5; ++x)
                if (cover_t.Load(int3(clamp(p + int2(x, y), 0, top), 0)) < 0.5) {
                    const float d = dot(float2(x, y), float2(x, y));
                    away += float2(x, y) / max(d, 1);
                    nearest = min(nearest, d);
                }
        const float deep = sqrt(nearest);
        const float size_of = length(away);
        if (deep < 5 && size_of > 1e-3) {
            // the hands' own colour a little further in
            const float2 in_ = -away / size_of;
            float3 hand = 0;
            float n = 0;
            [unroll] for (int s = 4; s <= 6; ++s) {
                const int2 q = clamp(p + int2(round(in_ * s)), 0, top);
                if (cover_t.Load(int3(q, 0)) >= 1) { hand += frame_t.Load(int3(q, 0)).rgb; n += 1; }
            }
            if (n > 0) {
                const float3 way = hand / n - behind;
                float share = dot(c - behind, way) / max(dot(way, way), 1e-5);
                const float3 left = c / max(behind, 1e-4);  // (never more scenery than the pixel holds)
                share = max(share, 1 - min(left.r, min(left.g, left.b)));
                a = min(m, clamp(share, saturate((deep - 2.5) / 2), 1));
            }
        }
    }
    // (unturned the two add up to the very pixel, whatever the share)
    ui_u[id.xy] = a < m ? float4(max(c - behind * (1 - a), 0), a) : lerp(ui, float4(c, 1), m);
}
)";

const char* const kEntries[] = {"cs_fill_depth", "cs_fill_light", "cs_fill_spread", "cs_fill_show", "cs_fill_grow", "cs_fill_layer", "cs_fill_keep", "cs_fill_keep_depth"};
enum Pass { kDepthPass, kLightPass, kSpreadPass, kShowPass, kGrowPass, kLayerPass, kKeepPass, kKeepDepthPass };
constexpr UINT kTile = 32;  // (the shaders')

struct Constants {
    float to_prev[16], from_prev[16];
    std::uint32_t size[2], flags, slot, ext[4];
};
static_assert(sizeof(Constants) == 40 * 4);
struct StripConstants {
    float to[FillBehind::kStrips][16], from[FillBehind::kStrips][16];
    std::uint32_t strips, order, rows[2];
};
constexpr UINT kStripBytes = (sizeof(StripConstants) + 255) / 256 * 256;

bool invert(const float (&m)[16], float (&out)[16]) {
    double a[4][8] = {};
    for (int y = 0; y < 4; ++y) { for (int x = 0; x < 4; ++x) a[y][x] = m[y * 4 + x]; a[y][4 + y] = 1; }
    for (int c = 0; c < 4; ++c) {
        int p = c;
        for (int y = c + 1; y < 4; ++y) if (std::abs(a[y][c]) > std::abs(a[p][c])) p = y;
        if (!(std::abs(a[p][c]) > 1e-12)) return false;
        if (p != c) std::swap(a[p], a[c]);
        const double s = 1 / a[c][c];
        for (double& v : a[c]) v *= s;
        for (int y = 0; y < 4; ++y) if (y != c) { const double k = a[y][c]; for (int x = 0; x < 8; ++x) a[y][x] -= k * a[c][x]; }
    }
    for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x) { out[y * 4 + x] = float(a[y][4 + x]); if (!std::isfinite(out[y * 4 + x])) return false; }
    return true;
}
D3D12_RESOURCE_BARRIER change(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
    D3D12_RESOURCE_BARRIER x{};
    x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
    return x;
}
constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
}  // namespace

const char* FillBehind::shaders() { return kShaderFill; }

bool FillBehind::prepare(ID3D12Device* device, const Compile& compile) {
    if (!device) { note_ = "missing device"; return false; }
    return pipelines(device, compile);
}

bool FillBehind::pipelines(ID3D12Device* device, const Compile& compile) {
    if (heap_) return true;
    if (failed_) { note_ = pipeline_note_; return false; }
    failed_ = true;  // (tried once)
    const auto fail = [&](std::string why) { pipeline_note_ = std::move(why); note_ = pipeline_note_; return false; };
    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 13, 0, 0, 0};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 12, 0, 0, 13};
    D3D12_ROOT_PARAMETER p[3]{};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p[0].Constants = {0, 0, sizeof(Constants) / 4};
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p[1].DescriptorTable = {2, ranges};
    p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    p[2].Descriptor = {1, 0};
    const D3D12_ROOT_SIGNATURE_DESC rd{3, p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    Microsoft::WRL::ComPtr<ID3DBlob> blob, errors;
    if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
        FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_)))) return fail("root signature");
    for (unsigned i = 0; i < kPasses; ++i) {
        std::string error;
        const auto code = compile(kEntries[i], error);
        if (!code) return fail(std::move(error));
        D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
        d.pRootSignature = root_.Get();
        d.CS = {code->GetBufferPointer(), code->GetBufferSize()};
        if (FAILED(device->CreateComputePipelineState(&d, IID_PPV_ARGS(pso_[i].ReleaseAndGetAddressOf())))) return fail(std::string(kEntries[i]) + " pipeline");
    }
    const D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kTables * kViews, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    D3D12_HEAP_PROPERTIES up{}; up.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = UINT64(kStripBytes) * kTables; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
    bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    const D3D12_RANGE none{0, 0};
    if (FAILED(device->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(constants_.ReleaseAndGetAddressOf()))) ||
        FAILED(constants_->Map(0, &none, reinterpret_cast<void**>(&mapped_)))) return fail("constants");
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap_)))) return fail("descriptors");
    pipeline_note_.clear();
    note_.clear();
    failed_ = false;
    return true;
}

bool FillBehind::textures(ID3D12Device* device, const Frame& f, const Retire& retire) {
    const auto c = f.hudless->GetDesc(), z = f.depth->GetDesc(), u = f.ui->GetDesc();
    auto make = [&](Texture& t, UINT64 w, UINT h, DXGI_FORMAT format) {
        if (t) {
            const auto d = t->GetDesc();
            if (d.Width == w && d.Height == h && d.Format == format) return true;
            have_ = false;
            retire(t);
            t.Reset();
        }
        D3D12_FEATURE_DATA_FORMAT_SUPPORT s{format, {}, {}};
        if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &s, sizeof(s))) ||
            (s.Support2 & (D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD | D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE)) != (D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD | D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE)) return false;
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = format; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        have_ = false;
        return SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, kRead, nullptr, IID_PPV_ARGS(t.ReleaseAndGetAddressOf())));
    };
    const UINT64 tw = (c.Width + kTile - 1) / kTile * 2;
    const UINT th = (c.Height + kTile - 1) / kTile;
    // (the game's own layer made anew, in the picture's precision; the coverage grown only where it ends at the hands)
    const DXGI_FORMAT layer = !f.own_layer ? u.Format : c.Format == DXGI_FORMAT_R8G8B8A8_UNORM ? c.Format : DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (!f.tight && grown_) { retire(grown_); grown_.Reset(); }
    bool ok = make(ui_, c.Width, c.Height, layer) && (!f.tight || make(grown_, c.Width, c.Height, DXGI_FORMAT_R8_UNORM)) &&
              make(light_, tw, th, DXGI_FORMAT_R16G16B16A16_FLOAT) && make(gain_, tw, th, DXGI_FORMAT_R16G16B16A16_FLOAT) &&
              make(strip_, c.Width, strip_rows(c.Height) * kStrips, c.Format) && make(strip_known_, c.Width, strip_rows(c.Height) * kStrips, DXGI_FORMAT_R8_UNORM) &&
              make(strip_depth_, f.depth_rect[2], strip_rows(f.depth_rect[3]) * kStrips, DXGI_FORMAT_R32_FLOAT);
    for (int i = 0; i < 2 && ok; ++i)
        ok = make(colour_[i], c.Width, c.Height, c.Format) && make(shown_[i], c.Width, c.Height, c.Format) && make(unseen_[i], c.Width, c.Height, DXGI_FORMAT_R8_UNORM) &&
             make(hidden_[i], c.Width, c.Height, DXGI_FORMAT_R8_UNORM) && make(depth_[i], z.Width, z.Height, DXGI_FORMAT_R32_FLOAT);
    if (!ok) { release(retire); note_ = "its textures could not be made"; }
    return ok;
}

void FillBehind::release(const Retire& retire) {
    Texture* const all[] = {colour_, colour_ + 1, unseen_, unseen_ + 1, hidden_, hidden_ + 1, depth_, depth_ + 1,
                            shown_, shown_ + 1, std::addressof(ui_), std::addressof(light_), std::addressof(gain_), std::addressof(grown_),
                            std::addressof(strip_), std::addressof(strip_known_), std::addressof(strip_depth_)};
    for (Texture* t : all)
        if (*t) { retire(*t); t->Reset(); }
    have_ = false;
}

// Whether the frame before is to be kept as a strip, as this one's view leaves some of its bottom edge behind: unless one in hand has that
// already. By the turn alone (points far away). The slot, or -1. Brings the strips' way from the frame before's view to this one's.
int FillBehind::strip_to_keep(const float (&from_prev)[16], const float (&to_prev)[16], bool depth_inverted, UINT height) {
    const double rows = strip_rows(height), far_away = depth_inverted ? 0 : 1, half = height / 2.0;
    const auto at = [&](double x, const auto& m, double& ox, double& oy) {  // (a point of the frame before's bottom edge)
        double o[4];
        for (int c = 0; c < 4; ++c) o[c] = x * m[c] - m[4 + c] + far_away * m[8 + c] + m[12 + c];
        ox = o[0] / o[3]; oy = o[1] / o[3];
        return o[3] > 0;
    };
    bool keep = false;
    for (const double x : {-0.5, 0.0, 0.5}) {
        double nx, ny;
        if (!at(x, from_prev, nx, ny)) { keep = true; break; }
        const double leaving = (-1 - ny) * half;
        if (leaving < 1) continue;
        bool have = false;
        for (const Strip& s : strips_) {
            if (!s.used || s.age > kStripLife / 2 || !at(x, s.to, nx, ny) || std::abs(nx) >= 1) continue;
            const double in = (ny + 1) * half;  // (rows above that frame's bottom edge)
            have = have || (in > -1 && in <= rows * 2 / 3 && in + leaving <= rows);
        }
        keep = keep || !have;
    }
    int slot = -1;
    if (keep) {
        // In the place of one from nearly the same view, else a free one, else the oldest.
        int near_one = -1, free_one = -1, oldest = 0;
        for (int i = 0; i < int(kStrips); ++i) {
            double nx, ny;
            if (!strips_[i].used) { free_one = i; continue; }
            if (at(0, strips_[i].to, nx, ny) && std::abs(ny + 1) * half < rows / 3 && std::abs(nx) < 0.2) near_one = i;
            if (strips_[i].age > strips_[oldest].age) oldest = i;
        }
        slot = near_one >= 0 ? near_one : free_one >= 0 ? free_one : oldest;
        strips_[slot] = {true, 0, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
    }
    for (Strip& s : strips_) {
        if (!s.used) continue;
        double m[16] = {};
        for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) for (int i = 0; i < 4; ++i) m[r * 4 + c] += double(to_prev[r * 4 + i]) * s.to[i * 4 + c];
        std::copy(m, m + 16, s.to);
        if (++s.age > kStripLife) s.used = false;
    }
    return slot;
}

bool FillBehind::run(ID3D12Device* device, ID3D12GraphicsCommandList* list, const Frame& f, const Compile& compile, const Retire& retire) {
    if (!f.hudless || !f.frame || !f.ui || !f.depth || !f.cover || !f.depth_rect[2] || !f.depth_rect[3]) { note_ = "missing inputs"; have_ = false; return false; }
    const auto c = f.hudless->GetDesc(), b = f.frame->GetDesc(), u = f.ui->GetDesc(), m = f.cover->GetDesc(), z = f.depth->GetDesc();
    auto same = [&](const D3D12_RESOURCE_DESC& d) { return d.Width == c.Width && d.Height == c.Height; };
    if (!same(b) || !same(u) || !same(m) || z.Format != DXGI_FORMAT_R32_FLOAT || (u.Format == DXGI_FORMAT_R8_UNORM && !f.own_layer) ||
        f.depth_rect[0] + f.depth_rect[2] > z.Width || f.depth_rect[1] + f.depth_rect[3] > z.Height) { note_ = "sizes or formats"; have_ = false; return false; }
    Constants k{};
    std::memcpy(k.to_prev, f.clip_to_prev, sizeof(k.to_prev));
    const bool camera = invert(f.clip_to_prev, k.from_prev);
    if (!pipelines(device, compile) || !textures(device, f, retire)) { have_ = false; return false; }

    const unsigned was = now_;
    now_ ^= 1;
    k.size[0] = UINT(c.Width); k.size[1] = c.Height;
    k.flags = (f.depth_inverted ? 1u : 0u) | (have_ && camera && !f.cut ? 2u : 0u) | (u.Format == DXGI_FORMAT_R8_UNORM ? 4u : 0u) | (f.own_layer ? 8u : 0u);
    std::memcpy(k.ext, f.depth_rect, sizeof(k.ext));
    if (!(k.flags & 2) || std::memcmp(strip_rect_, f.depth_rect, sizeof(strip_rect_))) for (Strip& s : strips_) s.used = false;
    std::memcpy(strip_rect_, f.depth_rect, sizeof(strip_rect_));
    const int keep = k.flags & 2 ? strip_to_keep(k.from_prev, k.to_prev, f.depth_inverted, k.size[1]) : -1;
    k.slot = UINT(std::max(keep, 0));
    StripConstants sc{};
    sc.rows[0] = strip_rows(k.size[1]); sc.rows[1] = strip_rows(k.ext[3]);
    {
        std::vector<unsigned> by_age;
        for (unsigned i = 0; i < kStrips; ++i) {
            if (!strips_[i].used) continue;
            for (int e = 0; e < 16; ++e) sc.to[i][e] = float(strips_[i].to[e]);
            if (invert(sc.to[i], sc.from[i])) by_age.push_back(i);
        }
        std::sort(by_age.begin(), by_age.end(), [&](unsigned a, unsigned b) { return strips_[a].age < strips_[b].age; });
        for (const unsigned i : by_age) sc.order |= i << (4 * sc.strips++);
    }
    // The frame's own pictures copied, the hands' part of them written over.
    std::vector<std::pair<ID3D12Resource*, ID3D12Resource*>> copies = {{shown_[now_].Get(), f.hudless}, {depth_[now_].Get(), f.depth}};
    std::vector<D3D12_RESOURCE_BARRIER> x;
    std::vector<ID3D12Resource*> sources = {f.hudless, f.depth}, own = {colour_[now_].Get(), unseen_[now_].Get(), hidden_[now_].Get(), light_.Get(), gain_.Get()};
    if (f.own_layer) own.push_back(ui_.Get());
    else { copies.push_back({ui_.Get(), f.ui}); sources.push_back(f.ui); }
    for (const auto& p : copies) x.push_back(change(p.first, kRead, D3D12_RESOURCE_STATE_COPY_DEST));
    for (ID3D12Resource* r : sources) x.push_back(change(r, kRead, D3D12_RESOURCE_STATE_COPY_SOURCE));
    list->ResourceBarrier(UINT(x.size()), x.data());
    for (const auto& p : copies) list->CopyResource(p.first, p.second);
    x.clear();
    for (const auto& p : copies) x.push_back(change(p.first, D3D12_RESOURCE_STATE_COPY_DEST, kWrite));
    for (ID3D12Resource* r : sources) x.push_back(change(r, D3D12_RESOURCE_STATE_COPY_SOURCE, kRead));
    for (ID3D12Resource* r : own) x.push_back(change(r, kRead, kWrite));
    if (f.tight) x.push_back(change(grown_.Get(), kRead, kWrite));
    list->ResourceBarrier(UINT(x.size()), x.data());

    // (a table per frame in flight)
    table_ = (table_ + 1) % kTables;
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto cpu = heap_->GetCPUDescriptorHandleForHeapStart();
    auto gpu = heap_->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += SIZE_T(table_) * kViews * step;
    gpu.ptr += UINT64(table_) * kViews * step;
    for (ID3D12Resource* r : {f.frame, f.ui, f.tight ? grown_.Get() : f.cover, colour_[was].Get(), unseen_[was].Get(), depth_[was].Get(), f.depth, hidden_[was].Get(), f.cover, shown_[was].Get(), strip_.Get(), strip_known_.Get(), strip_depth_.Get()}) { device->CreateShaderResourceView(r, nullptr, cpu); cpu.ptr += step; }
    for (ID3D12Resource* r : {colour_[now_].Get(), unseen_[now_].Get(), depth_[now_].Get(), ui_.Get(), hidden_[now_].Get(), shown_[now_].Get(), light_.Get(), gain_.Get(), f.tight ? grown_.Get() : unseen_[now_].Get(), strip_.Get(), strip_known_.Get(), strip_depth_.Get()}) { device->CreateUnorderedAccessView(r, nullptr, nullptr, cpu); cpu.ptr += step; }
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root_.Get());
    list->SetComputeRootDescriptorTable(1, gpu);
    std::memcpy(mapped_ + SIZE_T(table_) * kStripBytes, &sc, sizeof(sc));
    list->SetComputeRootConstantBufferView(2, constants_->GetGPUVirtualAddress() + UINT64(table_) * kStripBytes);
    auto pass = [&](Pass which, UINT w, UINT h) {
        list->SetPipelineState(pso_[which].Get());
        list->SetComputeRoot32BitConstants(0, sizeof(k) / 4, &k, 0);
        list->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    };
    D3D12_RESOURCE_BARRIER done{};
    done.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    if (keep >= 0) {
        D3D12_RESOURCE_BARRIER to[3], back[3];
        int n = 0;
        for (ID3D12Resource* r : {strip_.Get(), strip_known_.Get(), strip_depth_.Get()}) { to[n] = change(r, kRead, kWrite); back[n++] = change(r, kWrite, kRead); }
        list->ResourceBarrier(3, to);
        pass(kKeepPass, k.size[0], sc.rows[0]);
        pass(kKeepDepthPass, k.ext[2], sc.rows[1]);
        list->ResourceBarrier(3, back);
    }
    if (f.own_layer) pass(kLayerPass, k.size[0], k.size[1]);
    if (f.tight) {
        pass(kGrowPass, k.size[0], k.size[1]);
        const auto grown = change(grown_.Get(), kWrite, kRead);
        list->ResourceBarrier(1, &grown);
    }
    pass(kDepthPass, k.ext[2], k.ext[3]);
    list->ResourceBarrier(1, &done);
    const UINT tiles[2] = {(k.size[0] + kTile - 1) / kTile, (k.size[1] + kTile - 1) / kTile};
    pass(kLightPass, tiles[0] * 8, tiles[1] * 8);  // (a group a tile)
    list->ResourceBarrier(1, &done);
    pass(kSpreadPass, tiles[0] * (sc.strips ? 2 : 1), tiles[1]);
    list->ResourceBarrier(1, &done);
    pass(kShowPass, k.size[0], k.size[1]);
    x.clear();
    for (const auto& p : copies) x.push_back(change(p.first, kWrite, kRead));
    for (ID3D12Resource* r : own) x.push_back(change(r, kWrite, kRead));
    list->ResourceBarrier(UINT(x.size()), x.data());
    have_ = true;
    note_.clear();
    return true;
}

}  // namespace fw
