#pragma once

namespace fw {
inline constexpr char kShaders[] = R"(
Texture2D<float4> src : register(t0);
RWTexture2D<float4> dst4 : register(u0);
RWTexture2D<float> dst1 : register(u0);
cbuffer C : register(b0) { uint2 size; uint marker; uint counter; uint extra; uint extra2; };  // (extra, extra2: the frame counter's - set_fps_counter, set_generated_row)

[numthreads(8, 8, 1)] void cs_color(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    // (marker, counter: the source's size when it differs - motion vectors at output resolution over the render
    // grid: the matching position; 0: the same pixel)
    const uint2 source = uint2(marker, counter);
    const uint2 at = all(source > 0) ? min(uint2((float2(id.xy) + 0.5) * float2(source) / float2(size)), source - 1) : id.xy;
    dst4[id.xy] = src.Load(int3(at, 0));
}
[numthreads(8, 8, 1)] void cs_depth(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    dst1[id.xy] = src.Load(int3(id.xy, 0)).x;
}
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
static const uint kFpsGlyph[29 * 7] = {  // 5x7, a row a value, the leftmost pixel the highest of 5 bits: 0-9, G A M E O U T, space, L X P R - + F W I H :
    14, 17, 19, 21, 25, 17, 14,  // '0'
    4, 12, 4, 4, 4, 4, 14,  // '1'
    14, 17, 1, 2, 4, 8, 31,  // '2'
    30, 1, 1, 14, 1, 1, 30,  // '3'
    2, 6, 10, 18, 31, 2, 2,  // '4'
    31, 16, 30, 1, 1, 17, 14,  // '5'
    6, 8, 16, 30, 17, 17, 14,  // '6'
    31, 1, 2, 4, 8, 8, 8,  // '7'
    14, 17, 17, 14, 17, 17, 14,  // '8'
    14, 17, 17, 15, 1, 2, 12,  // '9'
    14, 17, 16, 23, 17, 17, 15,  // 'G'
    14, 17, 17, 31, 17, 17, 17,  // 'A'
    17, 27, 21, 21, 17, 17, 17,  // 'M'
    31, 16, 16, 30, 16, 16, 31,  // 'E'
    14, 17, 17, 17, 17, 17, 14,  // 'O'
    17, 17, 17, 17, 17, 17, 14,  // 'U'
    31, 4, 4, 4, 4, 4, 4,  // 'T'
    0, 0, 0, 0, 0, 0, 0,  // ' '
    16, 16, 16, 16, 16, 16, 31,  // 'L'
    17, 17, 10, 4, 10, 17, 17,  // 'X'
    30, 17, 17, 30, 16, 16, 16,  // 'P'
    30, 17, 17, 30, 20, 18, 17,  // 'R'
    0, 0, 0, 31, 0, 0, 0,  // '-'
    0, 4, 4, 31, 4, 4, 0,  // '+'
    31, 16, 16, 30, 16, 16, 16,  // 'F'
    17, 17, 17, 21, 21, 21, 10,  // 'W'
    14, 4, 4, 4, 4, 4, 14,  // 'I'
    17, 17, 17, 31, 17, 17, 17,  // 'H'
    0, 12, 12, 0, 12, 12, 0  // ':'
};
// The frame counter (marker bits 4-6 the corner, 1-4; 7-8 the text's brightness; 9-18 the game's frames a second, 19-28 the
// refreshes shown; extra: bits 0-1 its size - 1, bit 2 the latency rows, bit 3 XPAR known, 4-13 FT (the game's frame time),
// 14-23 XPAR's size, 24 XPAR negative, 25 FT known; extra2: bit 0 the frame generation row, 1 its value known, 2-11 the
// frames a second with the game's frame generation, generated images included - see Renderer::set_fps_counter,
// set_latency_rows, set_generated_row): "GAME nnn" (then "WITH FG: nnn" while the game's frame generation runs) over
// "OUT  nnn" (and "FT   nnn" over "XPAR-nnn"), light grey with a one-pixel shadow and no box - out of sight unless looked at
// (user 2026-11-11: the first, boxed at 3x, was too big and too noticeable). 8 characters wide (12 with the frame generation
// row), 6 units a character and 9 a row, of size.y / 2160 px times its size (1 up to 4K at 1x: 5 x 7 px characters), 6 units
// from the corner.
uint fps_rows() { return 2u + (extra2 & 1u) + ((extra & 4u) ? 2u : 0u); }
uint fps_cols() { return (extra2 & 1u) ? 12u : 8u; }
uint fps_digit_glyph(uint value, uint place) {  // (place 0 hundreds, 1 tens, 2 ones; no leading zeros: space)
    const uint digit = place == 0u ? value / 100u : place == 1u ? (value / 10u) % 10u : value % 10u;
    return (place == 0u && value < 100u) || (place == 1u && value < 10u) ? 17u : digit;
}
bool fps_lit(int2 u, uint game, uint shown) {  // (u: units from the text's top-left)
    if (any(u < 0)) return false;
    const uint shown_row = uint(u.y) / 9u, col = uint(u.x) / 6u, gx = uint(u.x) % 6u, gy = uint(u.y) % 9u;
    if (shown_row >= fps_rows() || col >= fps_cols() || gx > 4u || gy > 6u) return false;
    // (row as laid out with every row on: 0 GAME, 1 WITH FG, 2 OUT, 3 FT, 4 XPAR)
    const uint row = shown_row == 0u || (extra2 & 1u) ? shown_row : shown_row + 1u;
    uint glyph = 17u;
    if (row == 1u) {
        // WITH FG: (blank number while not known)
        static const uint kWithFg[8] = {25u, 26u, 16u, 27u, 17u, 24u, 10u, 28u};
        if (col < 8u) glyph = kWithFg[col];
        else if (col >= 9u && (extra2 & 2u)) glyph = fps_digit_glyph((extra2 >> 2) & 1023u, col - 9u);
    } else if (col > 7u) {
        return false;
    } else if (row < 3u) {
        const uint value = row == 0u ? game : shown;
        if (col < 4u) glyph = row == 0u ? 10u + col : (col < 3u ? 14u + col : 17u);
        else if (col >= 5u) glyph = fps_digit_glyph(value, col - 5u);
    } else {
        // FT / XPAR (blank numbers while not known)
        static const uint kFt[4] = {24u, 16u, 17u, 17u}, kXpar[4] = {19u, 20u, 11u, 21u};
        const bool known = (extra & (row == 3u ? (1u << 25) : 8u)) != 0u;
        const uint value = row == 3u ? (extra >> 4) & 1023u : (extra >> 14) & 1023u;
        if (col < 4u) glyph = row == 3u ? kFt[col] : kXpar[col];
        else if (known) {
            if (col >= 5u) glyph = fps_digit_glyph(value, col - 5u);
            // (XPAR's sign right before its first digit; none at 0)
            const uint first = value >= 100u ? 5u : value >= 10u ? 6u : 7u;
            if (row == 4u && value > 0u && col + 1u == first) glyph = (extra & (1u << 24)) ? 22u : 23u;
        }
    }
    return ((kFpsGlyph[glyph * 7u + gy] >> (4u - gx)) & 1u) != 0u;
}
float4 fps_counter(int2 p, float4 c) {
    const uint corner = (marker >> 4) & 7u;
    if (corner == 0) return c;
    const int s = int(max(1u, size.y / 2160u) * ((extra & 3u) + 1u));
    const int2 box = int2(int(fps_cols()) * 6, int(fps_rows()) * 9 - 1) * s;  // (the text and its shadow one unit right and down)
    const int m = 6 * s;
    const int2 o = int2((corner == 2u || corner == 4u) ? int(size.x) - m - box.x : m, corner >= 3u ? int(size.y) - m - box.y : m);
    const int2 q = p - o;
    if (any(q < 0) || any(q >= box)) return c;
    const uint game = (marker >> 9) & 1023u, shown = (marker >> 19) & 1023u;
    const int2 u = int2(uint2(q) / uint(s));  // (q is not negative here)
    if (fps_lit(u, game, shown)) {
        const uint kind = (marker >> 7) & 3u;
        // (light grey, about 100-120 nits in HDR: PQ 0.5, scRGB 1.5 - 1.0 there is 80 nits)
        c.rgb = kind == 1u ? 0.5 : kind == 2u ? 1.5 : 0.8;
    } else if (fps_lit(u - 1, game, shown)) {
        c.rgb *= 0.25;  // (the shadow: legible on a bright sky)
    }
    return c;
}
float4 ps(float4 pos : SV_Position) : SV_Target {
    int2 p = int2(pos.xy);
    // Scale to fit when the frame and the window differ in size (1:1 when they match, as usual).
    uint sw, sh;
    src.GetDimensions(sw, sh);
    const int2 sp = min(int2(pos.xy * float2(sw, sh) / float2(size)), int2(sw, sh) - 1);
    float4 c = src.Load(int3(sp, 0));
    // Debug strip (top-left, 16 cells of 48x48 px): one white cell advances every presented frame,
    // the rest is green while warping / red while showing the original. Only exists in our output.
    const uint strip = marker & 3u;
    if (strip != 0 && p.y < 48 && p.x < 48 * 16) {
        const uint cell = uint(p.x) / 48;
        c = cell == (counter % 16) ? float4(1, 1, 1, 1) : (strip == 1 ? float4(0, 0.6, 0, 1) : float4(0.6, 0, 0, 1));
    }
    // A sequence recording (development, see SequenceRecorder): a red dot in the top-right corner while it records (marker
    // 4), amber and blinking while it is written out (8) - only in our output, never in the game's picture.
    if (marker & 12u) {
        const float r = max(10.0, float(size.y) / 90.0);
        const float d = length(pos.xy - float2(float(size.x) - 3.0 * r, 3.0 * r));
        const bool lit = (marker & 4u) || ((counter / 30u) & 1u) == 0;
        if (d < r * 1.25 && lit) c = d < r ? ((marker & 4u) ? float4(1, 0.05, 0.05, 1) : float4(1, 0.65, 0, 1)) : float4(0, 0, 0, 1);
    }
    c = fps_counter(p, c);
    return float4(c.rgb, 1);
}
)";

// Compute passes on the game's render-resolution grid (depth/motion size) and at output resolution;
// `rect` is the valid render region. Motion is stored towards the previous frame, like the game's.
inline constexpr char kShadersX[] = R"(
cbuffer X : register(b0) {
    row_major float4x4 clip_to_prev;  // the game's clipToPrevClip (row vector: prev = clip * M)
    uint4 rect;                       // valid render region: x, y, w, h
    uint2 grid;                       // render texture size
    uint2 mv_size;                    // motion vector texture size
    uint2 out_size;                   // colour / output size
    float2 mv_scale;                  // game motion vector -> uv
    float alpha;                      // moving objects: game frames back towards the previous frame
    float threshold;                  // render px of own motion before a pixel counts as moving
    uint groups_x;                    // analyze: groups per row; reduce: total groups
    uint flags;                       // bit 0: mv_scale valid
};
// The game's picture for the HUD detections, on the scale their thresholds assume: values 0..1 roughly as bright as they
// look (SDR, HDR10 PQ). A linear scRGB picture (flag 32768, set for every pass while the game outputs scRGB: values up to
// 10-25, 1.0 = 80 nits) is encoded with the HDR10 curve (PQ) first - without it bright sky passed for HUD everywhere
// (Cyberpunk in scRGB: 40-58% of the screen "HUD", 2-13% in HDR10).
float3 seen(float3 c) {
    if (!(flags & 32768)) return c;
    const float3 l = pow(max(c, 0) * (80.0 / 10000.0), 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * l) / (1.0 + 18.6875 * l), 78.84375);
}


Texture2D<float> depth_t : register(t0);
Texture2D<float2> motion_t : register(t1);
Texture2D<float4> analyze_flow_t : register(t2);  // (flag 2: XPAR's own motion, z = trusted)
RWTexture2D<float4> object_u : register(u0);        // xy: own motion (render px, to previous frame), z: depth, w: 1 moving, 2 attached to camera
RWStructuredBuffer<float4> partial_u : register(u1);
groupshared float4 gs_a[64], gs_b[64];
// A floor at p (reversed-Z depth): getting closer down the screen, evenly (a plane, not a bump or an edge), by at
// least 60% of its own depth value per screen height - the ground under a third-person camera looking down at it.
// An upright body facing the camera (a character) barely changes down the screen. k: render rows (~1/190 height).
bool floor_at(int2 p, int k) {
    const int2 lo = int2(rect.xy), hi = int2(rect.xy + rect.zw) - 1;
    const float a = depth_t.Load(int3(clamp(p - int2(0, k), lo, hi), 0));
    const float c = depth_t.Load(int3(clamp(p, lo, hi), 0));
    const float b = depth_t.Load(int3(clamp(p + int2(0, k), lo, hi), 0));
    const float slope = (b - a) / float(2 * k) * float(rect.w);
    return slope > 0 && slope > 0.6 * max(c, 1e-6) && abs(b - 2 * c + a) < 0.25 * abs(b - a);
}
[numthreads(8, 8, 1)] void cs_analyze(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex, uint3 gid : SV_GroupID) {
    float4 a = 0, b = 0;
    if (all(id.xy < grid)) {
        const bool fit_only = (flags & 16384u) != 0;
        float4 o = 0;
        if (all(id.xy >= rect.xy) && all(id.xy < rect.xy + rect.zw)) {
            const float2 uv = (float2(id.xy - rect.xy) + 0.5) / float2(rect.zw);
            const float d = depth_t.Load(int3(id.xy, 0));
            // (nearness, as reversed-Z gives it - near / distance - from either kind of depth: with standard depth 1 - d is that,
            // closely for any far plane well past the near one, exactly for an infinite one. The rules below were reversed-Z only:
            // in a game with standard depth nothing was ever attached - Metro 2033 Redux's gun, a metre from the camera, was warped
            // as scenery that close, thrown hundreds of pixels by the camera's moving between frames)
            const float n = (flags & 16) ? d : 1.0 - d;
            const float4 prev = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, d, 1), clip_to_prev);
            const float2 cam = float2(prev.x / prev.w * 0.5 + 0.5, 0.5 - prev.y / prev.w * 0.5) - uv;
            const float2 g = motion_t.Load(int3(min(id.xy, mv_size - 1), 0));
            // Behind where the camera was a frame ago (the camera moved back past it - only when moving backwards,
            // only for what is very close: the back of a first-person gun): no point of the scene can be seen now
            // and have been behind the camera then, so it moves with the camera - attached. (It had no camera motion
            // at all to compare with and was left unclassified: warped with the scenery, DOOM Eternal walking back.)
            [branch] if (!fit_only) {
                if (prev.w <= 0 && all(abs(g) < 1e4))
                    o = float4(0, 0, n, ((flags & 1) && n > 1.0 / 4096.0) ? 2 : 0);
            }
            if (prev.w > 0 && all(abs(g) < 1e4)) {
                const float2 own = (g * mv_scale - cam) * float2(rect.zw);
                const float2 cam_px = cam * float2(rect.zw);
                const float limit = max(threshold, 0.15 * length(cam_px));  // camera-model error grows with camera speed
                // XPAR's own motion (flag 2), estimated from the picture: only where it is trusted can a pixel be
                // seen moving on its own. Elsewhere (flat or dark areas, a soft TAA picture) the motion is filled
                // in from around it and its error would pass for movement: up to a quarter of the picture, warped
                // along with that error, shook (RE2 with TAA).
                bool trusted = true;
                if (flags & 2) trusted = analyze_flow_t.Load(int3(min(uint2((float2(id.xy) + 0.5) * float2(out_size) / float2(grid)), out_size - 1), 0)).z > 0.5;
                const bool moving = (flags & 1) && trusted && dot(own, own) > limit * limit;
                [branch] if (!fit_only) {
                    // Attached to the camera (first-person weapon, hands): close to the camera and moving in a way the
                    // camera motion does not explain - stuck to the screen while the world moves under it, or mid
                    // animation (aiming in/out while walking). Nearby walls move exactly as the camera predicts.
                    // Only near the camera (reversed-Z: d = near / distance, so d > 1/64 means closer than 64x the
                    // near plane): the sky and distant scenery often have motion vectors that ignore the camera too.
                    // Near the camera the same threshold as "moving": with a separate, higher one, the band of a
                    // weapon whose motion vectors differ from the camera model by between the two (DOOM Eternal:
                    // an oval over the gun) was neither kept still nor warped as scenery.
                    // Further out (up to 4096x the near plane: a third-person character a few metres away) only what
                    // is stuck to the screen while the camera clearly moves - objects moving on their own (cars,
                    // people) do not do that, and they must keep warping. The near rule can be switched off (flag
                    // 64): with an estimated camera the nearby floor can miss the camera model while strafing.
                    const float2 screen_px = g * mv_scale * float2(rect.zw);
                    // The camera's turn alone here (its motion at infinite distance).
                    const float4 far = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, (flags & 16) ? 0.0 : 1.0, 1), clip_to_prev);  // (infinitely far)
                    const float2 turn_px = far.w > 0 ? (float2(far.x / far.w * 0.5 + 0.5, 0.5 - far.y / far.w * 0.5) - uv) * float2(rect.zw)
                                                     : float2(0, 0);
                    // Part of the camera rig (flag 2048): what stays on screen because it moves with the camera, not because
                    // the player keeps it there (a car or a person followed by turning the camera stays on screen too, and
                    // must warp - held, it split from the scenery, worse still with XPAR frame generation). Two ways of being
                    // carried by the camera: where the camera's motion at this spot comes mostly from its moving, not its
                    // turning (walking with a third-person character: the scenery shifts by its distance), or where the turn
                    // is cancelled at this distance (the centre an orbiting camera turns around: the character). A followed
                    // object far from both stays on screen against a turn that is not cancelled there.
                    const float cam_len = length(cam_px), turn_len = length(turn_px);
                    const bool carried = !(flags & 2048) || length(cam_px - turn_px) >= 0.5 * cam_len;
                    // (XPAR's own motion, flag 2: a camera estimated without any movement of its own here - the estimate found none,
                    // with only distant scenery to measure it on - can not tell an orbit's centre from a followed object: what stays
                    // on the screen while it turns is taken as the orbit's centre. Dark Souls: its character moved 3-32 px against a
                    // turn of 40-426 and was never held - warped with the turn, it snapped back every frame)
                    const bool unmoved = (flags & 2) && length(cam_px - turn_px) < 0.05 * turn_len;
                    const bool orbit_centre = !(flags & 2048) || cam_len < 0.5 * turn_len || unmoved;
                    // Still compared with the turn alone (flag 128, on by default): a camera orbiting a third-person
                    // character keeps it nearly still on screen. The camera model includes the orbit, so the
                    // character follows it and the rule above does not hold it - but the warp turns the view
                    // around the camera and would swing it away until the next frame snaps it back. Hold what
                    // moves under 20% of what the turn alone (the camera motion at infinite distance) moves.
                    bool turn_still = false;
                    if (flags & 128) {
                        turn_still = trusted && n > 1.0 / 4096.0 && turn_len >= 2.0 && length(screen_px) < 0.2 * turn_len && orbit_centre;
                        // Floor release (flag 512, debug test; alpha: the depth value of the orbit pivot, only set while turns
                        // are predicted around a measured pivot): the ground around the orbited character barely moves on
                        // screen either, but the warp moves it right now - not held when it is floor (two of three spots
                        // across agree) within half the pivot's distance.
                        if (turn_still && (flags & 512) && (flags & 16) && alpha > 0 && abs(1.0 / d - 1.0 / alpha) < 0.5 / alpha) {
                            const int k = max(2, int(round(float(rect.w) / 190.0)));
                            const int2 p = int2(id.xy);
                            const int votes = (floor_at(p, k) ? 1 : 0) + (floor_at(p - int2(k, 0), k) ? 1 : 0) + (floor_at(p + int2(k, 0), k) ? 1 : 0);
                            if (votes >= 2) turn_still = false;
                        }
                    }
                    // (near the camera - the first-person weapon and hands - the rig needs no proof. Stuck to the screen only
                    // where the motion is known: XPAR's own estimate, filled in where the picture has no detail, can come out
                    // near zero there - a dark floor or a flat wall was held, up to 29% of the screen in RE2)
                    const bool attached = (flags & 1) &&
                                          ((!(flags & 64) && n > 1.0 / 64.0 && moving) ||
                                           (trusted && n > 1.0 / 4096.0 && cam_len >= 2.0 && length(screen_px) < 0.2 * cam_len &&
                                            (n > 1.0 / 64.0 || carried)) ||
                                           turn_still);
                    o = float4(own, n, attached ? 2 : (moving ? 1 : 0));
                }
                // The scale fit only uses pixels whose motion vector points along the camera motion (either
                // sign per axis); attached or independently moving pixels would bias it.
                const float lg = length(g), lc = length(cam);
                const float c1 = abs(dot(g, cam)) / max(lg * lc, 1e-12), c2 = abs(dot(float2(g.x, -g.y), cam)) / max(lg * lc, 1e-12);
                a.w = 1; b.w = moving ? 1 : 0;  // pixel counts always
                if (max(c1, c2) > 0.95) {
                    a.xyz = float3(g.x * cam.x, g.x * g.x, cam.x * cam.x);
                    b.xyz = float3(g.y * cam.y, g.y * g.y, cam.y * cam.y);
                }
            }
        }
        [branch] if (!fit_only) object_u[id.xy] = o;
    }
    gs_a[gi] = a; gs_b[gi] = b;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint s = 32; s > 0; s >>= 1) {
        if (gi < s) { gs_a[gi] += gs_a[gi + s]; gs_b[gi] += gs_b[gi + s]; }
        GroupMemoryBarrierWithGroupSync();
    }
    if (gi == 0) { const uint g = gid.y * groups_x + gid.x; partial_u[g * 2] = gs_a[0]; partial_u[g * 2 + 1] = gs_b[0]; }
}

RWStructuredBuffer<float4> reduce_in_u : register(u0);
RWStructuredBuffer<float4> reduce_out_u : register(u1);
groupshared float4 rs_a[256], rs_b[256];
[numthreads(256, 1, 1)] void cs_reduce(uint gi : SV_GroupIndex) {
    float4 a = 0, b = 0;
    for (uint i = gi; i < groups_x; i += 256) { a += reduce_in_u[i * 2]; b += reduce_in_u[i * 2 + 1]; }
    rs_a[gi] = a; rs_b[gi] = b;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint s = 128; s > 0; s >>= 1) {
        if (gi < s) { rs_a[gi] += rs_a[gi + s]; rs_b[gi] += rs_b[gi + s]; }
        GroupMemoryBarrierWithGroupSync();
    }
    if (gi == 0) { reduce_out_u[0] = rs_a[0]; reduce_out_u[1] = rs_b[0]; }
}


// The passes with a second constant block (b1: Renderer::w_dispatch).
cbuffer W : register(b1) {
    row_major float4x4 wmat;
    float4 wproj;             // the projection's depth terms (a, b, c, e): clip z = vz a + b, clip w = vz c + e
    float4 wh0, wh1;          // (each pass's own values)
    float2 wh2;
};
// View distance (clip w) of a point from its stored depth, whichever way round depth is stored.
float view_w(float d) {
    const float den = d * wproj.z - wproj.x;
    if (abs(den) < 1e-20) return -1;
    const float vz = (wproj.y - d * wproj.w) / den;
    return vz * wproj.z + wproj.w;
}


