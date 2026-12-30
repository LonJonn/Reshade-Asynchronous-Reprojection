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
    uint unused;
    uint4 ext;                     // the frame's area in the depth
    row_major float4x4 to_current;
    uint4 bands;                  // 8x8 tiles on the left, left+right, top, top+bottom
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
RWTexture2D<float4> colour_u : register(u0);
RWTexture2D<unorm float> unseen_u : register(u1);  // the hands' coverage where nothing is known of what is behind them, else 0
RWTexture2D<float> depth_u : register(u2);
RWTexture2D<float4> ui_u : register(u3);
RWTexture2D<unorm float> hidden_u : register(u4);
RWTexture2D<float4> shown_u : register(u5);        // the picture for the warp: what is remembered, in today's light
RWTexture2D<float4> light_u : register(u6);        // a tile: log(now / remembered) * samples, samples
RWTexture2D<float4> gain_u : register(u7);         // a tile: log gain for what is remembered there
RWTexture2D<unorm float> grown_u : register(u8);

static const float kSmear = 1.0 / 255;
// Whether a pixel of the frame before was scenery: seen then or remembered.
bool seen(int3 q) { return was_unseen_t.Load(q) == 0 && abs(was_hidden_t.Load(q) - kSmear) > 0.5 / 255; }
// The frame before without its hands, as far as that is known: remembered, or its own picture (E072: not copied into one texture any more).
float3 was(int3 q) { return was_hidden_t.Load(q) > 1.5 * kSmear && was_unseen_t.Load(q) == 0 ? was_t.Load(q).rgb : was_shown_t.Load(q).rgb; }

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
// own fill on real frames (E049). Remembered as it was seen: the light is put right in the picture shown alone (cs_fill_show).
bool remembered(uint2 p, out float3 c) {
    c = 0;
    if (!(flags & 2)) return false;
    const float2 uv = (float2(p) + 0.5) / float2(size);
    const uint2 q = ext.xy + min(uint2(uv * float2(ext.zw)), ext.zw - 1);
    float2 there;
    if (depth_u[q] == depth_t[q] || !before(uv, depth_u[q], there)) return false;
    return was_at(there, c);
}

