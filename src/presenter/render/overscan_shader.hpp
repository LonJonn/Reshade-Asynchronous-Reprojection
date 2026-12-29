#pragma once
// E137: the final pass with overscan (shared/overscan.hpp): the middle of the wide picture enlarged to the screen, the game's HUD laid over it
// at its own pixels. Compiled after kShaders (`src`, the constants, vs and what is drawn over the picture are that one's).
#include <d3d12.h>

namespace fw {
inline constexpr char kShaderOverscan[] = R"(
cbuffer O : register(b1) {
    uint4 area;     // where the picture is in the frame (all of it but between black bars): x, y, w, h
    float shown;    // the share of it that is shown: 1 / (1 + 2 m / 100)
    uint over;      // 1 a HUD layer to lay over, 2 it is the game's own: its colour from the two pictures, 4 wherever they differ, 8 black bars
};
Texture2D<float4> over_hud : register(t1);      // premultiplied; over & 2: the game's own (its opacity)
Texture2D<float4> over_frame : register(t2);    // the finished picture, HUD and all
Texture2D<float4> over_hudless : register(t3);
Texture2D<float4> over_whole : register(t4);    // the frame with its bars
SamplerState smooth : register(s0);

// Catmull-Rom in 9 bilinear reads, held to the range of the four pixels around: as sharp as a cubic, without its bright and dark rims.
float3 enlarged(float2 uv) {
    float2 n;
    src.GetDimensions(n.x, n.y);
    const float2 p = uv * n, c = floor(p - 0.5) + 0.5, f = p - c;
    const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    const float2 w12 = w1 + w2, t0 = (c - 1.0) / n, t12 = (c + w2 / w12) / n, t3 = (c + 2.0) / n;
    float3 s = src.SampleLevel(smooth, float2(t0.x, t0.y), 0).rgb * (w0.x * w0.y);
    s += src.SampleLevel(smooth, float2(t12.x, t0.y), 0).rgb * (w12.x * w0.y);
    s += src.SampleLevel(smooth, float2(t3.x, t0.y), 0).rgb * (w3.x * w0.y);
    s += src.SampleLevel(smooth, float2(t0.x, t12.y), 0).rgb * (w0.x * w12.y);
    s += src.SampleLevel(smooth, float2(t12.x, t12.y), 0).rgb * (w12.x * w12.y);
    s += src.SampleLevel(smooth, float2(t3.x, t12.y), 0).rgb * (w3.x * w12.y);
    s += src.SampleLevel(smooth, float2(t0.x, t3.y), 0).rgb * (w0.x * w3.y);
    s += src.SampleLevel(smooth, float2(t12.x, t3.y), 0).rgb * (w12.x * w3.y);
    s += src.SampleLevel(smooth, float2(t3.x, t3.y), 0).rgb * (w3.x * w3.y);
    const int2 a = int2(c), last = int2(n) - 1;
    const float3 q0 = src.Load(int3(a, 0)).rgb, q1 = src.Load(int3(min(a + int2(1, 0), last), 0)).rgb,
                 q2 = src.Load(int3(min(a + int2(0, 1), last), 0)).rgb, q3 = src.Load(int3(min(a + 1, last), 0)).rgb;
    return clamp(s, min(min(q0, q1), min(q2, q3)), max(max(q0, q1), max(q2, q3)));
}

// The HUD over the picture without it, premultiplied. The game's own layer: as cs_fill_layer has it - what the frame has more than the picture
// showing through, so that laid back over that picture it is the frame, whatever way the game blends.
float4 hud_at(int2 p) {
    float4 ui = (over & 1) ? over_hud.Load(int3(p, 0)) : 0;
    if (!(over & 6)) return ui;
    const float3 f = over_frame.Load(int3(p, 0)).rgb, h = max(over_hudless.Load(int3(p, 0)).rgb, 0);
    if (ui.a <= 0 && !any(ui.rgb > 0)) {
        const float3 d = abs(f - h);
        if (!(over & 4) || max(d.r, max(d.g, d.b)) <= max(2.5 / 255.0, 0.02 * max(h.r, max(h.g, h.b)))) return 0;
    }
    const float3 darker = saturate((h - f) / max(h, 1e-4));
    const float a = max(saturate(ui.a), max(darker.r, max(darker.g, darker.b)));
    return float4(max(f - h * (1 - a), 0), a);
}

float4 ps_overscan(float4 pos : SV_Position) : SV_Target {
    const int2 p = int2(pos.xy), q = p - int2(area.xy);
    float4 c;
    if ((over & 8) && (any(q < 0) || any(q >= int2(area.zw)))) {
        c = over_whole.Load(int3(p, 0));
    } else {
        const float2 uv = (float2(q) + 0.5) / float2(area.zw);
        uint2 n;
        src.GetDimensions(n.x, n.y);
        const float4 hud = (over & 7) ? hud_at(min(int2(uv * float2(n)), int2(n) - 1)) : 0;
        c = float4(hud.a >= 1 ? hud.rgb : hud.rgb + enlarged((uv - 0.5) * shown + 0.5) * (1 - hud.a), 1);
    }
    return ps_marks(p, pos.xy, c);
}
)";
}  // namespace fw