// Moving objects, once per game frame before anything else: one object, one way of moving. The motion analysis
// tells pixel by pixel what moves with the camera (attached: kept still and moved along its own on-screen
// motion) and what moves on its own (moved in the world, then warped with the camera); a third-person
// character is often both - torso attached, legs and arms on their own - and the two ways disagree by the
// camera's motion, tearing it apart. So what moves on its own and touches something attached at about the same
// distance becomes attached too: jumps of 64, 32, ... 1 render px between pixels within 15% of each other's
// distance spread it over the whole object; the result goes back into the analysis, so the mask holds it too.
// Holding whole characters (option, rect.y 1 - see Renderer::hold_characters): the same spreading, but only into spots
// that have stayed in place on screen lately (t3, the score of cs_still: swinging limbs do, grass, walls and floor the
// character runs past do not - a different bit of them there every frame, moving with the camera), and spots that have
// stayed in place for several frames are attached themselves (seeds).
Texture2D<float4> oj_object_t : register(t0);
Texture2D<float> oj_kind_t : register(t1);
Texture2D<float> oj_depth_t : register(t2);
Texture2D<float> oj_still_t : register(t3);
RWTexture2D<float> oj_kind_u : register(u0);
[numthreads(8, 8, 1)] void cs_obj_join_init(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= grid)) return;
    float k = oj_object_t.Load(int3(id.xy, 0)).w;
    if ((uint(rect.y) & 1) && oj_still_t.Load(int3(id.xy, 0)) >= 0.6) k = 2.0;
    oj_kind_u[id.xy] = k;
}
[numthreads(8, 8, 1)] void cs_obj_join(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= grid)) return;
    float k = oj_kind_t.Load(int3(id.xy, 0));
    if (abs(k - 1.0) < 0.5 && (!(uint(rect.y) & 1) || oj_still_t.Load(int3(id.xy, 0)) >= 0.3)) {
        const float w = view_w(oj_depth_t.Load(int3(id.xy, 0)));
        const int step = int(rect.x);
        [unroll] for (int y = -1; y <= 1; ++y)
            [unroll] for (int x = -1; x <= 1; ++x) {
                const int2 q = clamp(int2(id.xy) + int2(x, y) * step, int2(0, 0), int2(grid) - 1);
                if (oj_kind_t.Load(int3(q, 0)) > 1.5 && w > 0 && abs(view_w(oj_depth_t.Load(int3(q, 0))) - w) <= 0.15 * w) k = 2.0;
            }
    }
    oj_kind_u[id.xy] = k;
}
// How much each spot of the screen has stayed in place lately while the camera moved (render px; 0..1, a quarter of the way
// towards this frame's verdict every frame the camera moves at least 2 px there; unchanged when it does not). This
// frame's verdict: on screen under half of what the camera's motion would move it, and held the way the motion analysis
// holds (near the camera, or carried by the camera's moving, or at the centre an orbit turns around - not an object
// followed by turning), where the motion is known (XPAR's own motion: its trusted spots). A character jittering a few
// pixels each frame - the camera following with lag, limbs swinging - stays in place this way; scenery passes by.
// rect: the depth region; flags 1 scale known, 2 own motion (t2: its trust, out_size its size), 8 start over,
// 16 depth inverted.
Texture2D<float4> st_object_t : register(t0);
Texture2D<float> st_depth_t : register(t1);
Texture2D<float4> st_flow_t : register(t2);
RWTexture2D<float> st_score_u : register(u0);
[numthreads(8, 8, 1)] void cs_still(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= rect.zw)) return;
    const int2 pr = int2(rect.xy + id.xy);
    float s = (flags & 8) ? 0.0 : st_score_u[pr];
    const float4 o = st_object_t.Load(int3(pr, 0));
    const float d = st_depth_t.Load(int3(pr, 0));
    const float n = (flags & 16) ? d : 1.0 - d;  // (nearness, either kind of depth - see cs_analyze)
    const float2 uv = (float2(id.xy) + 0.5) / float2(rect.zw);
    const float4 prev = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, d, 1), clip_to_prev);
    const float4 far = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, (flags & 16) ? 0.0 : 1.0, 1), clip_to_prev);
    if ((flags & 1) && prev.w > 0 && far.w > 0 && n > 1.0 / 4096.0) {
        const float2 cam_px = (float2(prev.x / prev.w * 0.5 + 0.5, 0.5 - prev.y / prev.w * 0.5) - uv) * float2(rect.zw);
        const float2 turn_px = (float2(far.x / far.w * 0.5 + 0.5, 0.5 - far.y / far.w * 0.5) - uv) * float2(rect.zw);
        const float cam_len = length(cam_px), turn_len = length(turn_px);
        if (cam_len >= 2.0) {
            bool trusted = true;
            if (flags & 2) trusted = st_flow_t.Load(int3(min(uint2((float2(pr) + 0.5) * float2(out_size) / float2(grid)), out_size - 1), 0)).z > 0.5;
            const bool rig = n > 1.0 / 64.0 || length(cam_px - turn_px) >= 0.5 * cam_len || cam_len < 0.5 * turn_len;
            const float2 screen_px = o.xy + cam_px;  // (o.xy: its own motion against the camera's, cs_analyze)
            const bool still = trusted && rig && any(o != 0) && length(screen_px) < 0.5 * cam_len;
            s = lerp(s, still ? 1.0 : 0.0, 0.25);
        }
    }
    st_score_u[pr] = s;
}
// The character/weapon by how much of the camera's turn each spot follows (Settings::follow_share, Renderer::follow_share):
// 1 the scenery, 0 what the camera carries (the third-person character it orbits or follows, the first-person weapon), in
// between what partly does (the ground around an orbited character). The least-squares fit of a spot's motion on screen
// against the turn's there over its recent frames, carried along with the spot (back along its motion to where it was a
// frame ago), this frame's added, capped by information, not time: a character on screen while the camera rests keeps its
// share until the camera turns again. The warp moves each spot by its share of the warp's motion (ow_lands): no
// held/not-held edge for the character to split along.
// Two shares (Settings::share_from_input, flag 32): how a spot follows the camera's turn in frames with input (I) and in
// frames without (X: a car's steering, a camera turning by itself) - each frame's whole turn, the game's own, goes to one
// of the two (flag 64: it had input), so no model of the input is needed (measured against the model's turn instead, the
// shares were as wrong as the model: Cyberpunk's guns warped). The warp applies each share to its part of the predicted
// turn (a car's interior follows the mouse-look but not the steering). Least squares on the two: sums s.I, I.I, I.X, s.X,
// X.X (s: the spot's motion). Without it, against the camera's turn alone (X none, the rest's share = the turn's).
// Either way a frame counts less the more it disagrees with what the spot has followed so far (a gun's own animation while
// turning, its bob while walking).
// A frame counts less where the motion is mostly across the turn (one share: something moving on its own); not at all where
// the motion is unknown (XPAR's own motion: its untrusted spots), far away (the sky) or without a turn.
// flags: 1 scale known, 2 own motion (t2 its trust, out_size its size), 4 against the camera's whole motion (the warp turns
// around an orbit), 8 start over, 16 depth inverted, 32 two shares (above). Units: 1080p px.
// The scenery's shares are then taken by distance alone (bands of depth, see cs_share_bins): measured spot by spot they came
// out in blotches where the motion estimate has few confident spots (RE2: 19-34%), and each blotch moved by its own share -
// the scenery rippled while turning. Per spot the measurement only tells what the camera carries: under half of its band's
// share of the input's turn.
static const float kShareMax = 2000.0;   // (20 frames of a 10 px turn)
static const float kSharePrior = 20.0;   // (no measurement: the scenery's 1)
static const int kShareBins = 24;        // bands: half octaves of (reversed) depth, 1/4096 to 1
int share_bin(float d) { return int(floor((log2(max(d, 1e-9)) + 12.0) * 2.0)); }  // (< 0: farther - the sky)
// The sums of a spot: s.I, I.I, I.X, s.X, X.X, and for the camera's movement s.T, T.T (and the depth they were measured
// at), as half floats in a uint4.
// The camera's movement (T: its motion at the spot minus its turn's - walking, a car driving) has a share of its own: the
// warp moves each spot by its shares of the turn and of the movement apart (ow_lands_by) - the movement's at most the
// turn's (see share_measure_at: only what the turn does not explain teaches it). With one share for both, measured
// on the turn alone, what follows the turn but not the movement - a car's interior while looking around - was moved by the
// car's driving as if it were the scenery flying past (torn apart while the mouse moved, Cyberpunk), and a gun with a
// share of 0.2 left from before it was drawn by a fifth of the walking's shift at its distance (torn while walking until a
// turn taught it). T = 0 against the camera's whole motion (flag 4: the warp turns around an orbit, the movement with it).
struct ShareSums { float sI, II, IX, sX, XX, sT, TT; };
uint4 share_pack(ShareSums a, float depth) {
    return uint4(f32tof16(a.sI) | (f32tof16(a.II) << 16), f32tof16(a.IX) | (f32tof16(depth) << 16),
                 f32tof16(a.sX) | (f32tof16(a.XX) << 16), f32tof16(a.sT) | (f32tof16(a.TT) << 16));
}
ShareSums share_unpack(uint4 v, out float depth) {
    ShareSums a;
    a.sI = f16tof32(v.x & 0xFFFF); a.II = f16tof32(v.x >> 16);
    a.IX = f16tof32(v.y & 0xFFFF); depth = abs(f16tof32(v.y >> 16));
    a.sX = f16tof32(v.z & 0xFFFF); a.XX = f16tof32(v.z >> 16);
    a.sT = f16tof32(v.w & 0xFFFF); a.TT = f16tof32(v.w >> 16);
    return a;
}
ShareSums share_scaled(ShareSums a, float k) {
    a.sI *= k; a.II *= k; a.IX *= k; a.sX *= k; a.XX *= k; a.sT *= k; a.TT *= k;
    return a;
}
// What the spot is (the depth's sign, see share_measure_at): not scenery - attached to the camera or moving on its own.
bool share_own(uint4 v) { return (v.y >> 31) != 0; }
// (the spread's weight between two spots: one of each kind - a character and the floor at its distance - counts as little
// as a spot at another distance)
float share_kind_w(bool a, bool b) { return a == b ? 1.0 : 0.02; }
// (flag 2048: no split by kind - spots blend by distance alone, see set_share_spread)
float share_kind_wf(bool a, bool b) { return (flags & 2048) ? 1.0 : share_kind_w(a, b); }
// (flag 4096: only along one surface - what lies halfway between two spots must be at the distance of one of them: a gap
// showing something farther or nearer between them is a depth step, and the two do not blend across it. lm: the halfway
// spot's log2 depth, l0 / lq the two spots')
float share_path_w(float lm, float l0, float lq) {
    if (!(flags & 4096)) return 1.0;
    const float r = min(abs(lm - l0), abs(lm - lq));
    return exp(-r * r * 25.0);
}
// (capped by information: the turn's sums and the movement's each on their own)
ShareSums share_capped(ShareSums a) {
    const float info = a.II + a.XX, k = info > kShareMax ? kShareMax / info : 1.0;
    a.sI *= k; a.II *= k; a.IX *= k; a.sX *= k; a.XX *= k;
    const float kt = a.TT > kShareMax ? kShareMax / a.TT : 1.0;
    a.sT *= kt; a.TT *= kt;
    return a;
}
// The movement's share (the scenery's 1 unmeasured).
float share_moved(ShareSums a) { return (a.sT + kSharePrior) / (a.TT + kSharePrior); }
// The two shares from the sums, with a prior of `prior` towards the scenery's 1 for each (a spot or band not measured: 1)
// and - two shares - one towards the two being the same, a tenth of what is known: only frames that tell the input's turn
// from the rest set them apart (mouse-look alone, steering alone). Turning both ways at once - the mouse and a car's
// steering the same way - leaves the two parts in step, and the shares came out anywhere between them (0.3 to 1 across
// RE2's scenery in a replay with the input half of every turn).
float2 share_solve(ShareSums a, float prior, bool two) {
    const float same = two ? 0.1 * (a.II + a.XX) : 0.0;
    const float m00 = a.II + prior + same, m11 = a.XX + prior + same, m01 = a.IX - same;
    const float r0 = a.sI + prior, r1 = a.sX + prior;
    const float det = m00 * m11 - m01 * m01;
    if (det <= 1e-6) return float2(r0 / m00, r1 / m11);
    return float2((r0 * m11 - m01 * r1) / det, (m00 * r1 - m01 * r0) / det);
}
Texture2D<float4> sm_object_t : register(t0);
Texture2D<float> sm_depth_t : register(t1);
Texture2D<float4> sm_flow_t : register(t2);
Texture2D<uint4> sm_prev_t : register(t3);  // (the sums as they were, share_pack)
RWTexture2D<uint4> sm_acc_u : register(u0);
// This frame's sums per band (fixed point, 4 per px^2, signed - kept as uint, two's complement: [s * 24 + band] for the
// sums s.I, I.I, I.X, s.X, X.X - every second spot each way, each at most a 16 px turn's worth), gathered per group first.
// [120, 240): the bands' sums so far (floats, same order); [240, 264) their share of the input's turn, [264, 288) of the rest.
// [288, 300): diagnostics (flag 128, recorded diagnostics: share.csv) - near-camera spots (closer than 64x the near plane),
// every fourth each way: 0 with motion, 1 measured, 2 sum of turn^2, 3 of motion.turn, 4 and 5 the same weighted, 6 the
// weights x1000, 7 the spots' shares x250, 8 motion lengths x10, 9 turn lengths x10, 10 information, 11 motion over twice the turn
RWByteAddressBuffer sm_bins_u : register(u1);
groupshared int sm_bins_gs[5 * kShareBins];
groupshared int sm_diag_gs[12];
float share_band_so_far(int b) {  // (a band not measured yet: the scenery's 1)
    return asfloat(sm_bins_u.Load((120 + 24 + uint(b)) * 4)) > 0 ? asfloat(sm_bins_u.Load((240 + uint(b)) * 4)) : 1.0;
}
// Half resolution: one spot per 2x2 block of render pixels (cell c: the render pixel 2c of the rect, its sample), the
// shares put back together at render resolution by distance (cs_share_up) - the shares are smooth over ~3% of the screen
// anyway; at render resolution the passes cost ~0.9 ms per game frame at 1080p render (RE2).
uint2 share_cells() { return (rect.zw + 1) / 2; }
int2 share_sample(uint2 cell) { return int2(rect.xy) + int2(min(cell * 2, rect.zw - 1)); }
// (bilinear; p in render px of the rect. Only from where the same surface was - within ~40% of this spot's distance: a spot
// just uncovered from behind something nearer - the wall beside a gun or a character moving past it - took that one's sums
// and stayed partly with it, a trail beside its outline; with none, it starts over)
ShareSums sm_prev_at(float2 p, float depth, out float own) {
    const float2 q = clamp((p - 0.5) * 0.5, float2(0, 0), float2(share_cells()) - 1.001);
    const int2 i = int2(floor(q));
    const float2 f = q - floor(q);
    const float l = log2(max(depth, 1e-9));
    ShareSums sum = (ShareSums)0;
    float w = 0;
    own = 0;
    [unroll] for (int k = 0; k < 4; ++k) {
        const int2 o = int2(k & 1, k >> 1);
        float dz;
        const uint4 packed = sm_prev_t.Load(int3(i + o, 0));
        const ShareSums v = share_unpack(packed, dz);
        const float wk = (o.x ? f.x : 1.0 - f.x) * (o.y ? f.y : 1.0 - f.y);
        if (abs(log2(max(dz, 1e-9)) - l) < 0.5) {
            sum.sI += wk * v.sI; sum.II += wk * v.II; sum.IX += wk * v.IX; sum.sX += wk * v.sX; sum.XX += wk * v.XX;
            sum.sT += wk * v.sT; sum.TT += wk * v.TT;
            w += wk;
            own += share_own(packed) ? wk : 0.0;
        }
    }
    own = w > 1e-4 ? own / w : 0.0;
    if (w > 1e-4) return share_scaled(sum, 1.0 / w);
    return (ShareSums)0;
}
void share_measure_at(uint2 id);
[numthreads(8, 8, 1)] void cs_share_measure(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex) {
    for (uint k = gi; k < uint(5 * kShareBins); k += 64) sm_bins_gs[k] = 0;
    if (gi < 12) sm_diag_gs[gi] = 0;
    GroupMemoryBarrierWithGroupSync();
    if (all(id.xy < share_cells())) share_measure_at(id.xy);
    GroupMemoryBarrierWithGroupSync();
    uint ignored;
    for (uint k2 = gi; k2 < uint(5 * kShareBins); k2 += 64)
        if (sm_bins_gs[k2] != 0) sm_bins_u.InterlockedAdd(k2 * 4, uint(sm_bins_gs[k2]), ignored);
    if ((flags & 128) && gi < 12 && sm_diag_gs[gi] != 0) sm_bins_u.InterlockedAdd((288 + gi) * 4, uint(sm_diag_gs[gi]), ignored);
}
void share_measure_at(uint2 id) {
    const int2 pr = share_sample(id);
    const float4 o = sm_object_t.Load(int3(pr, 0));
    const float raw_d = sm_depth_t.Load(int3(pr, 0));
    // (nearness from either kind of depth - see cs_analyze - for the bins, what is stored with the sums and the rules; the
    // depth as the game has it through the matrix. With standard depth nothing was measured: every share stayed at 1 -
    // Metro 2033 Redux's gun warped as scenery)
    const float d = (flags & 16) ? raw_d : 1.0 - raw_d;
    const float2 uv = (float2(pr - int2(rect.xy)) + 0.5) / float2(rect.zw);
    const float4 prev = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, raw_d, 1), clip_to_prev);
    const float4 far = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, (flags & 16) ? 0.0 : 1.0, 1), clip_to_prev);
    ShareSums acc = (ShareSums)0;
    float was_own = 0;
    bool told = false;  // (this frame tells scenery from the rest: a turn to measure)
    const bool diag = (flags & 128) && d > 1.0 / 64.0 && ((id.x | id.y) & 1) == 0 && prev.w > 0 && any(o != 0);
    if (diag) InterlockedAdd(sm_diag_gs[0], 1);
    if (prev.w > 0 && any(o != 0)) {
        const float2 cam_px = (float2(prev.x / prev.w * 0.5 + 0.5, 0.5 - prev.y / prev.w * 0.5) - uv) * float2(rect.zw);
        const float2 screen_px = o.xy + cam_px;  // (o.xy: its own motion against the camera's, cs_analyze)
        if (!(flags & 8)) acc = sm_prev_at(float2(pr - int2(rect.xy)) + 0.5 + screen_px, d, was_own);
        if ((flags & 1) && far.w > 0 && d > 1.0 / 4096.0) {
            bool trusted = true;
            if (flags & 2) trusted = sm_flow_t.Load(int3(min(uint2((float2(pr) + 0.5) * float2(out_size) / float2(grid)), out_size - 1), 0)).z > 0.5;
            // (flag 1024: the projection changed since the frame before - a zoom, the field of view of aiming: points at infinity
            // move radially, so the zoom counts as turn, and what has a projection of its own - Cyberpunk's gun, drawn with its
            // own field of view - does not follow it. Measured against it, leaving aim while walking, the gun lost its hold
            // and tore into streaks of different shares: such a frame teaches it nothing - its share and kind stay as they were.
            // Only what the camera carries so far - under half of the turn: the scenery follows a zoom, the camera's matrix has
            // it. Frozen too - all of it, or all the analysis finds not scenery, 43% of Cyberpunk's screen - while Cyberpunk
            // changes its projection in 40% of the frames: the scenery's false edges +10%)
            const bool frozen = (flags & 1024) && share_solve(acc, kSharePrior, (flags & 32) != 0).x < 0.5;
            if (frozen) trusted = false;
            const float2 turn_px = (float2(far.x / far.w * 0.5 + 0.5, 0.5 - far.y / far.w * 0.5) - uv) * float2(rect.zw);
            // (two shares: the frame's whole turn is the input's - flag 64 - or the rest's)
            // (flag 256 - the game's own camera, set_share_whole: against the camera's whole motion here - its turn and its
            // movement, as the warp applies both with one share (flag 4 downstream) - except where that is under half of the
            // turn's: the centre an orbiting camera turns around, where the whole motion is near none and measures nothing -
            // there against the turn, as before. Against the turn alone everywhere, scenery took the camera's movement
            // across the turn into its share: 0.6 in the synthetic orbit, under 0.5 on half the screen while strafing with
            // little turn - the warp moved it by that much of the turn, seen scenery error x2..x4.6 against no share at all)
            // (flag 512, with the warp turning around a measured orbit - flag 4: the same at the orbit's centre. Against the
            // whole motion there too, the character the camera circles - its whole motion near none - measured nothing, kept
            // the prior's 1: scenery - not in the mask, taken into the background memory, moved by the orbit warp's motion at
            // its spot, so any error in the pivot moved it: Enshrouded's character juddered, and the memory's copies of her
            // edge filled the strips beside her arms - a floating outline. Orbit pivot Off: both gone)
            const bool centre_by_turn = length(cam_px) < 0.5 * length(turn_px);
            // (...only where the analysis finds no scenery - attached to the camera or moving on its own, o.w: at the pivot's
            // distance the floor too barely moves under an orbit, and measured against the turn there it was held as well -
            // 5-10x the held pixels, the recording's error +38..59%)
            // (the same with the orbit option off - flag 256, the turn around a pivot only measured: the wall at the pivot's distance
            // measured against the turn, its whole motion near none, came out 0.2-0.4 and carried - 70-90% of the screen for as long
            // as a turn lasted, true attached 6-20%. Kept out of the memory, which froze with the light of before - RE Requiem's
            // streaks behind Leon and the rifle, seq_2)
            const bool by_turn = centre_by_turn && o.w > 0.5;
            const bool whole_here = ((flags & 4) && !((flags & 512) && by_turn)) || ((flags & 256) && !by_turn);
            const float2 whole_px = whole_here ? cam_px : turn_px;
            const bool rest = (flags & 32) && !(flags & 64);
            const float unit = 1080.0 / float(rect.w);
            const float2 r = rest ? float2(0, 0) : whole_px * unit, x = rest ? whole_px * unit : float2(0, 0), s = screen_px * unit;
            const float rr = dot(r, r), xx = dot(x, x), all_r = rr + xx;
            told = all_r > 0.25 && !frozen;
            // The camera's movement here (its motion minus its turn's). Its share is learned only from the movement the turn
            // does not explain: what the turn's known shares leave of the spot's motion, against the part of the movement
            // across the frame's turn. An orbiting camera moves as it turns - the movement along the turn, collinear with it:
            // the two can not be told apart there, and learned freely the pair drifted apart (Elden Ring: the ground near the
            // camera at a turn's share of 0.6-0.9 instead of ~0.3, its movement's share in blotches of 0); such frames teach
            // it nothing, the turn's share keeps what it absorbs of the movement, as before. Walking or driving straight -
            // the movement alone - teaches it (a gun, a car's interior: 0).
            const float2 t = (flags & (4 | 256)) ? float2(0, 0) : (cam_px - turn_px) * unit;
            const float2 turn_w = r + x;
            const float ww = dot(turn_w, turn_w);
            const float2 t_across = ww > 0.25 ? t - turn_w * (dot(t, turn_w) / ww) : t;
            const float ta = dot(t_across, t_across), moved = share_moved(acc);
            if (trusted && ta > 0.25) {
                // (counting less the more it disagrees with what the spot has followed so far, as the turn's)
                const float2 known_t = share_solve(acc, kSharePrior, (flags & 32) != 0);
                const float2 rest_t = s - r * known_t.x - x * ((flags & 32) ? known_t.y : known_t.x);
                const float2 miss_t = rest_t - t_across * moved;
                const float ct = lerp(1.0, 1.0 / (1.0 + dot(miss_t, miss_t) / (0.25 * ta + 4.0)), acc.TT / (acc.TT + 200.0));
                acc.sT += ct * dot(rest_t, t_across); acc.TT += ct * ta;
            }
            if (trusted && all_r > 0.25) {
                // (how far this frame is from what the spot has followed so far, against the turns' size - counting less the
                // more the spot already knows: a gun bobbing 8-15 px while walking against a head-bob turn of 1.5 px taught it
                // to follow 1.5-2.3 times the turn, Cyberpunk; a gun's own animation while turning likewise)
                const float2 known = share_solve(acc, kSharePrior, (flags & 32) != 0);
                const float2 miss = s - r * known.x - x * ((flags & 32) ? known.y : known.x);
                const float known_info = acc.II + acc.XX;
                float c = lerp(1.0, 1.0 / (1.0 + dot(miss, miss) / (0.25 * all_r + 4.0)), known_info / (known_info + 200.0));
                if (!(flags & 32)) {
                    const float2 across = s - r * (dot(s, r) / rr);
                    c *= rr / (rr + 4.0 * dot(across, across));
                }
                ShareSums f;
                f.sI = dot(s, r); f.II = rr; f.IX = dot(r, x); f.sX = dot(s, x); f.XX = xx;
                acc.sI += c * f.sI; acc.II += c * f.II; acc.IX += c * f.IX; acc.sX += c * f.sX; acc.XX += c * f.XX;
                if (diag) {
                    const float cap = min(all_r, 1024.0), kq = cap / all_r, sd = clamp((f.sI + f.sX) * kq, -3.0 * cap, 3.0 * cap);
                    InterlockedAdd(sm_diag_gs[1], 1);
                    InterlockedAdd(sm_diag_gs[2], int(round(cap)));
                    InterlockedAdd(sm_diag_gs[3], int(round(sd)));
                    InterlockedAdd(sm_diag_gs[4], int(round(c * cap)));
                    InterlockedAdd(sm_diag_gs[5], int(round(c * sd)));
                    InterlockedAdd(sm_diag_gs[6], int(round(c * 1000.0)));
                    InterlockedAdd(sm_diag_gs[8], int(round(min(length(s), 200.0) * 10.0)));
                    InterlockedAdd(sm_diag_gs[9], int(round(sqrt(cap) * 10.0)));
                    if (dot(s, s) > 4.0 * all_r) InterlockedAdd(sm_diag_gs[11], 1);
                }
                // (into its band only if it follows at least half of the band's share of the input's turn so far: what the
                // camera carries - the character filling most of its own band - would take the band down with it, and the
                // grass around it too. And only scenery - what this frame's motion analysis finds the camera explains, o.w 0:
                // at a distance with nothing else, the band learned from what the camera carries itself - a first-person gun,
                // a car's interior - swung between 0.05 and 1 within a second, and the spots above half of it took its value:
                // the gun a patchwork of 0 and 0.13-0.5, the car's interior torn apart by distance, Cyberpunk)
                const int b = share_bin(d);
                const ShareSums spot = share_capped(acc);
                if (b >= 0 && b < kShareBins && o.w < 0.5 &&
                    share_solve(spot, kSharePrior, (flags & 32) != 0).x >= 0.5 * share_band_so_far(b)) {
                    // (each at most a 16 px turn's worth; the motion at most 3 turns: the products bounded, in 32 bits)
                    const float k = c * min(1.0, 256.0 / all_r);
                    const float lim = 3.0 * all_r * k;
                    InterlockedAdd(sm_bins_gs[0 * kShareBins + b], int(round(clamp(f.sI * k, -lim, lim) * 4.0)));
                    InterlockedAdd(sm_bins_gs[1 * kShareBins + b], int(round(f.II * k * 4.0)));
                    InterlockedAdd(sm_bins_gs[2 * kShareBins + b], int(round(f.IX * k * 4.0)));
                    InterlockedAdd(sm_bins_gs[3 * kShareBins + b], int(round(clamp(f.sX * k, -lim, lim) * 4.0)));
                    InterlockedAdd(sm_bins_gs[4 * kShareBins + b], int(round(f.XX * k * 4.0)));
                }
            }
        }
    } else if (o.w > 1.5) {
        acc.II = acc.XX = 0.5 * kShareMax;  // (behind where the camera was a frame ago: carried by it, see cs_analyze)
        acc.TT = kShareMax;
    }
    const float info = acc.II + acc.XX;
    acc = share_capped(acc);
    if (diag) {
        InterlockedAdd(sm_diag_gs[7], int(round(clamp(share_solve(acc, kSharePrior, (flags & 32) != 0).x, -4.0, 4.0) * 250.0)));
        InterlockedAdd(sm_diag_gs[10], int(round(min(info, kShareMax))));
    }
    // What the spot is, in the depth's sign: what this frame's analysis finds attached to the camera or moving on its own
    // (o.w; the bands leave it out too), or what it was where this frame can not tell - no turn: everything stands still
    // against the camera's motion. The spread keeps the two apart (share_kind_w): spread by distance alone, a character took
    // the floor's share where the floor beside it is at its distance - RE2's orbiting camera, the floor at Claire's distance
    // following 0.23 of the turn: her head against the far wall carried, from the waist down 0.24, torn at the border.
    const bool own = o.w > 0.5 || (!told && was_own > 0.5);
    sm_acc_u[id] = share_pack(acc, own ? -d : d);
}
// The bands, once per game frame: this frame's sums carried on (capped by information, as the spots'), their shares, this
// frame's cleared (layout: see sm_bins_u). flags 8: start over.
static const float kShareBinMax = 1.0e8, kShareBinPrior = 400.0;
RWByteAddressBuffer sbn_u : register(u0);
[numthreads(32, 1, 1)] void cs_share_bins(uint3 id : SV_DispatchThreadID) {
    if (id.x >= uint(kShareBins)) return;
    const uint b = id.x;
    if ((flags & 128) && b < 12) sbn_u.Store((288 + b) * 4, 0);  // (the diagnostics, copied out before: see follow_share)
    float v[5];
    float info = 0;
    [unroll] for (uint k = 0; k < 5; ++k) {
        const float now = float(int(sbn_u.Load((k * 24 + b) * 4))) / 4.0;
        v[k] = ((flags & 8) ? 0.0 : asfloat(sbn_u.Load((120 + k * 24 + b) * 4))) + now;
        sbn_u.Store((k * 24 + b) * 4, 0);
    }
    info = v[1] + v[4];
    const float scale = info > kShareBinMax ? kShareBinMax / info : 1.0;
    [unroll] for (uint k2 = 0; k2 < 5; ++k2) { v[k2] *= scale; sbn_u.Store((120 + k2 * 24 + b) * 4, asuint(v[k2])); }
    ShareSums a;
    a.sI = v[0]; a.II = v[1]; a.IX = v[2]; a.sX = v[3]; a.XX = v[4];
    const float2 sh = saturate(share_solve(a, kShareBinPrior, (flags & 32) != 0));
    sbn_u.Store((240 + b) * 4, asuint(sh.x));
    sbn_u.Store((264 + b) * 4, asuint(sh.y));
}
// ...spread over its surroundings at its own distance (two passes over the cells, across then down: 17 taps groups_x cells apart,
// Gaussian; neighbours nearer or farther count less and less - a fifth by ~20%): a character's spots come to one value,
// and spots the motion estimate missed take their surroundings'. Across (cs_share_blur): u0 s.I, I.I, I.X; u1 s.X, X.X,
// s.T, T.T. Down (cs_share_final) gives the shares (u1: the input's turn, the rest's, the movement's): the turn's their
// band's (u0, interpolated by distance; the sky's 1) where the spot follows most of it, none where it follows under a
// tenth (carried by the camera), in between what it measured (share_kept); the movement's the spot's own, 0 under 0.15,
// 1 over 0.45 (what the camera
// carries or the scenery).
// flags 4: against the camera's whole motion (the movement's share = the turn's); 16: depth inverted (otherwise nothing is
// measured: 1); 32 two shares (otherwise the rest's = the input's).
Texture2D<uint4> sb_packed_t : register(t0);
Texture2D<float> sb_depth_t : register(t1);
RWTexture2D<float4> sb_acc_u : register(u0);
RWTexture2D<float4> sb_acc2_u : register(u1);
[numthreads(8, 8, 1)] void cs_share_blur(uint3 id : SV_DispatchThreadID) {
    const uint2 cells = share_cells();
    if (any(id.xy >= cells)) return;
    float d0;
    const uint4 packed0 = sb_packed_t.Load(int3(id.xy, 0));
    share_unpack(packed0, d0);
    const bool own0 = share_own(packed0);
    const float l0 = log2(max(d0, 1e-9));
    ShareSums sum = (ShareSums)0;
    float wsum = 0;
    [unroll] for (int k = -8; k <= 8; ++k) {
        const int2 q = clamp(int2(id.xy) + int2(int(groups_x), 0) * k, int2(0, 0), int2(cells) - 1);
        float dz;
        const uint4 packed = sb_packed_t.Load(int3(q, 0));
        const ShareSums v = share_unpack(packed, dz);
        const float rel = log2(max(dz, 1e-9)) - l0;
        float g = exp(-float(k * k) / 32.0 - rel * rel * 25.0) * share_kind_wf(own0, share_own(packed));
        if ((flags & 4096) && abs(k) > 0) {
            float dm;
            share_unpack(sb_packed_t.Load(int3(clamp(int2(id.xy) + int2((int(groups_x) * k) / 2, 0), int2(0, 0), int2(cells) - 1), 0)), dm);
            g *= share_path_w(log2(max(dm, 1e-9)), l0, log2(max(dz, 1e-9)));
        }
        sum.sI += g * v.sI; sum.II += g * v.II; sum.IX += g * v.IX; sum.sX += g * v.sX; sum.XX += g * v.XX;
        sum.sT += g * v.sT; sum.TT += g * v.TT;
        wsum += g;
    }
    sum = share_scaled(sum, 1.0 / wsum);
    sb_acc_u[id.xy] = float4(sum.sI, sum.II, sum.IX, own0 ? -d0 : d0);  // (w: the cell's depth and kind, for the pass down)
    sb_acc2_u[id.xy] = float4(sum.sX, sum.XX, sum.sT, sum.TT);
}
// (a cell's depth and kind in one: the depth, negative where it is not scenery - share_own)
bool share_own_w(float w) { return (asuint(w) >> 31) != 0; }
Texture2D<float4> sf_acc_t : register(t0);
Texture2D<float4> sf_acc2_t : register(t2);
RWByteAddressBuffer sf_bins_u : register(u0);
RWTexture2D<float4> sf_half_u : register(u1);   // (per cell: held for the input's turn, for the rest's, for the movement; its depth)
RWTexture2D<unorm float4> sf_share_u : register(u1);  // (cs_share_up: the shares at render resolution)
float2 share_band(float d) {
    const float x = (log2(max(d, 1e-9)) + 12.0) * 2.0 - 0.5;  // (band centres at b + 0.5)
    if (x < -0.5) return float2(1, 1);
    const int b0 = clamp(int(floor(x)), 0, kShareBins - 1), b1 = min(b0 + 1, kShareBins - 1);
    const float2 v0 = float2(asfloat(sf_bins_u.Load((240 + uint(b0)) * 4)), asfloat(sf_bins_u.Load((264 + uint(b0)) * 4)));
    const float2 v1 = float2(asfloat(sf_bins_u.Load((240 + uint(b1)) * 4)), asfloat(sf_bins_u.Load((264 + uint(b1)) * 4)));
    return lerp(v0, v1, saturate(x - floor(x)));
}
float share_kept(float r) { return saturate(min(2.0 * (r - 0.1), max(r, 2.0 * r - 0.6))); }
[numthreads(8, 8, 1)] void cs_share_final(uint3 id : SV_DispatchThreadID) {
    const uint2 cells = share_cells();
    if (any(id.xy >= cells)) return;
    const float w0 = sf_acc_t.Load(int3(id.xy, 0)).w, d0 = abs(w0);
    const bool own0 = share_own_w(w0);
    const float l0 = log2(max(d0, 1e-9));
    float4 sum = 0, sum2 = 0;
    float wsum = 0, w_at = 0, w_char = 0;
    [unroll] for (int k = -8; k <= 8; ++k) {
        const int2 q = clamp(int2(id.xy) + int2(0, int(groups_x)) * k, int2(0, 0), int2(cells) - 1);
        const float4 t = sf_acc_t.Load(int3(q, 0));
        const float rel = log2(max(abs(t.w), 1e-9)) - l0;
        float g_at = exp(-float(k * k) / 32.0 - rel * rel * 25.0);  // (at its distance, any kind)
        if ((flags & 4096) && abs(k) > 0)
            g_at *= share_path_w(log2(max(abs(sf_acc_t.Load(int3(clamp(int2(id.xy) + int2(0, (int(groups_x) * k) / 2), int2(0, 0), int2(cells) - 1), 0)).w), 1e-9)),
                                 l0, log2(max(abs(t.w), 1e-9)));
        w_at += g_at;
        w_char += share_own_w(t.w) ? g_at : 0.0;
        const float g = g_at * share_kind_wf(own0, share_own_w(t.w));
        sum += g * t;
        sum2 += g * sf_acc2_t.Load(int3(q, 0));
        wsum += g;
    }
    ShareSums a;
    a.sI = sum.x / wsum; a.II = sum.y / wsum; a.IX = sum.z / wsum; a.sX = sum2.x / wsum; a.XX = sum2.y / wsum;
    a.sT = sum2.z / wsum; a.TT = sum2.w / wsum;
    const float2 spot = share_solve(a, kSharePrior, (flags & 32) != 0);
    float2 band = share_band(d0);
    if (!(flags & 32)) band.y = band.x;
    // (two shares: the rest's also held where its own says so - a car's interior follows the mouse-look, its band's 1, but
    // not the steering: held by the input's alone, the rest's took its band's 1 too and the steering moved the interior. Held
    // by its own alone, a character - frames without input rare, the rest's share near the prior's 1 - followed 0.3 of the
    // rest and of the movement, RE2: so held where either holds it)
    // (in between, what the spot measured: under 0.1 of its band's share none - carried, the prior's pull leaves a carried
    // thing a little over 0; from 0.2 to 0.6 its own share; over 0.8 its band's - the scenery, its own measurement only
    // ripples; no steeper than twice the measured anywhere. A ramp from 0 at 0.15 to the band at 0.45 stretched what one
    // thing measures across itself - a gun's sway, 0.2 here and 0.35 there - into 0.07 against 0.74 of the turn, and a
    // firmer cut between 0.35 and 0.5 put RE2's Claire on the edge: carried above the waist, the floor's below. Against the
    // real previous frame, replayed: Stalker 2's rifle 0.041 -> 0.035, Cyberpunk 2077's car 0.022 -> 0.020)
    // (flag 256: a character - what the analysis finds attached or moving on its own, or a cell mostly among such at its
    // distance - carried as one, none of the turn: measured spot by spot it came out in patches, 0 here and 0.3 there, and
    // the patches split apart whenever the camera turned. What it does beyond being carried - legs that go with the floor,
    // a gun's sway - is its own motion, carried on smoothly (cs_share_resid))
    const bool character = (flags & 256) && (own0 || w_char > 0.6 * w_at);
    const float kept = character ? 0.0 : share_kept(spot.x / max(band.x, 0.05));
    const float kept_rest = character ? 0.0 : (flags & 32) ? min(kept, share_kept(spot.y / max(band.y, 0.05))) : kept;
    sf_half_u[id.xy] = float4(kept, kept_rest, smoothstep(0.15, 0.45, share_moved(a)), w0);
}
// ...at render resolution: each pixel from the four cells around it, by their distance against its own (as the spread; none
// at its distance - a thin thing between cells: the nearest in distance), the bands by its own distance.
Texture2D<float4> su_half_t : register(t0);
Texture2D<float4> su_object_t : register(t3);  // (this frame's analysis: w the pixel's kind, as the cells')
Texture2D<float> su_att_t : register(t4);      // (flag 8192: how much of the last frames each pixel was attached - cs_att_hist)
// How much of the last frames each render pixel was found attached to the camera (flag 1 set: none before - start over): a
// running average, a fifth of each new frame. The attached rule (cs_share_up, flag 1024) by this frame's analysis alone
// flipped with it: at a turn's start RE Requiem's Leon was attached on ~230k px, then 5k, then 227k again within a few
// frames, and his share jumped between 0 and what it measured from one frame to the next - his edges flickered, lines on
// him (seq_1 at stride 1: character edge flicker at turn starts +10% over e89f586, +1% with the rule off). Averaged, a
// frame's flip moves him a little.
RWTexture2D<float> ah_u : register(u0);
[numthreads(8, 8, 1)] void cs_att_hist(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= rect.zw)) return;
    const int2 pr = int2(rect.xy + id.xy);
    const float now = su_object_t.Load(int3(pr, 0)).w > 1.5 ? 1.0 : 0.0;
    ah_u[pr] = (flags & 1) ? now : lerp(ah_u[pr], now, 0.2);
}
[numthreads(8, 8, 1)] void cs_share_up(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= rect.zw)) return;
    const int2 pr = int2(rect.xy + id.xy);
    const float d0 = (flags & 16) ? sb_depth_t.Load(int3(pr, 0)) : 1.0 - sb_depth_t.Load(int3(pr, 0));  // (nearness - see cs_analyze)
    const float l0 = log2(max(d0, 1e-9));
    const bool own0 = su_object_t.Load(int3(pr, 0)).w > 0.5;
    const uint2 cells = share_cells();
    const float2 u = clamp(float2(id.xy) * 0.5, float2(0, 0), float2(cells) - 1.001);
    const int2 i = int2(floor(u));
    const float2 f = u - floor(u);
    float3 kept = 0, nearest = 0;
    float wsum = 0, best = 1e9;
    [unroll] for (int k = 0; k < 4; ++k) {
        const int2 o = int2(k & 1, k >> 1);
        const float4 v = su_half_t.Load(int3(min(i + o, int2(cells) - 1), 0));
        const float rel = abs(log2(max(abs(v.w), 1e-9)) - l0);
        const float g = (o.x ? f.x : 1.0 - f.x) * (o.y ? f.y : 1.0 - f.y) * exp(-rel * rel * 25.0) * share_kind_wf(own0, share_own_w(v.w));
        kept += g * v.xyz; wsum += g;
        if (rel < best) { best = rel; nearest = v.xyz; }
    }
    // (none of the four at its distance: the nearest in distance of the 4 x 4 cells around - the cell of its own surface one
    // further along. Of the four alone, a gauntlet's corner pixel at its diagonal edge, every cell around it the floor's, took
    // the floor's share - 0.65 of the camera's motion at a hand's length from it, 9,962 px walking backwards, the floor dragged
    // after it: specks, DOOM seq_3 f110)
    // (...and none of those at its distance either - as the four's weights have it - no share measured on its own surface at
    // all: what this pixel's own analysis finds decides. Attached, it is carried - none of the turn, as the attached rule below:
    // a one pixel row of a gauntlet coming in at the screen's foot, no cell on it, took the floor's "all of its band" - all of
    // the camera's motion at a hand's length, 2,400 px walking backwards - DOOM seq_2 f80)
    if (wsum <= 1e-3) {
        [unroll] for (int k = 0; k < 16; ++k) {
            const int2 o = int2(k & 3, k >> 2) - 1;
            const float4 v = su_half_t.Load(int3(clamp(i + o, int2(0, 0), int2(cells) - 1), 0));
            const float rel = abs(log2(max(abs(v.w), 1e-9)) - l0);
            if (rel < best) { best = rel; nearest = v.xyz; }
        }
        if (exp(-best * best * 25.0) <= 1e-3 && su_object_t.Load(int3(pr, 0)).w > 1.5) nearest.xy = 0;
    }
    kept = wsum > 1e-3 ? kept / wsum : nearest;
    // (flag 1024: what this frame's analysis finds attached to the camera - it went where the camera took it - and its spot
    // measured following less than the scenery at its distance (kept under 0.75) follows none of the turn: one body carried as
    // one. Measured spot by spot, RE Requiem's Leon over the
    // shoulder came out 0.07 of the turn on his shoulder and back, about half the scenery's at his distance along his sleeve -
    // carried there by the mask's cut no longer - and nothing on the gun: the sleeve slid off the held gun and the scenery
    // showed through the crack, the sleeve went into the background memory as scenery. Not what moves on its own - a person
    // walking past turns with the world. The measured share has the last word: the analysis' attached alone took in the floor
    // around an orbited character - just past its near-camera distance, up to a third of the screen in the synthetic orbit -
    // and held it, scenery +6%; the floor follows its band's share, kept near 1. Only with the game's motion vectors: with
    // XPAR's own estimate the character's false edges grew by 5-9%, synthetic)
    // (flag 262144 - set_share_scenery: what the analysis finds scenery, and neither attached nor moving now or in the last
    // frames (cs_att_hist), follows whatever was learned at the spot: a share left over on a flat wall - 0.2-0.4 next to 1 where
    // the rifle had just wiped it, RE Requiem seq_2 - moved the two sides apart and opened a strip at each step, filled from
    // the memory: the streaks)
    if ((flags & 262144) && !own0 && su_att_t.Load(int3(pr, 0)) < 0.5) kept = float3(1, 1, 1);
    if ((flags & 1024) && kept.x < 0.3) {
        if (flags & 8192) kept.xy *= 1.0 - su_att_t.Load(int3(pr, 0));  // (by how much of the last frames it was attached - cs_att_hist)
        else if (su_object_t.Load(int3(pr, 0)).w > 1.5) kept.xy = 0;
    }
    float2 band = share_band(d0);
    if (!(flags & 32)) band.y = band.x;
    const float2 turned = band * kept.xy;
    // (the movement moves a spot by the turn's share - the input's, or the rest's with two shares - as before, at most: its
    // own share only ever lowers it, where walking or driving showed it does not follow)
    const float moved = (flags & 4) ? turned.y : min(turned.y, kept.z);
    // (w: the pixel's nearness, 32 steps per doubling of the distance as ow_near, halved - for the outline - plus 0.5 where
    // it follows under half of its band's share: carried by the camera, not scenery that follows little because the camera
    // orbits - see cs_mask)
    // (flag 64, with the warp turning around a measured orbit: carried also where the analysis finds it attached to the
    // camera - its share stays as measured. Under the orbit the character the camera circles measures the scenery's share:
    // its whole motion is near none, there is nothing to tell it by - and marked nowhere, none of what keeps characters out
    // of the scenery acted on it: the background memory took it in, and the area behind it a turn uncovers was filled with
    // a dark copy of its silhouette, its edge drawn round it, sliding with the scenery - Enshrouded seq_2, its outline
    // floating off it. With ow_beside_carried, replayed: false edges -3.6..-5.1%, error -0.6..-0.7%, the edge gone)
    const bool by_kind = (flags & 64) && ((flags & 8192) ? su_att_t.Load(int3(pr, 0)) >= 0.5 : su_object_t.Load(int3(pr, 0)).w > 1.5);
    const float x = d0;
    sf_share_u[pr] = float4(turned, moved, 0.5 * saturate((log2(max(x, 1e-12)) + 30.0) / 32.0) + (kept.x < 0.5 || by_kind ? 0.5 : 0.0));
}
// ...and holes in it (cs_hold_fill): a spot not held, enclosed by held pixels at its own distance (within 15%) in at least
// 7 of 8 directions within 3% of the screen height (the frame's edge counts, a character cut off by it), before anything
// nearer or farther comes in the way, is part of what is held. Flat skin or cloth XPAR's own motion estimate cannot
// follow (RE2) left the character full of small holes that warped with the scenery: it fell apart into specks. The
// floor at its feet or a wall beside it touch it on one side only; what is seen between an arm and the body is farther.
// Into a kind texture (u0, 2 held), back into the analysis by cs_obj_join_final. rect.x: the step (render px), rect.y the
// steps.
static const int2 kHoldDirs[8] = {int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1), int2(1, 1), int2(1, -1), int2(-1, 1), int2(-1, -1)};
[numthreads(8, 8, 1)] void cs_hold_fill(uint3 id : SV_DispatchThreadID) {
    // (one thread per 2x2 block - holes are blobs, not single pixels: a quarter of the walks; the block's pixels at its
    // first one's distance are filled with it)
    const int2 b = int2(id.xy) * 2;
    if (any(b >= int2(grid))) return;
    const float4 o = oj_object_t.Load(int3(b, 0));
    const float w0 = view_w(oj_depth_t.Load(int3(b, 0)));
    bool fill = false;
    if (w0 > 0) {
        const int step = max(1, int(rect.x)), steps = int(rect.y);
        uint enclosed = 0, open = 0;
        [loop] for (uint i = 0; i < 8 && open < 2; ++i) {  // (two open directions: not enclosed - most spots stop here)
            const int2 dir = kHoldDirs[i];
            bool hit = false;
            [loop] for (int n = 1; n <= steps; ++n) {
                const int2 q = b + dir * (n * step);
                if (any(q < 0) || any(q >= int2(grid))) { hit = true; break; }
                const float wq = view_w(oj_depth_t.Load(int3(q, 0)));
                if (wq <= 0 || abs(wq - w0) > 0.15 * w0) break;
                if (oj_object_t.Load(int3(q, 0)).w > 1.5) { hit = true; break; }
            }
            if (hit) ++enclosed; else ++open;
        }
        fill = enclosed >= 7;
    }
    [unroll] for (int k = 0; k < 4; ++k) {
        const int2 p = b + int2(k & 1, k >> 1);
        if (any(p >= int2(grid))) continue;
        float kind = oj_object_t.Load(int3(p, 0)).w;
        if (fill && kind < 1.5) {
            const float wp = view_w(oj_depth_t.Load(int3(p, 0)));
            if (wp > 0 && abs(wp - w0) <= 0.15 * w0) kind = 2.0;
        }
        oj_kind_u[p] = kind;
    }
}
// Growing what is held along depth (hold_characters), only where XPAR's own motion estimate is not trusted - where the
// motion cannot tell (dark hair, a black gun stock: RE2 has no motion vectors): held spreads, one cell of half the
// render grid per pass, into such spots whose distance continues from a held neighbour's (within 15%: the same object -
// what is seen behind it is farther), never into the floor (it gets nearer evenly down the screen: the ground under the
// feet). As many passes as a tenth of the held area's size (rect.x passes; the area counted here, read back a few frames
// later). Games with motion vectors never come here: every pixel's motion is known.
// Cells of 2 * groups_x render px (out_size; groups_x 1: the half grid): x 1 held, 0 not held where the estimate is not
// trusted somewhere in the cell (growable), -1 not held and trusted; y depth (of the cell's held pixel if any, else its
// nearest). Not grown from the HUD (flag 32, t1: the last no-warp mask, 1 on the HUD): it is held too, but its depth is
// the scenery's behind it - grown from, it spread over the grass (Dark Souls).
Texture2D<float> og_mask_t : register(t1);
Texture2D<float4> og_object_t : register(t0);
Texture2D<float> og_depth_t : register(t2);
Texture2D<float4> og_flow_t : register(t4);
Texture2D<float2> og_half_t : register(t5);
RWTexture2D<float2> og_half_u : register(u0);
RWByteAddressBuffer og_count_u : register(u1);
groupshared uint og_n;
[numthreads(8, 8, 1)] void cs_grow_init(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex) {
    if (gi == 0) og_n = 0;
    GroupMemoryBarrierWithGroupSync();
    if (all(id.xy < out_size)) {
        const uint f = max(groups_x, 1u), s = 2 * f;
        float held = 0, d_held = 0, d_near = (flags & 16) ? 0.0 : 1.0;
        uint n_held = 0;
        [loop] for (uint k = 0; k < s * s; ++k) {
            const int2 p = min(int2(id.xy * s + uint2(k % s, k / s)), int2(grid) - 1);
            const float d = og_depth_t.Load(int3(p, 0));
            d_near = (flags & 16) ? max(d_near, d) : min(d_near, d);
            bool hud = false;
            if (flags & 32) {
                uint mw, mh;
                og_mask_t.GetDimensions(mw, mh);
                hud = og_mask_t.Load(int3(min(uint2((float2(p) + 0.5) * float2(mw, mh) / float2(grid)), uint2(mw, mh) - 1), 0)) > 0.9;
            }
            if (!hud && og_object_t.Load(int3(p, 0)).w > 1.5) { ++n_held; d_held = d; }
        }
        // (a seed: most of the cell held - a character's held parts come in patches; single blades of grass held next to
        // it, grown from, came out as blobs of held grass)
        held = 4 * n_held >= 3 * s * s ? 1.0 : 0.0;
        bool open = false;
        const int2 half_last = max(int2(grid) / 2, int2(1, 1)) - 1;
        [loop] for (uint j = 0; j < f * f && !open; ++j)
            open = og_flow_t.Load(int3(min(int2(id.xy * f + uint2(j % f, j / f)), half_last), 0)).z < 0.5;
        og_half_u[id.xy] = float2(held > 0 ? 1.0 : open ? 0.0 : -1.0, held > 0 ? d_held : d_near);
        if (held > 0 && f == 1) { uint ignored; InterlockedAdd(og_n, 1, ignored); }
    }
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0 && og_n) { uint ignored; og_count_u.InterlockedAdd(0, og_n, ignored); }
}
[numthreads(1, 1, 1)] void cs_grow_clear(uint3 id : SV_DispatchThreadID) { og_count_u.Store(0, 0); }
// (floor: the depth value grows down the screen, evenly - as floor_at, on the half grid)
bool grow_floor(int2 p) {
    const int k = max(1, int(round(float(out_size.y) / 190.0)));
    const int2 hi = int2(out_size) - 1;
    const float a = og_half_t.Load(int3(clamp(p - int2(0, k), int2(0, 0), hi), 0)).y;
    const float c = og_half_t.Load(int3(p, 0)).y;
    const float b = og_half_t.Load(int3(clamp(p + int2(0, k), int2(0, 0), hi), 0)).y;
    const float slope = (b - a) / float(2 * k) * float(out_size.y);
    return (flags & 16) && slope > 0 && slope > 0.6 * max(c, 1e-6) && abs(b - 2 * c + a) < 0.25 * abs(b - a);
}
[numthreads(8, 8, 1)] void cs_grow(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= out_size)) return;
    float2 v = og_half_t.Load(int3(id.xy, 0));
    if (abs(v.x) < 0.5) {
        const float w = view_w(v.y);
        if (w > 0 && !grow_floor(int2(id.xy))) {
            [unroll] for (int k = 0; k < 8; ++k) {
                const int2 q = clamp(int2(id.xy) + kHoldDirs[k], int2(0, 0), int2(out_size) - 1);
                const float2 n = og_half_t.Load(int3(q, 0));
                if (n.x > 0.5 && abs(view_w(n.y) - w) <= 0.15 * w) v.x = 1;
            }
        }
    }
    og_half_u[id.xy] = v;
}
// Back into the analysis: a pixel of a grown cell at its distance (within 15%), where the motion is not trusted.
RWTexture2D<float4> og_object_u : register(u0);
[numthreads(8, 8, 1)] void cs_grow_final(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= grid)) return;
    float4 o = og_object_u[id.xy];
    if (o.w > 1.5) return;
    const int2 h = min(int2(id.xy) / int(2 * max(groups_x, 1u)), int2(out_size) - 1);
    const float2 v = og_half_t.Load(int3(h, 0));
    if (v.x < 0.5 || og_flow_t.Load(int3(min(int2(id.xy) / 2, max(int2(grid) / 2, int2(1, 1)) - 1), 0)).z >= 0.5) return;
    const float w = view_w(og_depth_t.Load(int3(id.xy, 0))), wc = view_w(v.y);
    if (w > 0 && wc > 0 && abs(w - wc) <= 0.15 * wc) { o.w = 2.0; og_object_u[id.xy] = o; }
}
RWTexture2D<float4> oj_object_u : register(u0);
[numthreads(8, 8, 1)] void cs_obj_join_final(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= grid)) return;
    float4 o = oj_object_u[id.xy];
    if (o.w < 1.5 && oj_kind_t.Load(int3(id.xy, 0)) > 1.5) { o.w = 2.0; oj_object_u[id.xy] = o; }
}