// What is remembered keeps the light it had when it went behind the hands; a flashlight or a shadow has moved on since, and the strip a
// turn uncovers stood out with the hands' outline as its edge (E057). How far off it is can be measured: scenery that has just come out
// was remembered a frame ago and is seen now. On the other side, where scenery goes in, what was seen a frame ago does the same.
static const uint kTile = 32;
// Whether the hands come within this many tiles of a tile (looked up every 16 pixels: they are larger).
bool hands_near(int2 tile, int reach) {
    const int2 lo = max((tile - reach) * int(kTile), 0), hi = min((tile + reach + 1) * int(kTile), int2(size) - 1);
    [loop] for (int y = lo.y; y <= hi.y; y += 16)
        [loop] for (int x = lo.x; x <= hi.x; x += 16) if (cover_t.Load(int3(x, y, 0)) > 0) return true;
    return false;
}
groupshared float4 g_now[64];
groupshared float3 g_was[64];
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
    float4 now = 0;
    float3 then = 0;
    [loop] for (uint k = 0; k < 2 && g_near; ++k) {  // (every fourth pixel of every fourth row, twice, staggered)
        const uint2 p = tile.xy * kTile + uint2(at.x * 4 + k * 2, at.y * 4 + k * 2);
        if (any(p >= size) || cover_t.Load(int3(p, 0)) > 0) continue;
        const float2 uv = (float2(p) + 0.5) / float2(size);
        float2 there;
        if (!before(uv, depth_t[ext.xy + min(uint2(uv * float2(ext.zw)), ext.zw - 1)], there)) continue;
        const int3 q = int3(there * float2(size), 0);
        if (!seen(q)) continue;
        if (was_hidden_t.Load(q) <= 0) {  // (seen in both: only if it is about to go behind the hands)
            const float2 next = 2 * uv - there;
            if (any(next < 0) || any(next >= 1) || cover_t.Load(int3(next * float2(size), 0)) <= 0) continue;
        }
        now += float4(shown_u[p].rgb, 1);  // (the picture without the HUD, as remembered: a HUD beside the weapon is no light of the scenery's - E074)
        then += was(q);
    }
    g_now[gi] = now;
    g_was[gi] = then;
    GroupMemoryBarrierWithGroupSync();
    if (gi) return;
    [loop] for (uint i = 1; i < 64; ++i) { now += g_now[i]; then += g_was[i]; }
    const float n = now.a;
    // (the light goes with the camera, and so do the hands: a few frames' measurements of one place are of the same thing)
    const float4 kept = (flags & 2) ? light_u[tile.xy] * 0.6 : 0;
    light_u[tile.xy] = kept + (n > 0 ? float4(clamp(log((max(now.rgb, 0) / n + 0.004) / (max(then, 0) / n + 0.004)), -1.6, 1.6), 1) * n : 0);
}
[numthreads(8, 8, 1)] void cs_fill_spread(uint3 id : SV_DispatchThreadID) {
    const int2 tiles = int2((size + kTile - 1) / kTile), at = int2(id.xy);
    if (any(at >= tiles)) return;
    if (!hands_near(at, 1)) { gain_u[id.xy] = 0; return; }
    float3 sum = 0;
    float weight = 0.025;  // (nothing measured near: as remembered)
    const int2 lo = max(at - 12, 0), hi = min(at + 12, tiles - 1);
    [loop] for (int y = lo.y; y <= hi.y; ++y)
        [loop] for (int x = lo.x; x <= hi.x; ++x) {
            const float4 l = light_u[int2(x, y)];
            const float2 d = float2(int2(x, y) - at);
            const float w = 1 / ((dot(d, d) + 0.5) * (dot(d, d) + 0.5));
            sum += l.rgb * w;
            weight += l.a * w;
        }
    gain_u[id.xy] = float4(sum / weight, 0);
}
float3 gain_at(uint2 p) {
    const float2 t = (float2(p) + 0.5) / kTile - 0.5;
    const int2 b = int2(floor(t)), top = int2((size + kTile - 1) / kTile) - 1;
    const float2 f = t - b;
    const float3 up = lerp(gain_u[clamp(b, 0, top)].rgb, gain_u[clamp(b + int2(1, 0), 0, top)].rgb, f.x);
    const float3 down = lerp(gain_u[clamp(b + int2(0, 1), 0, top)].rgb, gain_u[clamp(b + 1, 0, top)].rgb, f.x);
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
    if (!remembered(id.xy, kept)) {
        // (the smear alone, nothing known behind it: it moves with the scenery as without all this, but is not remembered)
        hidden_u[id.xy] = own > 0 ? max(m, 2 * kSmear) : kSmear;
        unseen_u[id.xy] = own;
        if (own > 0) ui_u[id.xy] = lerp(ui, float4(c, 1), own);
        return;
    }
    colour_u[id.xy] = float4(kept, 1);
    hidden_u[id.xy] = max(m, 2 * kSmear);
    unseen_u[id.xy] = 0;
    const float3 behind = colour_u[id.xy].rgb * gain_at(id.xy);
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

// E134. The edge table reuses the fill slots. to_prev and from_prev now connect the requested
// view and the view two game frames ago. During light measurement the requested view is today's.
bool edge_sample(float2 p, out float3 rgb) {
    float2 clip = (p + .5) / size * float2(2,-2) + float2(-1,1);
    float d = (flags & 1) ? 0 : 1;
    rgb = 0;
    [unroll] for (uint i = 0; i < 4; ++i) {
        float4 q = mul(float4(clip,d,1), to_prev);
        if (q.w <= 0 || any(abs(q.xy) >= q.w)) return false;
        float2 uv = q.xy / q.w * float2(.5,-.5) + .5;
        if (i == 3) {
            float2 s = uv * size - .5;
            int2 a = int2(floor(s));
            if (any(a < 0) || any(a + 1 >= int2(size))) return false;
            int3 b = int3(a,0);
            int3 x = int3(1,0,0), y = int3(0,1,0);
            if (was_hidden_t.Load(b) + was_hidden_t.Load(b+x) + was_hidden_t.Load(b+y) + was_hidden_t.Load(b+x+y) > 0) return false;
            float2 t = frac(s);
            rgb = lerp(lerp(was_shown_t.Load(b).rgb, was_shown_t.Load(b+x).rgb, t.x),
                       lerp(was_shown_t.Load(b+y).rgb, was_shown_t.Load(b+x+y).rgb, t.x), t.y);
            return true;
        }
        float z = was_depth_t.Load(int3(ext.xy + min(uint2(uv * ext.zw), ext.zw-1),0));
        float4 r = mul(float4(q.xy / q.w,z,1), from_prev);
        if (r.w <= 0) return false;
        d = saturate(r.z/r.w);
    }
    return false;
}

// Median log brightness ratio over the inner 48 pixels of each side, binned to 1/100.
groupshared uint histogram[221];
[numthreads(256,1,1)] void cs_edge_light(uint3 group : SV_GroupID, uint i : SV_GroupIndex) {
    uint side = group.x;
    if (i < 221) histogram[i] = 0;
    GroupMemoryBarrierWithGroupSync();
    uint length_px = side < 2 ? size.y : size.x;
    for (uint j = i; j < 12 * (length_px / 4); j += 256) {
        uint u = (j % 12) * 4 + 2, v = (j / 12) * 4 + 2;
        uint2 p = side < 2 ? uint2(side == 0 ? u : size.x-1-u,v) : uint2(v,side == 2 ? u : size.y-1-u);
        float3 old;
        if (cover_t.Load(int3(p,0)) > 0 || !edge_sample(p, old)) continue;
        float3 now = frame_t.Load(int3(p,0)).rgb;
        float g = log((max(0,dot(now,1.0/3))+.001)/(max(0,dot(old,1.0/3))+.001));
        InterlockedAdd(histogram[uint(clamp(round(g*100)+110,0,220))],1);
    }
    GroupMemoryBarrierWithGroupSync();
    if (i == 0) {
        uint n = 0;
        [loop] for (uint h=0; h<221; ++h) n += histogram[h];
        float gain = 1;
        if (n > 100) {
            uint sum = 0;
            [loop] for (uint k=0; k<221; ++k) {
                sum += histogram[k];
                if (2*sum >= n) {
                    float g = (int(k)-110)*.01;
                    if (abs(g) > .06) gain = exp(g);
                    break;
                }
            }
        }
        light_u[uint2(side,0)] = gain;
    }
}

[numthreads(8,8,1)] void cs_edge_draw(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID) {
    // Pack the two side bands, then the uncovered parts of the top and bottom, into one dispatch.
    uint2 tiles = (size+7)/8;
    uint i = group.x + 65535*group.y;
    uint2 tile;
    if (i < bands.y*tiles.y) {
        tile = uint2(i % max(1u,bands.y), i / max(1u,bands.y));
        if (tile.x >= bands.x) tile.x += tiles.x-bands.y;
    } else {
        i -= bands.y*tiles.y;
        uint middle = tiles.x-bands.y;
        if (i >= middle*bands.w) return;
        tile = uint2(bands.x + i % max(1u,middle), i / max(1u,middle));
        if (tile.y >= bands.z) tile.y += tiles.y-bands.w;
    }
    uint2 p = tile*8 + local.xy;
    if (any(p >= size)) return;
    float2 clip = (p+.5) / size * float2(2,-2) + float2(-1,1);
    // A homogeneous half-space is linear in depth. Both endpoints must miss the same side,
    // so even a nearer wall cannot cause memory to overwrite a covered pixel.
    float4 a = mul(float4(clip,0,1), to_current);
    float4 b = a + to_current[2];
    float2 guard = 1 + 2.0 / size;
    if (a.w <= 0 || b.w <= 0 || !any(min(a.xy-a.w*guard,b.xy-b.w*guard) > 0 ||
                                    max(a.xy+a.w*guard,b.xy+b.w*guard) < 0)) return;
    float4 far_clip = (flags & 1) ? a : b;
    if (any(abs(far_clip.xy) > 1.3*far_clip.w)) return;
    // Leave the already composited HUD and hands (including partially covered pixels) alone.
    if (cover_t.Load(int3(p,0)) > 0 || any(ui_t.Load(int3(p,0)) != 0)) return;
    float3 old;
    if (!edge_sample(p,old)) return;
    uint2 opposite = size-1-p;
    uint side = min(p.x,opposite.x) <= min(p.y,opposite.y) ? (p.x <= opposite.x ? 0 : 1) : (p.y <= opposite.y ? 2 : 3);
    shown_u[p] = float4(old * light_u[uint2(side,0)].r,1);
}
)";

