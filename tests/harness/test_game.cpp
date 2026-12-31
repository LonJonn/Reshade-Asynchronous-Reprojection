// A made-up Direct3D 12 (or 11) game for the whole of LARR, without a person (E084): the real add-on under the real ReShade, the shared
// memory, the real presenter and its overlay. A room with pillars, a held weapon and a HUD, at a GPU load that keeps it near 60 fps, turned
// by a scripted mouse. The script goes to the presenter through the test bench (shared/test_bench.hpp): Windows' mouse is neither read
// nor moved, no window is sent anything, and the game never takes the focus. Not a CTest: it needs a display. Run it with
// tools/testing/test_game.py, which puts the scratch folder together, starts this and judges what it writes:
//   game.csv     each frame: its id, when the mouse was read for it, its camera, when it was presented, its GPU time
//   script.csv   the scripted turn, each mouse report
//   refresh.csv  each refresh the presenter drew (bench::Refresh)
//   picture.csv  some of the presented pictures against the room drawn exactly for the camera the warp aimed at, and for the game frame's
// LARRTestGame.exe <seconds> [case=plain|resize|reload|bars|generic|killed|second|splash|modded] [load=<n>] [lists=<n>] [cpu=<ms>] [swing=<percent>] [look=1] [api=d3d12|d3d11] [leave=1] [x=<n> y=<n>]
//   resize: another window size a third of the way, and back. reload: the device let go half-way and made again, on which ReShade unloads
//   and loads its add-ons. bars: the room between black bars. generic: nothing handed over as Streamline does (depth and camera are found).
//   killed: ended from outside at the end, a frame still on the GPU.
//   second: a small window of the same process, there before the game's, goes on presenting through every frame, and while the game stalls.
//   splash: such a window a third of the way in, that presents three times and stays.
//   modded: a game drawn as GAMMA is (E119, Direct3D 11, with [LARR] Adapter=xray; from its recorded frames): the scene at three quarters of
//   the size into an 8-bit target with more bound beside it, a laser's beam added to it, scaled up, the weapon drawn once more on top at the
//   full size, ReShade's effects drawn by the game itself and then the HUD, with a mark that sits on a wall; for 1.5 s in every 8 an item
//   held before the eyes fills most of the picture. late=1: ReShade left to draw its effects as it does by itself, over the HUD.
//   cpu: the game's own work on the CPU, each frame. swing: the GPU load goes up and down by this much, changed every 1.5 s.
//   api=d3d11: the same game in Direct3D 11, its swap chain and depth made as Anomaly's are.
//   at=<s>:<what>, any number of them (E089): <Setting>=<value> as the panel sets it (kSettings), size=<w>x<h>, minimize, restore,
//   stall=<ms>: the game does nothing at all for that long, its window's messages included; loading=1: it presents, but hands nothing over (0: again).
//   leave=1: the process exits in the middle of its play, nothing let go, as many games do.
//   x, y: the corner of the display to run on; with them never the primary one.
//   mouse=raw (E140): the script comes to the game as raw input does, a WM_INPUT message each report, read with GetRawInputData as each frame starts -
//   what LARR's mouse lead changes ([LARR] MouseLead=1, or at=<s>:MouseLead=1). Windows' part is played by the game itself, under that function,
//   in its own process. game.csv then tells the hand from what the game was given. fire=1: with mouse buttons pressed now and then.
//   zoom=<share>[,<turn>] (E142): twice in every 8 s the field of view goes to this share of its angle for 1.5 s, there and back in 0.15 s, and a
//   count turns the view by as much less, or by the share <turn>. The script is then what the hand's counts turned the view by. Not with mouse=raw.
//   camera=<share>[,<s>] (E149): from then on (12 s) the camera the game tells of turns by this share of what the picture does. A fault put in, for LARR's
//   picture watch to name: late enough that LARR has taken the camera as proven. camera=none: it tells of none.
//   overlay=<dll> (E147): another program's overlay in the process before anything of LARR's, as a game store's launcher puts it there.
//   Once a second a "status" line says what LARR's menu would say of the HUD, the weapon, moving objects and the mouse lead.
//   lists: how many submissions the load is made in (12). In one alone the GPU lets the presenter in once a frame, not once a refresh.
#include <windows.h>
#include <timeapi.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <winternl.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include <reshade.hpp>
#include "addon/support/inline_hook.hpp"
#include "shared/mouse_lead.hpp"
#include "shared/protocol.hpp"
#include "shared/test_bench.hpp"
using Microsoft::WRL::ComPtr;
namespace bench = fw::bench;

namespace {
constexpr int kFrames = 2;                 // in flight
constexpr UINT kScoreW = 384, kScoreH = 216;
constexpr float kNear = 0.05f, kTanY = 0.7f;
constexpr double kPi = 3.14159265358979, kGain = 0.0005;  // (radians a count)
constexpr int kLoadDraws = 60;

const char kShader[] = R"(
struct Cam { float3 pos; float tan_x; float3 right; float tan_y; float3 up; float near_z; float3 fwd; float bars; };
cbuffer C : register(b0) { Cam cam; Cam prev; float4x4 view_proj; uint2 size; uint load; uint look; uint item; uint modded; float2 cart; };  // (cart: where it is for cam, and for prev; 0 none)
Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);
SamplerState smooth : register(s0);
void vs(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : UV) { uv = float2((id << 1) & 2, id & 2); pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); }
float box(float3 o, float3 d, float3 lo, float3 hi, bool inside, out float3 n) {
    float3 a = (lo - o) / d, b = (hi - o) / d, near3 = min(a, b), far3 = max(a, b);
    float tn = max(near3.x, max(near3.y, near3.z)), tf = min(far3.x, min(far3.y, far3.z));
    n = inside ? float3(tf == far3.x, tf == far3.y, tf == far3.z) : float3(tn == near3.x, tn == near3.y, tn == near3.z);
    return inside ? tf : (tn < tf && tn > 0 ? tn : 1e9);
}
float3 paint(float3 p, float3 n, float3 tint) {
    float2 q = n.x > 0.5 ? p.zy : n.y > 0.5 ? p.xz : p.xy;
    float check = saturate(0.5 + 8 * sin(q.x * 3.14159) * sin(q.y * 3.14159));
    float fine = 0.5 + 0.5 * sin(q.x * 17.3) * sin(q.y * 13.1 + 1.7 * sin(q.x * 2.3));
    return tint * (0.25 + 0.45 * check + 0.3 * fine) * (0.6 + 0.4 * dot(n, float3(0.7, 1, 0.4)));
}
// The room as a camera sees it: colour, and the distance along the view (z). cart_x: a cart driving through it (cart=1), its place; 0 none
static bool on_cart = false;
float3 room(Cam c, float2 uv, out float z, float cart_x) {
    float2 s = float2(uv.x * 2 - 1, 1 - uv.y * 2) * float2(c.tan_x, c.tan_y);
    float3 d = c.fwd + c.right * s.x + c.up * s.y, n;
    z = box(c.pos, d, float3(-14, 0, -14), float3(14, 6, 14), true, n);
    float3 colour = paint(c.pos + d * z, n, float3(0.75, 0.8, 0.9));
    for (int i = 0; i < 12; ++i) {
        float a = i * 0.5236, r = 5 + 2.5 * (i % 3);
        float3 at = float3(sin(a) * r, 0, cos(a) * r), m;
        float t = box(c.pos, d, at - float3(0.5, 0, 0.5), at + float3(0.5, 1.5 + (i % 4), 0.5), false, m);
        if (t < z) { z = t; colour = paint(c.pos + d * t, m, 0.4 + 0.6 * float3(i % 2, (i / 2) % 2, i % 3 == 0)); }
    }
    on_cart = false;
    if (cart_x != 0) {
        float3 at = float3(cart_x, 0, 4), m;
        float t = box(c.pos, d, at - float3(0.7, 0, 0.4), at + float3(0.7, 1.6, 0.4), false, m);
        if (t < z) { z = t; on_cart = true; colour = paint(c.pos + d * t - at, m, float3(1, 0.5, 0.1)); }  // (its own paint goes with it)
    }
    return colour;
}
float3 room(Cam c, float2 uv, out float z) { return room(c, uv, z, 0); }
bool weapon(float2 uv, out float z, out float3 colour) {  // (fixed to the view)
    float3 d = float3(float2(uv.x * 2 - 1, 1 - uv.y * 2) * float2(cam.tan_x, cam.tan_y), 1), n;
    z = box(0, d, float3(0.12, -0.40, 0.45), float3(0.26, -0.16, 1.3), false, n);
    colour = float3(0.35, 0.3, 0.25) * (0.5 + 0.5 * dot(n, float3(0.3, 1, 0.6))) * (0.8 + 0.2 * sin(z * 60));
    if (item) {
        float t = box(0, d, float3(-0.42, -0.21, 0.36), float3(0.42, 0.21, 0.5), false, n);
        if (t < z) { z = t; colour = float3(0.3, 0.35, 0.45) * (0.7 + 0.3 * sin(d.x * 40) * sin(d.y * 40)); }
    }
    return z < 100;
}
// (case modded) A laser fixed to the view, its strength at a pixel; a mark on a wall, 48 pixels wide
static const float3 beam_colour = float3(0.8, 0.08, 0.08);
float beam(float2 uv) {
    if (!modded || item) return 0;
    float2 a = float2(0.10, 0.20), ab = float2(0.12, -0.32), q = (uv - 0.5) * float2(size.x / float(size.y), 1) - a;
    return saturate((0.024 - length(q - ab * saturate(dot(q, ab) / dot(ab, ab)))) * 400);
}
static const float4 mark_colour = float4(1, 0.9, 0.1, 1);
bool mark(Cam c, float2 p) {
    float3 d = float3(3, 3.5, 13.9) - c.pos;
    float z = dot(d, c.fwd);
    if (!modded || item || z < 0.1) return false;
    float2 at = float2(dot(d, c.right) / c.tan_x, -dot(d, c.up) / c.tan_y) / z * 0.5 + 0.5;
    float2 q = abs(p - at * size);
    return max(q.x, q.y) < 24 && (max(q.x, q.y) > 15 || min(q.x, q.y) < 5);
}
bool panel(float2 p) { p = abs(p - float2(0.22, 0.42) * size); return modded && p.x < 190 && p.y < 150; }  // (an inventory: grey, and nothing to be seen through it)
float4 hud(float2 p) {
    float2 c = p - size * 0.5;
    if ((abs(c.x) < 1.5 && abs(c.y) < 14) || (abs(c.y) < 1.5 && abs(c.x) < 14)) return float4(0.2, 1, 0.3, 1);
    float2 b = p - float2(60, size.y - 110);
    if (b.x > 0 && b.y > 0 && b.x < 320 && b.y < 50) return b.x % 32 < 24 && b.x < 230 && b.y > 8 && b.y < 42 ? float4(1, 0.35, 0.2, 1) : float4(0, 0, 0, 0.6);
    b = p - float2(size.x - 260, 60);
    if (b.x > 0 && b.y > 0 && b.x < 200 && b.y < 200) return (uint(b.x / 10) * 7 + uint(b.y / 10) * 13) % 5 < 2 ? float4(0.9, 0.9, 0.6, 1) : float4(0, 0, 0, 0.6);
    if (panel(p)) return float4(0.45, 0.42, 0.4, 1);
    return 0;
}
float2 inside(float2 uv) { return float2(uv.x, (uv.y - 0.5) / cam.bars + 0.5); }  // (the window to the picture between the bars)
bool barred(float2 uv) { return abs(uv.y - 0.5) * 2 > cam.bars; }
float ps_load(float4 pos : SV_Position, float2 uv : UV) : SV_Target {
    float v = uv.x;
    [loop] for (uint i = 0; i < load; ++i) v = sin(v * 1.7 + uv.y);
    return v;
}
void ps_scene(float4 pos : SV_Position, float2 uv : UV, out float4 colour : SV_Target0, out float2 motion : SV_Target1, out float depth : SV_Depth) {
    float z, wz; float3 wc;
    colour = float4(room(cam, uv, z), 1);
    float2 s = float2(uv.x * 2 - 1, 1 - uv.y * 2) * float2(cam.tan_x, cam.tan_y);
    float3 p = cam.pos + (cam.fwd + cam.right * s.x + cam.up * s.y) * z - prev.pos;
    float2 q = float2(dot(p, prev.right), dot(p, prev.up)) / dot(p, prev.fwd) / float2(prev.tan_x, prev.tan_y);
    motion = float2(q.x * 0.5 + 0.5, 0.5 - q.y * 0.5) - uv;
    if (weapon(uv, wz, wc)) { colour = float4(wc, 1); motion = 0; z = wz; }
    depth = cam.near_z / z;
}
float4 ps_hud(float4 pos : SV_Position, float2 uv : UV) : SV_Target { float4 h = hud(pos.xy); return float4(h.rgb * h.a, h.a); }
float4 ps_compose(float4 pos : SV_Position, float2 uv : UV) : SV_Target { float4 h = t1.Load(int3(pos.xy, 0)); return float4(t0.Load(int3(pos.xy, 0)).rgb * (1 - h.a) + h.rgb, 1); }
// --- case modded: the same, in the passes GAMMA makes of it (standard depth, the weapon and what is on it in the first 0.02)
struct Low { float4 colour : SV_Target0; float2 motion : SV_Target1; };
void ps_world(float4 pos : SV_Position, float2 uv : UV, out Low o, out float depth : SV_Depth) {
    float z;
    o.colour = float4(room(cam, uv, z, cart.x), 1);
    float2 s = float2(uv.x * 2 - 1, 1 - uv.y * 2) * float2(cam.tan_x, cam.tan_y);
    float3 p = cam.pos + (cam.fwd + cam.right * s.x + cam.up * s.y) * z - prev.pos;
    if (on_cart) p.x += cart.y - cart.x;
    float2 q = float2(dot(p, prev.right), dot(p, prev.up)) / dot(p, prev.fwd) / float2(prev.tan_x, prev.tan_y);
    o.motion = float2(q.x * 0.5 + 0.5, 0.5 - q.y * 0.5) - uv;
    depth = 1 - cam.near_z / z;
}
void vs_weapon(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : UV) {
    static const uint corner[36] = {0,1,2,2,1,3, 4,6,5,5,6,7, 0,4,1,1,4,5, 2,3,6,6,3,7, 0,2,4,4,2,6, 1,5,3,3,5,7};
    uint c = corner[id % 36];
    float3 lo = id < 36 ? float3(0.12, -0.40, 0.45) : float3(-0.42, -0.21, 0.36), hi = id < 36 ? float3(0.26, -0.16, 1.3) : float3(0.42, 0.21, 0.5);
    float3 v = float3(c & 1 ? hi.x : lo.x, c & 2 ? hi.y : lo.y, c & 4 ? hi.z : lo.z);
    pos = float4(v.x / cam.tan_x, v.y / cam.tan_y, v.z - cam.near_z, v.z);
    uv = 0;
}
void ps_weapon(float4 pos : SV_Position, out Low o) {
    uint2 at; t0.GetDimensions(at.x, at.y);  // (the target's size: a picture of it is bound)
    float z; float3 c;
    weapon(pos.xy / at, z, c);
    o.colour = float4(c, 1); o.motion = 0;
}
void vs_beam(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : UV) { uv = float2((id << 1) & 2, id & 2); pos = float4(uv * float2(2, -2) + float2(-1, 1), 1 - cam.near_z / 1.25, 1); }
float4 ps_beam(float4 pos : SV_Position, float2 uv : UV) : SV_Target { return float4(beam_colour, beam(uv)); }
float4 ps_up(float4 pos : SV_Position, float2 uv : UV) : SV_Target { return float4(t0.SampleLevel(smooth, uv, 0).rgb, 0); }
float4 ps_onto(float4 pos : SV_Position, float2 uv : UV) : SV_Target { return float4(t0.Load(int3(pos.xy, 0)).rgb, 0); }
float4 ps_hud_onto(float4 pos : SV_Position, float2 uv : UV) : SV_Target {
    float4 h = hud(pos.xy);
    if (h.a <= 0 && mark(cam, pos.xy)) h = mark_colour;
    if (h.a <= 0) discard;
    return h;
}
// cam: the camera the warp aimed at, prev: the shown game frame's. x: off the first, y: off the second, z: 1 room, 2 weapon, 3 HUD, 4 bars, 5 the mark on the wall, 6 the laser, 7 the inventory, 0 near an edge of these
float4 ps_score(float4 pos : SV_Position, float2 uv : UV) : SV_Target {
    int2 p = int2(uv * size);
    float2 at = (p + 0.5) / size;
    float z, kind = 1; float3 wc, got = 0, want = 0, still = 0, drawn = 0, on = 0;
    bool driven = false;
    float2 e = 12.0 / size;
    for (int k = 0; k < 9; ++k) {
        float2 o = at + float2(k % 3 - 1, k / 3 - 1) * e;
        float here = hud(o * size).a > 0 ? 3 : barred(o) ? 4 : weapon(inside(o), z, wc) ? 2 : beam(o) > 0 ? 6 : 1;
        if (k == 0) kind = here; else if (here != kind) kind = 0;
    }
    bool there = mark(cam, p + 0.5), was = mark(prev, p + 0.5);
    if (there || was) kind = kind == 1 ? 5 : 0;
    [loop] for (int i = 0; i < 9; ++i) {  // (3 x 3 pixels: an edge a pixel's fraction off counts little)
        int2 q = p + int2(i % 3 - 1, i / 3 - 1);
        float2 u = inside((q + 0.5) / size);
        float4 h = hud(q + 0.5);
        if (kind == 3 && h.a < 0.9) kind = 0;  // (the room shows through)
        drawn += h.rgb;
        got += t0.Load(int3(q, 0)).rgb;
        want += mark(cam, q + 0.5) ? mark_colour.rgb : room(cam, u, z, cart.x); driven = driven || on_cart;
        if (cart.x != 0) { on += room(cam, u, z, cart.y); driven = driven || on_cart; room(prev, u, z, cart.x); driven = driven || on_cart; }
        still += mark(prev, q + 0.5) ? mark_colour.rgb : room(prev, u, z);
    }
    if (look) return float4((look == 1 ? got : want) / 9, kind);
    if (driven && (kind == 1 || kind == 5)) { kind = 8; still = on; }  // (x: off the cart where the game drew it, y: where it will be a frame later)
    if (kind == 2) { weapon(inside(at), z, wc); want = still = wc * 9; }
    if (kind == 6) { float3 a = min(still / 9 + beam_colour * beam(at), 1) * 9; still = want; want = a; }  // (held with the weapon: as in the game's frame; else the room turned)
    if (kind == 3) want = still = drawn;
    if (kind == 3 && panel(p + 0.5)) kind = 7;
    if (kind == 4) want = still = 0;
    return float4(dot(abs(got - want), 1) / 27, dot(abs(got - still), 1) / 27, kind, 0);
}
)";