// The viewmodel mask as the character source (Renderer::viewmodel_character, after cs_analyze - before anything reads the
// analysis): each rendered pixel whose depth lies in the first-person depth range, alpha .. threshold (SlotMeta::fp_depth), is
// attached (w 2) - the weapon and hands by their exact depth slice, not as the motion makes them out; one the analysis found
// attached near the camera (closer than 64x the near plane - its rule for a first-person weapon) outside the range is not: the
// scenery beside the gun (moving, w 1, if its own motion is past the analysis' limit; else 0). Further out - a third-person
// character, the turn's orbit centre - the analysis stands. vc_depth_t: the depth; vc_object_u: kPObject (see cs_analyze).
Texture2D<float> vc_depth_t : register(t0);
RWTexture2D<float4> vc_object_u : register(u0);
[numthreads(8, 8, 1)] void cs_vm_character(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= rect.zw)) return;
    const int2 p = int2(rect.xy) + int2(id.xy);
    const float d = vc_depth_t.Load(int3(p, 0));
    const float n = (flags & 16) ? d : 1.0 - d;
    float4 o = vc_object_u[p];
    if (d >= alpha && d <= threshold) {
        if (o.w > 1.5) return;  // (attached already)
        o = float4(o.xy, n, 2);
    } else {
        if (o.w < 1.5 || n <= 1.0 / 64.0) return;
        // (cs_analyze's limit: the camera's motion here, its error growing with its speed)
        const float2 uv = (float2(id.xy) + 0.5) / float2(rect.zw);
        const float4 prev = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, d, 1), clip_to_prev);
        const float2 cam_px = prev.w > 0 ? (float2(prev.x / prev.w * 0.5 + 0.5, 0.5 - prev.y / prev.w * 0.5) - uv) * float2(rect.zw) : float2(0, 0);
        const float limit = max(1.0, 0.15 * length(cam_px));
        o.w = (flags & 1) && dot(o.xy, o.xy) > limit * limit ? 1 : 0;
    }
    vc_object_u[p] = o;
}