const char* const kEntries[] = {"cs_fill_depth", "cs_fill_light", "cs_fill_spread", "cs_fill_show", "cs_fill_grow", "cs_fill_layer"};
enum Pass { kDepthPass, kLightPass, kSpreadPass, kShowPass, kGrowPass, kLayerPass };
constexpr UINT kTile = 32;  // (the shaders')

struct Constants {
    float to_prev[16], from_prev[16];
    std::uint32_t size[2], flags, unused, ext[4];
    float to_current[16];
    UINT bands[4];
};
static_assert(sizeof(Constants) == 60 * 4);

void product(const float* a, const float* b, float* out) {
    for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) {
        float v = 0;
        for (int k = 0; k < 4; ++k) v += a[4*i+k] * b[4*k+j];
        out[4*i+j] = v;
    }
}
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

bool FillBehind::prepare_edges(ID3D12Device* device, const Compile& compile) { return prepare(device, compile) && edge_pipelines(device, compile); }
bool FillBehind::edge_pipelines(ID3D12Device* device, const Compile& compile) {
    const auto ensure = [&](const char* name, Microsoft::WRL::ComPtr<ID3D12PipelineState>& pso) {
        if (pso) return true;
        std::string error;
        const auto code = compile(name, error);
        if (!code) { note_ = error; return false; }
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root_.Get();
        desc.CS = {code->GetBufferPointer(), code->GetBufferSize()};
        return SUCCEEDED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pso)));
    };
    return ensure("cs_edge_light", edge_light_) && ensure("cs_edge_draw", edge_draw_);
}