using Mat = double[4][4];
struct Cam { float pos[3], tan_x, right[3], tan_y, up[3], near_z, fwd[3], bars; };
struct Constants { Cam cam, prev; float view_proj[16]; UINT size[2], load, look, item, modded; float cart[2]; };
struct Token { virtual operator std::uint32_t() const { return id; } std::uint32_t id = 0; };
// Streamline's structures, as in exit_harness.cpp
struct SlBase { void* next = nullptr; std::uint64_t type[2] = {0x1111, 0x2222}; std::uint64_t version = 1; };
struct SlResource { SlBase base; std::uint8_t type = 0; std::uint8_t pad[7]{}; void* native = nullptr; void* rest[2]{}; std::uint32_t state = 0, width = 0, height = 0; std::uint32_t more[16]{}; };
struct SlTag { SlBase base; SlResource* resource = nullptr; std::uint32_t type = 0, lifecycle = 0; const std::uint32_t* extent = nullptr; };

std::int64_t now() { LARGE_INTEGER v; QueryPerformanceCounter(&v); return v.QuadPart; }
std::int64_t g_freq, g_start;
double since(std::int64_t q) { return double(q - g_start) / double(g_freq); }
std::string g_case = "plain";
POINT g_at{};  // (the corner of the display it runs on)
bool g_loading = false;
double g_zoom = 1, g_zoom_turn = 1;  // (zoom=)
double g_told_turn = 1, g_told_from = 12;  // (camera=<share>)
bool g_cart = false, g_no_camera = false;  // (cart=1: something that moves by itself; camera=none: Streamline is told of none, as Anomaly's)
float cart_at(double t) { return g_cart ? float(3.5 * std::sin(1.1 * t) + 0.0001) : 0; }
reshade::api::effect_runtime* g_effects = nullptr;
int g_effects_drawn = 0;
bool g_effects_late = false;  // (case modded: ReShade's, for the game to draw them itself)
std::atomic<bool> g_stop{false};
std::atomic<std::int64_t> g_counts{0};  // the mouse so far: x in the high half, y in the low one
bench::Header* g_bench = nullptr;       // (the presenter's, once it is there)
FILE *g_game, *g_refresh, *g_picture;

FILE* csv(const char* name, const char* header) { FILE* f = nullptr; fopen_s(&f, name, "w"); if (f) std::fprintf(f, "%s\n", header); return f; }

// The turn at a moment, radians: 2 s of rest, then swings up to ~100 degrees/s, still for 1 s in every 8
void script(double t, double& yaw, double& pitch) {
    t = t < 2 ? 0 : t - 2;
    const double whole = std::floor(t / 8), part = t - whole * 8, u = whole * 7 + (part < 7 ? part : 7);
    yaw = (60 * std::sin(2 * kPi * 0.13 * u) + 12 * std::sin(2 * kPi * 0.71 * u)) * kPi / 180;
    pitch = (g_zoom == 1 ? 10 : 2) * std::sin(2 * kPi * 0.29 * u) * kPi / 180;  // (zoom=: what is not turned back in the zoom stays, and adds up)
}

// How far the view is zoomed at a moment: 0 not, 1 all the way
double zoomed(double t) {
    if (g_zoom == 1 || t < 8) return 0;
    const double part = std::fmod(t, 8.0) < 4 ? std::fmod(t, 8.0) - 1 : std::fmod(t, 8.0) - 4.5;
    return std::clamp(std::min(part, 1.65 - part) / 0.15, 0.0, 1.0);
}
double zoom_of(double share, double t) { return 1 + (share - 1) * zoomed(t); }
std::atomic<std::int64_t> g_view{0};  // (zoom=: the view turned so far, 1e-7 rad: yaw in the high half, pitch in the low one)

// mouse=raw: the reports of the script, where Windows would keep them
bool g_raw = false, g_fire = false, g_fired = false;
HWND g_raw_window = nullptr;
struct Report { LONG x, y; USHORT buttons; };
Report g_reports[65536];
std::atomic<std::uint32_t> g_reported{0};
constexpr std::uint32_t kReportMark = 0x7E570000;
fw::InlineHook g_under;
UINT WINAPI windows_raw_data(HRAWINPUT h, UINT command, LPVOID data, PUINT size, UINT header) {
    const auto id = reinterpret_cast<std::uint64_t>(h);
    if ((id >> 16) != (kReportMark >> 16)) return reinterpret_cast<decltype(&GetRawInputData)>(g_under.original())(h, command, data, size, header);
    if (!data) { *size = sizeof(RAWINPUT); return 0; }
    const Report& from = g_reports[id & 0xFFFF];
    RAWINPUT r{};
    r.header.dwType = RIM_TYPEMOUSE; r.header.dwSize = sizeof(r);
    r.data.mouse.lLastX = from.x; r.data.mouse.lLastY = from.y; r.data.mouse.usButtonFlags = from.buttons;
    const UINT n = command == RID_HEADER ? sizeof(RAWINPUTHEADER) : sizeof(RAWINPUT);
    std::memcpy(data, &r, n);
    return n;
}
void report(LONG x, LONG y, USHORT buttons) {
    const std::uint32_t n = g_reported++ & 0xFFFF;
    g_reports[n] = {x, y, buttons};
    PostMessageW(g_raw_window, WM_INPUT, RIM_INPUT, LPARAM(kReportMark | n));
}
// What the game was given, what of it was the hand's, and whether a button is down (seen by the frame that reads it).
struct Read { std::int64_t given[2] = {}, hand[2] = {}; bool button = false; } g_read;
void read_raw(LPARAM handle) {
    RAWINPUT r{};
    UINT size = sizeof(r);
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(handle), RID_INPUT, &r, &size, sizeof(RAWINPUTHEADER)) == UINT(-1) || r.header.dwType != RIM_TYPEMOUSE) return;
    g_read.given[0] += r.data.mouse.lLastX; g_read.given[1] += r.data.mouse.lLastY;
    if ((std::uint64_t(handle) >> 16) == (kReportMark >> 16)) { const Report& from = g_reports[handle & 0xFFFF]; g_read.hand[0] += from.x; g_read.hand[1] += from.y; }
    if (r.data.mouse.usButtonFlags & RI_MOUSE_LEFT_BUTTON_DOWN) g_read.button = true;
    if (r.data.mouse.usButtonFlags & RI_MOUSE_LEFT_BUTTON_UP) g_read.button = false;
}
void pump() {
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { if (g_raw && m.message == WM_INPUT) read_raw(m.lParam); DispatchMessageW(&m); }
}