// HUD score (output resolution). Evidence for "overlay" is a pixel that stays the same at the same
// screen position while the camera moved the scene under it: either the same colour (opaque HUD) or the
// same edge (semi-transparent HUD, whose colour follows the scene but whose outline and text do not).
// A pixel that clearly changed in both colour and edge loses half its score. Pixels in the first-person
// weapon's depth range never count: the weapon is masked per frame from motion vectors instead, so it
// cannot linger in this slower map.
Texture2D<float4> hud_current_t : register(t0);
Texture2D<float4> hud_previous_t : register(t1);
Texture2D<float> hud_depth_t : register(t2);
Texture2D<float4> hud_object_t : register(t3);  // per-pixel analysis: w > 1.5 = attached to the camera
RWTexture2D<float> hud_score_u : register(u0);
float luma(Texture2D<float4> t, int2 p) {
    return dot(seen(t.Load(int3(clamp(p, int2(0, 0), int2(out_size) - 1), 0)).rgb), float3(0.299, 0.587, 0.114));
}
float2 edge(Texture2D<float4> t, int2 p) {  // Sobel luminance gradient
    const float a = luma(t, p + int2(-1, -1)), b = luma(t, p + int2(0, -1)), c = luma(t, p + int2(1, -1));
    const float d = luma(t, p + int2(-1, 0)), f = luma(t, p + int2(1, 0));
    const float g = luma(t, p + int2(-1, 1)), h = luma(t, p + int2(0, 1)), i = luma(t, p + int2(1, 1));
    return float2((c + 2 * f + i) - (a + 2 * d + g), (g + 2 * h + i) - (a + 2 * b + c)) * 0.25;
}
RWByteAddressBuffer hud_counts_u : register(u1);  // [0] evidence pixels, [4] changed pixels (this frame)
// The frame guard: at most this share of the telling pixels looking unchanged (see hud_update; kHudRepeatShareCpu the same)
static const float kHudRepeatShare = 0.85;
// 0: nothing to learn; 1: evidence for HUD (weight); 2: clearly changed where motion would show it;
// 3: first-person weapon range; 4: clearly changed elsewhere.
uint hud_classify(uint2 id, out float weight) {
    weight = 0;
    const float2 uv = (float2(id) + 0.5) / float2(out_size);
    const int2 pr = int2(rect.xy) + int2(min(uint2(uv * float2(rect.zw)), rect.zw - 1));
    const float depth = hud_depth_t.Load(int3(pr, 0));
    // The first-person weapon never enters the HUD map. Exactly the pixels the motion vectors flag as
    // attached to the camera this frame; before the motion-vector scale is known, everything in the
    // weapon's depth range (which in some games reaches metres - a crosshair over a near wall would be
    // missed, so only as a fallback).
    // Nor anything the motion vectors say moves on its own (w 1): a third-person character stays put on the screen as the
    // camera turns around her, as a HUD does, but her motion vectors say she moved with the camera - the HUD's are the
    // scenery's under it. Counted as changed (kind 4: the score halves, the frame's counts untouched): what she gathered on
    // frames the analysis did not tell her apart goes again (RE2: speckles of HUD over Claire until the game's HUD point was
    // learned; as no evidence, 24% of the score left over a clip sat on her).
    if (flags & 32) { const float kind = hud_object_t.Load(int3(pr, 0)).w; if (kind > 1.5) return 3; if (kind > 0.5) return 4; }
    else if ((flags & 16) && depth > 1.0 / 64.0) return 3;
    const int2 p = int2(id);
    const float3 delta = abs(seen(hud_current_t.Load(int3(p, 0)).rgb) - seen(hud_previous_t.Load(int3(p, 0)).rgb));
    const float change = max(delta.r, max(delta.g, delta.b));
    const bool same_colour = change < 0.03;
    const float4 pv = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, depth, 1), clip_to_prev);
    const float2 cam_px = pv.w > 0 ? (float2(pv.x / pv.w * 0.5 + 0.5, 0.5 - pv.y / pv.w * 0.5) - uv) * float2(out_size) : float2(0, 0);
    const float moved = length(cam_px);
    // (the edges - 8 loads each - only where the answer needs them: the camera moving under 3 px here nothing is telling, and
    // short of a clear change - not over 0.06 - the answer is 0 whatever the edges are; the colour the same, the previous
    // frame's edge is never asked for. The same answers as with both read first - FW_HUD_EDGES_FIRST, development: so)
    const bool far_enough = moved >= 3.0;
    [branch] if (!far_enough && !(change > 0.06) && !(flags & 4194304)) return 0;
    const float2 ec = edge(hud_current_t, p);
    const float lc = length(ec);
    bool same_edge = false;
    [branch] if (!same_colour || (flags & 4194304)) {
        const float2 ep = edge(hud_previous_t, p);
        const float lp = length(ep);
        same_edge = lc > 0.05 && lp > 0.05 && dot(ec, ep) > 0.9 * lc * lp && lc < 2.0 * lp && lp < 2.0 * lc;
    }
    // Only detail ALONG the camera motion (>= 3 px here) can show whether a pixel moved: flat areas and
    // edges parallel to the motion (a rooftop during a horizontal pan) look the same either way.
    const bool telling = far_enough && abs(dot(ec, cam_px / max(moved, 1e-6))) >= 0.05;
    if (!same_colour && !same_edge) return change > 0.06 ? (telling ? 2u : 4u) : 0u;
    if (!telling) return 0;
    // If moving scenery explains the pixel just as well (it matches where the scene came from), it is no
    // evidence: repeating detail (windows, railings, tiles) can land on an identical copy of itself.
    const int2 q = clamp(int2(round(float2(p) + cam_px)), int2(0, 0), int2(out_size) - 1);
    const float3 scenery = abs(seen(hud_current_t.Load(int3(p, 0)).rgb) - seen(hud_previous_t.Load(int3(q, 0)).rgb));
    if (max(scenery.r, max(scenery.g, scenery.b)) < 0.03) return 0;
    const float2 eq = edge(hud_previous_t, q);
    const float lq = length(eq);
    if (lc > 0.05 && lq > 0.05 && dot(ec, eq) > 0.9 * lc * lq && lc < 2.0 * lq && lq < 2.0 * lc) return 0;
    // Stronger evidence for a bigger camera move, but never enough in one frame to reach the mask
    // threshold (0.6): a single repeated or glitched game frame cannot mask scenery.
    weight = min(0.45, 0.1 + 0.6 * saturate(moved / 12.0));
    return 1;
}
[numthreads(1, 1, 1)] void cs_clear_counts(uint3 id : SV_DispatchThreadID) { hud_counts_u.Store2(0, uint2(0, 0)); }
// The classification of each pixel, made once (cs_hud_count) for the passes after it: kind, weight - in one uint, exactly:
// kind 1 (the only one with a weight, 0.1-0.45) as the weight's bits; any other kind as the top bit and the kind, weight 0.
// (32 bits per pixel instead of 64: 32 MB less at 4K)
RWTexture2D<uint> hud_kind_u : register(u0);  // (cs_hud_count)
Texture2D<uint> hud_kind_t : register(t5);     // (cs_hud, cs_hud_world)
uint hud_kind_pack(uint kind, float weight) { return kind == 1 ? asuint(weight) : (0x80000000u | kind); }
uint hud_kind_of(uint2 id, out float weight) {
    const uint v = hud_kind_t.Load(int3(id, 0));
    if (v == 0 || (v & 0x80000000u)) { weight = 0; return v & 0xFFu; }  // (0: never written - kind 0, as the float pair read)
    weight = asfloat(v);
    return 1;
}
// (flags 256: the camera check's maps at half the size - one pixel of each 2x2 classified, see build_no_warp_mask)
// (flag 1024 - the learned detection alone, set_hud_sparse: progressive - each 8x8 output px tile (a group) as dense as what it
// holds needs. A tile holding learned HUD (marked: any score above 0 when cs_hud last left it): every pixel, every frame, as
// before - the element's whole outline found, what is learned fading as it did. A tile beside one (any of its 8 neighbours
// marked): one pixel of each 2x2 a frame, turning (each pixel every 4th frame). Elsewhere one of each 4x4 (every 16th frame).
// A sample finding evidence gives the tile a score - all of it next frame, its neighbours the middle density: coarse
// everywhere, fine where the HUD is. Decided once a tile, by one thread: a pixel left out this frame is not read or written
// at all, here or in cs_hud (deciding it per pixel - each reading the score - saved nothing: the visit itself was the cost,
// EDF6 seq_1). Each sample counted for the pixels it stands for (4, 16) in the whole frame's guard (see cs_hud). In the counts
// buffer after the counts: the marks (a bit a tile, cs_hud writes them) and the levels (2 bits a tile, this pass writes them
// for cs_hud). alpha: the turn, 0-15. Flag 2048, development (FW_HUD_SPARSE_ALL): every tile at the sparsest)
static const uint kHudTileHalf = 81920;  // (bytes of marks: 655,360 tiles - 8K; the levels after them, twice that)
// (a group per 4x4 tiles - 32x32 output px - in this mode: the tiles' visited pixels listed and taken by the group's 64
// threads in turn. A group per tile left 60 of 64 threads idle in a sparse tile, and a wave costs what its busiest thread does:
// every tile at the sparsest saved 10-15%, EDF6 seq_1 - the visit cost per wave, not per pixel)
groupshared uint hp_level[16];
groupshared uint hp_start[17];
bool hud_tile_marked(int2 t, uint2 tiles) {
    if (any(t < 0) || any(t >= int2(tiles))) return false;
    const uint i = uint(t.y) * tiles.x + uint(t.x);
    return ((hud_counts_u.Load(16 + (i >> 5) * 4) >> (i & 31u)) & 1u) != 0;
}
uint hud_level_of(uint2 tile, uint2 tiles) {
    const uint i = tile.y * tiles.x + tile.x;
    return (hud_counts_u.Load(16 + kHudTileHalf + (i >> 4) * 4) >> ((i & 15u) * 2)) & 3u;
}
// (the pixels a level visits in its tile this frame: every one; one of each 2x2, turning - each every 4th frame; one of each
// 4x4 - every 16th. alpha: the turn, 0-15)
uint hud_level_count(uint level) { return level == 0 ? 64u : level == 1 ? 16u : level == 2 ? 4u : 0u; }
uint2 hud_level_px(uint r, uint level) {
    const uint step = level == 0 ? 1u : level == 1 ? 2u : 4u, per = 8u / step, turn = uint(alpha + 0.5);
    const uint2 o = level == 0 ? uint2(0, 0) : level == 1 ? uint2(turn & 1u, (turn >> 1) & 1u) : uint2(turn & 3u, (turn >> 2) & 3u);
    return uint2(r % per, r / per) * step + o;
}
// (the group's 16 tiles listed: hp_level - 3 for a tile off the picture - and hp_start, where each one's pixels begin)
void hud_list_tiles(uint gi) {
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0) {
        uint total = 0;
        [unroll] for (uint k = 0; k < 16; ++k) { hp_start[k] = total; total += hud_level_count(hp_level[k]); }
        hp_start[16] = total;
    }
    GroupMemoryBarrierWithGroupSync();
}
// (the j-th listed pixel: its tile in the group, k, and its place)
uint2 hud_listed_px(uint3 gid, uint j, out uint k) {
    k = 0;
    [loop] while (k < 15 && j >= hp_start[k + 1]) ++k;
    return (gid.xy * 4 + uint2(k & 3u, k >> 2)) * 8 + hud_level_px(j - hp_start[k], hp_level[k]);
}
void hud_count_px(uint2 p, uint2 at, uint n) {
    float weight;
    const uint kind = hud_classify(p, weight);
    hud_kind_u[at] = hud_kind_pack(kind, weight);
    uint ignored;
    if (kind == 1) hud_counts_u.InterlockedAdd(0, n, ignored);
    else if (kind == 2) hud_counts_u.InterlockedAdd(4, n, ignored);
}
[numthreads(8, 8, 1)] void cs_hud_count(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
    if (!(flags & 1024)) {
        const uint2 p = id.xy * ((flags & 256) ? 2u : 1u);
        if (all(p < out_size) && (flags & 2)) hud_count_px(p, id.xy, 1);
        return;
    }
    const uint2 tiles = (out_size + 7) / 8;
    if (gi < 16) {
        const uint2 t = gid.xy * 4 + uint2(gi & 3u, gi >> 2);
        uint level = 3;
        if (all(t < tiles) && (flags & 2)) {
            level = 2;
            if (flags & 4096) level = 0;  // (the marks not known - another HUD source wrote the score since: every tile dense, once)
            else if (!(flags & 2048)) {
                if (hud_tile_marked(int2(t), tiles)) level = 0;
                else {
                    [unroll] for (int k = 0; k < 9; ++k)
                        if (k != 4 && hud_tile_marked(int2(t) + int2(k % 3 - 1, k / 3 - 1), tiles)) level = 1;
                }
            }
            const uint i = t.y * tiles.x + t.x, w = 16 + kHudTileHalf + (i >> 4) * 4, sh = (i & 15u) * 2;
            hud_counts_u.InterlockedAnd(w, ~(3u << sh));
            hud_counts_u.InterlockedOr(w, level << sh);
        }
        hp_level[gi] = level;
    }
    hud_list_tiles(gi);
    [loop] for (uint j = gi; j < hp_start[16]; j += 64) {
        uint k;
        const uint2 p = hud_listed_px(gid, j, k);
        if (all(p < out_size)) hud_count_px(p, p, 64u / max(hud_level_count(hp_level[k]), 1u));
    }
}
// The score after this frame (-1: left as it is).
float hud_update(uint2 id) {
    float weight;
    const uint kind = hud_kind_of(id, weight);
    if (kind == 3) { hud_score_u[id] = 0; return 0.0; }
    // (flag 1024, the progressive detection - see cs_hud_count: halved below 1/256 - below what any output shows - it is 0 again,
    // so that a tile once touched by stray evidence goes back to the sparse rate; halving alone never reached 0 and every tile
    // stayed dense - EDF6 seq_1)
    if (kind == 2 || kind == 4) {
        const float h = hud_score_u[id] * 0.5;
        const float v = (flags & 1024) && h < 1.0 / 256.0 ? 0.0 : h;
        hud_score_u[id] = v;
        return v;
    }
    if (kind != 1) return -1.0;
    // When nearly all telling pixels look unchanged, the frame itself is suspect (repeated image, hitch, camera data without a
    // new image): learn nothing from it. Nearly all: 0.35 held back every pan in Baldur's Gate 3 - its big, finely drawn HUD
    // over dark scenery is 0.47-0.64 of the telling pixels; repeated frames there 0.95-1.0, games that learn 0.13-0.34
    // (kHudRepeatShare, and the counts' log in Renderer::begin).
    const uint evidence = hud_counts_u.Load(0), changed = hud_counts_u.Load(4);
    if (evidence + changed < 256 || evidence > kHudRepeatShare * (evidence + changed)) return -1.0;
    const float v = lerp(hud_score_u[id], 1.0, weight);
    hud_score_u[id] = v;
    return v;
}
groupshared uint hh_has[16];
[numthreads(8, 8, 1)] void cs_hud(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
    if (!(flags & 1024)) {
        if (all(id.xy < out_size) && (flags & 2)) hud_update(id.xy);
        return;
    }
    // (progressive - see cs_hud_count: a group per 4x4 tiles, the pixels each tile's level visits; each tile marked for the next
    // frame where any score is left - a pixel not visited has none: its tile was unmarked, so all of it was 0, and nothing
    // changed it since)
    const uint2 tiles = (out_size + 7) / 8;
    if (gi < 16) {
        const uint2 t = gid.xy * 4 + uint2(gi & 3u, gi >> 2);
        hp_level[gi] = all(t < tiles) && (flags & 2) ? hud_level_of(t, tiles) : 3u;
        hh_has[gi] = 0;
    }
    hud_list_tiles(gi);
    [loop] for (uint j = gi; j < hp_start[16]; j += 64) {
        uint k;
        const uint2 p = hud_listed_px(gid, j, k);
        if (!all(p < out_size)) continue;
        float v = hud_update(p);
        if (v < 0.0) v = hud_score_u[p];
        if (v > 0.0) InterlockedOr(hh_has[k], 1u);
    }
    GroupMemoryBarrierWithGroupSync();
    if (gi < 16 && hp_level[gi] < 3) {
        const uint2 t = gid.xy * 4 + uint2(gi & 3u, gi >> 2);
        const uint i = t.y * tiles.x + t.x, bit = 1u << (i & 31u);
        if (hh_has[gi]) hud_counts_u.InterlockedOr(16 + (i >> 5) * 4, bit);
        else hud_counts_u.InterlockedAnd(16 + (i >> 5) * 4, ~bit);
    }
}
// Combined HUD detection: what the upscaler-output detector finds is HUD only where the pixel does not
// follow the world. Two things per pixel, packed in one float (world evidence in the fraction, see
// pack_world):
//  - world evidence: towards 1 where the pixel changed exactly as the camera moved the scenery under it
//    (post-processed scenery: bloom, lights, effects), towards 0 where it stayed put while the camera
//    moved (same evidence and guard as cs_hud);
//  - persistence: how far (px) the camera has moved while the detector kept finding HUD at this very
//    spot. The HUD stays where it is on screen; scenery the detector catches moves on and loses it. A
//    see-through HUD panel changes with the world behind it and can look like it follows the world, but
//    it stays found at the same spot: past 1/12 of the screen width of camera movement it is HUD whatever
//    the world evidence says. When the detector stops finding it, the persistence halves every frame.
Texture2D<float> hud_found_t : register(t4);  // the upscaler-output detector's result this frame
// ...and what it finds is HUD only where it joins HUD the learned map confirms (cs_hud's score, kept alongside in this mode):
// tiles of 8 output px - 1 holding some confirmed HUD, 0.5 holding found HUD that has stayed put (cs_hud_tiles) - the
// confirmation spreading through touching tiles of the latter (cs_hud_spread; see cs_mask). Glare, bloom, lit signs and
// foliage - drawn after the upscaler, so the upscaler-output detector takes them for HUD - never stay put on the screen
// as the camera moves, so none of them is confirmed; text, icons and gauges are, and a panel's plain inside joins the text
// in it. Stayed put: found while the camera moved past 1/12 of the screen width (the persistence, cs_hud_world) - in a
// lit facade the found tiles touch one another, and the confirmation of the crosshair ran through all of them (a fixed
// reach instead held every light within 1/30 of the screen height of it); the minimap's and a gauge's tiles have
// stayed put (93-98%), a facade's lights mostly not (18%).
Texture2D<float> tiles_learned_t : register(t0);
Texture2D<float> tiles_found_t : register(t1);
Texture2D<float> tiles_world_t : register(t2);  // (persistence and world evidence, packed: see pack_world)
RWTexture2D<unorm float> tiles_u : register(u0);
[numthreads(8, 8, 1)] void cs_hud_tiles(uint3 id : SV_DispatchThreadID) {
    const uint2 tiles = (out_size + 7) / 8;
    if (any(id.xy >= tiles)) return;
    const uint step = (flags & 256) ? 2u : 1u;  // (the learned score and the world evidence at half the size - see cs_hud_count)
    bool confirmed = false, steady = false;
    [loop] for (uint y = 0; y < 8; ++y)
        [loop] for (uint x = 0; x < 8; ++x) {
            const uint2 p = id.xy * 8 + uint2(x, y);
            if (any(p >= out_size)) continue;
            confirmed = confirmed || tiles_learned_t.Load(int3(p / step, 0)) > 0.6;
            steady = steady || (tiles_found_t.Load(int3(p, 0)) > 0.6 && floor(tiles_world_t.Load(int3(p / step, 0))) >= float(out_size.x) / 12.0);
        }
    tiles_u[id.xy] = confirmed ? 1.0 : steady ? 0.5 : 0.0;
}
// The spreading, in blocks of 16x16 tiles (32 steps: all of a block), the blocks shifted by rect.xy tiles on every other
// pass so that it crosses their borders (in place: each block reads and writes only its own tiles).
groupshared float spread_gs[16 * 16];
[numthreads(16, 16, 1)] void cs_hud_spread(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID, uint gi : SV_GroupIndex) {
    uint tw, th;
    tiles_u.GetDimensions(tw, th);
    const int2 t = int2(gid.xy * 16 + tid.xy) - int2(rect.xy);
    const bool inside = all(t >= 0) && all(t < int2(tw, th));
    spread_gs[gi] = inside ? tiles_u[t] : 0.0;
    GroupMemoryBarrierWithGroupSync();
    [loop] for (int i = 0; i < 32; ++i) {
        float v = spread_gs[gi];
        if (v > 0.25 && v < 0.75) {
            [unroll] for (int y = -1; y <= 1; ++y)
                [unroll] for (int x = -1; x <= 1; ++x) {
                    const int2 n = int2(tid.xy) + int2(x, y);
                    if (all(n >= 0) && all(n < 16) && spread_gs[n.y * 16 + n.x] > 0.75) v = 1.0;
                }
        }
        GroupMemoryBarrierWithGroupSync();
        spread_gs[gi] = v;
        GroupMemoryBarrierWithGroupSync();
    }
    if (inside) tiles_u[t] = spread_gs[gi];
}
float world_part(float v) { return frac(v); }
float persist_part(float v) { return floor(v); }
float pack_world(float persist, float world) { return floor(clamp(persist, 0.0, 4095.0)) + clamp(world, 0.0, 0.999); }
// Where the scenery at this pixel was in the previous frame (output px); z <= 0: unknown.
float3 hud_came_from(uint2 id) {
    const float2 uv = (float2(id) + 0.5) / float2(out_size);
    const int2 pr = int2(rect.xy) + int2(min(uint2(uv * float2(rect.zw)), rect.zw - 1));
    const float depth = hud_depth_t.Load(int3(pr, 0));
    const float4 pv = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, depth, 1), clip_to_prev);
    if (pv.w <= 0) return float3(0, 0, 0);
    return float3(float2(id) + (float2(pv.x / pv.w * 0.5 + 0.5, 0.5 - pv.y / pv.w * 0.5) - uv) * float2(out_size), 1);
}
bool hud_follows_world(uint2 id) {
    const float3 came = hud_came_from(id);
    if (came.z <= 0) return false;
    const float2 from = came.xy;
    if (length(from - float2(id)) < 3.0) return false;
    // The camera rarely moves whole pixels: the best of the 4 pixels around where the scenery came from.
    const float3 c = seen(hud_current_t.Load(int3(id, 0)).rgb);
    const int2 base = int2(floor(from - 0.5));
    float best = 1e9;
    [unroll] for (int i = 0; i < 4; ++i) {
        const int2 q = clamp(base + int2(i & 1, i >> 1), int2(0, 0), int2(out_size) - 1);
        const float3 d = abs(c - seen(hud_previous_t.Load(int3(q, 0)).rgb));
        best = min(best, max(d.r, max(d.g, d.b)));
    }
    return best < 0.04;
}
// The camera check's world evidence and learned score in one pass (2026-11-07; were cs_hud_world and cs_hud, each over every
// pixel): the frame's counts read as t3, the learned score written at u1. flags 256: maps at half the size (cs_hud_count), the
// upscaler-output detector's HUD taken where any pixel of the 2x2 has it.
ByteAddressBuffer apply_counts_t : register(t3);
RWTexture2D<float> apply_learned_u : register(u1);
[numthreads(8, 8, 1)] void cs_hud_apply(uint3 id : SV_DispatchThreadID) {
    const uint step = (flags & 256) ? 2u : 1u;
    const uint2 p = id.xy * step;
    if (any(p >= out_size) || !(flags & 2)) return;
    // (the frame's guard, as cs_hud: the counts of a quarter of the pixels, scaled)
    const uint evidence = apply_counts_t.Load(0), changed = apply_counts_t.Load(4);
    const bool frame_ok = (evidence + changed) * step * step >= 256 && evidence <= kHudRepeatShare * (evidence + changed);
    float weight;
    const uint kind = hud_kind_of(id.xy, weight);
    // World evidence and persistence (as cs_hud_world).
    const float packed = hud_score_u[id.xy];
    float world = world_part(packed), persist = persist_part(packed);
    const float3 came = hud_came_from(p);
    const float moved = came.z > 0 ? length(came.xy - float2(p)) : 0.0;
    bool found = false;
    [unroll] for (uint k = 0; k < 4; ++k) {
        const uint2 q = min(p + uint2(k & 1, k >> 1) * (step - 1), out_size - 1);
        found = found || hud_found_t.Load(int3(q, 0)) > 0.5;
    }
    persist = found ? persist + moved : floor(persist * 0.5);
    if (kind == 1) { if (frame_ok) world = lerp(world, 0.0, weight); }
    else if ((kind == 2 || kind == 4) && hud_follows_world(p)) world = lerp(world, 1.0, 0.5);
    hud_score_u[id.xy] = pack_world(persist, world);
    // The learned score (as cs_hud).
    if (kind == 3) apply_learned_u[id.xy] = 0;
    else if (kind == 2 || kind == 4) apply_learned_u[id.xy] = apply_learned_u[id.xy] * 0.5;
    else if (kind == 1 && frame_ok) apply_learned_u[id.xy] = lerp(apply_learned_u[id.xy], 1.0, weight);
}
// Whether the camera check can learn anything this frame: only pixels the camera moved 3 output px or more are evidence of any kind
// (hud_classify's "telling", hud_follows_world) - the most it moved over 64x36 points; below 3 px the classification and cs_hud_apply
// are dispatched with no groups (the args at u0: two dispatches, mv_size the groups of each). Metro 2033 Redux: 259 of 300 frames
// gave nothing to learn.
RWByteAddressBuffer gate_args_u : register(u0);
groupshared float gate_gs[64];
[numthreads(8, 8, 1)] void cs_hud_gate(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex) {
    float most = 0;
    for (uint k = gi; k < 64 * 36; k += 64) {
        const uint2 g = uint2(k % 64, k / 64);
        const uint2 p = min(uint2((float2(g) + 0.5) * float2(out_size) / float2(64, 36)), out_size - 1);
        const float3 came = hud_came_from(p);
        if (came.z > 0) most = max(most, length(came.xy - float2(p)));
    }
    gate_gs[gi] = most;
    GroupMemoryBarrierWithGroupSync();
    for (uint s = 32; s > 0; s >>= 1) {
        if (gi < s) gate_gs[gi] = max(gate_gs[gi], gate_gs[gi + s]);
        GroupMemoryBarrierWithGroupSync();
    }
    if (gi == 0) {
        const uint3 a = gate_gs[0] >= 3.0 ? uint3(mv_size, 1) : uint3(0, 0, 1);
        gate_args_u.Store3(0, a);
        gate_args_u.Store3(12, a);
    }
}