bool FillBehind::pipelines(ID3D12Device* device, const Compile& compile) {
    if (heap_) return true;
    if (failed_) { note_ = pipeline_note_; return false; }
    failed_ = true;  // (tried once)
    const auto fail = [&](std::string why) { pipeline_note_ = std::move(why); note_ = pipeline_note_; return false; };
    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 10, 0, 0, 0};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 9, 0, 0, 10};
    D3D12_ROOT_PARAMETER p[2]{};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p[0].Constants = {0, 0, sizeof(Constants) / 4};
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p[1].DescriptorTable = {2, ranges};
    const D3D12_ROOT_SIGNATURE_DESC rd{2, p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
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
    const D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2 * kTables * kViews, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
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
    const UINT64 tw = (c.Width + kTile - 1) / kTile;
    const UINT th = (c.Height + kTile - 1) / kTile;
    // (the game's own layer made anew, in the picture's precision; the coverage grown only where it ends at the hands)
    const DXGI_FORMAT layer = !f.own_layer ? u.Format : c.Format == DXGI_FORMAT_R8G8B8A8_UNORM ? c.Format : DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (!f.tight && grown_) { retire(grown_); grown_.Reset(); }
    bool ok = make(ui_, c.Width, c.Height, layer) && (!f.tight || make(grown_, c.Width, c.Height, DXGI_FORMAT_R8_UNORM)) &&
              make(light_, tw, th, DXGI_FORMAT_R16G16B16A16_FLOAT) && make(gain_, tw, th, DXGI_FORMAT_R16G16B16A16_FLOAT);
    for (int i = 0; i < 2 && ok; ++i)
        ok = make(colour_[i], c.Width, c.Height, c.Format) && make(shown_[i], c.Width, c.Height, c.Format) && make(unseen_[i], c.Width, c.Height, DXGI_FORMAT_R8_UNORM) &&
             make(hidden_[i], c.Width, c.Height, DXGI_FORMAT_R8_UNORM) && make(depth_[i], z.Width, z.Height, DXGI_FORMAT_R32_FLOAT);
    // The optional third frame must never prevent the ordinary hand fill.
    const bool had = have_;
    if (!(ok && f.edge_time > 0 && c.Width >= 128 && c.Height >= 48 &&
          make(old_scene_, c.Width, c.Height, c.Format) && make(old_hidden_, c.Width, c.Height, DXGI_FORMAT_R8_UNORM) &&
          make(old_depth_, z.Width, z.Height, DXGI_FORMAT_R32_FLOAT))) {
        for (Texture* t : {std::addressof(old_scene_), std::addressof(old_depth_), std::addressof(old_hidden_)})
            if (*t) { retire(*t); t->Reset(); }
        edge_count_ = 0;
    }
    if (!have_) edge_count_ = 0;
    have_ = had;
    if (!ok) { release(retire); note_ = "its textures could not be made"; }
    return ok;
}