void mouse_thread() {
    FILE* out = csv("script.csv", "qpc,yaw,pitch");
    std::int64_t x = 0, y = 0;
    const std::wstring name = L"Local\\LARR_Bench_" + std::to_wstring(GetCurrentProcessId());
    const HANDLE signal = CreateEventW(nullptr, FALSE, FALSE, (name + L"_input").c_str());
    HWND overlay = nullptr;
    bool seen = false;
    while (!g_stop) {
        Sleep(1);
        if (!IsWindow(overlay)) overlay = g_bench ? FindWindowW(L"LARROverlay", nullptr) : nullptr;
        if (const bool visible = overlay && IsWindowVisible(overlay); visible != seen) { seen = visible; std::printf("overlay %d %.4f\n", int(seen), since(now())); }
        if (!g_bench)
            if (const HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name.c_str()))
                g_bench = static_cast<bench::Header*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(bench::Header)));
        double yaw, pitch;
        const std::int64_t q = now();
        script(since(q), yaw, pitch);
        const std::int64_t nx = std::llround(yaw / kGain), ny = std::llround(pitch / kGain);
        static double view[2]{};
        view[0] += double(nx - x) * kGain * zoom_of(g_zoom_turn, since(q)); view[1] += double(ny - y) * kGain * zoom_of(g_zoom_turn, since(q));
        if (g_zoom == 1) { view[0] = double(nx) * kGain; view[1] = double(ny) * kGain; }
        std::fprintf(out, "%lld,%.7f,%.7f\n", q, view[0], view[1]);
        g_view = (std::llround(view[0] * 1e7) << 32) | std::int64_t(std::uint32_t(std::int32_t(std::llround(view[1] * 1e7))));
        if (g_fire) {  // (every other time in a report that moves too, else in one of its own)
            static std::int64_t next = q + 9 * g_freq;
            static unsigned presses = 0, dice = 12345;
            if (q >= next) {
                dice = dice * 1103515245u + 12345u;
                const bool down = !(presses++ & 1), alone = presses & 2;
                const USHORT flag = down ? RI_MOUSE_LEFT_BUTTON_DOWN : RI_MOUSE_LEFT_BUTTON_UP;
                next = q + g_freq * (down ? 40 + (dice >> 16) % 160 : 500 + (dice >> 16) % 1200) / 1000;
                if (alone) report(0, 0, flag);
                else { report(LONG(nx - x), LONG(ny - y), flag); g_fired = true; }
            }
        }
        if (nx == x && ny == y) { g_fired = false; continue; }
        if (g_raw && !g_fired) report(LONG(nx - x), LONG(ny - y), 0);
        g_fired = false;
        if (auto* h = g_bench; h && h->magic == bench::kMagic && h->version == bench::kVersion) {
            h->input_owner = 1;
            const std::int64_t n = h->mouse_written;
            h->mouse[n % bench::kMouseRing] = {q, std::int32_t(nx - x), std::int32_t(ny - y)};
            InterlockedExchange64(&h->mouse_written, n + 1);
            SetEvent(signal);
        }
        x = nx; y = ny;
        g_counts = (x << 32) | std::int64_t(std::uint32_t(y));
    }
    std::fclose(out);
}

void multiply(const Mat& a, const Mat& b, Mat& out) {
    for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) { out[i][j] = 0; for (int k = 0; k < 4; ++k) out[i][j] += a[i][k] * b[k][j]; }
}
// (row vectors: world to view, its inverse, and the projection with depth = near / distance and its inverse)
void matrices(const Cam& c, Mat& view, Mat& back, Mat& proj, Mat& unproj) {
    const float* axis[3] = {c.right, c.up, c.fwd};
    std::memset(&view, 0, sizeof(Mat)); std::memset(&back, 0, sizeof(Mat)); std::memset(&proj, 0, sizeof(Mat)); std::memset(&unproj, 0, sizeof(Mat));
    for (int a = 0; a < 3; ++a) {
        for (int i = 0; i < 3; ++i) { view[i][a] = back[a][i] = axis[a][i]; view[3][a] -= double(c.pos[i]) * axis[a][i]; }
        back[3][a] = c.pos[a];
    }
    view[3][3] = back[3][3] = 1;
    proj[0][0] = 1 / c.tan_x; proj[1][1] = 1 / c.tan_y; proj[2][3] = 1; proj[3][2] = c.near_z;
    if (g_case == "modded") {  // (standard depth: 1 - near / distance)
        proj[2][2] = 1; proj[3][2] = -c.near_z;
        unproj[0][0] = c.tan_x; unproj[1][1] = c.tan_y; unproj[3][2] = 1; unproj[2][3] = -1 / c.near_z; unproj[3][3] = 1 / c.near_z;
        return;
    }
    unproj[0][0] = c.tan_x; unproj[1][1] = c.tan_y; unproj[3][2] = 1; unproj[2][3] = 1 / c.near_z;
}
Cam camera(double yaw, double pitch, double t, UINT w, UINT h) {
    Cam c{};
    const double s = t < 2 ? 0 : t - 2;  // (walking, slowly)
    c.pos[0] = float(1.5 * std::sin(s * 0.7)); c.pos[1] = 1.7f; c.pos[2] = float(1.5 * std::sin(s * 0.43));
    const double cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    c.fwd[0] = float(sy * cp); c.fwd[1] = float(sp); c.fwd[2] = float(cy * cp);
    c.right[0] = float(cy); c.right[2] = float(-sy);
    c.up[0] = float(-sy * sp); c.up[1] = float(cp); c.up[2] = float(-cy * sp);
    c.near_z = kNear; c.bars = g_case == "bars" ? 0.75f : 1.0f;
    c.tan_y = g_zoom == 1 ? kTanY : float(std::tan(std::atan(kTanY) * zoom_of(g_zoom, t))); c.tan_x = c.tan_y * float(w) / (float(h) * c.bars);
    return c;
}

ComPtr<ID3DBlob> compile(const char* entry, const char* target) {
    ComPtr<ID3DBlob> code, err;
    if (FAILED(D3DCompile(kShader, sizeof(kShader) - 1, nullptr, nullptr, nullptr, entry, target, 0, 0, &code, &err))) { std::printf("%s: %s\n", entry, err ? static_cast<const char*>(err->GetBufferPointer()) : "?"); return nullptr; }
    return code;
}
ComPtr<IDXGIAdapter1> nvidia(IDXGIFactory1* factory) {
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d; adapter->GetDesc1(&d);
        if (d.VendorId == 0x10DE) return adapter;
        adapter.Reset();
    }
    return nullptr;
}
std::wstring bench_name(const wchar_t* what) { return L"Local\\LARR_Bench_" + std::to_wstring(GetCurrentProcessId()) + what; }

// (Game and Game11: the same frame in Direct3D 12 and 11, for play and drain)
// Another window of the same process, small, presented to three times.
bool another_window(IUnknown* presents_with, ComPtr<IDXGISwapChain1>& chain) {
    ComPtr<IDXGIFactory4> factory;
    DXGI_SWAP_CHAIN_DESC1 sd{}; sd.Width = 320; sd.Height = 200; sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 2; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    const HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"FwTestGame", L"another window", WS_POPUP, g_at.x, g_at.y, 320, 200, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) || FAILED(factory->CreateSwapChainForHwnd(presents_with, window, &sd, nullptr, nullptr, &chain))) return false;
    for (int i = 0; i < 3; ++i) chain->Present(0, 0);
    return true;
}

struct Game {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGISwapChain3> chain;
    ComPtr<IDXGISwapChain1> second;  // (case second)
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> load_pso, scene_pso, hud_pso, compose_pso, score_pso;
    ComPtr<ID3D12Resource> back[2], colour, ui, motion, depth, junk, score, constants, readback, stamps;
    ComPtr<ID3D12DescriptorHeap> rtvs, dsvs, srvs;
    ComPtr<ID3D12QueryHeap> queries;
    ComPtr<ID3D12CommandAllocator> alloc[kFrames];
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::uint64_t submitted = 0, frame_value[kFrames]{};
    UINT w = 0, h = 0, rtv_step = 0, srv_step = 0;
    // the presenter's pictures
    std::int32_t generation = 0;
    UINT shown_w = 0;
    ComPtr<ID3D12Resource> shown[bench::kSlots];
    ComPtr<ID3D12Fence> shown_fence;
    std::uint8_t *cb = nullptr, *px = nullptr, *ts = nullptr;
    UINT64 ticks = 1;