// Motion/depth samples on a grid (mv_size = grid size) over the render rect, for camera estimation.
// flags bit 1: the motion vectors are XPAR's own (see cs_flow_lk) - a sample counts only where they are
// confident (t2: the displacements, out_size: their size).
// flags bit 2: after the grid, the same spots of the motion search's candidate (t3).
Texture2D<float4> sample_flow_t : register(t2);
Texture2D<float4> sample_probe_t : register(t3);
RWStructuredBuffer<float4> sample_u : register(u0);
[numthreads(8, 8, 1)] void cs_sample(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= mv_size)) return;
    const uint2 p = rect.xy + uint2((float2(id.xy) + 0.5) * float2(rect.zw) / float2(mv_size));
    float valid = 1;
    if (flags & 2) valid = sample_flow_t.Load(int3(min(uint2((float2(id.xy) + 0.5) * float2(out_size) / float2(mv_size)), out_size - 1), 0)).z;
    sample_u[id.y * mv_size.x + id.x] = float4(motion_t.Load(int3(p, 0)), depth_t.Load(int3(p, 0)), valid);
    if (flags & 4) sample_u[mv_size.x * mv_size.y + id.y * mv_size.x + id.x] = sample_probe_t.Load(int3(p, 0));
}

[numthreads(8, 8, 1)] void cs_clear_score(uint3 id : SV_DispatchThreadID) { if (all(id.xy < out_size)) hud_score_u[id.xy] = 0; }
// HUD learning (score_hud_probe): the probe - where the final picture differs from the copy taken at the candidate point -
// in tiles of 16x16 output px (mv_size), the share of each that differs.
Texture2D<unorm float> pr_probe_t : register(t0);
RWTexture2D<float> pr_tiles_u : register(u0);
[numthreads(8, 8, 1)] void cs_probe_tiles(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= mv_size)) return;
    float s = 0, n = 0;
    [loop] for (uint k = 0; k < 256; ++k) {
        const uint2 p = id.xy * 16 + uint2(k % 16, k / 16);
        if (all(p < out_size)) { s += pr_probe_t.Load(int3(p, 0)); n += 1; }
    }
    pr_tiles_u[id.xy] = n > 0 ? s / n : 0;
}
// ...and against the previous frame's tiles of the same candidate, where the camera's motion moves a tile by at least a
// tile and a half (closer, the two can not be told apart): the overlap at the same spot (what stays on the screen - the
// HUD) and where the scenery came from (what moves with it). u1: [0] the share that differs (all tiles), [1]/[2] min/max at
// the same spot, [3]/[4] min/max where the scenery came from (x256); [5] tiles holding HUD the detection has confirmed (t3,
// the map it learned itself - combined or plain - flag 1: over 0.6 at any of 16 spots; never a HUD map taken from elsewhere,
// the upscaler output's guess or the point's own layer), [6] of them those the candidate differs on, [7] tiles the candidate
// differs on that hold no confirmed HUD (hud_learn_rules.hpp); [8]/[9] the point in use (flag 2): its usual tiles (u0, a
// running average of its tiles over ~500 frames, started over with flag 4) and of them what it gives now (min) - a panel
// opened over the HUD keeps them, a point that lands on another place by spells does not.
Texture2D<float> ps_now_t : register(t0);
Texture2D<float> ps_prev_t : register(t1);
Texture2D<float> ps_depth_t : register(t2);
Texture2D<float> ps_hud_t : register(t3);
RWTexture2D<float> ps_foot_u : register(u0);
RWByteAddressBuffer ps_sums_u : register(u1);
[numthreads(1, 1, 1)] void cs_probe_clear(uint3 id : SV_DispatchThreadID) {
    [unroll] for (uint k = 0; k < 64; k += 16) ps_sums_u.Store4(k, uint4(0, 0, 0, 0));
}
[numthreads(8, 8, 1)] void cs_probe_score(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= mv_size)) return;
    const float h = ps_now_t.Load(int3(id.xy, 0));
    uint ignored;
    ps_sums_u.InterlockedAdd(0, uint(h * 256.0), ignored);
    if (flags & 2) {
        const float usual = (flags & 4) ? h : ps_foot_u[id.xy];
        ps_sums_u.InterlockedAdd(32, uint(usual * 256.0), ignored);
        ps_sums_u.InterlockedAdd(36, uint(min(h, usual) * 256.0), ignored);
        ps_foot_u[id.xy] = lerp(usual, h, 1.0 / 512.0);
    }
    if (flags & 1) {
        uint sw, sh;
        ps_hud_t.GetDimensions(sw, sh);
        bool found = false;
        [unroll] for (int k = 0; k < 16; ++k) {
            const uint2 p = min(id.xy * 16 + uint2((k & 3) * 4 + 2, (k >> 2) * 4 + 2), out_size - 1);
            if (ps_hud_t.Load(int3(p * uint2(sw, sh) / out_size, 0)) > 0.6) found = true;
        }
        if (found) {
            ps_sums_u.InterlockedAdd(20, 1, ignored);
            if (h > 1.0 / 64.0) ps_sums_u.InterlockedAdd(24, 1, ignored);
        } else if (h > 1.0 / 64.0) ps_sums_u.InterlockedAdd(28, 1, ignored);
    }
    const float2 uv = (float2(id.xy) * 16.0 + 8.0) / float2(out_size);
    const int2 pr = int2(rect.xy) + int2(min(uint2(saturate(uv) * float2(rect.zw)), rect.zw - 1));
    const float4 pv = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, ps_depth_t.Load(int3(pr, 0)), 1), clip_to_prev);
    if (pv.w <= 0) return;
    const float2 from = float2(pv.x / pv.w * 0.5 + 0.5, 0.5 - pv.y / pv.w * 0.5);
    const float2 shift = (from - uv) * float2(out_size) / 16.0;
    if (length(shift) < 1.5) return;
    const int2 q = int2(round(float2(id.xy) + shift));
    if (any(q < 0) || any(q >= int2(mv_size))) return;
    const float f = ps_prev_t.Load(int3(id.xy, 0)), w = ps_prev_t.Load(int3(q, 0));
    ps_sums_u.InterlockedAdd(4, uint(min(h, f) * 256.0), ignored);
    ps_sums_u.InterlockedAdd(8, uint(max(h, f) * 256.0), ignored);
    ps_sums_u.InterlockedAdd(12, uint(min(h, w) * 256.0), ignored);
    ps_sums_u.InterlockedAdd(16, uint(max(h, w) * 256.0), ignored);
}

// HUD from the game's HUD layer, without a HUD-less picture (the add-on takes the layer where the game blends it onto the
// picture - Cyberpunk 2077 draws its whole HUD into one: see ui_layer.hpp): exactly where the layer is not transparent,
// every frame - nothing guessed (lights, glare, foliage behind the crosshair are not in it).
Texture2D<float4> hl_layer_t : register(t0);
RWTexture2D<float> hl_score_u : register(u0);
// Flag 1 (the game's own motion vectors this frame): held only where the layer covers half or more (text, icons, a
// minimap - the mask adds a pixel around: a glyph's soft edge). What it covers faintly - a panel behind text, ~20% in
// Cyberpunk's quest text - is seen through: moved with the scenery under it (the warp evens out its tint, flag 8388608,
// ow_faint). Held like the text before 2026-10-20: the scenery under the panels stood still while the rest turned
// (synthetic benchmark: 10x the error of plain scenery there; moved: -40%). Not with motion estimated from the picture:
// the HUD standing still in it threw the estimate off around the panels (synthetic, estimated motion: +21% overall) - only
// since the estimate leaves out what the layer covers (fl_under_hud, 2026-10-21).
// Seen through is only a backdrop, though: a faint stroke that gives off its own light - Cyberpunk's shotgun crosshair,
// thin cyan brackets at a third coverage - was moved with the scenery, sliding off the screen's centre while turning (the
// pistol's, brighter, held). Told apart by the layer's colour per unit of coverage: the backdrops are dark (quest panel 0.12),
// the strokes light (the brackets 1.3, 1.06 their 10th percentile) - held from 0.5, mid-way, in that wide gap (2026-10-27).
// Flag 2 (a layer with its colour - the scenery taken out of the frame, cs_layer_unblend): held only where the layer lets
// too little through to take the scenery back: taken out, the frame's rounding to 8 bits grows by 1 / (1 - a) - at a quarter
// let through, 4 steps of 256: past that the scenery is held, the fill behind it. Below, exact whatever the HUD is.
[numthreads(8, 8, 1)] void cs_layer_hud(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= out_size)) return;
    const float4 l = hl_layer_t.Load(int3(id.xy, 0));
    const bool stroke = (flags & 1) && !(flags & 2) && l.a > 0.02 && max(l.r, max(l.g, l.b)) > 0.5 * l.a;
    hl_score_u[id.xy] = stroke || l.a > ((flags & 2) ? 0.75 : (flags & 1) ? 0.5 : 0.02) ? 1.0 : 0.0;
}
// Is that layer the game's HUD (see Renderer::layer_trust)? Everything of a HUD - fixed or anchored in the world - is drawn
// over the finished picture, after the upscaler: where the layer clearly covers, the frame differs from the upscaler's
// output (cs_scene_hud's verdict, t1). Every second pixel each way: [0] covered, [4] covered and differing (a pixel
// next to one that differs counts: the verdict misses anti-aliased edges).
Texture2D<float4> lc_layer_t : register(t0);
Texture2D<float> lc_found_t : register(t1);
RWByteAddressBuffer lc_counts_u : register(u0);
// (flag 1, development - Renderer::set_layer_check_motion: no upscaler output to check against. t1 is then the frame before's layer
// (kPLayerPrev, half size: covered or not), t2 the depth. Where the camera moved the scenery under a covered pixel 2 px or more: [8]
// decided - the frame before's layer covered either the same spot on the screen or the spot the scenery came from, not both; [4]
// of them the same spot: it stays on the screen, as a HUD does - a layer of the 3D picture moves with the scenery. Something fixed
// to the camera - a gun's own texture - stays as well: told apart only with the upscaler's output)
Texture2D<float> lc_depth_t : register(t2);
groupshared uint lc_n[3];
[numthreads(1, 1, 1)] void cs_layer_check_clear(uint3 id : SV_DispatchThreadID) { lc_counts_u.Store3(0, uint3(0, 0, 0)); }
[numthreads(8, 8, 1)] void cs_layer_check(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex) {
    if (gi == 0) { lc_n[0] = 0; lc_n[1] = 0; lc_n[2] = 0; }
    GroupMemoryBarrierWithGroupSync();
    const int2 p = int2(id.xy * 2);
    if ((flags & 1) && all(p < int2(out_size)) && lc_layer_t.Load(int3(p, 0)).a > 0.5) {
        uint ignored;
        InterlockedAdd(lc_n[0], 1, ignored);
        const float2 uv = (float2(p) + 0.5) / float2(out_size);
        const int2 dq = int2(rect.xy) + min(int2(uv * float2(rect.zw)), int2(rect.zw) - 1);
        const float4 pr = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, lc_depth_t.Load(int3(dq, 0)), 1), clip_to_prev);
        if (pr.w > 0) {
            const float2 from = float2(pr.x / pr.w * 0.5 + 0.5, 0.5 - pr.y / pr.w * 0.5) * float2(out_size);
            const float2 m = from - (float2(p) + 0.5);
            if (dot(m, m) >= 4.0 && all(from >= 0) && all(from < float2(out_size))) {
                const int2 hs = max(int2(out_size / 2), int2(1, 1)) - 1;
                const bool stays = lc_found_t.Load(int3(min(p / 2, hs), 0)) > 0.5;
                const bool follows = lc_found_t.Load(int3(min(int2(from) / 2, hs), 0)) > 0.5;
                if (stays != follows) { InterlockedAdd(lc_n[2], 1, ignored); if (stays) InterlockedAdd(lc_n[1], 1, ignored); }
            }
        }
    } else if (all(p < int2(out_size)) && lc_layer_t.Load(int3(p, 0)).a > 0.5) {
        uint ignored;
        InterlockedAdd(lc_n[0], 1, ignored);
        bool found = false;
        [unroll] for (int k = 0; k < 5; ++k) {
            const int2 q = clamp(p + int2(k == 1 ? 1 : k == 2 ? -1 : 0, k == 3 ? 1 : k == 4 ? -1 : 0), int2(0, 0), int2(out_size) - 1);
            found = found || lc_found_t.Load(int3(q, 0)) > 0.5;
        }
        if (found) InterlockedAdd(lc_n[1], 1, ignored);
    }
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0 && lc_n[0]) { uint ignored; lc_counts_u.InterlockedAdd(0, lc_n[0], ignored); lc_counts_u.InterlockedAdd(4, lc_n[1], ignored); if (flags & 1) lc_counts_u.InterlockedAdd(8, lc_n[2], ignored); }
}
// ...and this frame's layer kept for the next one's check (half size: covered or not)
RWTexture2D<float> lc_keep_u : register(u1);
[numthreads(8, 8, 1)] void cs_layer_keep(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= max(out_size / 2, uint2(1, 1)))) return;
    lc_keep_u[id.xy] = lc_layer_t.Load(int3(id.xy * 2, 0)).a > 0.5 ? 1.0 : 0.0;
}

// HUD from the game's HUD-less picture (a game that sends it without a UI layer - Cyberpunk 2077 with frame
// generation): exactly where the frame differs from it, every frame (the mask widens it by a pixel). Unless
// they differ over half the screen or more: then the HUD-less picture is not this frame's picture without its
// HUD (an effect drawn after the HUD, another frame) and gives no HUD. The picture itself is the scene behind
// the HUD (the fill, alpha 1 on HUD pixels).
Texture2D<float4> hh_frame_t : register(t0);
Texture2D<float4> hh_hudless_t : register(t1);
RWByteAddressBuffer hh_counts_u : register(u1);  // [8] pixels that differ, [12] of them as sharpened; the rest: see cs_hudless_trust
bool hh_differs(uint2 p) {
    const float3 a = hh_frame_t.Load(int3(p, 0)).rgb, b = hh_hudless_t.Load(int3(p, 0)).rgb;
    const float3 d = abs(a - b);
    return max(d.r, max(d.g, d.b)) > max(threshold, 0.02 * max(max(b.r, b.g), b.b));
}
// A game that sharpens its picture after it hands the HUD-less one on (S.T.A.L.K.E.R. 2's slider, on by default: E059) differs from it
// along every fine bright edge, and that went into the HUD: specks of the foliage that stood still while the rest turned. Sharpening
// adds the same amount to all three channels, and no more than the picture varies right there; a HUD does neither. (Channels at the
// end of their range are cut off: those only no further than the rest. Captures of S.T.A.L.K.E.R. 2: 74-86% of what differs, and
// 7 of 53021 pixels that differ by more than 0.12.)
bool hh_sharpened(uint2 p) {
    const float3 f = hh_frame_t.Load(int3(p, 0)).rgb, h = hh_hudless_t.Load(int3(p, 0)).rgb, d = f - h;
    const bool3 free = f > 0.5 / 255.0 && f < 1.0 - 0.5 / 255.0;
    if (!any(free)) return false;
    const float3 low = free ? d : 9.0, high = free ? d : -9.0;
    const float lo = min(low.r, min(low.g, low.b)), hi = max(high.r, max(high.g, high.b)), step = 2.6 / 255.0;
    const float m = abs(lo + hi) * 0.5;
    if (hi - lo > step || any(abs(d) > m + step)) return false;
    float darkest = 1e9, brightest = -1e9;
    [unroll] for (int k = 0; k < 9; ++k) {
        const float l = dot(hh_hudless_t.Load(int3(clamp(int2(p) + int2(k % 3, k / 3) - 1, 0, int2(out_size) - 1), 0)).rgb, float3(0.2126, 0.7152, 0.0722));
        darkest = min(darkest, l); brightest = max(brightest, l);
    }
    return m <= 0.5 * (brightest - darkest) + 1.0 / 255.0;
}
// Whether this game sharpens: an eighth of what differs looks it (S.T.A.L.K.E.R. 2: 36-74% sharpened, least with a quest on screen;
// 0.2% with its sharpness at 0). Else a HUD's odd pixel that looks it stays the HUD's.
bool hh_sharpens() { return hh_counts_u.Load(12) * 8 > hh_counts_u.Load(8); }
// The game's own marking of its HUD (E061): an engine that hands its HUD on for frame generation leaves it in the finished picture's alpha
// (Unreal; S.T.A.L.K.E.R. 2: 2 bits of it, 0 where there is no HUD, soft edges lost). Too coarse to be the layer, but it knows two things the two
// pictures cannot tell: a marked pixel is never sharpening, and a menu over the whole screen is a menu, not a HUD-less picture of another
// frame. In most games the alpha means nothing (1 or 0 everywhere, a mask of something else), so it has to prove itself first: 30 more frames
// with some of the screen marked where the marked pixels differ from the HUD-less picture and the others do not, than four times those
// where not. A frame with nothing marked, or most of the screen, says nothing either way. (11 captures of S.T.A.L.K.E.R. 2: 36-100% of the
// marked pixels differ - a dark panel at night hardly does - and 2-34% as many outside)
// [16] marked, [20] of them that differ and not as sharpened, [24] marked solid (over half), [28] the proof (kept), [32] differ, neither marked nor as sharpened,
// [36] a menu over the whole screen, [40] the frame before too. (The buffer of cs_hudless_score's path ends before [16]: never proven there)
bool hh_trusted() { return hh_counts_u.Load(28) >= 30; }
bool hh_marked(uint2 p) { return hh_frame_t.Load(int3(p, 0)).a > 0.1; }
bool hh_menu() { return hh_counts_u.Load(36) != 0; }
bool hh_matches() {
    const uint out_of_place = hh_trusted() ? hh_counts_u.Load(32) : hh_counts_u.Load(8) - (hh_sharpens() ? hh_counts_u.Load(12) : 0);
    return out_of_place * 2 < out_size.x * out_size.y;
}
[numthreads(1, 1, 1)] void cs_hudless_clear(uint3 id : SV_DispatchThreadID) {
    hh_counts_u.Store2(8, uint2(0, 0)); hh_counts_u.Store3(16, uint3(0, 0, 0)); hh_counts_u.Store(32, 0);
}
[numthreads(1, 1, 1)] void cs_hudless_trust(uint3 id : SV_DispatchThreadID) {
    const uint area = out_size.x * out_size.y, marked = hh_counts_u.Load(16);
    int proof = int(hh_counts_u.Load(28));
    if (marked * 1000.0 > area && marked * 2 < area)
        proof = hh_counts_u.Load(20) * 5 > marked && hh_counts_u.Load(32) * 2 < marked ? min(proof + 1, 120) : max(proof - 4, 0);
    hh_counts_u.Store(28, uint(proof));
    hh_counts_u.Store(40, hh_counts_u.Load(36));
    hh_counts_u.Store(36, proof >= 30 && hh_counts_u.Load(24) * 20.0 >= area * 19.0 ? 1 : 0);
}
[numthreads(8, 8, 1)] void cs_hudless_count(uint3 id : SV_DispatchThreadID) {
    uint ignored;
    if (any(id.xy >= out_size)) return;
    const bool marked = hh_marked(id.xy);
    if (marked) {
        hh_counts_u.InterlockedAdd(16, 1, ignored);
        if (hh_frame_t.Load(int3(id.xy, 0)).a > 0.5) hh_counts_u.InterlockedAdd(24, 1, ignored);
    }
    if (!hh_differs(id.xy)) return;
    hh_counts_u.InterlockedAdd(8, 1, ignored);
    if (hh_sharpened(id.xy)) hh_counts_u.InterlockedAdd(12, 1, ignored);
    else hh_counts_u.InterlockedAdd(marked ? 20 : 32, 1, ignored);
}
[numthreads(8, 8, 1)] void cs_hudless_score(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= out_size)) return;
    hud_score_u[id.xy] = hh_matches() && hh_differs(id.xy) && !(hh_sharpens() && hh_sharpened(id.xy)) ? 1.0 : 0.0;
}
// A HUD layer from the HUD-less picture, for a game that sends it without one (The Blood of Dawnwalker): the HUD the frame
// shows over the HUD-less picture as a layer - its coverage the least that explains the frame per channel (a darker frame:
// the HUD at most black over it; a brighter one: at most white - or the frame's own value above 1, HDR), its colour
// premultiplied, so that frame = HUD-less (1 - a) + rgb exactly. With it the frame is split as a game that sends both
// (the warp moves the HUD-less picture and lays the layer over it): a faint backdrop - Dawnwalker's dark panel behind its
// quest text - stays where it is, the scenery under it moving. Before: the HUD was where the two differed by 3/255 or more,
// held - under that backdrop only the scenery's brighter spots (the gaps between leaves) differed that much, held one frame
// and not the next, filled from the memory: boiling speckles over the foliage. threshold: differences no larger are none.
// The two differing over half the screen (cs_hudless_count): the HUD-less picture is not this frame's - no layer, and
// cs_hudless_keep puts the frame in its place (the HUD then moves with the picture for that frame, as before).
// (one picture pair only bounds the coverage from below: a mid-grey letter over mid-toned scenery differs from it a little,
// its least coverage 0.2 - seen through, the scenery moving in it: the synthetic HUD-less scenes' solid HUD +43..50% error.
// The HUD stays where it is while the scenery behind it changes, each frame raising the bound: the most of it seen lately
// is kept - the layer's own alpha from the frame before (flag 1), 0.02 less each game frame - and gone at once where the
// two are the same: the HUD has left that pixel. Any coverage above the least still gives the frame exactly: rgb >= 0)
RWTexture2D<float4> hu_ui_u : register(u0);
[numthreads(8, 8, 1)] void cs_hudless_ui(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= out_size)) return;
    if (hh_menu()) { hu_ui_u[id.xy] = float4(hh_frame_t.Load(int3(id.xy, 0)).rgb, 1.0); return; }  // (all of it HUD: it stays put)
    const bool matches = hh_matches();
    const float3 f = hh_frame_t.Load(int3(id.xy, 0)).rgb, h = hh_hudless_t.Load(int3(id.xy, 0)).rgb;
    const float3 d = f - h;
    // (flag 8: a HUD-less picture in R11G11B10_FLOAT holding the frame's values - Cyberpunk's HDR10 picture - keeps 6, 6, 5 bits
    // of mantissa, and the conversion cuts rather than rounds: the frame brighter in 91/82/98% of R/G/B, by ~2% of the value -
    // a whole step, up to 1/64, 1/64, 1/32 of it, plus the frame's own half of 1/1023. Within that the two are the same
    // picture. Capture 27: the layer's faint coverage (under 0.05) along the scenery's edges 13.7% of the screen -> 1.9%,
    // every pixel at 0.25 or more the same, 211 pixels over 0.05 dropped)
    const float3 tol = (flags & 8) ? max(threshold, h * float3(1.0 / 64.0, 1.0 / 64.0, 1.0 / 32.0) + 0.5 / 1023.0) : threshold;
    float a = 0;
    if (matches && any(abs(d) > tol) && !(hh_sharpens() && hh_sharpened(id.xy) && !(hh_trusted() && hh_marked(id.xy)))) {
        const float3 top = max(f, 1.0);
        const float3 need = d < 0 ? -d / max(h, 1e-4) : d / max(top - h, 1e-4);
        a = saturate(max(need.r, max(need.g, need.b)));
        // (flag 2 - set_hud_keep_check, development: kept only while the layer as it was still gives this frame over this
        // frame's HUD-less picture - within what counts as a difference, as hh_differs: the HUD unchanged there. Kept
        // regardless, a message sliding in left its letters' coverage at every place they had passed - and where the
        // HUD-less picture never meets the frame again (taken before the game's bloom: Enshrouded's glow round the
        // beacon) for 50 frames: ghost copies of "Return Beacon" stacked under it, capture 31)
        if ((flags & 1) && hh_counts_u.Load(40) == 0) {  // (not a menu's, just closed)
            const float4 p = hu_ui_u[id.xy];
            const float3 again = h * (1.0 - p.a) + p.rgb, miss = abs(again - f);
            const bool same_hud = !(flags & 2) || max(miss.r, max(miss.g, miss.b)) <= max(2.0 * threshold, 0.02 * max(max(f.r, f.g), f.b));
            if (same_hud) a = max(a, p.a - 0.02);
        }
    }
    hu_ui_u[id.xy] = a > 0 ? float4(max(f - h * (1.0 - a), 0.0), a) : float4(0, 0, 0, 0);
}
RWTexture2D<float4> hk_hudless_u : register(u0);
Texture2D<float4> hk_ui_t : register(t2);  // (the layer cs_hudless_ui just made)
[numthreads(8, 8, 1)] void cs_hudless_keep(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= out_size)) return;
    // (a game that sharpens: where there is no HUD the frame itself, so the sharpened picture is what turns)
    if (!hh_menu() && hh_matches() && !(hh_sharpens() && hk_ui_t.Load(int3(id.xy, 0)).a == 0)) return;
    hk_hudless_u[id.xy] = hh_frame_t.Load(int3(id.xy, 0));
}
// The scenery under a HUD layer that has its colour (the add-on's layers; not a coverage alone): the frame with the layer
// taken back out - frame = scene (1 - a) + rgb solved for the scene - the picture the warp moves (as a game's own HUD-less
// one), the layer laid over it again where the HUD is (ow_over). Nothing faint is held and nothing guessed: a thin white
// ring (Armored Core VI's), a glow added without coverage (Cyberpunk's, DOOM's), a light plate come out of the scenery
// exactly and stay where they are, the scenery under them moving. Where the layer lets too little through, the scenery is
// not there to take: see cs_layer_hud's flag 2. In which values the game blends - its picture's own, or linear light (DOOM
// Eternal: decoded, blended, encoded) - is measured here: along the edges of the layer's faint parts the scenery taken
// out must go on as the scenery just outside it does; each way's misfit is summed (u1: [0] in the stored values, [4] in
// linear light, [8] the pixels, x1024) and the presenter takes the one that fits better (flag 1: linear). And whether the
// layer's colour is itself linear (flag 2 - RE Requiem: frame = encode(layer) where it is opaque, misfit 0.0012 against
// 0.25 taken as it is; DOOM's is encoded): where the layer is opaque the frame is the layer's colour alone - as it is, or
// encoded ([12], [16], the pixels [20]). A linear layer is blended in linear light. scRGB pictures are linear already
// (flag 32768): all the same. The scenery is kept as it comes out - half floats, nothing clamped - so taken out and laid
// back it is the frame again exactly where nothing moved, whatever way was taken (clamped to 8 bits, a way not yet
// measured darkened the menus' translucent panels - Requiem, until gameplay had measured it).
Texture2D<float4> lu_frame_t : register(t0);
Texture2D<float4> lu_ui_t : register(t1);
RWTexture2D<float4> lu_scene_u : register(u0);
RWByteAddressBuffer lu_seam_u : register(u1);
// (sRGB both ways, the sign kept and nothing clamped - see above)
float3 lu_lin(float3 c) {
    if (flags & 32768) return c;
    const float3 m = abs(c);
    return sign(c) * (m <= 0.04045 ? m / 12.92 : pow((m + 0.055) / 1.055, 2.4));
}
float3 lu_enc(float3 c) {
    if (flags & 32768) return c;
    const float3 m = abs(c);
    return sign(c) * (m <= 0.0031308 ? m * 12.92 : 1.055 * pow(m, 1.0 / 2.4) - 0.055);
}
float3 lu_scene(float3 f, float4 ui, bool lin, bool layer_lin) {
    const float through = max(1.0 - ui.a, 1.0 / 255.0);
    return lin ? lu_enc((lu_lin(f) - (layer_lin ? ui.rgb : lu_lin(ui.rgb))) / through) : (f - ui.rgb) / through;
}
[numthreads(1, 1, 1)] void cs_layer_seam_clear(uint3 id : SV_DispatchThreadID) { lu_seam_u.Store4(0, uint4(0, 0, 0, 0)); lu_seam_u.Store2(16, uint2(0, 0)); }
[numthreads(8, 8, 1)] void cs_layer_unblend(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= out_size)) return;
    const float3 f = lu_frame_t.Load(int3(id.xy, 0)).rgb;
    const float4 ui = lu_ui_t.Load(int3(id.xy, 0));
    const bool drawn = ui.a > 0.0 || any(ui.rgb > 0.0);
    const bool layer_lin = (flags & 2) != 0;
    // (within range - flag 4 (dev, set_unblend_exact): as it comes, nothing clamped - laid back exactly where nothing moved,
    // but the layer's 8-bit rounding, grown under faint panels, came out of range and gave the fills behind the gun false
    // edges, +11% at 30 fps; within range the frame comes back exactly wherever the way is the game's - measured, see above)
    float3 scene = drawn ? lu_scene(f, ui, (flags & 1) || layer_lin, layer_lin) : f;
    if (!(flags & 4)) scene = (flags & 32768) ? max(scene, 0.0) : saturate(scene);
    lu_scene_u[id.xy] = float4(scene, 1.0);
    uint ignored;
    // (the layer's colour: where it is opaque, the frame against it as it is and encoded)
    if (ui.a > 0.99 && max(ui.r, max(ui.g, ui.b)) > 0.05) {
        lu_seam_u.InterlockedAdd(12, uint(dot(abs(f - ui.rgb), 1.0) * 1024.0), ignored);
        lu_seam_u.InterlockedAdd(16, uint(dot(abs(f - lu_enc(ui.rgb)), 1.0) * 1024.0), ignored);
        lu_seam_u.InterlockedAdd(20, 1, ignored);
        return;
    }
    // (the seam: a faint pixel of the layer - the scenery recoverable, see cs_layer_hud - beside one it does not touch)
    if (ui.a <= 0.0 || ui.a > 0.75) return;
    const float3 s0 = lu_scene(f, ui, false, false), s1 = lu_scene(f, ui, true, layer_lin);
    float m0 = 0, m1 = 0;
    uint n = 0;
    const int2 last = int2(out_size) - 1;
    [unroll] for (int k = 0; k < 4; ++k) {
        const int2 q = clamp(int2(id.xy) + int2(k == 0 ? -1 : k == 1 ? 1 : 0, k == 2 ? -1 : k == 3 ? 1 : 0), int2(0, 0), last);
        const float4 uq = lu_ui_t.Load(int3(q, 0));
        if (uq.a > 0.0 || any(uq.rgb > 0.0)) continue;
        const float3 fq = lu_frame_t.Load(int3(q, 0)).rgb;
        m0 += dot(abs(s0 - fq), 1.0); m1 += dot(abs(s1 - fq), 1.0);
        ++n;
    }
    if (n == 0) return;
    lu_seam_u.InterlockedAdd(0, uint(min(m0, 64.0) * 1024.0), ignored);
    lu_seam_u.InterlockedAdd(4, uint(min(m1, 64.0) * 1024.0), ignored);
    lu_seam_u.InterlockedAdd(8, n, ignored);
}