void FillBehind::release(const Retire& retire) {
    edge_count_ = 0;
    Texture* const all[] = {std::addressof(old_scene_), std::addressof(old_depth_), std::addressof(old_hidden_), colour_, colour_ + 1, unseen_, unseen_ + 1, hidden_, hidden_ + 1, depth_, depth_ + 1,
                            shown_, shown_ + 1, std::addressof(ui_), std::addressof(light_), std::addressof(gain_), std::addressof(grown_)};
    for (Texture* t : all)
        if (*t) { retire(*t); t->Reset(); }
    have_ = false;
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
    if (old_scene_) {
        if (!have_ || !camera || f.cut || inverted_ != f.depth_inverted || std::memcmp(rect_, f.depth_rect, sizeof(rect_)) ||
            std::abs(f.projection_x - sx_) > 1e-5f || std::abs(f.projection_y - sy_) > 1e-5f ||
            !(f.edge_time > last_time_) || f.edge_time - last_time_ > .25 ||
            (edge_count_ >= 2 && f.edge_time - older_time_ > .25)) edge_count_ = 0;
        if (edge_pipelines(device, compile)) {
            old_scene_.Swap(shown_[now_]);
            old_hidden_.Swap(hidden_[now_]);
            old_depth_.Swap(depth_[now_]);
            product(f.clip_to_prev, previous_, to_old_);
            std::memcpy(previous_, f.clip_to_prev, sizeof(previous_));
            std::memcpy(rect_, f.depth_rect, sizeof(rect_));
            inverted_ = f.depth_inverted;
            older_time_ = last_time_; last_time_ = f.edge_time;
            sx_ = f.projection_x; sy_ = f.projection_y;
            gain_ready_ = false;
            edge_count_ = std::min(3u, edge_count_ + 1);
        } else edge_count_ = 0;
    }
    k.size[0] = UINT(c.Width); k.size[1] = c.Height;
    k.flags = (f.depth_inverted ? 1u : 0u) | (have_ && camera && !f.cut ? 2u : 0u) | (u.Format == DXGI_FORMAT_R8_UNORM ? 4u : 0u) | (f.own_layer ? 8u : 0u);
    std::memcpy(k.ext, f.depth_rect, sizeof(k.ext));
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
    for (ID3D12Resource* r : {f.frame, f.ui, f.tight ? grown_.Get() : f.cover, colour_[was].Get(), unseen_[was].Get(), depth_[was].Get(), f.depth, hidden_[was].Get(), f.cover, shown_[was].Get()}) { device->CreateShaderResourceView(r, nullptr, cpu); cpu.ptr += step; }
    for (ID3D12Resource* r : {colour_[now_].Get(), unseen_[now_].Get(), depth_[now_].Get(), ui_.Get(), hidden_[now_].Get(), shown_[now_].Get(), light_.Get(), gain_.Get(), f.tight ? grown_.Get() : unseen_[now_].Get()}) { device->CreateUnorderedAccessView(r, nullptr, nullptr, cpu); cpu.ptr += step; }
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root_.Get());
    list->SetComputeRootDescriptorTable(1, gpu);
    auto pass = [&](Pass which, UINT w, UINT h) {
        list->SetPipelineState(pso_[which].Get());
        list->SetComputeRoot32BitConstants(0, sizeof(k) / 4, &k, 0);
        list->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    };
    D3D12_RESOURCE_BARRIER done{};
    done.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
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
    pass(kSpreadPass, tiles[0], tiles[1]);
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