    ~Game() { if (list) idle(); CloseHandle(done); }
    void wait(std::uint64_t v) { if (fence->GetCompletedValue() < v) { fence->SetEventOnCompletion(v, done); WaitForSingleObject(done, 10000); } }
    void idle() { queue->Signal(fence.Get(), ++submitted); wait(submitted); }
    D3D12_CPU_DESCRIPTOR_HANDLE rtv(int i) const { auto r = rtvs->GetCPUDescriptorHandleForHeapStart(); r.ptr += SIZE_T(i) * rtv_step; return r; }
    ComPtr<ID3D12Resource> texture(UINT tw, UINT th, DXGI_FORMAT f, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC d{}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = tw; d.Height = th; d.DepthOrArraySize = 1; d.MipLevels = 1; d.Format = f; d.SampleDesc.Count = 1; d.Flags = flags;
        D3D12_CLEAR_VALUE clear{}; clear.Format = f == DXGI_FORMAT_R32_TYPELESS ? DXGI_FORMAT_D32_FLOAT : f;
        ComPtr<ID3D12Resource> r;
        device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, state, &clear, IID_PPV_ARGS(&r));
        return r;
    }
    ComPtr<ID3D12Resource> buffer(UINT64 bytes, D3D12_HEAP_TYPE type) {
        D3D12_HEAP_PROPERTIES heap{type};
        D3D12_RESOURCE_DESC d{}; d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = bytes; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1; d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> r;
        device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r));
        return r;
    }
    bool targets(UINT width, UINT height) {
        w = width; h = height;
        const auto rt = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        colour = texture(w, h, DXGI_FORMAT_R8G8B8A8_UNORM, rt, D3D12_RESOURCE_STATE_RENDER_TARGET);
        ui = texture(w, h, DXGI_FORMAT_R8G8B8A8_UNORM, rt, D3D12_RESOURCE_STATE_RENDER_TARGET);
        motion = texture(w, h, DXGI_FORMAT_R16G16_FLOAT, rt, D3D12_RESOURCE_STATE_RENDER_TARGET);
        junk = texture(w, h, DXGI_FORMAT_R16_FLOAT, rt, D3D12_RESOURCE_STATE_RENDER_TARGET);
        depth = texture(w, h, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        for (UINT i = 0; i < 2; ++i) { if (FAILED(chain->GetBuffer(i, IID_PPV_ARGS(&back[i])))) return false; device->CreateRenderTargetView(back[i].Get(), nullptr, rtv(int(i))); }
        ID3D12Resource* more[] = {colour.Get(), motion.Get(), ui.Get(), junk.Get(), score.Get()};
        for (int i = 0; i < 5; ++i) device->CreateRenderTargetView(more[i], nullptr, rtv(2 + i));
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{}; dv.Format = DXGI_FORMAT_D32_FLOAT; dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        device->CreateDepthStencilView(depth.Get(), &dv, dsvs->GetCPUDescriptorHandleForHeapStart());
        auto s = srvs->GetCPUDescriptorHandleForHeapStart();
        device->CreateShaderResourceView(colour.Get(), nullptr, s); s.ptr += srv_step;
        device->CreateShaderResourceView(ui.Get(), nullptr, s);
        return depth && motion && colour;
    }
    bool resize(HWND window, UINT width, UINT height) {
        idle();
        for (auto& b : back) b.Reset();
        SetWindowPos(window, nullptr, g_at.x, g_at.y, int(width), int(height), SWP_NOZORDER | SWP_NOACTIVATE);
        const HRESULT hr = chain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) { std::printf("ResizeBuffers: %08lx\n", static_cast<unsigned long>(hr)); return false; }
        return targets(width, height);
    }
    ComPtr<ID3D12PipelineState> pipeline(const char* ps, std::initializer_list<DXGI_FORMAT> formats, bool z) {
        const auto v = compile("vs", "vs_5_1"), p = compile(ps, "ps_5_1");
        if (!v || !p) return nullptr;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
        d.pRootSignature = root.Get(); d.VS = {v->GetBufferPointer(), v->GetBufferSize()}; d.PS = {p->GetBufferPointer(), p->GetBufferSize()};
        d.BlendState.RenderTarget[0].RenderTargetWriteMask = d.BlendState.RenderTarget[1].RenderTargetWriteMask = 15; d.BlendState.IndependentBlendEnable = TRUE;
        d.SampleMask = ~0u; d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE; d.SampleDesc.Count = 1;
        for (auto f : formats) d.RTVFormats[d.NumRenderTargets++] = f;
        if (z) { d.DSVFormat = DXGI_FORMAT_D32_FLOAT; d.DepthStencilState = {TRUE, D3D12_DEPTH_WRITE_MASK_ALL, D3D12_COMPARISON_FUNC_GREATER}; }
        ComPtr<ID3D12PipelineState> pso;
        device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso));
        return pso;
    }
    IUnknown* presents_with() { return queue.Get(); }
    bool make(HWND window, UINT width, UINT height) {
        ComPtr<IDXGIFactory4> factory;
        if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) return false;
        if (const auto adapter = nvidia(factory.Get())) D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device));
        if (!device) { std::printf("SKIP: no NVIDIA device\n"); return false; }
        const D3D12_COMMAND_QUEUE_DESC qd{};
        device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
        DXGI_SWAP_CHAIN_DESC1 sd{}; sd.Width = width; sd.Height = height; sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 2; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        if (g_case == "second" && !another_window(queue.Get(), second)) return false;
        ComPtr<IDXGISwapChain1> c1;
        if (FAILED(factory->CreateSwapChainForHwnd(queue.Get(), window, &sd, nullptr, nullptr, &c1)) || FAILED(c1.As(&chain))) return false;
        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0};
        D3D12_ROOT_PARAMETER rp[2]{};
        rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; rp[1].DescriptorTable = {1, &range};
        const D3D12_ROOT_SIGNATURE_DESC rd{2, rp, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ComPtr<ID3DBlob> blob;
        D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr);
        device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root));
        const auto rgba = DXGI_FORMAT_R8G8B8A8_UNORM;
        load_pso = pipeline("ps_load", {DXGI_FORMAT_R16_FLOAT}, false); scene_pso = pipeline("ps_scene", {rgba, DXGI_FORMAT_R16G16_FLOAT}, true);
        hud_pso = pipeline("ps_hud", {rgba}, false); compose_pso = pipeline("ps_compose", {rgba}, false); score_pso = pipeline("ps_score", {DXGI_FORMAT_R32G32B32A32_FLOAT}, false);
        if (!load_pso || !scene_pso || !hud_pso || !compose_pso || !score_pso) return false;
        D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 8};
        device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvs));
        hd = {D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1};
        device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&dsvs));
        hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2 + bench::kSlots * 2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
        device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srvs));
        rtv_step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV); srv_step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        score = texture(kScoreW, kScoreH, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET);
        constants = buffer(kFrames * 1024, D3D12_HEAP_TYPE_UPLOAD);
        readback = buffer(UINT64(kFrames) * kScoreW * 16 * kScoreH, D3D12_HEAP_TYPE_READBACK);
        stamps = buffer(kFrames * 16, D3D12_HEAP_TYPE_READBACK);
        const D3D12_QUERY_HEAP_DESC qh{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kFrames * 2, 0};
        device->CreateQueryHeap(&qh, IID_PPV_ARGS(&queries));
        for (auto& a : alloc) device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a));
        device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
        if (!targets(width, height)) return false;
        device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc[0].Get(), nullptr, IID_PPV_ARGS(&list));
        list->Close();
        constants->Map(0, nullptr, reinterpret_cast<void**>(&cb));
        readback->Map(0, nullptr, reinterpret_cast<void**>(&px));
        stamps->Map(0, nullptr, reinterpret_cast<void**>(&ts));
        queue->GetTimestampFrequency(&ticks);
        return true;
    }
    void barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
        D3D12_RESOURCE_BARRIER b{}; b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
        list->ResourceBarrier(1, &b);
    }
    void view(UINT vw, UINT vh, UINT top = 0) {
        const D3D12_VIEWPORT v{0, float(top), float(vw), float(vh - 2 * top), 0, 1}; const D3D12_RECT r{0, 0, LONG(vw), LONG(vh)};
        list->RSSetViewports(1, &v); list->RSSetScissorRects(1, &r);
    }
    // The presenter's textures, opened again when it makes them anew
    bool open_shown() {
        if (g_bench->generation == generation) return shown[0] != nullptr;
        idle();
        generation = g_bench->generation;
        auto open = [&](const std::wstring& name, REFIID id, void** out) {
            HANDLE handle = nullptr;
            const bool ok = SUCCEEDED(device->OpenSharedHandleByName(name.c_str(), GENERIC_ALL, &handle)) && SUCCEEDED(device->OpenSharedHandle(handle, id, out));
            if (handle) CloseHandle(handle);
            return ok;
        };
        shown_fence.Reset();
        bool ok = open(bench_name(L"_fence"), IID_PPV_ARGS(&shown_fence));
        for (int i = 0; i < bench::kSlots; ++i) {
            shown[i].Reset();
            ok = ok && open(bench_name(L"_tex") + std::to_wstring(i), IID_PPV_ARGS(&shown[i]));
            auto s = srvs->GetCPUDescriptorHandleForHeapStart(); s.ptr += SIZE_T(2 + i * 2) * srv_step;
            if (ok) { device->CreateShaderResourceView(shown[i].Get(), nullptr, s); s.ptr += srv_step; device->CreateShaderResourceView(shown[i].Get(), nullptr, s); }
        }
        if (!ok) { std::printf("the presenter's pictures could not be opened\n"); shown[0].Reset(); }
        shown_w = g_bench->width;
        return ok;
    }
    static constexpr bool kStreamlineFirst = false;
    double gpu_ms(int f) const { const auto* s = reinterpret_cast<const UINT64*>(ts + f * 16); return double(s[1] - s[0]) * 1000.0 / double(ticks); }
    const float* pixels(int f) const { return reinterpret_cast<const float*>(px + UINT64(f) * kScoreW * 16 * kScoreH); }
    void sent(int f) { queue->Signal(fence.Get(), ++submitted); frame_value[f] = submitted; }
    // One frame, up to its Present; tag hands its textures over as Streamline does. score_for: the presenter's picture in that slot scored too
    template <class Tag>
    bool frame(int f, const Constants& c, int splits, const Constants* score_for, int slot, const Tag& tag) {
        std::memcpy(cb + f * 1024, &c, sizeof(c));
        alloc[f]->Reset();
        auto* l = list.Get();
        ID3D12CommandList* lists[] = {l};
        ID3D12DescriptorHeap* heaps[] = {srvs.Get()};
        const auto srv0 = srvs->GetGPUDescriptorHandleForHeapStart();
        auto begin = [&] {
            l->Reset(alloc[f].Get(), nullptr);
            l->SetGraphicsRootSignature(root.Get());
            l->SetDescriptorHeaps(1, heaps);
            l->SetGraphicsRootConstantBufferView(0, constants->GetGPUVirtualAddress() + UINT64(f) * 1024);
            l->SetGraphicsRootDescriptorTable(1, srv0);
            l->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            view(w, h);
        };
        begin();
        l->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, UINT(f * 2));
        auto draw = [&](ID3D12PipelineState* pso, int first, int count, const D3D12_CPU_DESCRIPTOR_HANDLE* dsv, int times) {
            const auto r = rtv(first);
            l->OMSetRenderTargets(UINT(count), &r, TRUE, dsv);
            l->SetPipelineState(pso);
            for (int i = 0; i < times; ++i) l->DrawInstanced(3, 1, 0, 0);
        };
        for (int i = 0; i < splits; ++i) {
            draw(load_pso.Get(), 5, 1, nullptr, kLoadDraws / splits);
            l->Close();
            queue->ExecuteCommandLists(1, lists);
            begin();
        }
        const auto dsv = dsvs->GetCPUDescriptorHandleForHeapStart();
        l->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0, 0, 0, nullptr);
        const UINT top = UINT(std::lround(h * (1 - c.cam.bars) / 2));
        const float black[4] = {};
        if (top) for (int i = 2; i < 4; ++i) l->ClearRenderTargetView(rtv(i), black, 0, nullptr);
        view(w, h, top);
        draw(scene_pso.Get(), 2, 2, &dsv, 1);
        view(w, h);
        draw(hud_pso.Get(), 4, 1, nullptr, 1);
        const auto rt = D3D12_RESOURCE_STATE_RENDER_TARGET, ps = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        barrier(colour.Get(), rt, ps); barrier(ui.Get(), rt, ps);
        void* const native[4] = {depth.Get(), motion.Get(), colour.Get(), ui.Get()};
        tag(l, native, top);
        l->SetGraphicsRootSignature(root.Get());  // (the add-on's copies leave the state alone: set again as Streamline asks)
        const UINT bi = chain->GetCurrentBackBufferIndex();
        barrier(back[bi].Get(), D3D12_RESOURCE_STATE_PRESENT, rt);
        l->SetGraphicsRootConstantBufferView(0, constants->GetGPUVirtualAddress() + UINT64(f) * 1024);
        l->SetGraphicsRootDescriptorTable(1, srv0);
        draw(compose_pso.Get(), int(bi), 1, nullptr, 1);
        barrier(back[bi].Get(), rt, D3D12_RESOURCE_STATE_PRESENT);
        barrier(colour.Get(), ps, rt); barrier(ui.Get(), ps, rt);
        if (score_for) {
            std::memcpy(cb + f * 1024 + 512, score_for, sizeof(c));
            view(kScoreW, kScoreH);
            l->SetGraphicsRootConstantBufferView(0, constants->GetGPUVirtualAddress() + UINT64(f) * 1024 + 512);
            auto at = srv0; at.ptr += UINT64(2 + slot * 2) * srv_step;
            l->SetGraphicsRootDescriptorTable(1, at);
            draw(score_pso.Get(), 6, 1, nullptr, 1);
            barrier(score.Get(), rt, D3D12_RESOURCE_STATE_COPY_SOURCE);
            D3D12_TEXTURE_COPY_LOCATION from{score.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX}, to{readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
            to.PlacedFootprint = {UINT64(f) * kScoreW * 16 * kScoreH, {DXGI_FORMAT_R32G32B32A32_FLOAT, kScoreW, kScoreH, 1, kScoreW * 16}};
            l->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            barrier(score.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, rt);
        }
        l->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, UINT(f * 2 + 1));
        l->ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, UINT(f * 2), 2, stamps.Get(), UINT64(f) * 16);
        if (FAILED(l->Close())) { std::printf("the command list failed\n"); return false; }
        queue->ExecuteCommandLists(1, lists);
        return true;
    }
};