// Camera-attached pixels widened by 1 render px, at render resolution (R8), for the mask below.
Texture2D<float4> att_object_t : register(t0);
RWTexture2D<unorm float> att_u : register(u0);
// (flags 1 - set_progressive_exact: the group's 8 x 8 pixels and a pixel around them read once each into the group's memory - each
// pixel read its 9 in turn, 9 reads a pixel for 1.6. The same mask)
groupshared uint att_gs[10 * 10];
[numthreads(8, 8, 1)] void cs_attached(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
    if (flags & 1) {
        for (uint k = gi; k < 100; k += 64) {
            const int2 q = clamp(int2(rect.xy) + int2(gid.xy * 8) + int2(k % 10, k / 10) - 1, int2(rect.xy), int2(rect.xy + rect.zw) - 1);
            att_gs[k] = att_object_t.Load(int3(q, 0)).w > 1.5 ? 1u : 0u;
        }
        GroupMemoryBarrierWithGroupSync();
        if (any(id.xy >= rect.zw)) return;
        const uint2 l = id.xy - gid.xy * 8;
        uint any_kept = 0;
        [unroll] for (int y = 0; y <= 2; ++y)
            [unroll] for (int x = 0; x <= 2; ++x) any_kept |= att_gs[(l.y + y) * 10 + l.x + x];
        att_u[int2(rect.xy + id.xy)] = any_kept ? 1.0 : 0.0;
        return;
    }
    if (any(id.xy >= rect.zw)) return;
    const int2 pr = int2(rect.xy + id.xy);
    bool keep = false;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x) {
            const int2 q = clamp(pr + int2(x, y), int2(rect.xy), int2(rect.xy + rect.zw) - 1);
            keep = keep || att_object_t.Load(int3(q, 0)).w > 1.5;
        }
    att_u[pr] = keep ? 1.0 : 0.0;
}
// Sight reticles (option): a reticle the game draws without depth or motion vectors of its own (a red dot on a
// sight's glass) has the scenery's behind it, so the warp moves it with the scenery and every game frame snaps it
// back onto the gun - it skips while turning. What is on the glass (reticle, its glow, reflections) is treated as
// a layer fixed to the gun and added on top of the scenery seen through it: estimated per game frame inside the
// sight's window (enclosed by the held character/weapon), and the warp moves only the scenery under it (the frame
// minus the layer) and adds the layer back where the gun shows it. Nothing is held: no mask edges.
// Sizes are shares of the screen height (the values that worked at 4K, scaled): coarse cells of groups_x render px
// (0.55% of the height; mv_size: their grid).
static const int2 kRetDirs[8] = {int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1), int2(1, 1), int2(1, -1), int2(-1, 1), int2(-1, -1)};
// Per cell: the held pixels' mean on-screen motion to the previous frame (output px), how many there are, and the nearest
// one's nearness (32 steps per doubling of the distance, as the share's: flag 16 reversed depth).
Texture2D<float4> rc_object_t : register(t0);
Texture2D<float> rc_depth_t : register(t1);
RWTexture2D<float4> rc_cells_u : register(u0);
// Only near the screen's centre: a sight's window is accepted only where its box - at most `threshold` cells (the reach) each
// way from the window cell - takes in the centre, give or take the sway (see cs_ret_enclose); no cell farther than reach + sway
// from it on either axis can be, and the cells' map is read only within one reach more. Beyond those the passes write what a
// cell with nothing there gets, without its loads - the same maps (the user, 2026-11-20: search only where it is accepted).
bool ret_out_of_reach(uint2 id, float reaches) {
    if (!(flags & 1048576u)) return false;  // (set_progressive_exact off: every cell, as before)
    const float2 centre = float2(rect.zw) * 0.5 / float(max(groups_x, 1u));
    const float sway = 0.05 * float(rect.w) / float(max(groups_x, 1u));
    return any(abs(float2(id) + 0.5 - centre) > threshold * reaches + sway + 1.0);
}
[numthreads(8, 8, 1)] void cs_ret_cells(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= mv_size)) return;
    if (ret_out_of_reach(id.xy, 2.0)) { rc_cells_u[id.xy] = float4(0, 0, 0, 0); return; }
    float2 sum = 0;
    float n = 0, nearest = 0;
    [loop] for (uint y = 0; y < groups_x; ++y)
        [loop] for (uint x = 0; x < groups_x; ++x) {
            const uint2 p = id.xy * groups_x + uint2(x, y);
            if (any(p >= rect.zw)) continue;
            const int2 pr = int2(rect.xy + p);
            const float4 o = rc_object_t.Load(int3(pr, 0));
            if (o.w < 1.5) continue;
            const float2 uv = (float2(p) + 0.5) / float2(rect.zw);
            const float d = rc_depth_t.Load(int3(pr, 0));
            nearest = max(nearest, saturate((log2(max((flags & 16) ? d : 1.0 - d, 1e-12)) + 30.0) / 32.0));
            const float4 pv = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, d, 1), clip_to_prev);
            const float2 cam = pv.w > 0 ? float2(pv.x / pv.w * 0.5 + 0.5, 0.5 - pv.y / pv.w * 0.5) - uv : float2(0, 0);
            sum += (o.xy / float2(rect.zw) + cam) * float2(out_size);  // its own motion plus the camera's (see cs_analyze)
            n += 1;
        }
    rc_cells_u[id.xy] = float4(n > 0 ? sum / n : float2(0, 0), n, nearest);
}
// The same for cells of up to 8 px (render heights up to ~1545) without a loop: first whether the cell holds anything attached
// at all - 64 loads with nothing between them; most cells hold nothing - then its pixels in the loop's order, each taken or
// not: the same values, bit for bit (the cells hashed over AC6, Metro and the synthetic clips, 2026-11-11). The loop above was
// what cost: 36-49 loads one after the other a thread took 2-5x as long as these 64-192 (it did with nothing attached too,
// and nothing without the loads). Pixels past the cell's own (cells under 8 px) and past the frame are read and not counted.
[numthreads(8, 8, 1)] void cs_ret_cells_flat(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= mv_size)) return;
    if (ret_out_of_reach(id.xy, 2.0)) { rc_cells_u[id.xy] = float4(0, 0, 0, 0); return; }  // (see ret_out_of_reach)
    bool any_on = false;
    [unroll] for (uint yy = 0; yy < 8; ++yy)
        [unroll] for (uint xx = 0; xx < 8; ++xx) {
            const uint2 q = id.xy * groups_x + uint2(xx, yy);
            const bool inside = xx < groups_x && yy < groups_x && all(q < rect.zw);
            const float w = rc_object_t.Load(int3(rect.xy + min(q, rect.zw - 1), 0)).w;
            any_on = any_on || (inside && !(w < 1.5));
        }
    float2 sum = 0;
    float n = 0, nearest = 0;
    [branch] if (any_on) {
        [unroll] for (uint y = 0; y < 8; ++y)
            [unroll] for (uint x = 0; x < 8; ++x) {
                const uint2 p = id.xy * groups_x + uint2(x, y);
                const bool inside = x < groups_x && y < groups_x && all(p < rect.zw);
                const int2 pr = int2(rect.xy + min(p, rect.zw - 1));
                const float4 o = rc_object_t.Load(int3(pr, 0));
                const float2 uv = (float2(p) + 0.5) / float2(rect.zw);
                const float d = rc_depth_t.Load(int3(pr, 0));
                const float4 pv = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, d, 1), clip_to_prev);
                const float2 cam = pv.w > 0 ? float2(pv.x / pv.w * 0.5 + 0.5, 0.5 - pv.y / pv.w * 0.5) - uv : float2(0, 0);
                [flatten] if (inside && !(o.w < 1.5)) {
                    nearest = max(nearest, saturate((log2(max((flags & 16) ? d : 1.0 - d, 1e-12)) + 30.0) / 32.0));
                    sum += (o.xy / float2(rect.zw) + cam) * float2(out_size);
                    n += 1;
                }
            }
    }
    rc_cells_u[id.xy] = float4(n > 0 ? sum / n : float2(0, 0), n, nearest);
}
// Per cell: enclosed by held cells (z 1), the gun's motion there (xy: the mean of the 8 held cells met) and how near the
// frame around it is (w: the farthest of the 8 cells met, each by its nearest pixel).
// threshold: the reach in cells. Only a window that holds the screen's centre, give or take the gun's sway (5% of the
// height): a sight is aimed with. The box the frame encloses along the 4 axes must take in the centre. A gap a third-person
// character encloses - between an arm and the body, in the hair - was taken for a sight's window too (Enshrouded: the
// reticle layers made, 128 MB at 4K, in a game with no sights); an over-the-shoulder camera keeps the centre off the
// character.
Texture2D<float4> re_cells_t : register(t0);
RWTexture2D<float4> re_encl_u : register(u0);
RWByteAddressBuffer re_buf_u : register(u1);  // (the window cells counted: see cs_ret_args)
[numthreads(8, 8, 1)] void cs_ret_enclose(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= mv_size)) return;
    float4 r = 0;
    if (!ret_out_of_reach(id.xy, 1.0) && re_cells_t.Load(int3(id.xy, 0)).z < 0.5) {  // (see ret_out_of_reach)
        const int reach = int(threshold);
        float2 g = 0;
        float frame = 1.0;
        uint hits = 0;
        float4 axes = 0;  // (the frame's distance to the right, left, down, up)
        [loop] for (uint i = 0; i < 8 && hits == i; ++i) {
            [loop] for (int k = 1; k <= reach; ++k) {
                const int2 q = int2(id.xy) + kRetDirs[i] * k;
                if (any(q < 0) || any(q >= int2(mv_size))) break;
                const float4 c = re_cells_t.Load(int3(q, 0));
                if (c.z > 0.5) {
                    g += c.xy; frame = min(frame, c.w); ++hits;
                    if (i == 0) axes.x = float(k); else if (i == 1) axes.y = float(k);
                    else if (i == 2) axes.z = float(k); else if (i == 3) axes.w = float(k);
                    break;
                }
            }
        }
        const float2 centre = float2(rect.zw) * 0.5 / float(max(groups_x, 1u));
        const float sway = 0.05 * float(rect.w) / float(max(groups_x, 1u));
        const float2 lo = float2(id.xy) + 0.5 - float2(axes.y, axes.w) - sway, hi = float2(id.xy) + 0.5 + float2(axes.x, axes.z) + sway;
        if (hits == 8 && all(centre >= lo) && all(centre <= hi)) {
            r = float4(g / 8.0, 1, frame);
            // (counted - a sight's window seen, the layers made and the passes run - only within a small circle round the
            // screen's centre: 8% of the height, the sway and the recoil's kick. The box alone let a gap beside Armored
            // Core VI's machine through - its frame spans the centre - and the layers were made, 128 MB at 4K, in a game
            // with no sights. A sight is aimed with: its glass is on the centre. The window's other cells are kept as
            // they were - a wide scope's whole glass carries the layer)
            const float circle = 0.08 * float(rect.w) / float(max(groups_x, 1u));
            uint ignored;
            if (length(float2(id.xy) + 0.5 - centre) <= circle) re_buf_u.InterlockedAdd(0, 1, ignored);
        }
    }
    re_encl_u[id.xy] = r;
}
// This frame's window cells (cs_ret_enclose counted them, u1), for the CPU: at 28 in what is read back (see ret_seen_bits_).
RWByteAddressBuffer ry_args_u : register(u0);
RWByteAddressBuffer ry_buf_u : register(u1);
[numthreads(1, 1, 1)] void cs_ret_args(uint3 id : SV_DispatchThreadID) {
    ry_args_u.Store(28, ry_buf_u.Load(0));
    ry_buf_u.Store(0, 0);
}
RWTexture2D<float4> rs_encl_u : register(u0);
// Which window cells the mask holds a reticle in (cs_mask, z): only those joined to the screen's centre.
[numthreads(8, 8, 1)] void cs_ret_connect(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= mv_size)) return;
    float4 e = rs_encl_u[id.xy];
    // (a sight's glass is one piece around the screen's centre: a cell with window cells all the way to it, the small circle of
    // cs_ret_enclose. Cells that only passed that pass's box were taken for a sight's glass too: stray gaps between the
    // specks of RE2's character mask, blocks of old colour on the floor far from any sight, 2026-10-30)
    if (e.z > 0.5) {
        const float2 centre = float2(rect.zw) * 0.5 / float(max(groups_x, 1u));
        const float circle = 0.08 * float(rect.w) / float(max(groups_x, 1u));
        const float2 from = float2(id.xy) + 0.5, way = centre - from;
        const int steps = int(ceil(max(abs(way.x), abs(way.y))));
        [loop] for (int k = 1; k < steps; ++k) {
            const float2 at = from + way * (float(k) / float(steps));
            if (length(at - centre) <= circle) break;
            if (rs_encl_u[int2(at)].z < 0.5) { e.z = 0; break; }
        }
    }
    rs_encl_u[id.xy] = e;
}