bool FillBehind::draw_edges(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* output, const float* target_to_current) {
    if (edge_count_ < 3 || !have_ || !output || !target_to_current) return false;
    const auto d = output->GetDesc(), c = shown_[now_]->GetDesc();
    if (d.Width != c.Width || d.Height != c.Height || !(d.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) return false;
    Constants k{};
    k.size[0] = UINT(d.Width); k.size[1] = d.Height;
    k.flags = inverted_ ? 1u : 0u;
    std::memcpy(k.ext, rect_, sizeof(rect_));
    std::memcpy(k.to_current, target_to_current, sizeof(k.to_current));
    // At the far plane each signed side test is linear in x and y. Find the greatest distance
    // into the screen where it can be positive (the maximum on the other axis is at an end).
    // Round out to whole groups. The shader still tests both depth endpoints at each pixel.
    const UINT w = (k.size[0]+7)/8, h = (k.size[1]+7)/8;
    const auto band = [&](int axis, double sign, UINT limit) {
        auto coeff = [&](int row) { return sign * k.to_current[row*4+axis] - k.to_current[row*4+3]; };
        const double slope = sign * coeff(axis);
        const double miss = slope + std::abs(coeff(1-axis)) + coeff(3) + (inverted_ ? 0 : coeff(2));
        if (!(slope > 0) || !std::isfinite(miss)) return limit;
        return std::min(limit, UINT(std::ceil(std::clamp(miss / slope, 0.0, 2.0) * k.size[axis] / 16)));
    };
    k.bands[0] = band(0,-1,w);
    k.bands[1] = std::min(w, k.bands[0]+band(0,1,w));
    k.bands[2] = band(1,1,h);
    k.bands[3] = std::min(h, k.bands[2]+band(1,-1,h));
    const UINT groups = k.bands[1]*h + (w-k.bands[1])*k.bands[3];
    if (!groups) return false;
    product(k.to_current, to_old_, k.to_prev);
    if (!invert(k.to_prev, k.from_prev)) return false;
    Constants light = k;
    if (!gain_ready_) {
        std::memcpy(light.to_prev, to_old_, sizeof(to_old_));
        if (!invert(light.to_prev, light.from_prev)) return false;
    }
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    edge_table_ = (edge_table_ + 1) % kTables;
    const UINT offset = (kTables + edge_table_) * kViews * step;
    auto cpu = heap_->GetCPUDescriptorHandleForHeapStart();
    auto gpu = heap_->GetGPUDescriptorHandleForHeapStart();
    gpu.ptr += offset;
    auto view = [&](UINT slot) { return D3D12_CPU_DESCRIPTOR_HANDLE{cpu.ptr + offset + step * slot}; };
    auto srv = [&](UINT slot, ID3D12Resource* r) { device->CreateShaderResourceView(r, nullptr, view(slot)); };
    srv(0, shown_[now_].Get()); srv(1, ui_.Get()); srv(2, hidden_[now_].Get());
    srv(5, old_depth_.Get()); srv(7, old_hidden_.Get()); srv(9, old_scene_.Get());
    device->CreateUnorderedAccessView(output, nullptr, nullptr, view(10 + 5));
    device->CreateUnorderedAccessView(light_.Get(), nullptr, nullptr, view(10 + 6));
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root_.Get());
    list->SetComputeRootDescriptorTable(1, gpu);
    auto barrier = change(light_.Get(), kRead, kWrite);
    list->ResourceBarrier(1, &barrier);
    D3D12_RESOURCE_BARRIER done{};
    done.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    if (!gain_ready_) {
        list->SetPipelineState(edge_light_.Get());
        list->SetComputeRoot32BitConstants(0, sizeof(light) / 4, &light, 0);
        list->Dispatch(4, 1, 1);
        gain_ready_ = true;
    }
    list->ResourceBarrier(1, &done);  // Latewarp and the four gains
    list->SetPipelineState(edge_draw_.Get());
    list->SetComputeRoot32BitConstants(0, sizeof(k) / 4, &k, 0);
    list->Dispatch(std::min(65535u, groups), (groups+65534)/65535, 1);
    barrier = change(light_.Get(), kWrite, kRead);
    list->ResourceBarrier(1, &barrier);
    return true;
}

}  // namespace fw