struct Game11 {
    static constexpr bool kStreamlineFirst = true;  // (the add-on looks for Streamline once, as it loads: only Direct3D 12 looks again)
    ComPtr<ID3D11Device5> device;
    ComPtr<ID3D11DeviceContext4> context;
    ComPtr<IDXGISwapChain> chain;
    ComPtr<IDXGISwapChain1> second;  // (case second)
    IUnknown* presents_with() { return device.Get(); }
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> load_ps, scene_ps, hud_ps, compose_ps, score_ps;
    // (case modded)
    ComPtr<ID3D11VertexShader> weapon_vs, beam_vs;
    ComPtr<ID3D11PixelShader> world_ps, weapon_ps, beam_ps, up_ps, onto_ps, hud_onto_ps;
    ComPtr<ID3D11DepthStencilState> less, less_only, untested;
    ComPtr<ID3D11BlendState> added, over;
    ComPtr<ID3D11Texture2D> low, low_motion, low_depth, low_more, full, full_depth;
    ComPtr<ID3D11RenderTargetView> low_rt, low_motion_rt, low_more_rt, full_rt;
    ComPtr<ID3D11DepthStencilView> low_dsv, full_dsv;
    ComPtr<ID3D11ShaderResourceView> low_srv, full_srv;
    UINT lw = 0, lh = 0;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11DepthStencilState> nearer;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11Texture2D> colour, ui, motion, depth, junk, score, readback[kFrames];
    ComPtr<ID3D11RenderTargetView> back, colour_rt, ui_rt, motion_rt, junk_rt, score_rt;
    ComPtr<ID3D11DepthStencilView> depth_view;
    ComPtr<ID3D11ShaderResourceView> colour_srv, ui_srv, shown_srv[bench::kSlots];
    ComPtr<ID3D11Query> disjoint[kFrames], stamps[kFrames][2];
    ComPtr<ID3D11Fence> fence, shown_fence;
    HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::uint64_t submitted = 0, frame_value[kFrames]{};
    UINT w = 0, h = 0, shown_w = 0;
    std::int32_t generation = 0;
    std::vector<float> copy = std::vector<float>(kScoreW * kScoreH * 4);

    ~Game11() { if (fence) { context->ClearState(); idle(); } CloseHandle(done); }
    void wait(std::uint64_t v) { if (fence->GetCompletedValue() < v) { fence->SetEventOnCompletion(v, done); WaitForSingleObject(done, 10000); } }
    void idle() { context->Signal(fence.Get(), ++submitted); context->Flush(); wait(submitted); }
    void sent(int f) { context->Signal(fence.Get(), ++submitted); context->Flush(); frame_value[f] = submitted; }
    double gpu_ms(int f) {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{}; UINT64 t[2]{};
        while (context->GetData(disjoint[f].Get(), &d, sizeof(d), 0) == S_FALSE) YieldProcessor();
        for (int i = 0; i < 2; ++i) while (context->GetData(stamps[f][i].Get(), &t[i], 8, 0) == S_FALSE) YieldProcessor();
        return d.Disjoint || !d.Frequency ? 0 : double(t[1] - t[0]) * 1000.0 / double(d.Frequency);
    }
    const float* pixels(int f) {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(context->Map(readback[f].Get(), 0, D3D11_MAP_READ, 0, &m))) return copy.data();
        for (UINT y = 0; y < kScoreH; ++y) std::memcpy(&copy[y * kScoreW * 4], static_cast<std::uint8_t*>(m.pData) + y * m.RowPitch, kScoreW * 16);
        context->Unmap(readback[f].Get(), 0);
        return copy.data();
    }
    void texture(ComPtr<ID3D11Texture2D>& t, UINT tw, UINT th, DXGI_FORMAT f, UINT bind, ID3D11RenderTargetView** rt) {
        CD3D11_TEXTURE2D_DESC d(f, tw, th, 1, 1, bind | D3D11_BIND_SHADER_RESOURCE);
        t.Reset();
        device->CreateTexture2D(&d, nullptr, &t);
        if (rt && t) device->CreateRenderTargetView(t.Get(), nullptr, rt);
    }
    bool targets(UINT width, UINT height) {
        w = width; h = height;
        const auto rt = D3D11_BIND_RENDER_TARGET;
        texture(colour, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, rt, &colour_rt); texture(ui, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, rt, &ui_rt);
        texture(motion, w, h, DXGI_FORMAT_R16G16_FLOAT, rt, &motion_rt); texture(junk, w, h, DXGI_FORMAT_R16_FLOAT, rt, &junk_rt);
        texture(depth, w, h, DXGI_FORMAT_R24G8_TYPELESS, D3D11_BIND_DEPTH_STENCIL, nullptr);
        ComPtr<ID3D11Texture2D> picture;
        if (!colour || !ui || !motion || !junk || !depth || FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&picture)))) return false;
        const CD3D11_DEPTH_STENCIL_VIEW_DESC dv(D3D11_DSV_DIMENSION_TEXTURE2D, DXGI_FORMAT_D24_UNORM_S8_UINT);
        device->CreateRenderTargetView(picture.Get(), nullptr, &back); device->CreateDepthStencilView(depth.Get(), &dv, &depth_view);
        device->CreateShaderResourceView(colour.Get(), nullptr, &colour_srv); device->CreateShaderResourceView(ui.Get(), nullptr, &ui_srv);
        if (g_case == "modded") {
            lw = w * 3 / 4; lh = h * 3 / 4;
            low_rt.Reset(); low_motion_rt.Reset(); low_more_rt.Reset(); full_rt.Reset();
            texture(low, lw, lh, DXGI_FORMAT_R8G8B8A8_UNORM, rt, &low_rt); texture(low_more, lw, lh, DXGI_FORMAT_R8G8B8A8_UNORM, rt, &low_more_rt);
            texture(low_motion, lw, lh, DXGI_FORMAT_R16G16_FLOAT, rt, &low_motion_rt); texture(full, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, rt, &full_rt);
            texture(low_depth, w, h, DXGI_FORMAT_R24G8_TYPELESS, D3D11_BIND_DEPTH_STENCIL, nullptr); texture(full_depth, w, h, DXGI_FORMAT_R24G8_TYPELESS, D3D11_BIND_DEPTH_STENCIL, nullptr);
            if (!low || !low_more || !low_motion || !full || !low_depth || !full_depth) return false;
            device->CreateDepthStencilView(low_depth.Get(), &dv, &low_dsv); device->CreateDepthStencilView(full_depth.Get(), &dv, &full_dsv);
            device->CreateShaderResourceView(low.Get(), nullptr, &low_srv); device->CreateShaderResourceView(full.Get(), nullptr, &full_srv);
        }
        return back && depth_view && colour_srv && ui_srv;
    }
    bool resize(HWND window, UINT width, UINT height) {
        context->ClearState(); back.Reset(); idle();
        SetWindowPos(window, nullptr, g_at.x, g_at.y, int(width), int(height), SWP_NOZORDER | SWP_NOACTIVATE);
        const HRESULT hr = chain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) { std::printf("ResizeBuffers: %08lx\n", static_cast<unsigned long>(hr)); return false; }
        return targets(width, height);
    }
    bool make(HWND window, UINT width, UINT height) {
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
        const auto adapter = nvidia(factory.Get());
        ComPtr<ID3D11Device> d; ComPtr<ID3D11DeviceContext> c;
        if (!adapter || FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, &c)) ||
            FAILED(d.As(&device)) || FAILED(c.As(&context))) { std::printf("SKIP: no NVIDIA device\n"); return false; }
        DXGI_SWAP_CHAIN_DESC sd{}; sd.BufferDesc.Width = width; sd.BufferDesc.Height = height; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 1; sd.OutputWindow = window; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        if (g_case == "second" && !another_window(device.Get(), second)) return false;
        if (FAILED(factory->CreateSwapChain(device.Get(), &sd, &chain))) return false;
        const auto code = compile("vs", "vs_5_0");
        if (!code) return false;
        device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs);
        auto pixel = [&](const char* entry, ComPtr<ID3D11PixelShader>& out) {
            const auto p = compile(entry, "ps_5_0");
            return p && SUCCEEDED(device->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &out));
        };
        if (!pixel("ps_load", load_ps) || !pixel("ps_scene", scene_ps) || !pixel("ps_hud", hud_ps) || !pixel("ps_compose", compose_ps) || !pixel("ps_score", score_ps)) return false;
        if (g_case == "modded") {
            const auto a = compile("vs_weapon", "vs_5_0"), b = compile("vs_beam", "vs_5_0");
            if (!a || !b || !pixel("ps_world", world_ps) || !pixel("ps_weapon", weapon_ps) || !pixel("ps_beam", beam_ps) || !pixel("ps_up", up_ps) || !pixel("ps_onto", onto_ps) || !pixel("ps_hud_onto", hud_onto_ps)) return false;
            device->CreateVertexShader(a->GetBufferPointer(), a->GetBufferSize(), nullptr, &weapon_vs); device->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &beam_vs);
            CD3D11_DEPTH_STENCIL_DESC ld(D3D11_DEFAULT);
            device->CreateDepthStencilState(&ld, &less);
            ld.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
            device->CreateDepthStencilState(&ld, &less_only);
            ld.DepthEnable = FALSE;
            device->CreateDepthStencilState(&ld, &untested);
            CD3D11_BLEND_DESC bl(D3D11_DEFAULT);
            auto& t = bl.RenderTarget[0];
            t.BlendEnable = TRUE; t.SrcBlend = D3D11_BLEND_SRC_ALPHA; t.DestBlend = D3D11_BLEND_ONE;
            device->CreateBlendState(&bl, &added);
            t.DestBlend = D3D11_BLEND_INV_SRC_ALPHA; t.SrcBlendAlpha = D3D11_BLEND_SRC_ALPHA; t.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
            device->CreateBlendState(&bl, &over);
        }
        CD3D11_RASTERIZER_DESC rd(D3D11_DEFAULT); rd.CullMode = D3D11_CULL_NONE;
        CD3D11_DEPTH_STENCIL_DESC dd(D3D11_DEFAULT); dd.DepthFunc = D3D11_COMPARISON_GREATER;
        const CD3D11_BUFFER_DESC bd(sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER);
        device->CreateRasterizerState(&rd, &raster); device->CreateDepthStencilState(&dd, &nearer); device->CreateBuffer(&bd, nullptr, &constants);
        texture(score, kScoreW, kScoreH, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_BIND_RENDER_TARGET, &score_rt);
        const CD3D11_TEXTURE2D_DESC back_desc(DXGI_FORMAT_R32G32B32A32_FLOAT, kScoreW, kScoreH, 1, 1, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
        const CD3D11_QUERY_DESC span(D3D11_QUERY_TIMESTAMP_DISJOINT), stamp(D3D11_QUERY_TIMESTAMP);
        for (int f = 0; f < kFrames; ++f) {
            device->CreateTexture2D(&back_desc, nullptr, &readback[f]); device->CreateQuery(&span, &disjoint[f]);
            for (auto& q : stamps[f]) device->CreateQuery(&stamp, &q);
        }
        return SUCCEEDED(device->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))) && score_rt && constants && targets(width, height);
    }
    // (Direct3D 11 opens a shared fence by its handle only: the handle by its name from the system)
    static HANDLE fence_handle(const std::wstring& name) {
        struct Args { DWORD access; OBJECT_ATTRIBUTES* object; HANDLE handle; };
        const auto call = reinterpret_cast<LONG(APIENTRY*)(Args*)>(GetProcAddress(GetModuleHandleW(L"gdi32.dll"), "D3DKMTOpenSyncObjectNtHandleFromName"));
        DWORD session = 0; ProcessIdToSessionId(GetCurrentProcessId(), &session);
        std::wstring path = L"\\Sessions\\" + std::to_wstring(session) + L"\\BaseNamedObjects\\" + name;
        UNICODE_STRING text{USHORT(path.size() * 2), USHORT(path.size() * 2), path.data()};
        OBJECT_ATTRIBUTES object{}; object.Length = sizeof(object); object.ObjectName = &text; object.Attributes = OBJ_CASE_INSENSITIVE;
        Args args{GENERIC_ALL, &object, nullptr};
        const LONG status = call ? call(&args) : -1;
        if (status) std::printf("the presenter's fence by name: %08lx\n", static_cast<unsigned long>(status));
        return status ? nullptr : args.handle;
    }
    bool open_shown() {
        if (g_bench->generation == generation) return shown_srv[0] != nullptr;
        idle();
        generation = g_bench->generation;
        shown_fence.Reset();
        const HANDLE handle = fence_handle(bench_name(L"_fence"));
        bool ok = handle && SUCCEEDED(device->OpenSharedFence(handle, IID_PPV_ARGS(&shown_fence)));
        if (handle) CloseHandle(handle);
        for (int i = 0; i < bench::kSlots; ++i) {
            ComPtr<ID3D11Texture2D> t;
            shown_srv[i].Reset();
            ok = ok && SUCCEEDED(device->OpenSharedResourceByName((bench_name(L"_tex") + std::to_wstring(i)).c_str(), DXGI_SHARED_RESOURCE_READ, IID_PPV_ARGS(&t))) &&
                 SUCCEEDED(device->CreateShaderResourceView(t.Get(), nullptr, &shown_srv[i]));
        }
        if (!ok) { std::printf("the presenter's pictures could not be opened\n"); shown_srv[0].Reset(); }
        shown_w = g_bench->width;
        return ok;
    }
    // Case modded, from the scene to the HUD
    template <class Tag>
    void modded(const Constants& c, const Tag& tag) {
        auto* l = context.Get();
        auto view = [&](UINT vw, UINT vh, float far_end) { const D3D11_VIEWPORT v{0, 0, float(vw), float(vh), 0, far_end}; l->RSSetViewports(1, &v); };
        auto read = [&](ID3D11ShaderResourceView* v) { l->PSSetShaderResources(0, 1, &v); };
        auto draw = [&](ID3D11VertexShader* v, ID3D11PixelShader* p, UINT vertices) { l->VSSetShader(v, nullptr, 0); l->PSSetShader(p, nullptr, 0); l->Draw(vertices, 0); };
        const UINT weapon = c.item ? 72 : 36;
        ID3D11RenderTargetView* scene[4] = {low_rt.Get(), low_motion_rt.Get()};
        ID3D11RenderTargetView* lit[4] = {low_rt.Get(), low_more_rt.Get()};
        l->ClearDepthStencilView(low_dsv.Get(), D3D11_CLEAR_DEPTH, 1, 0); l->ClearDepthStencilView(full_dsv.Get(), D3D11_CLEAR_DEPTH, 1, 0);
        l->OMSetDepthStencilState(less.Get(), 0);
        read(nullptr);
        l->OMSetRenderTargets(4, scene, low_dsv.Get());
        view(lw, lh, 1); draw(vs.Get(), world_ps.Get(), 3);
        // (the weapon's shader asks a bound picture for its target's size: here one of that size that is not being drawn to)
        ComPtr<ID3D11ShaderResourceView> sized;
        device->CreateShaderResourceView(low_more.Get(), nullptr, &sized);
        read(sized.Get());
        view(lw, lh, 0.02f); draw(weapon_vs.Get(), weapon_ps.Get(), weapon);
        read(nullptr);
        l->OMSetRenderTargets(4, lit, low_dsv.Get());
        l->OMSetDepthStencilState(less_only.Get(), 0); l->OMSetBlendState(added.Get(), nullptr, ~0u);
        if (!c.item) draw(beam_vs.Get(), beam_ps.Get(), 3);
        l->OMSetBlendState(nullptr, nullptr, ~0u); l->OMSetDepthStencilState(less.Get(), 0);
        l->OMSetRenderTargets(0, nullptr, nullptr);
        void* const native[4] = {low_depth.Get(), low_motion.Get(), nullptr, nullptr};
        tag(l, native, 0);
        view(w, h, 1);
        l->OMSetRenderTargets(1, full_rt.GetAddressOf(), nullptr);
        read(low_srv.Get()); draw(vs.Get(), up_ps.Get(), 3);
        l->OMSetRenderTargets(1, full_rt.GetAddressOf(), full_dsv.Get());
        read(colour_srv.Get());
        view(w, h, 0.02f); draw(weapon_vs.Get(), weapon_ps.Get(), weapon);
        view(w, h, 1);
        // (Anomaly keeps the scene's own depth buffer bound from here to the present: a texture of the screen's size, the frame drawn in a corner)
        l->OMSetDepthStencilState(untested.Get(), 0);
        l->OMSetRenderTargets(1, back.GetAddressOf(), low_dsv.Get());
        read(full_srv.Get()); draw(vs.Get(), onto_ps.Get(), 3);
        if (g_effects && !g_effects_late) {
            ++g_effects_drawn;
            const reshade::api::resource_view to{reinterpret_cast<std::uint64_t>(back.Get())};
            g_effects->render_effects(g_effects->get_command_queue()->get_immediate_command_list(), to, to);
            l->IASetInputLayout(nullptr); l->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            l->PSSetConstantBuffers(0, 1, constants.GetAddressOf()); l->RSSetState(raster.Get());
            view(w, h, 1);
            l->OMSetRenderTargets(1, back.GetAddressOf(), low_dsv.Get());
        }
        l->OMSetDepthStencilState(untested.Get(), 0); l->OMSetBlendState(over.Get(), nullptr, ~0u);
        draw(vs.Get(), hud_onto_ps.Get(), 3);
        l->OMSetBlendState(nullptr, nullptr, ~0u); l->OMSetDepthStencilState(nearer.Get(), 0);
    }
    template <class Tag>
    bool frame(int f, const Constants& c, int splits, const Constants* score_for, int slot, const Tag& tag) {
        auto* l = context.Get();
        auto view = [&](UINT vw, UINT vh, UINT top) { const D3D11_VIEWPORT v{0, float(top), float(vw), float(vh - 2 * top), 0, 1}; l->RSSetViewports(1, &v); };
        auto draw = [&](ID3D11PixelShader* ps, std::initializer_list<ID3D11RenderTargetView*> rt, ID3D11DepthStencilView* dsv, int times) {
            l->OMSetRenderTargets(UINT(rt.size()), rt.begin(), dsv);
            l->PSSetShader(ps, nullptr, 0);
            for (int i = 0; i < times; ++i) l->Draw(3, 0);
        };
        auto read = [&](ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b) { ID3D11ShaderResourceView* v[2] = {a, b}; l->PSSetShaderResources(0, 2, v); };
        l->Begin(disjoint[f].Get()); l->End(stamps[f][0].Get());
        l->UpdateSubresource(constants.Get(), 0, nullptr, &c, 0, 0);
        l->IASetInputLayout(nullptr); l->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        l->VSSetShader(vs.Get(), nullptr, 0); l->PSSetConstantBuffers(0, 1, constants.GetAddressOf()); l->VSSetConstantBuffers(0, 1, constants.GetAddressOf());
        l->RSSetState(raster.Get()); l->OMSetDepthStencilState(nearer.Get(), 0); l->OMSetBlendState(nullptr, nullptr, ~0u);
        view(w, h, 0);
        for (int i = 0; i < splits; ++i) { draw(load_ps.Get(), {junk_rt.Get()}, nullptr, kLoadDraws / splits); l->Flush(); }
        if (g_case == "modded") modded(c, tag);
        else {
        l->ClearDepthStencilView(depth_view.Get(), D3D11_CLEAR_DEPTH, 0, 0);
        const UINT top = UINT(std::lround(h * (1 - c.cam.bars) / 2));
        const float black[4] = {};
        if (top) { l->ClearRenderTargetView(colour_rt.Get(), black); l->ClearRenderTargetView(motion_rt.Get(), black); }
        view(w, h, top);
        draw(scene_ps.Get(), {colour_rt.Get(), motion_rt.Get()}, depth_view.Get(), 1);
        view(w, h, 0);
        draw(hud_ps.Get(), {ui_rt.Get()}, nullptr, 1);
        l->OMSetRenderTargets(0, nullptr, nullptr);
        void* const native[4] = {depth.Get(), motion.Get(), colour.Get(), ui.Get()};
        tag(l, native, top);
        l->OMSetRenderTargets(1, back.GetAddressOf(), nullptr);
        read(colour_srv.Get(), ui_srv.Get());
        draw(compose_ps.Get(), {back.Get()}, nullptr, 1);
        }
        if (score_for) {
            l->UpdateSubresource(constants.Get(), 0, nullptr, score_for, 0, 0);
            view(kScoreW, kScoreH, 0);
            read(shown_srv[slot].Get(), nullptr);
            draw(score_ps.Get(), {score_rt.Get()}, nullptr, 1);
            l->CopyResource(readback[f].Get(), score.Get());
        }
        read(nullptr, nullptr);
        l->End(stamps[f][1].Get()); l->End(disjoint[f].Get());
        return true;
    }
};