// No-warp mask (output resolution, R8): HUD (score, widened by 1 px for anti-aliased edges) and
// camera-attached pixels (widened by 1 render px, see cs_attached).
Texture2D<float> mask_score_t : register(t0);
Texture2D<float> mask_attached_t : register(t1);
Texture2D<float> mask_world_t : register(t2);  // combined HUD detection (flag 64): see cs_hud_world
// (t3: with the share, the sight windows - flag 2048, see mask_in_sight)
Texture2D<float4> mask_sight_t : register(t3);
Texture2D<unorm float> mask_tiles_t : register(t4);  // (flag 256) tiles of HUD the learned map confirms (cs_hud_spread)
// (flag 512: t5, the shares of the input's turn and of the rest each render pixel follows, Renderer::follow_share - bilinear
// at uv)
Texture2D<float4> mask_share_t : register(t5);
// (flag 2048, with the share: t3 - mask_sight_t - the sight windows found this frame, cs_ret_enclose, per cell of groups_x render px)
// Inside a sight's window - within 2 cells of one - what this frame's analysis finds attached (widened by a render pixel,
// t1): a reticle drawn small on the glass (S.T.A.L.K.E.R. 2's red dot: the gun's motion at its centre, the scenery's motion
// and distance in its glow and ring) takes the scenery's share where the share is spread at that distance - it moved
// with the turn, a second dot and ring and the frame's inner edge beside the real ones. Held there, as before the share.
// Only what is farther than the window's frame, by 10% or more (the frame's farthest side, its nearest pixels): on the glass
// is what the game draws at the distance of the scenery behind, or past it (the front sight's ring). A gap in a character
// enclosed by itself - between strands of hair, fingers - is a window too, but what borders it is as near as what encloses
// it: held, RE2 Claire's hair and hands came apart in straight-edged cracks while the rest of her moved with her share.
float mask_near(float w);
bool mask_in_sight(int2 pr) {
    if (!(flags & 2048) || !(flags & 8) || mask_attached_t.Load(int3(pr, 0)) < 0.5) return false;
    uint cw, ch;
    mask_sight_t.GetDimensions(cw, ch);
    const int2 c = (pr - int2(rect.xy)) / int(max(groups_x, 1u));
    const float near = mask_near(mask_share_t.Load(int3(pr, 0)).w);
    [loop] for (int dy = -2; dy <= 2; ++dy)
        [loop] for (int dx = -2; dx <= 2; ++dx) {
            const int2 q = clamp(c + int2(dx, dy), int2(0, 0), int2(cw, ch) - 1);
            const float4 e = mask_sight_t.Load(int3(q, 0));
            if (e.z > 0.5 && near < e.w - 0.15 / 32.0) return true;
        }
    return false;
}
// Next to what the share holds (a render pixel away, any of the 8): the outline. Its pixels blend the held thing's colour
// with what is behind, and many carry what is behind's distance and motion - spread by distance, they took the scenery's
// share and slid off with it, a ghost of the outline left in the scenery (Cyberpunk's gun and hand while turning, RE2's
// character, a car's dashboard ornament). Held with it, as the widened attached mask held them before the share.
// (the share's w: the nearness, and whether the camera carries it - see cs_share_up)
float mask_near(float w) { return 2.0 * (w >= 0.5 ? w - 0.5 : w); }
bool mask_carried(int2 pr) { return mask_share_t.Load(int3(pr, 0)).w >= 0.5; }
bool mask_next_to_carried(int2 pr) {
    const int2 lo = int2(rect.xy), hi = int2(rect.xy + rect.zw) - 1;
    // (only where what the share holds is in front - nearer by 10% or more: an outline against what is behind it. Inside
    // one surface - a gun whose sway gives it 0.05 here and 0.2 there, a body - a border of the share is no outline, and
    // holding it drew lines across the gun while turning, Stalker 2's rifle, RE2's Claire)
    const float near = mask_near(mask_share_t.Load(int3(pr, 0)).w);
    const int reach = (flags & 16384) ? 2 : 1;  // (flag 16384: two render pixels out - see set_outline_wide)
    [loop] for (int dy = -reach; dy <= reach; ++dy)
        [loop] for (int dx = -reach; dx <= reach; ++dx) {
            if (dx == 0 && dy == 0) continue;
            const int2 q = clamp(pr + int2(dx, dy), lo, hi);
            const float4 n = mask_share_t.Load(int3(q, 0));
            if (n.x < 0.1 && mask_near(n.w) > near + 0.15 / 32.0) return true;
        }
    return false;
}
float4 mask_share(float2 uv) {
    const float2 p = clamp(uv * float2(rect.zw) - 0.5, 0, float2(rect.zw) - 1.001);
    const int2 i = int2(rect.xy) + int2(floor(p));
    const float2 f = p - floor(p);
    const float4 a = mask_share_t.Load(int3(i, 0)), b = mask_share_t.Load(int3(i + int2(1, 0), 0));
    const float4 c = mask_share_t.Load(int3(i + int2(0, 1), 0)), d = mask_share_t.Load(int3(i + int2(1, 1), 0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}
bool mask_follows_world(int3 q) {
    const float v = mask_world_t.Load(int3((flags & 65536) ? q.xy / 2 : q.xy, 0));  // (flag 65536: the camera check's maps at half the size)
    return world_part(v) >= 0.5 && persist_part(v) < float(out_size.x) / 12.0;
}
RWTexture2D<unorm float> mask_u : register(u0);
groupshared uint mask_hud_gs[10 * 10];  // the group's pixels and a 1 px border: HUD kept there (see cs_mask)
// (flag 268435456 - set_pass_limits, with the share (512): a group whose rendered pixels, 2 around
// them too, hold nothing carried (w 0.5 and up), nothing following under a tenth of the turn (x under 0.1 - what an outline
// borders) and no camera-attached pixel (with flag 8) has no sight, no outline, nothing carried: each pixel is the HUD or 0,
// as the full test below gives it - worked out once a group, not at every output pixel)
groupshared uint mask_live;
int2 mask_pr_of(uint2 o) {
    const float2 uv = (float2(o) + 0.5) / float2(out_size);
    return int2(rect.xy) + int2(min(uint2(uv * float2(rect.zw)), rect.zw - 1));
}
bool mask_group_plain(uint3 gid, uint gi) {
    if (gi == 0) mask_live = 0;
    GroupMemoryBarrierWithGroupSync();
    const int2 lo = int2(rect.xy), hi = int2(rect.xy + rect.zw) - 1;
    const int2 a = max(mask_pr_of(gid.xy * 8) - 2, lo);
    const int2 b = min(mask_pr_of(min(gid.xy * 8 + 7, out_size - 1)) + 2, hi);
    const int2 n = b - a + 1;
    for (int k = int(gi); k < n.x * n.y; k += 64) {
        const int2 q = a + int2(k % n.x, k / n.x);
        const float4 sh = mask_share_t.Load(int3(q, 0));
        bool live = sh.w >= 0.5 || sh.x < 0.1;
        if (flags & 8) live = live || mask_attached_t.Load(int3(q, 0)) >= 0.5;
        if (live) InterlockedOr(mask_live, 1u);
    }
    GroupMemoryBarrierWithGroupSync();
    return mask_live == 0;
}
[numthreads(8, 8, 1)] void cs_mask(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex, uint3 gid : SV_GroupID) {
    bool plain = false;
    if ((flags & 268435456u) && (flags & 512)) plain = mask_group_plain(gid, gi);
    // Whether the HUD is kept at each pixel of the group and its 1 px border, worked out once per pixel
    // (positions clamped to the screen, as the 3x3 test below reads them).
    if (flags & 4) {
        for (uint k = gi; k < 100; k += 64) {
            const int3 q = int3(clamp(int2(gid.xy * 8) + int2(k % 10, k / 10) - 1, int2(0, 0), int2(out_size) - 1), 0);
            // (combined detection, flag 256: only in a tile the learned map's confirmation reached, cs_hud_spread)
            if (flags & 536870912u) {
                // (flag 536870912 - set_progressive_exact: the same test, its reads only where the one before passed - HLSL's
                // && and || read both sides: the tiles and the camera check's map were read at every pixel)
                uint kept = 0;
                [branch] if (mask_score_t.Load(q) > 0.6) {
                    [branch] if (!(flags & 256) || mask_tiles_t.Load(int3(q.xy / 8, 0)) > 0.75) kept = (!(flags & 64) || !mask_follows_world(q)) ? 1u : 0u;
                }
                mask_hud_gs[k] = kept;
                continue;
            }
            const bool confirmed = !(flags & 256) || mask_tiles_t.Load(int3(q.xy / 8, 0)) > 0.75;
            mask_hud_gs[k] = (confirmed &&mask_score_t.Load(q) > 0.6 && (!(flags & 64) || !mask_follows_world(q))) ? 1u : 0u;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (any(id.xy >= out_size)) return;
    const float2 uv = (float2(id.xy) + 0.5) / float2(out_size);
    const int2 pr = int2(rect.xy) + int2(min(uint2(uv * float2(rect.zw)), rect.zw - 1));
    bool keep = false;
    if (flags & 4) {
        const uint2 l = id.xy - gid.xy * 8;
        [unroll] for (int y = 0; y <= 2; ++y)
            [unroll] for (int x = 0; x <= 2; ++x) keep = keep || mask_hud_gs[(l.y + y) * 10 + l.x + x] != 0;
    }
    const bool hud = keep;
    if (plain) { mask_u[id.xy] = hud ? 1.0 : 0.0; return; }
    if (flags & 512) {
        // The share of the turn followed: the warp moves the spot by that much of its motion; held only the HUD. (As
        // character/weapon where it follows under half of its band's share: kept out of the background memory, XPAR frame
        // generation - 0.75 where held, under 0.1, 0.7 where it follows a little: the mask view shows only what is held, see
        // cs_tint. Not where the scenery itself follows little: the ground at an orbited character's distance - Elden Ring
        // 0.12-0.16 of the turn, RE2's floor beside Claire 0.23 - was marked by its share alone, under half, and the memory
        // never took it in: 39% of the screen in RE2, the gaps beside her filled with streaks of her outline instead)
        const float4 share = mask_share(uv);
        // (held in a sight: 0.96 - held like the HUD by the warp, which reads > 0.9 from this mask - see ow_mask_at; an
        // outline 0.95 - not held, see ow_held)
        bool sight = false, outline = false;
        // (the outline: not where the share holds already - only where it would slide off)
        // (flag 4096: only on what the share counts as scenery - not carried, see mask_carried: an edge against the road
        // that would slide off with it, Cyberpunk's hand. Within a character that follows part of the turn - hair, hands -
        // what borders a nearer strand is the character itself: held, it parted from the rest of it, RE2 Claire)
        if (flags & 536870912u) {
            // (flag 536870912 - set_progressive_exact: the same tests in turn, each only where the ones before passed - HLSL's &&
            // reads both sides: the sight's 25 reads and the outline's 8-24 at every pixel)
            [branch] if (!hud) {
                sight = mask_in_sight(pr);
                [branch] if (!sight && share.x >= 0.1 && (!(flags & 4096) || !mask_carried(pr))) outline = mask_next_to_carried(pr);
            }
        } else {
            sight = !hud && mask_in_sight(pr);
            outline = !hud && !sight && share.x >= 0.1 && (!(flags & 4096) || !mask_carried(pr)) && mask_next_to_carried(pr);
        }
        // (flag 8192, default: 0.73 - carried, held by the warp - share under 1/60, see ow_mask_at - beside a carried render
        // pixel it moves a little: not held, see ow_held. Held, it stayed where the frame had it while the part beside it moved
        // a few pixels with its share - a crack with the floor behind, RE2 Claire's hair and hands while turning; scored
        // between game frames, character false edges -1% to -9%. Held elsewhere: carried pixels freed everywhere left a
        // striped copy of Cyberpunk's hand edge on the road (capture 19) - its hand does not border a moving part)
        float carried = !mask_carried(pr) ? 0.0 : share.x < 0.1 ? 0.75 : 0.7;
        if ((flags & 8192) && carried > 0.7 && mask_share_t.Load(int3(pr, 0)).x < 1.0 / 60.0) {
            const int2 lo = int2(rect.xy), hi = int2(rect.xy + rect.zw) - 1;
            [unroll] for (int k = 0; k < 9; ++k) {
                if (k == 4) continue;
                const float4 n = mask_share_t.Load(int3(clamp(pr + int2(k % 3 - 1, k / 3 - 1), lo, hi), 0));
                if (n.w >= 0.5 && n.x >= 1.0 / 60.0) carried = 0.73;
            }
        }
        mask_u[id.xy] = hud ? 1.0 : sight ? 0.96 : outline ? 0.95 : carried;
        return;
    }
    // Preserve the existing scRGB exclusion (bit 32768 is supplied by x_dispatch).
    if (!keep && (flags & 8) && !(flags & 32768)) keep = mask_attached_t.Load(int3(pr, 0)) > 0.5;
    mask_u[id.xy] = hud ? 1.0 : keep ? 0.75 : 0.0;
}

// HUD from the upscaler's output (opt-in). The upscaler's output is the scene before post-processing
// and HUD; the game's frame is that scene tone-mapped and post-processed, plus the HUD. Predict the
// frame from the scene and what the prediction misses is HUD, in this very frame. The model only holds
// what tone mapping generally does:
//  - a tone curve per channel over the whole screen;
//  - highlights washing out towards grey/white (filmic and ACES-style tone mappers): per brightness
//    level, how far the colour moves towards that level's grey - only in bright levels, where it
//    happens; in dark ones HUD over dark scenery would teach it the HUD;
//  - a smooth affine colour correction per 128 px tile (vignette, damage tint, bloom).
// Fits sample every fourth pixel (kStride; every eighth tried 2026-11-07: too few samples on a small washed-out highlight, taken
// for HUD - pipeline test N); each is fitted first from every pixel, then again without the pixels the previous stage missed
// (the HUD must not bend them).
// rect: x predictor/curve read, y slot or tile set written, z which pixels count (0 all, 1 near curve 0,
// 2 near tile set 0 over predictor 1); grid: tile counts.
Texture2D<float4> sc_frame_t : register(t0);
Texture2D<float4> sc_scene_t : register(t1);
RWTexture2D<float> sc_hud_u : register(u0);
RWByteAddressBuffer sc_fit_u : register(u1);
static const uint kBins = 64, kTile = 128, kMaxTiles = 4096, kStride = 4;
// Byte offsets in the fit buffer.
static const uint kCurveAcc = 0;                                  // 3 curves x 3 ch x 64 bins x (sum, count)
static const uint kMeanBase = kCurveAcc + 3 * kBins * 3 * 2 * 4;   // 3 curves x 3 ch x 64 means
static const uint kDesatAcc = kMeanBase + 3 * kBins * 3 * 4;       // 2 x 64 bins x (grey sum, count, k num, k den)
static const uint kDesatBase = kDesatAcc + 2 * kBins * 4 * 4;      // 2 x 64 bins x (grey, k)
static const uint kTileBase = kDesatBase + 2 * kBins * 2 * 4;      // 2 tile sets x tiles x 3 ch x (a, b)
static const uint kHudCount = kTileBase + 2 * kMaxTiles * 3 * 2 * 4;
static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);
static const float kHighlight = 0.5;  // grey level (display) from which highlights may wash out
float bin_pos(float v) { return (log2(max(v, 1.0 / 4096.0)) + 12.0) * (float(kBins) / 20.0); }
uint bin_of(float v) { return min(uint(max(bin_pos(v), 0.0)), kBins - 1); }
float mean_of(uint slot, uint c, int b) { return asfloat(sc_fit_u.Load(kMeanBase + ((slot * 3 + c) * kBins + uint(b)) * 4)); }
// The curve and its slope per doubling of the scene value.
float curve_slope(uint slot, uint c, float v, out float slope) {
    const float f = bin_pos(v) - 0.5, fl = floor(f);
    const int i0 = clamp(int(fl), 0, int(kBins) - 1), i1 = clamp(int(fl) + 1, 0, int(kBins) - 1);
    const float m0 = mean_of(slot, c, i0), m1 = mean_of(slot, c, i1);
    slope = (m1 - m0) * (float(kBins) / 20.0);
    return lerp(m0, m1, saturate(f - fl));
}
float curve(uint slot, uint c, float v) { float s; return curve_slope(slot, c, v, s); }
float3 curve3(uint slot, float3 s) { return float3(curve(slot, 0, s.r), curve(slot, 1, s.g), curve(slot, 2, s.b)); }
float grey_of(uint d, int b) { return asfloat(sc_fit_u.Load(kDesatBase + ((d * kBins + uint(b)) * 2) * 4)); }
float wash_of(uint d, int b) { return asfloat(sc_fit_u.Load(kDesatBase + ((d * kBins + uint(b)) * 2 + 1) * 4)); }
// Curve, then washed towards the grey of the scene's brightness level.
float3 washed(uint d, uint slot, float3 s) {
    const float3 a = curve3(slot, s);
    const float f = bin_pos(dot(s, kLuma)) - 0.5, fl = floor(f);
    const int i0 = clamp(int(fl), 0, int(kBins) - 1), i1 = clamp(int(fl) + 1, 0, int(kBins) - 1);
    const float t = saturate(f - fl);
    const float grey = lerp(grey_of(d, i0), grey_of(d, i1), t), k = lerp(wash_of(d, i0), wash_of(d, i1), t);
    return a + k * (grey - a);
}
// Predictor 1: curve 1 + wash-out 0; predictor 2: curve 2 + wash-out 1.
float3 predictor(uint sel, float3 s) { return sel == 1 ? washed(0, 1, s) : washed(1, 2, s); }
// Tile correction (a, b per channel), bilinear between tile centres.
void correction(uint set, uint2 p, out float3 a, out float3 b) {
    const float2 t = (float2(p) + 0.5) / float(kTile) - 0.5;
    const float2 fl = floor(t), f = saturate(t - fl);
    const int2 last = int2(grid) - 1;
    a = 0; b = 0;
    [unroll] for (int k = 0; k < 4; ++k) {
        const int2 q = clamp(int2(fl) + int2(k & 1, k >> 1), int2(0, 0), last);
        const float w = ((k & 1) ? f.x : 1 - f.x) * ((k >> 1) ? f.y : 1 - f.y);
        const uint base = kTileBase + ((set * kMaxTiles + uint(q.y) * grid.x + uint(q.x)) * 3) * 8;
        [unroll] for (uint c = 0; c < 3; ++c) {
            a[c] += w * asfloat(sc_fit_u.Load(base + c * 8));
            b[c] += w * asfloat(sc_fit_u.Load(base + c * 8 + 4));
        }
    }
}
float miss(float3 frame, float3 pred) { const float3 d = abs(frame - pred); return max(d.r, max(d.g, d.b)); }
bool counts(uint rule, uint2 p, float3 frame, float3 scene) {
    if (rule == 1) return miss(frame, curve3(0, scene)) < 0.1;
    if (rule == 2) { float3 a, b; correction(0, p, a, b); return miss(frame, a * predictor(1, scene) + b) < 0.08; }
    return true;
}
[numthreads(64, 1, 1)] void cs_scene_clear(uint3 id : SV_DispatchThreadID) {
    for (uint i = id.x; i < 3 * kBins * 3 * 2; i += 64) sc_fit_u.Store(kCurveAcc + i * 4, 0);
    for (uint j = id.x; j < 2 * kBins * 4; j += 64) sc_fit_u.Store(kDesatAcc + j * 4, 0);
    if (id.x == 0) sc_fit_u.Store(kHudCount, 0);
}
bool sample_at(uint3 id, out uint2 p, out float3 frame, out float3 scene) {
    p = id.xy * kStride;
    frame = 0; scene = 0;
    if (any(p >= out_size)) return false;
    frame = seen(sc_frame_t.Load(int3(p, 0)).rgb);
    scene = max(sc_scene_t.Load(int3(p, 0)).rgb, 0);
    return true;
}
// Tone curve rect.y: mean frame value per scene-value bin, per channel.
groupshared uint sc_bins[kBins * 3 * 2];
[numthreads(8, 8, 1)] void cs_scene_accum(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex) {
    for (uint i = gi; i < kBins * 3 * 2; i += 64) sc_bins[i] = 0;
    GroupMemoryBarrierWithGroupSync();
    uint2 p; float3 frame, scene;
    if (sample_at(id, p, frame, scene) && counts(rect.z, p, frame, scene))
        [unroll] for (uint c = 0; c < 3; ++c) {
            const uint b = bin_of(scene[c]);
            InterlockedAdd(sc_bins[(c * kBins + b) * 2], uint(saturate(frame[c]) * 1024.0 + 0.5));
            InterlockedAdd(sc_bins[(c * kBins + b) * 2 + 1], 1);
        }
    GroupMemoryBarrierWithGroupSync();
    for (uint j = gi; j < kBins * 3 * 2; j += 64)
        if (sc_bins[j]) sc_fit_u.InterlockedAdd(kCurveAcc + (rect.y * kBins * 3 * 2 + j) * 4, sc_bins[j]);
}
// Mean per bin; empty bins take the line between their nearest filled neighbours. `acc`: word index of
// bin 0's (sum, count) pair; `stride`: words between bins.
float filled_mean(uint acc, uint stride, uint b) {
    int lo = -1, hi = -1;
    for (int k = int(b); k >= 0; --k) if (sc_fit_u.Load((acc + uint(k) * stride + 1) * 4)) { lo = k; break; }
    for (int m = int(b); m < int(kBins); ++m) if (sc_fit_u.Load((acc + uint(m) * stride + 1) * 4)) { hi = m; break; }
    if (lo < 0 && hi < 0) return 0;
    const int l = lo >= 0 ? lo : hi, h = hi >= 0 ? hi : lo;
    const uint el = (acc + uint(l) * stride) * 4, eh = (acc + uint(h) * stride) * 4;
    const float vl = float(sc_fit_u.Load(el)) / 1024.0 / float(sc_fit_u.Load(el + 4));
    const float vh = float(sc_fit_u.Load(eh)) / 1024.0 / float(sc_fit_u.Load(eh + 4));
    return h > l ? lerp(vl, vh, float(int(b) - l) / float(h - l)) : vl;
}
[numthreads(64, 3, 1)] void cs_scene_finish(uint3 id : SV_DispatchThreadID) {
    const uint b = id.x, c = id.y;
    const float v = filled_mean(kCurveAcc / 4 + (rect.y * 3 + c) * kBins * 2, 2, b);
    sc_fit_u.Store(kMeanBase + ((rect.y * 3 + c) * kBins + b) * 4, asuint(v));
}
// Wash-out rect.y, step 1: the frame's grey (luminance) per scene-luminance bin.
groupshared uint sc_grey[kBins * 2];
[numthreads(8, 8, 1)] void cs_scene_grey(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex) {
    for (uint i = gi; i < kBins * 2; i += 64) sc_grey[i] = 0;
    GroupMemoryBarrierWithGroupSync();
    uint2 p; float3 frame, scene;
    if (sample_at(id, p, frame, scene) && counts(rect.z, p, frame, scene)) {
        const uint b = bin_of(dot(scene, kLuma));
        InterlockedAdd(sc_grey[b * 2], uint(saturate(dot(frame, kLuma)) * 1024.0 + 0.5));
        InterlockedAdd(sc_grey[b * 2 + 1], 1);
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint j = gi; j < kBins * 2; j += 64)
        if (sc_grey[j]) sc_fit_u.InterlockedAdd(kDesatAcc + ((rect.y * kBins + j / 2) * 4 + (j & 1)) * 4, sc_grey[j]);
}
[numthreads(64, 1, 1)] void cs_scene_grey_finish(uint3 id : SV_DispatchThreadID) {
    const uint b = id.x;
    const float grey = filled_mean(kDesatAcc / 4 + rect.y * kBins * 4, 4, b);
    sc_fit_u.Store(kDesatBase + ((rect.y * kBins + b) * 2) * 4, asuint(grey));
}
// Step 2: per bin, how far the curve's colour moves towards that grey (least squares over channels).
groupshared int sc_num[kBins];
groupshared uint sc_den[kBins];
[numthreads(8, 8, 1)] void cs_scene_wash(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex) {
    sc_num[gi] = 0; sc_den[gi] = 0;  // 64 threads, 64 bins
    GroupMemoryBarrierWithGroupSync();
    uint2 p; float3 frame, scene;
    if (sample_at(id, p, frame, scene) && counts(rect.z, p, frame, scene)) {
        const uint b = bin_of(dot(scene, kLuma));
        const float3 a = curve3(rect.x, scene), towards = grey_of(rect.y, int(b)) - a;
        InterlockedAdd(sc_num[b], int(round(dot(frame - a, towards) * 1024.0)));
        InterlockedAdd(sc_den[b], uint(dot(towards, towards) * 1024.0 + 0.5));
    }
    GroupMemoryBarrierWithGroupSync();
    if (sc_den[gi]) {
        sc_fit_u.InterlockedAdd(kDesatAcc + ((rect.y * kBins + gi) * 4 + 2) * 4, asuint(sc_num[gi]));
        sc_fit_u.InterlockedAdd(kDesatAcc + ((rect.y * kBins + gi) * 4 + 3) * 4, sc_den[gi]);
    }
}
[numthreads(64, 1, 1)] void cs_scene_wash_finish(uint3 id : SV_DispatchThreadID) {
    const uint b = id.x, acc = kDesatAcc + (rect.y * kBins + b) * 16;
    const float num = float(asint(sc_fit_u.Load(acc + 8))), den = float(sc_fit_u.Load(acc + 12));
    float k = den > 0 ? saturate(num / den) : 0.0;
    if (grey_of(rect.y, int(b)) < kHighlight) k = 0;
    sc_fit_u.Store(kDesatBase + ((rect.y * kBins + b) * 2 + 1) * 4, asuint(k));
}
groupshared float sc_red[256];
groupshared float sc_tot[13];
[numthreads(16, 16, 1)] void cs_scene_tiles(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID, uint gi : SV_GroupIndex) {
    float v[13];
    [unroll] for (uint q = 0; q < 13; ++q) v[q] = 0;
    for (uint y = 0; y < kTile / (16 * kStride); ++y)  // (16x16 threads over the tile, a sample every kStride px)
        for (uint x = 0; x < kTile / (16 * kStride); ++x) {
            const uint2 p = gid.xy * kTile + (tid.xy * (kTile / (16 * kStride)) + uint2(x, y)) * kStride;
            if (any(p >= out_size)) continue;
            const float3 frame = seen(sc_frame_t.Load(int3(p, 0)).rgb), scene = max(sc_scene_t.Load(int3(p, 0)).rgb, 0);
            if (!counts(rect.z, p, frame, scene)) continue;
            const float3 pr = predictor(rect.x, scene);
            [unroll] for (uint c = 0; c < 3; ++c) {
                v[c * 4] += pr[c]; v[c * 4 + 1] += frame[c]; v[c * 4 + 2] += pr[c] * pr[c]; v[c * 4 + 3] += pr[c] * frame[c];
            }
            v[12] += 1;
        }
    [unroll] for (uint k = 0; k < 13; ++k) {
        sc_red[gi] = v[k];
        GroupMemoryBarrierWithGroupSync();
        for (uint s = 128; s > 0; s >>= 1) {
            if (gi < s) sc_red[gi] += sc_red[gi + s];
            GroupMemoryBarrierWithGroupSync();
        }
        if (gi == 0) sc_tot[k] = sc_red[0];
        GroupMemoryBarrierWithGroupSync();
    }
    if (gi != 0) return;
    const float n = sc_tot[12];
    const uint base = kTileBase + ((rect.y * kMaxTiles + gid.y * grid.x + gid.x) * 3) * 8;
    [unroll] for (uint c = 0; c < 3; ++c) {
        float a = 1, b = 0;
        if (n >= float(kTile * kTile / (kStride * kStride * 8))) {  // an eighth of the tile's samples
            const float sp = sc_tot[c * 4], sf = sc_tot[c * 4 + 1], spp = sc_tot[c * 4 + 2], spf = sc_tot[c * 4 + 3];
            const float var = spp - sp * sp / n;
            a = var > 1e-4 * n ? clamp((spf - sp * sf / n) / var, 0.4, 2.5) : 1.0;
            b = (sf - a * sp) / n;
        }
        sc_fit_u.Store(base + c * 8, asuint(a));
        sc_fit_u.Store(base + c * 8 + 4, asuint(b));
    }
}
// Final prediction (predictor 2, tile set 1) at full resolution. The tolerance grows with the
// prediction's own gradient (sharpening, sub-pixel differences between the two images): the tone
// curve's slope times the scene's gradient, per channel.
groupshared uint sc_hud_pixels;
// What every pixel of the group reads, loaded once per group: curve 2, wash-out 1, and tile set 1 at the
// group's four tile centres (a group of 8x8 never straddles a tile centre: 64 is a multiple of 8).
groupshared float sh_mean[3 * kBins], sh_grey[kBins], sh_wash[kBins], sh_tile[4 * 6];
float sh_curve_slope(uint c, float v, out float slope) {
    const float f = bin_pos(v) - 0.5, fl = floor(f);
    const int i0 = clamp(int(fl), 0, int(kBins) - 1), i1 = clamp(int(fl) + 1, 0, int(kBins) - 1);
    const float m0 = sh_mean[c * kBins + uint(i0)], m1 = sh_mean[c * kBins + uint(i1)];
    slope = (m1 - m0) * (float(kBins) / 20.0);
    return lerp(m0, m1, saturate(f - fl));
}
float3 sh_predictor(float3 s) {  // predictor(2): curve 2, then wash-out 1
    float unused;
    const float3 a = float3(sh_curve_slope(0, s.r, unused), sh_curve_slope(1, s.g, unused), sh_curve_slope(2, s.b, unused));
    const float f = bin_pos(dot(s, kLuma)) - 0.5, fl = floor(f);
    const int i0 = clamp(int(fl), 0, int(kBins) - 1), i1 = clamp(int(fl) + 1, 0, int(kBins) - 1);
    const float t = saturate(f - fl);
    const float grey = lerp(sh_grey[i0], sh_grey[i1], t), k = lerp(sh_wash[i0], sh_wash[i1], t);
    return a + k * (grey - a);
}
// (origin: the group's first pixel - 8x8 pixels a group in cs_scene_fill, 16x16 in cs_scene_hud; a group never straddles a tile
// centre either way: 64 is a multiple of 16)
void sh_load(uint2 origin, uint gi) {
    for (uint i = gi; i < 3 * kBins; i += 64) sh_mean[i] = mean_of(2, i / kBins, int(i % kBins));
    sh_grey[gi] = grey_of(1, int(gi));  // 64 threads, 64 bins
    sh_wash[gi] = wash_of(1, int(gi));
    const float2 t0 = (float2(origin) + 0.5) / float(kTile) - 0.5;
    const int2 fl0 = int2(floor(t0));
    if (gi < 24) {  // corner k, channel c, a or b
        const uint k = gi / 6, c = (gi % 6) / 2, ab = gi & 1;
        const int2 q = clamp(fl0 + int2(k & 1, k >> 1), int2(0, 0), int2(grid) - 1);
        sh_tile[gi] = asfloat(sc_fit_u.Load(kTileBase + ((1 * kMaxTiles + uint(q.y) * grid.x + uint(q.x)) * 3) * 8 + c * 8 + ab * 4));
    }
}
// Tile correction (set 1), bilinear between tile centres.
void sh_tile_ab(uint2 id, out float3 a, out float3 b) {
    const float2 t = (float2(id) + 0.5) / float(kTile) - 0.5;
    const float2 f = saturate(t - floor(t));
    a = 0; b = 0;
    [unroll] for (int k = 0; k < 4; ++k) {
        const float w = ((k & 1) ? f.x : 1 - f.x) * ((k >> 1) ? f.y : 1 - f.y);
        [unroll] for (uint c = 0; c < 3; ++c) { a[c] += w * sh_tile[k * 6 + c * 2]; b[c] += w * sh_tile[k * 6 + c * 2 + 1]; }
    }
}
// (2x2 pixels a thread, 16x16 a group, 2026-11-07: the tables each group loads - sh_load - serve four times the pixels; every pixel
// decided as before, at full size - averaged to half the size, a washed-out highlight's edges were taken for HUD and the fill came
// out twice as far off, pipeline tests N and P. Metro 2033 Redux at 4K: the detection ~4 ms of the presenter's GPU per game frame)
[numthreads(8, 8, 1)] void cs_scene_hud(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
    if (gi == 0) sc_hud_pixels = 0;
    sh_load(gid.xy * 16, gi);
    GroupMemoryBarrierWithGroupSync();
    uint found = 0;
    [unroll] for (uint k = 0; k < 4; ++k) {
        const uint2 q = id.xy * 2 + uint2(k & 1, k >> 1);
        if (any(q >= out_size)) continue;
        float3 a, b;
        sh_tile_ab(q, a, b);
        const int2 p = int2(q), last = int2(out_size) - 1;
        const float3 scene = max(sc_scene_t.Load(int3(p, 0)).rgb, 0);
        float3 slope;
        sh_curve_slope(0, scene.r, slope.r); sh_curve_slope(1, scene.g, slope.g); sh_curve_slope(2, scene.b, slope.b);
        const float3 pred = a * sh_predictor(scene) + b;
        float3 ls[4];
        const int2 offs[4] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)};
        [unroll] for (uint j = 0; j < 4; ++j)
            ls[j] = log2(max(sc_scene_t.Load(int3(clamp(p + offs[j], int2(0, 0), last), 0)).rgb, 1.0 / 4096.0));
        const float3 g = max(abs(ls[1] - ls[0]), abs(ls[3] - ls[2]));
        const float gradient = dot(abs(a * slope) * g, float3(1, 1, 1) / 3.0);
        const bool hud = miss(seen(sc_frame_t.Load(int3(p, 0)).rgb), pred) > 0.06 + 0.5 * gradient;
        sc_hud_u[q] = hud ? 1.0 : 0.0;
        found += hud ? 1u : 0u;
    }
    if (found) InterlockedAdd(sc_hud_pixels, found);
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0 && sc_hud_pixels) sc_fit_u.InterlockedAdd(kHudCount, sc_hud_pixels);
}