struct Run {
    int seconds = 30;
    UINT load = 0;           // (0: found in the first seconds)
    std::uint32_t frame = 100;
    std::int64_t taken = 0;  // refreshes read from the bench
    bool held[256]{};        // (case modded: an item before the eyes)
    std::pair<float, float> cart[256]{};  // (cart=1: where it was in the last frames, and where it is one frame later)
    Cam made[256]{};         // (the last frames' cameras, by id: the presenter keeps positions from an origin of its own)
    double score_deadline = 0;
    int cpu = 0, swing = 0;  // (ms, percent)
    int lists = 12;          // command lists the load is submitted in, one by one
    bool look = false, leave = false;
    int looks = 0;
    struct Event { double at; std::string what; };
    std::vector<Event> events;  // (at=, in order)
    std::size_t done = 0;
};

constexpr struct { const char* key; std::uint32_t fw::Settings::*value; } kSettings[] = {
    {"Enabled", &fw::Settings::enabled}, {"ShowOriginal", &fw::Settings::show_original}, {"AutoLatency", &fw::Settings::auto_prediction},
    {"FrameCap", &fw::Settings::frame_cap}, {"CarryMovingThings", &fw::Settings::carry_objects},
    {"HandsByMotion", &fw::Settings::hands_by_motion}, {"AdapterOff", &fw::Settings::adapter_off}};

// What the menu's status is made of, once a second (E147): the test fails where something is switched on and not in use.
void say_status() {
    static double next = 0;
    const double t = since(now());
    if (t < next) return;
    next = t + 1;
    long lead_state = -1;
    if (const HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, fw::mouselead::map_name(GetCurrentProcessId()).c_str())) {
        if (const auto* lead = static_cast<const fw::mouselead::Channel*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, sizeof(fw::mouselead::Channel)))) { lead_state = lead->wanted ? lead->state : fw::mouselead::kOff; UnmapViewOfFile(lead); }
        CloseHandle(map);
    }
    const HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, fw::map_name(GetCurrentProcessId()).c_str());
    if (!map) return;
    if (const auto* shared = static_cast<const fw::Shared*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, sizeof(fw::Shared)))) {
        const auto& p = shared->presenter;
        if (shared->version == fw::kVersion)
            std::printf("status %.1f hud=%u weapon=%u outline=%u objects=%u lead=%ld fallen=%u | %s | %s\n", t, p.hud_source, p.character_source, p.viewmodel_state, p.objects_state, lead_state, p.self_check,
                        fw::objects_text(p.objects_state), lead_state < 0 ? "no mouse lead" : fw::mouselead::reason_text(lead_state));
        UnmapViewOfFile(shared);
    }
    CloseHandle(map);
}

template <class G>
bool happen(const std::string& what, G& g, HWND window) {
    const std::size_t eq = what.find('=');
    const std::string key = what.substr(0, eq), value = eq == std::string::npos ? "" : what.substr(eq + 1);
    std::printf("event %.3f %s\n", since(now()), what.c_str());
    if (key == "minimize") ShowWindow(window, SW_SHOWMINNOACTIVE);
    else if (key == "restore") ShowWindow(window, SW_SHOWNOACTIVATE);
    else if (key == "loading") g_loading = value == "1";
    else if (key == "MouseLead") {
        const HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, fw::mouselead::map_name(GetCurrentProcessId()).c_str());
        auto* lead = map ? static_cast<fw::mouselead::Channel*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(fw::mouselead::Channel))) : nullptr;
        if (lead) { InterlockedExchange(&lead->wanted, value == "1"); UnmapViewOfFile(lead); }
        if (map) CloseHandle(map);
    }
    else if (key == "stall") {
        const std::int64_t from = now();
        for (; since(now()) - since(from) < std::atoi(value.c_str()) / 1000.0; Sleep(5)) if (g_case == "second") g.second->Present(0, 0);
    }
    else if (key == "size") { UINT w = 0, h = 0; return sscanf_s(value.c_str(), "%ux%u", &w, &h) == 2 && g.resize(window, w, h); }
    else {
        const HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, fw::map_name(GetCurrentProcessId()).c_str());
        auto* shared = map ? static_cast<fw::Shared*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(fw::Shared))) : nullptr;
        bool found = false;
        if (shared && shared->version == fw::kVersion)
            for (const auto& s : kSettings) if (key == s.key) { shared->settings.*(s.value) = std::uint32_t(std::atoi(value.c_str())); found = true; }
        if (shared) UnmapViewOfFile(shared);
        if (map) CloseHandle(map);
        if (!found) { std::printf("no such event, or an add-on of another protocol\n"); return false; }
    }
    return true;
}

// What the presenter drew since, to refresh.csv; one picture in ~150 ms kept to be scored (its serial, else 0)
template <class G>
bool drain(Run& run, G& g, bench::Refresh& pick) {
    if (!g_bench || g_bench->magic != bench::kMagic) return false;
    const std::int64_t written = g_bench->written;
    if (written < run.taken) run.taken = 0;  // (another presenter)
    if (written - run.taken > bench::kRing) {
        std::printf("refreshes not read in time: %lld\n", written - run.taken - bench::kRing);
        run.taken = written - bench::kRing;
        // (a stall longer than the ring: the pictures of the refreshes lost are let go, or the presenter has nowhere left to put one)
        bool told[bench::kSlots]{};
        for (std::int64_t n = run.taken; n < written; ++n) if (const int slot = g_bench->ring[n % bench::kRing].slot; slot >= 0) told[slot] = true;
        for (int i = 0; i < bench::kSlots; ++i) if (!told[i]) g_bench->slot_busy[i] = 0;
    }
    const bool open = g.open_shown();
    bool have = false;
    for (; run.taken < written; ++run.taken) {
        const bench::Refresh e = g_bench->ring[run.taken % bench::kRing];
        std::fprintf(g_refresh, "%llu,%u,%lld,%lld,%lld,%llu,%lld,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.5f,%.5f,%.5f,%u,%u,%u,%lld,%.3f,%.3f,%u\n", e.serial, e.flags, e.qpc_present_call, e.qpc_target_vblank, e.qpc_camera,
                     e.source_frame, e.source_qpc_present, e.target_fwd[0], e.target_fwd[1], e.target_fwd[2], e.source_fwd[0], e.source_fwd[1], e.source_fwd[2], e.target_pos[0], e.target_pos[1], e.target_pos[2],
                     e.present_count, e.present_refresh_count, e.sync_refresh_count, e.sync_qpc, e.model_latency_ms, e.display_ahead_ms, g_bench->refresh_hz_x1000);
        if (e.slot < 0 || e.slot >= bench::kSlots) continue;
        const bool ready = open && !have && since(now()) > run.score_deadline && g.shown_fence->GetCompletedValue() >= e.fence_value && g.shown_w == g.w && (e.flags & bench::kNotShown) == 0;
        if (ready) { pick = e; have = true; run.score_deadline = since(now()) + 0.15; }
        else g_bench->slot_busy[e.slot] = 0;
    }
    return have;
}

// look=1: what was shown and what it should have been, small, as shown_<n>.ppm and true_<n>.ppm (these pictures are not scored)
void save(const float* p, UINT look, int n) {
    char name[32]; std::snprintf(name, sizeof(name), "%s_%03d.ppm", look == 1 ? "shown" : "true", n);
    FILE* f = nullptr;
    if (fopen_s(&f, name, "wb") || !f) return;
    std::fprintf(f, "P6 %u %u 255\n", kScoreW, kScoreH);
    for (UINT i = 0; i < kScoreW * kScoreH * 4; ++i) if (i % 4 != 3) std::fputc(int(std::fmin(std::fmax(p[i], 0), 1) * 255 + 0.5f), f);
    std::fclose(f);
}

// The camera the warp aimed at, in the game's world
Cam aimed(const bench::Refresh& e, Cam c) {
    if (!g_no_camera) {
        for (int i = 0; i < 3; ++i) c.pos[i] += e.target_pos[i] - e.source_pos[i];
        std::memcpy(c.right, e.target_right, 12); std::memcpy(c.up, e.target_up, 12); std::memcpy(c.fwd, e.target_fwd, 12);
        return c;
    }
    // (a camera LARR found has a world of its own: how it moved from the frame's camera, laid onto the game's)
    const Cam from = c;
    const float *f = e.source_fwd, *r = e.source_right, *su = e.source_up;
    const auto lay = [&](const float* v, float* out, bool add) {
        const float a = v[0] * r[0] + v[1] * r[1] + v[2] * r[2], b = v[0] * su[0] + v[1] * su[1] + v[2] * su[2], d = v[0] * f[0] + v[1] * f[1] + v[2] * f[2];
        for (int i = 0; i < 3; ++i) out[i] = (add ? out[i] : 0) + a * from.right[i] + b * from.up[i] + d * from.fwd[i];
    };
    float step[3]; for (int i = 0; i < 3; ++i) step[i] = (e.target_pos[i] - e.source_pos[i]) * kNear;  // (its lengths are in near planes)
    lay(step, c.pos, true); lay(e.target_right, c.right, false); lay(e.target_up, c.up, false); lay(e.target_fwd, c.fwd, false);
    return c;
}