SamplerState ow_linear : register(s0);  // bilinear, clamped to the edge


// XPAR's own motion estimation, for games that give depth but no motion vectors (no DLSS or FSR: depth
// from ReShade). From the picture of this game frame and of the one before: for every pixel of a grid
// half the render grid's size, where that pixel was in the previous frame.
//  - Both pictures as brightness, in a pyramid of 5 levels (each half the one before; all in one texture,
//    level 0 at the origin and the others stacked to its right).
//  - Coarse to fine. At the coarsest level every pixel first tries whole-pixel displacements of its 5x5
//    window (fast turns: up to 12 px there, 384 px of the render grid). Then, level by level, the
//    displacement is refined (Lucas-Kanade, inverse-compositional: the brightness gradients of this frame,
//    one bilinear sample of the previous frame per window pixel, the window sharing one displacement),
//    with a 3x3 median after every level.
//  - A pixel's displacement counts as known (confident) where its window has detail in both directions
//    and the two frames agree there once matched; rain, water, flat sky and moving things do not.
// Motion vectors in uv to the previous frame (as a game's) go to the motion texture; the camera is
// estimated from the confident ones.
// grid: level 0 size; rect.x: level; rect.y: 1 = take the displacement from the coarser level (x2).
static const uint kFlowLevels = 5;
static const int kFlowWindow = 2;        // 5x5
static const float kFlowNoise = 1e-5;    // brightness gradient energy below which a window has no detail
static const float kFlowRatio = 0.8;     // left-over difference allowed per unit of detail
uint2 fl_size(uint k) { return max(grid >> k, uint2(1, 1)); }
uint2 fl_origin(uint k) {
    if (k == 0) return uint2(0, 0);
    uint y = 0;
    for (uint j = 1; j < k; ++j) y += fl_size(j).y;
    return uint2(grid.x, y);
}
float2 fl_atlas() { return float2(grid.x + fl_size(1).x, grid.y); }
// (flags bit 0: the picture is linear HDR - compressed so that dark and bright detail weigh alike)
float fl_tone(float3 c) {
    const float l = dot(max(c, 0), float3(0.299, 0.587, 0.114));
    return (flags & 1) ? sqrt(l / (1.0 + l)) : l;
}
Texture2D<float4> fl_color_t : register(t0);
RWTexture2D<float> fl_luma_u : register(u0);
// Level 0 from the picture (the part of it each pixel stands for, averaged: bilinear taps two source pixels apart), the
// coarser levels each from the 2x2 pixels of the level below, in the group's shared memory: one 16x16 group of level 0
// makes one pixel of level 4. (Each level from the picture itself read the whole picture once per level - up to 1024
// taps per pixel at the coarsest, a few threads holding up the pass: 0.7 ms at 4K. Where a level's span is a whole
// number of taps - the render grid half the output, as usual - the averages are the same.)
groupshared float fl_gs[256];
[numthreads(16, 16, 1)] void cs_flow_luma(uint3 id : SV_DispatchThreadID, uint3 gt : SV_GroupThreadID) {
    float v = 0;
    if (all(id.xy < grid)) {
        const float2 span = float2(out_size) / float2(grid);
        const int n = clamp(int(ceil(max(span.x, span.y) * 0.5)), 1, 32);
        [loop] for (int j = 0; j < n; ++j)
            [loop] for (int i = 0; i < n; ++i)
                v += fl_tone(fl_color_t.SampleLevel(ow_linear, (float2(id.xy) + (float2(i, j) + 0.5) / float(n)) * span / float2(out_size), 0).rgb);
        v /= float(n * n);
        fl_luma_u[id.xy] = v;
    }
    const uint g = gt.y * 16 + gt.x;
    fl_gs[g] = v;
    [unroll] for (uint k = 1; k < kFlowLevels; ++k) {
        GroupMemoryBarrierWithGroupSync();
        const uint h = 1u << (k - 1);
        const bool lead = all((gt.xy & ((h << 1) - 1)) == 0);
        float r = 0;
        if (lead) r = 0.25 * (fl_gs[g] + fl_gs[g + h] + fl_gs[g + h * 16] + fl_gs[g + h * 16 + h]);
        GroupMemoryBarrierWithGroupSync();
        if (lead) {
            fl_gs[g] = r;
            const uint2 q = id.xy >> k;
            if (all(q < fl_size(k))) fl_luma_u[fl_origin(k) + q] = r;
        }
    }
}
// Brightness and its gradients (x: brightness, y/z: central differences, 0 on a level's border).
Texture2D<float> fl_luma_t : register(t0);
RWTexture2D<float4> fl_feat_u : register(u0);
[numthreads(8, 8, 1)] void cs_flow_feat(uint3 id : SV_DispatchThreadID) {
    uint k = 0;
    int2 p = int2(id.xy);
    if (id.x >= grid.x) {
        bool found = false;
        for (uint j = 1; j < kFlowLevels && !found; ++j) {
            const uint2 o = fl_origin(j), s = fl_size(j);
            if (all(id.xy >= o) && all(id.xy < o + s)) { k = j; p = int2(id.xy - o); found = true; }
        }
        if (!found) return;
    } else if (id.y >= grid.y) return;
    const int2 o = int2(fl_origin(k)), last = int2(fl_size(k)) - 1;
    const float gx = (p.x > 0 && p.x < last.x) ? 0.5 * (fl_luma_t.Load(int3(o + p + int2(1, 0), 0)) - fl_luma_t.Load(int3(o + p - int2(1, 0), 0))) : 0.0;
    const float gy = (p.y > 0 && p.y < last.y) ? 0.5 * (fl_luma_t.Load(int3(o + p + int2(0, 1), 0)) - fl_luma_t.Load(int3(o + p - int2(0, 1), 0))) : 0.0;
    fl_feat_u[id.xy] = float4(fl_luma_t.Load(int3(o + p, 0)), gx, gy, 0);
}
Texture2D<float4> fl_feat_t : register(t0);   // this frame: brightness and gradients
Texture2D<float> fl_prev_t : register(t1);    // the previous frame's brightness
Texture2D<float4> fl_flow_t : register(t2);   // displacement so far (px of its level), z: confident
Texture2D<float4> fl_ui_t : register(t3);     // (flag 4: the game's HUD layer - its coverage in x with flag 8, else in w)
RWTexture2D<float4> fl_flow_u : register(u0);
// (flag 4, the confidence pass: not where the game's HUD layer covers the window - anything over 2%, faint panels too.
// Still on the screen while the scenery moves under it, the HUD made the windows over it match standing still: the scenery
// under a faint panel seemed to stop and the masks and the camera estimate took it at its word - so faint panels were
// held in games without motion vectors (synthetic, estimated motion: +21% with them seen through). Unknown, those pixels
// take their motion from the scenery around them, as flat walls and sky do - see cs_flow_fill)
bool fl_under_hud(int2 p, int2 size) {
    [unroll] for (int j = 0; j < 9; ++j) {
        const float2 q = (float2(p) + 0.5 + float2(j % 3 - 1, j / 3 - 1) * float(kFlowWindow)) / float2(size);
        const float4 v = fl_ui_t.SampleLevel(ow_linear, saturate(q), 0);
        if (((flags & 8) ? v.x : v.w) > 0.02) return true;
    }
    return false;
}
// The previous frame's brightness at a position of level k (pixel centres at +0.5), clamped to the level.
float fl_prev(uint k, float2 pos) {
    const float2 s = float2(fl_size(k));
    return fl_prev_t.SampleLevel(ow_linear, (float2(fl_origin(k)) + clamp(pos, 0.5, s - 0.5)) / fl_atlas(), 0);
}
[numthreads(8, 8, 1)] void cs_flow_search(uint3 id : SV_DispatchThreadID) {
    const uint k = rect.x;
    const int2 size = int2(fl_size(k)), o = int2(fl_origin(k));
    if (any(int2(id.xy) >= size)) return;
    float c[25];
    [unroll] for (int j = 0; j < 25; ++j)
        c[j] = fl_feat_t.Load(int3(o + clamp(int2(id.xy) + int2(j % 5 - 2, j / 5 - 2), int2(0, 0), size - 1), 0)).x;
    const int reach = int(rect.z);
    float best = 1e9;
    int2 shift = int2(0, 0);
    [loop] for (int sy = -reach; sy <= reach; ++sy)
        [loop] for (int sx = -reach; sx <= reach; ++sx) {
            float e = 1e-4 * float(abs(sx) + abs(sy)) * 25.0;  // (equal matches: the smaller displacement)
            [unroll] for (int j = 0; j < 25; ++j) {
                const int2 q = clamp(clamp(int2(id.xy) + int2(j % 5 - 2, j / 5 - 2), int2(0, 0), size - 1) + int2(sx, sy), int2(0, 0), size - 1);
                e += abs(c[j] - fl_prev_t.Load(int3(o + q, 0)));
            }
            if (e < best) { best = e; shift = int2(sx, sy); }
        }
    fl_flow_u[id.xy] = float4(shift, 0, 0);
}
// ...the same search, a group per pixel (the coarsest level, reach 12: 625 shifts). One thread a pixel left most of the GPU
// idle - ~500 pixels at a 960x540 render, 8 groups - each thread through all 625 shifts in turn: 0.77 ms a game frame,
// the costliest pass of XPAR's own motion estimate. Here the 64 threads take every 64th shift each, and the group keeps the
// smallest error, the earlier shift on a tie: each shift's error summed as above, in the same order - the same result.
groupshared float fs_err[64];
groupshared int fs_at[64];
[numthreads(64, 1, 1)] void cs_flow_search_par(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
    const uint k = rect.x;
    const int2 size = int2(fl_size(k)), o = int2(fl_origin(k));
    const int2 p = int2(gid.xy);  // (one group per pixel of the level: always inside it)
    float c[25];
    [unroll] for (int j = 0; j < 25; ++j)
        c[j] = fl_feat_t.Load(int3(o + clamp(p + int2(j % 5 - 2, j / 5 - 2), int2(0, 0), size - 1), 0)).x;
    const int reach = int(rect.z), side = 2 * reach + 1;
    float best = 1e9;
    int at = 0x7fffffff;
    [loop] for (int i = int(gi); i < side * side; i += 64) {
        const int sx = i % side - reach, sy = i / side - reach;
        float e = 1e-4 * float(abs(sx) + abs(sy)) * 25.0;  // (equal matches: the smaller displacement)
        [unroll] for (int j2 = 0; j2 < 25; ++j2) {
            const int2 q = clamp(clamp(p + int2(j2 % 5 - 2, j2 / 5 - 2), int2(0, 0), size - 1) + int2(sx, sy), int2(0, 0), size - 1);
            e += abs(c[j2] - fl_prev_t.Load(int3(o + q, 0)));
        }
        if (e < best) { best = e; at = i; }
    }
    fs_err[gi] = best; fs_at[gi] = at;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint s = 32; s > 0; s >>= 1) {
        if (gi < s) {
            const float e2 = fs_err[gi + s];
            const int a2 = fs_at[gi + s];
            if (e2 < fs_err[gi] || (e2 == fs_err[gi] && a2 < fs_at[gi])) { fs_err[gi] = e2; fs_at[gi] = a2; }
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (gi == 0) {
        const int a = fs_at[0];
        fl_flow_u[p] = float4(a == 0x7fffffff ? int2(0, 0) : int2(a % side - reach, a / side - reach), 0, 0);
    }
}
// One refinement of a pixel's displacement; z of the result: confident (written by the last pass, flags bit 1).
[numthreads(8, 8, 1)] void cs_flow_lk(uint3 id : SV_DispatchThreadID) {
    const uint k = rect.x;
    const int2 size = int2(fl_size(k)), o = int2(fl_origin(k));
    if (any(int2(id.xy) >= size)) return;
    float2 u;
    if (rect.y) {
        uint tw, th;
        fl_flow_t.GetDimensions(tw, th);
        const float2 coarse = float2(fl_size(k + 1));
        u = 2.0 * fl_flow_t.SampleLevel(ow_linear, clamp((float2(id.xy) + 0.5) / float2(size) * coarse, 0.5, coarse - 0.5) / float2(tw, th), 0).xy;
    } else {
        u = fl_flow_t.Load(int3(id.xy, 0)).xy;
    }
    // (flag 32, development - set_flow_stop: a level below the last one refined takes the coarser level's displacements as they are)
    if (flags & 32) { fl_flow_u[id.xy] = float4(u, 0, 0); return; }
    float sxx = 0, sxy = 0, syy = 0, bx = 0, by = 0, rr = 0;
    [loop] for (int dy = -kFlowWindow; dy <= kFlowWindow; ++dy)
        [loop] for (int dx = -kFlowWindow; dx <= kFlowWindow; ++dx) {
            const int2 q = clamp(int2(id.xy) + int2(dx, dy), int2(0, 0), size - 1);
            const float3 f = fl_feat_t.Load(int3(o + q, 0)).xyz;
            const float d = f.x - fl_prev(k, float2(q) + 0.5 + u);
            sxx += f.y * f.y; sxy += f.y * f.z; syy += f.z * f.z;
            bx += f.y * d; by += f.z * d; rr += d * d;
        }
    const float n = float((2 * kFlowWindow + 1) * (2 * kFlowWindow + 1));
    sxx /= n; sxy /= n; syy /= n; bx /= n; by /= n; rr /= n;
    if (flags & 2) {
        // Confident: detail in both directions (the smaller eigenvalue of the window's gradient matrix) and
        // little left between the two frames once matched.
        const float tr = sxx + syy;
        const float lmin = 0.5 * (tr - sqrt(max(tr * tr - 4.0 * (sxx * syy - sxy * sxy), 0.0)));
        const bool known = lmin > kFlowNoise && rr < kFlowRatio * lmin + kFlowNoise && !((flags & 4) && fl_under_hud(int2(id.xy), size));
        fl_flow_u[id.xy] = float4(u, known ? 1.0 : 0.0, 0);
        return;
    }
    const float lam = 1e-7;
    const float det = (sxx + lam) * (syy + lam) - sxy * sxy;
    float2 du = float2((syy + lam) * bx - sxy * by, (sxx + lam) * by - sxy * bx) / det;
    du *= min(1.0, threshold / max(length(du), 1e-9));  // (at most `threshold` px per refinement)
    fl_flow_u[id.xy] = float4(u + du, 0, 0);
}
[numthreads(8, 8, 1)] void cs_flow_median(uint3 id : SV_DispatchThreadID) {
    const int2 size = int2(fl_size(rect.x));
    if (any(int2(id.xy) >= size)) return;
    float2 v[9];
    [unroll] for (int j = 0; j < 9; ++j) v[j] = fl_flow_t.Load(int3(clamp(int2(id.xy) + int2(j % 3 - 1, j / 3 - 1), int2(0, 0), size - 1), 0)).xy;
    // (a sorting network for the median of 9, per component)
#define FL_SORT(a, b) { const float2 lo = min(v[a], v[b]); v[b] = max(v[a], v[b]); v[a] = lo; }
    FL_SORT(1, 2) FL_SORT(4, 5) FL_SORT(7, 8) FL_SORT(0, 1) FL_SORT(3, 4) FL_SORT(6, 7) FL_SORT(1, 2) FL_SORT(4, 5) FL_SORT(7, 8)
    FL_SORT(0, 3) FL_SORT(5, 8) FL_SORT(4, 7) FL_SORT(3, 6) FL_SORT(1, 4) FL_SORT(2, 5) FL_SORT(4, 7) FL_SORT(4, 2) FL_SORT(6, 4) FL_SORT(4, 2)
#undef FL_SORT
    fl_flow_u[id.xy] = float4(v[4], 0, 0);
}
// Where nothing is known (flat sand, sky, a plain wall) the displacement found is a guess, and the masks
// would take it at its word: ground that seems to stand still while the camera turns counts as attached
// to the camera. Those pixels take the displacement of the known ones around them instead: the known
// displacements are averaged down a pyramid (levels laid out like the brightness pyramid, in the
// displacement textures; z: how much of a pixel is known), and on the way back up every pixel that knows
// nothing takes the coarser level's. Displacements stay in level-0 px at every level.
// During a turn the side of the picture that has just come into view has no previous position at all,
// yet something there always matches something: once the pyramid's top says how the picture moved as a
// whole, a pixel that would have come from outside the previous picture is not known after all (mode 3),
// and the pyramid is built again without those.
// rect.x: the level written; rect.y: 0 average the level above it, 1 copy, 2 own where known, else from
// the coarser level, 3 level 0 without what came from outside (rect.z: the top level).
[numthreads(8, 8, 1)] void cs_flow_fill(uint3 id : SV_DispatchThreadID) {
    const uint k = rect.x;
    const int2 size = int2(fl_size(k)), o = int2(fl_origin(k));
    if (any(int2(id.xy) >= size)) return;
    float4 r = 0;
    if (rect.y == 0) {
        const int2 fs = int2(fl_size(k - 1)), fo = int2(fl_origin(k - 1));
        float3 sum = 0;
        [unroll] for (int j = 0; j < 4; ++j) {
            const float4 v = fl_flow_t.Load(int3(fo + min(int2(id.xy) * 2 + int2(j & 1, j >> 1), fs - 1), 0));
            sum += float3(v.xy * v.z, v.z);
        }
        if (sum.z > 0) r = float4(sum.xy / sum.z, sum.z * 0.25, 0);
    } else if (rect.y == 1) {
        r = fl_flow_t.Load(int3(o + int2(id.xy), 0));
    } else if (rect.y == 3) {
        r = fl_flow_t.Load(int3(id.xy, 0));
        const int2 ts = int2(fl_size(rect.z)), to = int2(fl_origin(rect.z));
        float3 whole = 0;
        [loop] for (int y = 0; y < ts.y; ++y)
            [loop] for (int x = 0; x < ts.x; ++x) {
                const float4 v = fl_flow_t.Load(int3(to + int2(x, y), 0));
                whole += float3(v.xy * v.z, v.z);
            }
        if (whole.z > 0) {
            const float2 from = float2(id.xy) + 0.5 + whole.xy / whole.z;
            if (any(from < 0.0) || any(from > float2(size))) r.z = 0;
        }
    } else {
        r = fl_flow_t.Load(int3(o + int2(id.xy), 0));
        if (r.z <= 0) {
            uint tw, th;
            fl_flow_t.GetDimensions(tw, th);
            const float2 cs = float2(fl_size(k + 1));
            const float2 at = float2(fl_origin(k + 1)) + clamp((float2(id.xy) + 0.5) / float2(size) * cs, 0.5, cs - 0.5);
            r = float4(fl_flow_t.SampleLevel(ow_linear, at / float2(tw, th), 0).xy, 0, 0);
        }
    }
    fl_flow_u[o + int2(id.xy)] = r;
}
// The motion texture (mv_size: its size, the render grid): uv to the previous frame. flags bit 2: no
// previous frame yet - no motion.
// flags bit 16: the game's vectors drawn only on what moves on its own (t3, its channels x and y as they come; clip_to_prev[0].xy:
// the value where nothing is drawn, mv_scale: its units in px of this grid). Where it drew, its own; elsewhere this, in its units. And
// what it drew counts as known (u1: level 0 of the confident displacements, z) - where XPAR's own is not trusted, a character's
// motion would not be seen as its own (cs_analyze), nor sampled for the camera.
RWTexture2D<float2> fl_motion_u : register(u0);
Texture2D<float2> fl_game_t : register(t3);
RWTexture2D<float4> fl_known_u : register(u1);
bool fl_drawn(uint2 p) {
    const float2 v = fl_game_t.Load(int3(p, 0)), clear = f16tof32(f32tof16(clip_to_prev[0].xy));  // (as the half floats hold it)
    return any(v != clear);
}
[numthreads(8, 8, 1)] void cs_flow_motion(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= mv_size)) return;
    float2 m = 0;
    if (!(flags & 4)) {
        uint tw, th;
        fl_flow_t.GetDimensions(tw, th);
        const float2 g = float2(grid);
        m = fl_flow_t.SampleLevel(ow_linear, clamp((float2(id.xy) + 0.5) / float2(mv_size) * g, 0.5, g - 0.5) / float2(tw, th), 0).xy / g;
    }
    if (flags & 16) {
        const bool drawn = fl_drawn(id.xy);
        fl_motion_u[id.xy] = drawn ? fl_game_t.Load(int3(id.xy, 0)) : m * float2(mv_size) / mv_scale;
        // (each pixel of level 0 once: by the thread at its first full pixel - known if any of its four was drawn)
        if (all((id.xy & 1) == 0)) {
            const uint2 q = id.xy / 2;
            if (all(q < grid)) {
                bool any_drawn = drawn;
                [unroll] for (uint k = 1; k < 4; ++k) {
                    const uint2 p = id.xy + uint2(k & 1, k >> 1);
                    any_drawn = any_drawn || (all(p < mv_size) && fl_drawn(p));
                }
                if (any_drawn) { float4 f = fl_known_u[q]; f.z = 1; fl_known_u[q] = f; }
            }
        }
        return;
    }
    fl_motion_u[id.xy] = m;
}
// The scenery's motion where the game drew none (its clear value: alpha, threshold), from depth and the camera found - as cs_analyze takes the camera's:
// what does not move on its own moves by that alone. mv_scale: raw -> uv, the analysis'. (Behind the camera a frame ago: left as estimated)
Texture2D<float> cf_depth_t : register(t0);
Texture2D<float2> cf_game_t : register(t1);
Texture2D<float4> cf_known_t : register(t2);  // (flag 2: XPAR's own estimate's displacements, level 0 - z: confident)
RWTexture2D<float2> cf_motion_u : register(u0);
[numthreads(8, 8, 1)] void cs_camera_fill(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= mv_size) || any(id.xy < rect.xy) || any(id.xy >= rect.xy + rect.zw)) return;
    if (!(flags & 1) && any(cf_game_t.Load(int3(id.xy, 0)) != f16tof32(f32tof16(float2(alpha, threshold))))) return;
    const float2 uv = (float2(id.xy - rect.xy) + 0.5) / float2(rect.zw);
    const float4 prev = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, cf_depth_t.Load(int3(id.xy, 0)), 1), clip_to_prev);
    if (prev.w <= 0) return;
    const float2 cam = (float2(prev.x / prev.w * 0.5 + 0.5, 0.5 - prev.y / prev.w * 0.5) - uv) / mv_scale;
    // (flag 1, development - set_camera_scenery: no game vectors, the motion here is XPAR's own estimate, filled. It stays where it
    // differs from the camera's by more than its own resolution - one pixel of its grid, two of the render grid: that pixel
    // moves on its own. Elsewhere the camera's, exact at the render grid)
    if (flags & 1) {
        const float2 d = (cf_motion_u[id.xy] - cam) * mv_scale * float2(rect.zw);
        // (flag 2: only where the estimate is confident - a guess filled in from around it, flat insides included, takes the camera's)
        const bool sure = !(flags & 2) || cf_known_t.Load(int3(min(id.xy / 2, out_size - 1), 0)).z > 0;
        if (sure && dot(d, d) > threshold) return;  // (threshold: the gate in render px, squared - 4 = 2 px)
    }
    cf_motion_u[id.xy] = cam;
}

// Debug view on the warped output: masked pixels magenta, HUD score still below the threshold green
// (learned HUD only, flag 1: with the upscaler's output there is nothing being learned).
Texture2D<unorm float> tint_mask_t : register(t0);
Texture2D<float> tint_score_t : register(t1);
RWTexture2D<float4> tint_u : register(u0);
[numthreads(8, 8, 1)] void cs_tint(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= out_size)) return;
    const float m = tint_mask_t.Load(int3(id.xy, 0)), s = tint_score_t.Load(int3(id.xy, 0));
    const float4 c = tint_u[id.xy];
    // (flag 2, the continuous warp - set_tether: only what it holds, the HUD)
    if ((flags & 2) ? m > 0.97 : m > 0.72) tint_u[id.xy] = float4(lerp(c.rgb, float3(1, 0, 1), 0.5), c.a);  // (held: not 0.7, see cs_mask)
    else if ((flags & 1) && s > 0.05) tint_u[id.xy] = float4(lerp(c.rgb, float3(0, 1, 0), 0.5 * saturate(s / 0.6)), c.a);
}
// Sequence recording (development, Renderer::record_frame): the game's picture shrunk by a whole factor (groups_x) to about
// 1080 lines - a box average, grid its size, out_size the picture's - and with flag 1 the HUD layer likewise: its coverage,
// or with its colour (RGBA - a layer that has one: see cs_layer_unblend) all four.
Texture2D<float4> rec_colour_t : register(t0);
Texture2D<float4> rec_ui_t : register(t1);
RWTexture2D<float4> rec_colour_u : register(u0);
RWTexture2D<float4> rec_ui_u : register(u1);
[numthreads(8, 8, 1)] void cs_rec_down(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= grid)) return;
    const uint f = max(groups_x, 1u);
    float3 c = 0;
    float4 u = 0;
    for (uint y = 0; y < f; ++y)
        for (uint x = 0; x < f; ++x) {
            const int3 q = int3(min(id.xy * f + uint2(x, y), out_size - 1), 0);
            c += rec_colour_t.Load(q).rgb;
            if (flags & 1) u += rec_ui_t.Load(q);
        }
    rec_colour_u[id.xy] = float4(c / float(f * f), 1);
    u /= float(f * f);
    // (a one-channel texture keeps x: the coverage there)
    rec_ui_u[id.xy] = (flags & 1) ? ((flags & 2) ? u : u.aaaa) : 0.0;
}
)";
}  // namespace fw