template <class G>
bool play(Run& run, HWND window, UINT width, UINT height, double until) {
    if (G::kStreamlineFirst && g_case != "generic") LoadLibraryW(L"sl.interposer.dll");
    G g;
    if (!g.make(window, width, height)) return false;
    using SetConstants = int (*)(const void*, const void*, const void*);
    using SetTag = int (*)(const void*, const void*, const void*, std::uint32_t, void*);
    const HMODULE sl = g_case == "generic" ? nullptr : LoadLibraryW(L"sl.interposer.dll");
    const auto set_constants = sl ? reinterpret_cast<SetConstants>(GetProcAddress(sl, "slSetConstants")) : nullptr;
    const auto set_tag = sl ? reinterpret_cast<SetTag>(GetProcAddress(sl, "slSetTagForFrame")) : nullptr;
    if (g_case != "generic" && (!set_constants || !set_tag)) { std::printf("SKIP: sl.interposer.dll is missing\n"); return false; }
    if (!GetModuleHandleW(L"LARR.addon64")) { std::printf("the add-on is not loaded\n"); return false; }
    struct Kept { std::uint32_t frame = 0; std::int64_t read = 0, presented = 0; double yaw = 0, pitch = 0; int slot = -1; UINT look = 0; bench::Refresh e{}; Read raw; } kept[kFrames];
    Cam before = camera(0, 0, 0, g.w, g.h), told_before = before;
    double told_yaw = 0, told_pitch = 0, was_yaw = 0, was_pitch = 0;  // (camera=<share>)
    float cart_before = 0;
    const bool find = run.load == 0;
    if (find) run.load = 20;
    int resized = 0, look_slot = -1;
    bench::Refresh looking{};
    const double began = since(now());
    for (std::uint64_t n = 0;; ++n) {
        pump();
        const int f = int(n % kFrames);
        g.wait(g.frame_value[f]);
        Kept& k = kept[f];
        if (k.frame) {
            const double ms = g.gpu_ms(f);
            std::fprintf(g_game, "%u,%lld,%.7f,%.7f,%lld,%.3f,%lld,%lld,%lld,%lld,%d,%.3f\n", k.frame, k.read, k.yaw, k.pitch, k.presented, ms,
                         k.raw.hand[0], k.raw.hand[1], k.raw.given[0] - k.raw.hand[0], k.raw.given[1] - k.raw.hand[1], int(k.raw.button), zoomed(since(k.read)));
            if (find && since(now()) < began + 3 && n > 5 && n % 4 == 0 && ms > 0.01) run.load = UINT(std::fmin(std::fmax(run.load * std::fmin(1.5, std::fmax(0.7, 14.0 / ms)), 5), 20000));
            const float* p = k.slot >= 0 ? g.pixels(f) : nullptr;
            if (k.slot >= 0 && k.look) {
                save(p, k.look, run.looks / 2);
                if (++run.looks % 2) { looking = k.e; look_slot = k.slot; }  // (the same picture once more, for what it should be)
                else if (g_bench) g_bench->slot_busy[k.slot] = 0;
            } else if (k.slot >= 0) {
                double sum[9][3]{};
                for (UINT i = 0; i < kScoreW * kScoreH; ++i, p += 4) { double* a = sum[int(p[2] + 0.5f)]; a[0] += p[0]; a[1] += p[1]; a[2] += 1; }
                std::fprintf(g_picture, "%llu,%u,%llu", k.e.serial, k.e.flags, k.e.source_frame);
                for (int i = 1; i < 8; ++i) std::fprintf(g_picture, ",%.5f,%.5f", sum[i][0] / std::fmax(1, sum[i][2]), sum[i][1] / std::fmax(1, sum[i][2]));
                std::fprintf(g_picture, ",%.0f,%.5f,%.5f,%.0f\n", sum[6][2], sum[8][0] / std::fmax(1, sum[8][2]), sum[8][1] / std::fmax(1, sum[8][2]), sum[8][2]);
                if (g_bench) g_bench->slot_busy[k.slot] = 0;
            }
            k = {};
        }
        const double t = since(now());
        const bool last = g_case == "killed" && t >= until;
        say_status();
        if (t >= until && run.leave) { std::printf("load %u, frames %u\nleaving with everything held\n", run.load, run.frame - 100); std::fflush(nullptr); ExitProcess(0); }
        if (t >= until && !last) break;
        if (last) { std::printf("load %u, frames %u\nkilled with a frame on the GPU\n", run.load, run.frame - 100); std::fflush(nullptr); }
        if (g_case == "resize" && resized < 2 && t > run.seconds * (resized + 1) / 3.0) {
            ++resized;
            if (!g.resize(window, resized == 1 ? 1600 : width, resized == 1 ? 900 : height)) return false;
            std::printf("resized to %ux%u at %.1f s\n", g.w, g.h, t);
        }
        while (run.done < run.events.size() && t >= run.events[run.done].at) if (!happen(run.events[run.done++].what, g, window)) return false;
        bench::Refresh pick{};
        bool picture = look_slot < 0 && drain(run, g, pick);
        const UINT look = !run.look ? 0 : look_slot >= 0 ? 2 : 1;
        if (look_slot >= 0) { pick = looking; picture = true; look_slot = -1; }

        if (g_raw) pump();  // (as late as it can)
        k.read = now();
        const std::int64_t counts = g_counts;
        k.yaw = double(counts >> 32) * kGain; k.pitch = double(std::int32_t(counts & 0xFFFFFFFF)) * kGain;
        if (g_zoom != 1) { const std::int64_t v = g_view; k.yaw = double(v >> 32) * 1e-7; k.pitch = double(std::int32_t(v & 0xFFFFFFFF)) * 1e-7; }
        if (g_raw) { k.raw = g_read; k.yaw = double(g_read.given[0]) * kGain; k.pitch = double(g_read.given[1]) * kGain; }
        k.frame = run.frame++;
        const Cam cam = run.made[k.frame % 256] = camera(k.yaw, k.pitch, since(k.read), g.w, g.h);
        Mat view, back, proj, unproj, view0, back0, proj0, unproj0, a, b, vp, to_prev;
        matrices(cam, view, back, proj, unproj);
        matrices(before, view0, back0, proj0, unproj0);
        multiply(view, proj, vp); multiply(unproj, back, a); multiply(a, view0, b); multiply(b, proj0, to_prev);
        const double told_share = since(k.read) < g_told_from ? 1 : g_told_turn;
        told_yaw += (k.yaw - was_yaw) * told_share; told_pitch += (k.pitch - was_pitch) * told_share;
        was_yaw = k.yaw; was_pitch = k.pitch;
        const Cam told = g_told_turn == 1 ? cam : camera(told_yaw, told_pitch, since(k.read), g.w, g.h);
        if (g_told_turn != 1) {
            matrices(told, view, back, proj, unproj);
            matrices(told_before, view0, back0, proj0, unproj0);
            multiply(unproj, back, a); multiply(a, view0, b); multiply(b, proj0, to_prev);
        }
        told_before = told;
        while (since(now()) - since(k.read) < run.cpu / 1000.0) YieldProcessor();
        const int swing = run.swing * (int(since(k.read) / 1.5) % 2 ? 1 : -1);
        Constants c{cam, before, {}, {g.w, g.h}, run.load * UINT(100 + swing) / 100, 0, UINT(run.held[k.frame % 256] = g_case == "modded" && std::fmod(since(k.read), 8.0) > 6.5), UINT(g_case == "modded"), {cart_at(since(k.read)), cart_before}};
        run.cart[k.frame % 256] = {c.cart[0], 2 * c.cart[0] - c.cart[1]};
        cart_before = c.cart[0];
        for (int i = 0; i < 16; ++i) c.view_proj[i] = float(vp[i % 4][i / 4]);
        auto tag = [&](void* list, void* const* native, UINT top) {
            if (!set_constants || g_loading) return;
            Token token; token.id = k.frame;
            const std::uint32_t viewport = 0;
            alignas(16) std::uint8_t raw[32 + 424 + 64]{};
            auto put = [&](int at, const Mat& mat) { for (int i = 0; i < 16; ++i) { const float v = float(mat[i / 4][i % 4]); std::memcpy(raw + 32 + at + i * 4, &v, 4); } };
            auto floats = [&](int at, std::initializer_list<float> v) { std::memcpy(raw + 32 + at, v.begin(), v.size() * 4); };
            put(0, proj); put(64, unproj); put(192, to_prev);
            floats(328, {1, 1}); std::memcpy(raw + 32 + 344, told.pos, 12); std::memcpy(raw + 32 + 356, told.up, 12); std::memcpy(raw + 32 + 368, told.right, 12); std::memcpy(raw + 32 + 380, told.fwd, 12);
            floats(392, {kNear, 1000, 2 * std::atan(kTanY), cam.tan_x / cam.tan_y});
            raw[32 + 412] = g_case == "modded" ? 0 : 1; raw[32 + 413] = 1;  // (depth inverted, camera motion in the vectors)
            SlResource res[4]; SlTag tags[4];
            const std::uint32_t state[4] = {D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE}, type[4] = {0, 1, 2, 23};
            for (int i = 0; i < 4; ++i) { res[i].native = native[i]; res[i].state = state[i]; tags[i].resource = &res[i]; tags[i].type = type[i]; }
            const std::uint32_t extent[4] = {top, 0, g.w, g.h - 2 * top};  // (depth and motion: where the picture is)
            if (top) tags[0].extent = tags[1].extent = extent;
            const std::uint32_t corner[4] = {0, 0, g.w * 3 / 4, g.h * 3 / 4};
            if (g_case == "modded") tags[0].extent = corner;
            if (g_no_camera) { for (int i = 0; i < 80; ++i) floats(i * 4, {FLT_MAX}); floats(328, {1, 1}); for (int i = 86; i < 99; ++i) floats(i * 4, {FLT_MAX}); }
            set_constants(raw, &token, &viewport);
            set_tag(&token, &viewport, tags, g_case == "modded" ? 2 : 4, list);  // (GAMMA's says nothing of the HUD)
        };
        Constants s{};
        if (picture) {
            const Cam& source = run.made[pick.source_frame % 256];
            s = {aimed(pick, source), source, {}, {g.w, g.h}, 0, look, UINT(run.held[pick.source_frame % 256]), UINT(g_case == "modded"), {run.cart[pick.source_frame % 256].first, run.cart[pick.source_frame % 256].second}};
            k.slot = pick.slot; k.e = pick; k.look = look;
        }
        if (!g.frame(f, c, run.lists, picture ? &s : nullptr, pick.slot, tag)) return false;
        if (g_case == "second") g.second->Present(0, 0);
        if (g_case == "splash" && !g.second && t > run.seconds / 3.0 && !another_window(g.presents_with(), g.second)) return false;
        const HRESULT hr = g.chain->Present(0, 0);
        if (last) TerminateProcess(GetCurrentProcess(), 0);
        k.presented = now();
        g.sent(f);
        before = cam;
        if (FAILED(hr)) { std::printf("Present: %08lx\n", static_cast<unsigned long>(hr)); return false; }
    }
    return true;
}  // (everything let go here, the device last)
void effects_there(reshade::api::effect_runtime* r) { g_effects = r; }
void effects_gone(reshade::api::effect_runtime* r) { if (g_effects == r) g_effects = nullptr; }
}  // namespace
extern "C" __declspec(dllexport) const char* NAME = "LARR test game";

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Run run;
    bool d3d11 = false, elsewhere = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a.rfind("case=", 0) == 0) g_case = a.substr(5);
        else if (a.rfind("lists=", 0) == 0) run.lists = std::clamp(std::atoi(a.c_str() + 6), 1, kLoadDraws);
        else if (a.rfind("cpu=", 0) == 0) run.cpu = std::atoi(a.c_str() + 4);
        else if (a.rfind("swing=", 0) == 0) run.swing = std::clamp(std::atoi(a.c_str() + 6), 0, 90);
        else if (a.rfind("at=", 0) == 0 && a.find(':') != std::string::npos) run.events.push_back({std::atof(a.c_str() + 3), a.substr(a.find(':') + 1)});
        else if (a == "look=1") run.look = true;
        else if (a.rfind("zoom=", 0) == 0) { g_zoom = g_zoom_turn = std::clamp(std::atof(a.c_str() + 5), 0.05, 1.0); if (const auto at = a.find(','); at != std::string::npos) g_zoom_turn = std::atof(a.c_str() + at + 1); }
        else if (a == "leave=1") run.leave = true;
        else if (a.rfind("overlay=", 0) == 0) std::printf("overlay: %s\n", LoadLibraryA(a.c_str() + 8) ? "in the process" : "could not be loaded");
        else if (a == "late=1") g_effects_late = true;
        else if (a == "mouse=raw") g_raw = true;
        else if (a == "fire=1") g_fire = true;
        else if (a == "cart=1") g_cart = true;
        else if (a == "camera=none") g_no_camera = true;
        else if (a.rfind("camera=", 0) == 0) { g_told_turn = std::atof(a.c_str() + 7); if (const auto at = a.find(','); at != std::string::npos) g_told_from = std::atof(a.c_str() + at + 1); }
        else if (a.rfind("x=", 0) == 0) g_at.x = std::atoi(a.c_str() + 2), elsewhere = true;
        else if (a.rfind("y=", 0) == 0) g_at.y = std::atoi(a.c_str() + 2), elsewhere = true;
        else if (a.rfind("api=", 0) == 0) d3d11 = a == "api=d3d11";
        else if (a.rfind("load=", 0) == 0) run.load = UINT(std::atoi(a.c_str() + 5));
        else run.seconds = std::atoi(a.c_str());
    }
    LARGE_INTEGER q; QueryPerformanceFrequency(&q); g_freq = q.QuadPart; g_start = now();
    std::printf("qpc %lld from %lld\n", g_freq, g_start);
    g_game = csv("game.csv", "frame,qpc_read,yaw,pitch,qpc_present,gpu_ms,hand_x,hand_y,lent_x,lent_y,button,zoomed");
    g_refresh = csv("refresh.csv", "serial,flags,present_call,target_vblank,camera_qpc,source_frame,source_present,fx,fy,fz,sx,sy,sz,px,py,pz,present_count,present_refresh,sync_refresh,sync_qpc,model_latency_ms,ahead_ms,hz_x1000");
    g_picture = csv("picture.csv", "serial,flags,source_frame,room,room_still,weapon,weapon_b,hud,hud_b,bars,bars_b,mark,mark_still,beam,beam_lost,panel,panel_b,beam_seen,cart,cart_later,cart_seen");
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"FwTestGame";
    RegisterClassW(&wc);
    // (asked to run on another display: never on the primary one, whatever Windows did with the other meanwhile - unless it is the virtual one
    // and the only one: every monitor is switched off - E148)
    MONITORINFOEXW on{};
    on.cbSize = sizeof(on);
    const auto virtual_alone = [&] {
        DISPLAY_DEVICEW d{sizeof(d)};
        for (DWORD i = 0; GetSystemMetrics(SM_CMONITORS) == 1 && EnumDisplayDevicesW(nullptr, i, &d, 0); ++i)
            if (!wcscmp(d.DeviceName, on.szDevice)) return !wcscmp(d.DeviceString, L"Virtual Display Driver");
        return false;
    };
    const HMONITOR monitor = MonitorFromPoint(g_at, MONITOR_DEFAULTTONULL);
    if (!monitor || !GetMonitorInfoW(monitor, &on) || (elsewhere && (on.dwFlags & MONITORINFOF_PRIMARY) && !virtual_alone())) { std::printf("no other display at %ld,%ld: not run\n", g_at.x, g_at.y); return 3; }
    const UINT w = UINT(std::min(1920L, on.rcMonitor.right - on.rcMonitor.left)), h = UINT(std::min(1080L, on.rcMonitor.bottom - on.rcMonitor.top));
    HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"LARR test game", WS_POPUP, g_at.x, g_at.y, int(w), int(h), nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    timeBeginPeriod(1);
    // (Windows 11 may drop that where a window is covered, as this one is by LARR's overlay: the script then moved every 15.6 ms, "the computer was busy" - E149)
    PROCESS_POWER_THROTTLING_STATE exact{PROCESS_POWER_THROTTLING_CURRENT_VERSION, PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION, 0};
    if (!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &exact, sizeof(exact))) std::printf("the timer may be coarse: %lu\n", GetLastError());
    SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED);  // (a display that is on stays on for the run)
    if (g_case == "modded") {  // (as GAMMA's engine does: an add-on of ReShade itself, that has it draw before the HUD)
        if (!reshade::register_addon(GetModuleHandleW(nullptr))) { std::printf("ReShade does not take the game as an add-on\n"); return 2; }
        reshade::register_event<reshade::addon_event::init_effect_runtime>(effects_there);
        reshade::register_event<reshade::addon_event::destroy_effect_runtime>(effects_gone);
    }
    if (g_raw) {  // (registered as a game does, so that LARR finds the thread it reads on; never in front, it gets none of Windows' own)
        g_raw_window = window;
        RAWINPUTDEVICE d{1, 2, 0, window};
        if (!RegisterRawInputDevices(&d, 1, sizeof(d)) || !g_under.install(reinterpret_cast<void*>(&GetRawInputData), reinterpret_cast<void*>(&windows_raw_data))) { std::printf("no raw input: %s\n", g_under.error().c_str()); return 2; }
    }
    std::thread mouse(mouse_thread);
    bool ok = true;
    const auto game = d3d11 ? &play<Game11> : &play<Game>;
    if (g_case == "reload") {
        ok = game(run, window, w, h, run.seconds / 2.0);
        std::printf("the device let go at %.1f s, the add-on %s\n", since(now()), GetModuleHandleW(L"LARR.addon64") ? "still in the process" : "gone");
    }
    ok = ok && game(run, window, w, h, run.seconds);
    std::printf("load %u, frames %u\n", run.load, run.frame - 100);
    g_stop = true;
    mouse.join();
    for (FILE* f : {g_game, g_refresh, g_picture}) std::fclose(f);
    if (g_case == "modded") { std::printf("effects drawn by the game on %d frames\n", g_effects_drawn); reshade::unregister_addon(GetModuleHandleW(nullptr)); }
    DestroyWindow(window);
    std::printf("%s, leaving main\n", ok ? "done" : "FAILED");
    return ok ? 0 : 2;
}
