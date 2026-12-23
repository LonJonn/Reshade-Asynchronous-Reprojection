// E038 parity harness (development, GPU): what reaches NVIDIA Latewarp in NVIDIA mode, and what comes back, per scenario.
// Drives the real Producer -> Renderer -> Latewarp12 path in the order and under the conditions of presenter/main.cpp's NVIDIA
// path and writes results.jsonl (hashes of every texture handed to Latewarp, rects, flags, matrices, the motion fits and camera
// estimates main.cpp reads back) and the warped pictures (raw) to --out. A comparison script outside this repository compares two runs.
//
//   latewarp_parity_harness --latewarp-dir <310.7 folder> --out <folder> [--scenario <name>] [--size WxH] [--quick] [--dump <names>] [--list]
//   --dump mask,motion: those inputs written raw too (colour, hudless, ui, depth, motion, mask; about 20 MB a picture at 3440x1440)
//
// Rules that keep it alive while the renderer shrinks:
//  - Only Renderer calls main.cpp makes in NVIDIA mode. Settings that only steer XPAR's own warp are left out on purpose.
//  - A setter whose behaviour may become fixed (and the setter go) is called through FW_OPTIONAL: gone, the call is left out and its
//    name is written to the results. What it steered is still compared.
//  - The calls whose parameter lists are likely to change are together in class Presenter, marked EDIT.
// Line numbers "main:NNN" are src/presenter/main.cpp at 5dc2293.
#include "addon/producer.hpp"
#include "presenter/camera_estimator.hpp"
#include "presenter/latewarp12.hpp"
#include "presenter/nvidia_presenter.hpp"
#include "presenter/pose.hpp"
#include "presenter/renderer.hpp"
#include <d3dcompiler.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace fw;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace {
int g_failures = 0;
#define EXPECT(cond, ...)                                                  \
    do {                                                                   \
        if (!(cond)) {                                                     \
            ++g_failures;                                                  \
            std::printf("FAIL %s:%d: ", "latewarp_parity_harness.cpp", __LINE__); \
            std::printf(__VA_ARGS__);                                      \
            std::printf("\n");                                             \
        }                                                                  \
    } while (0)

std::set<std::string> g_missing;  // optional Renderer calls this build no longer has

// opt_<name>(renderer, args...): calls it where it exists.
#define FW_OPTIONAL(name)                                                                                                   \
    template <class R, class... A>                                                                                          \
    auto opt_##name##_(int, R& r, A&&... a) -> decltype((void)r.name(std::forward<A>(a)...)) { r.name(std::forward<A>(a)...); } \
    template <class R, class... A>                                                                                          \
    void opt_##name##_(long, R&, A&&...) { g_missing.insert(#name); }                                                      \
    template <class R, class... A>                                                                                          \
    void opt_##name(R& r, A&&... a) { opt_##name##_(0, r, std::forward<A>(a)...); }
// get_<name>(renderer): its value as a double, -1 where it no longer exists.
#define FW_OPTIONAL_VALUE(name)                                                                              \
    template <class R> auto get_##name##_(int, R& r) -> decltype(double(r.name())) { return double(r.name()); } \
    template <class R> double get_##name##_(long, R&) { g_missing.insert(#name); return -1.0; }              \
    template <class R> double get_##name(R& r) { return get_##name##_(0, r); }
FW_OPTIONAL(set_log_stamps)
FW_OPTIONAL(set_camera_scenery)
FW_OPTIONAL(set_ui_from_hudless)
FW_OPTIONAL(set_mem_resolution)
FW_OPTIONAL(set_frames_consecutive)
FW_OPTIONAL(set_intake_piece)
FW_OPTIONAL(mark_intake_complete)
FW_OPTIONAL(intake_break)
FW_OPTIONAL(set_motion_reference)
FW_OPTIONAL(set_rig_check)
FW_OPTIONAL(set_share_whole)
FW_OPTIONAL(set_projection_changed)
FW_OPTIONAL(release_own_motion)
FW_OPTIONAL(set_fps_counter)
FW_OPTIONAL(set_latency_rows)
FW_OPTIONAL(set_generated_row)
FW_OPTIONAL(set_bench_copy)
FW_OPTIONAL_VALUE(character_source)
FW_OPTIONAL_VALUE(layer_trust)
FW_OPTIONAL_VALUE(hud_learn_pick)
FW_OPTIONAL_VALUE(hud_learn_fail)
FW_OPTIONAL_VALUE(learning_stalled)
FW_OPTIONAL_VALUE(layer_fits)
FW_OPTIONAL_VALUE(blend_linear)
FW_OPTIONAL_VALUE(intakes_unallocated)
FW_OPTIONAL_VALUE(allocators_replaced)

// Fields of Settings / PresenterState that may go with the engine choice.
template <class S> auto choose_nvidia(int, S& s) -> decltype((void)s.warp_engine) { s.warp_engine = 0; }
template <class S> void choose_nvidia(long, S&) { g_missing.insert("Settings::warp_engine"); }
template <class P> auto report_latewarp(int, P& p) -> decltype((void)p.latewarp) { p.latewarp = 2u; }
template <class P> void report_latewarp(long, P&) { g_missing.insert("presenter.latewarp"); }

// ---------------------------------------------------------------------------------------------------------------- results
std::string format(const char* f, ...) {
    char b[1024];
    va_list a;
    va_start(a, f);
    std::vsnprintf(b, sizeof(b), f, a);
    va_end(a);
    return b;
}
std::string hex(const float* v, int n) {  // bit exact
    std::string out = "\"";
    for (int i = 0; i < n; ++i) { std::uint32_t u; std::memcpy(&u, v + i, 4); out += format(i ? " %08x" : "%08x", u); }
    return out + "\"";
}
std::string hex(const double* v, int n) {
    std::string out = "\"";
    for (int i = 0; i < n; ++i) { std::uint64_t u; std::memcpy(&u, v + i, 8); out += format(i ? " %016llx" : "%016llx", static_cast<unsigned long long>(u)); }
    return out + "\"";
}
std::uint64_t rotl(std::uint64_t v, int n) { return (v << n) | (v >> (64 - n)); }
std::uint64_t hash_bytes(const std::uint8_t* p, std::size_t n) {  // (four lanes of 64 bits, then mixed: speed, not cryptography)
    constexpr std::uint64_t k1 = 0x9E3779B185EBCA87ull, k2 = 0xC2B2AE3D27D4EB4Full, k3 = 0x165667B19E3779F9ull;
    std::uint64_t lane[4] = {k1, k2, k3, k1 ^ k2};
    std::size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        std::uint64_t w[4];
        std::memcpy(w, p + i, 32);
        for (int k = 0; k < 4; ++k) lane[k] = rotl(lane[k] + w[k] * k2, 31) * k1;
    }
    std::uint64_t h = rotl(lane[0], 1) + rotl(lane[1], 7) + rotl(lane[2], 12) + rotl(lane[3], 18) + n;
    for (; i < n; ++i) h = rotl(h ^ (p[i] * k3), 11) * k1;
    h ^= h >> 33; h *= k2; h ^= h >> 29; h *= k3; h ^= h >> 32;
    return h;
}
std::uint32_t bytes_per_pixel(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R8_UNORM: return 1;
        case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R8G8_UNORM: return 2;
        case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R32G32_FLOAT: return 8;
        case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
        default: return 4;
    }
}

struct Options {
    fs::path latewarp_dir, out;
    std::string scenario;
    std::uint32_t only_w = 0, only_h = 0;
    bool quick = false;
    std::set<std::string> dump;
} g_opt;
std::FILE* g_results = nullptr;
Latewarp12 g_latewarp;
ID3D12Device* g_ngx_device = nullptr;  // (the device D3D12 gives everyone in the process for one adapter, the game's here holds it)

// ------------------------------------------------------------------------------------------------------------- readbacks
// Copies textures on the caller's command list; hashed (and written) once the GPU is done.
struct Snapshot {
    struct Item {
        std::string name;
        ComPtr<ID3D12Resource> buffer;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT foot{};
        UINT64 bytes = 0;
        DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
        std::uint32_t w = 0, h = 0;
        std::string file;
    };
    std::multimap<UINT64, ComPtr<ID3D12Resource>> pool;
    std::vector<Item> items;

    void add(ID3D12Device* dev, ID3D12GraphicsCommandList* list, const char* name, ID3D12Resource* r, D3D12_RESOURCE_STATES state, const std::string& file) {
        Item it;
        it.name = name;
        it.file = file;
        const auto d = r->GetDesc();
        dev->GetCopyableFootprints(&d, 0, 1, 0, &it.foot, nullptr, nullptr, &it.bytes);
        it.fmt = d.Format; it.w = std::uint32_t(d.Width); it.h = d.Height;
        if (auto f = pool.find(it.bytes); f != pool.end()) { it.buffer = f->second; pool.erase(f); }
        else {
            D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_READBACK;
            D3D12_RESOURCE_DESC b{}; b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; b.Width = it.bytes; b.Height = 1;
            b.DepthOrArraySize = 1; b.MipLevels = 1; b.SampleDesc.Count = 1; b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (FAILED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&it.buffer)))) {
                EXPECT(false, "readback buffer for %s", name);
                return;
            }
        }
        D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, state, D3D12_RESOURCE_STATE_COPY_SOURCE};
        list->ResourceBarrier(1, &b);
        D3D12_TEXTURE_COPY_LOCATION dst{it.buffer.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        dst.PlacedFootprint = it.foot;
        const D3D12_TEXTURE_COPY_LOCATION src{r, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        list->ResourceBarrier(1, &b);
        items.push_back(std::move(it));
    }
    // {"name":{"f":format,"w":..,"h":..,"x":"hash","file":".."},...} without the braces; the GPU has finished the copies.
    std::string finish() {
        std::vector<std::future<std::string>> jobs;
        for (auto& it : items) jobs.push_back(std::async(std::launch::async, [&it] {
            const std::uint32_t row = it.w * bytes_per_pixel(it.fmt);
            std::vector<std::uint8_t> tight(std::size_t(row) * it.h);
            std::uint8_t* p = nullptr;
            if (FAILED(it.buffer->Map(0, nullptr, reinterpret_cast<void**>(&p)))) return std::string("\"" + it.name + "\":null");
            for (std::uint32_t y = 0; y < it.h; ++y) std::memcpy(&tight[std::size_t(y) * row], p + it.foot.Offset + std::size_t(y) * it.foot.Footprint.RowPitch, row);
            const D3D12_RANGE none{0, 0};
            it.buffer->Unmap(0, &none);
            std::string s = format("\"%s\":{\"f\":%d,\"w\":%u,\"h\":%u,\"x\":\"%016llx\"", it.name.c_str(), int(it.fmt), it.w, it.h,
                                   static_cast<unsigned long long>(hash_bytes(tight.data(), tight.size())));
            if (!it.file.empty()) {
                std::FILE* f = nullptr;
                if (_wfopen_s(&f, (g_opt.out / it.file).c_str(), L"wb") == 0 && f) {
                    std::fwrite(tight.data(), 1, tight.size(), f);
                    std::fclose(f);
                    s += ",\"file\":\"" + it.file + "\"";
                }
            }
            return s + "}";
        }));
        std::string out;
        for (auto& j : jobs) out += (out.empty() ? "" : ",") + j.get();
        for (auto& it : items) pool.emplace(it.bytes, it.buffer);
        items.clear();
        return out;
    }
};

// ----------------------------------------------------------------------------------------------------------- the "game"
// A room with pillars and a box moving on its own, an animated HUD and a first-person weapon (the silhouette of
// latewarp_mask_tests.cpp), drawn exactly - no sampling, no noise of its own - by a compute shader: the same pictures every run.
const char kGameShader[] = R"(
cbuffer C : register(b0) {
    uint2 size; uint2 dsize;
    float3 pos; float aspect; float3 R; float znear; float3 U; float t; float3 F; float t_prev;
    float3 ppos; uint frame; float3 pR; uint flags; float3 pU; float pad1; float3 pF; float pad2;
};
RWTexture2D<unorm float4> o_back : register(u0);
RWTexture2D<unorm float4> o_hudless : register(u1);
RWTexture2D<unorm float> o_cover : register(u2);
RWTexture2D<unorm float4> o_ui : register(u3);
RWTexture2D<float4> o_scene : register(u4);
RWTexture2D<float> o_depth : register(u5);
RWTexture2D<float2> o_motion : register(u6);

float h3(int3 p) { uint h = uint(p.x) * 374761393u + uint(p.y) * 668265263u + uint(p.z) * 2147483647u; h = (h ^ (h >> 13)) * 1274126177u; return float((h ^ (h >> 16)) & 0xFFFFu) / 65535.0; }
float vn(float3 p) {
    const int3 i = int3(floor(p)); float3 f = p - floor(p); f = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(lerp(h3(i), h3(i + int3(1,0,0)), f.x), lerp(h3(i + int3(0,1,0)), h3(i + int3(1,1,0)), f.x), f.y),
                lerp(lerp(h3(i + int3(0,0,1)), h3(i + int3(1,0,1)), f.x), lerp(h3(i + int3(0,1,1)), h3(i + int3(1,1,1)), f.x), f.y), f.z);
}
float3 paint(float3 p, float3 tint) {
    const float n = 0.5 * vn(p / 90.0) + 0.3 * vn(p / 31.0) + 0.2 * vn(p / 12.0);
    const float3 cell = floor(p / 160.0);
    const float check = frac(dot(cell, float3(0.5, 0.5, 0.5))) > 0.25 ? 1.0 : 0.72;
    return saturate(tint * (0.25 + 1.1 * n) * check);
}
bool box(float3 o, float3 d, float3 lo, float3 hi, out float tn, out float tf) {
    const float3 inv = 1.0 / (abs(d) < 1e-7 ? 1e-7 : d), a = (lo - o) * inv, b = (hi - o) * inv, mn = min(a, b), mx = max(a, b);
    tn = max(mn.x, max(mn.y, mn.z)); tf = min(mx.x, min(mx.y, mx.z));
    return tf > max(tn, 0.0);
}
float3 mover(float when) { return float3(700.0, 260.0 * sin(when * 1.7), -120.0 + 60.0 * cos(when * 2.3)); }
// The nearest surface along o + d * s: s, its colour, and where the same point was a frame before.
float trace(float3 o, float3 d, out float3 colour, out float3 before) {
    float tn, tf;
    box(o, d, float3(-1600, -1400, -300), float3(1600, 1400, 420), tn, tf);
    float best = tf;
    float3 p = o + d * tf;
    const float3 away = min(abs(p - float3(-1600, -1400, -300)), abs(p - float3(1600, 1400, 420)));
    colour = paint(p, away.z < 0.5 ? float3(0.75, 0.66, 0.5) : away.x < 0.5 ? float3(0.5, 0.66, 0.85) : float3(0.62, 0.8, 0.55));
    before = p;
    static const float3 at[5] = { float3(500, -420, 0), float3(900, 380, 0), float3(260, 210, 0), float3(-500, 300, 0), float3(1200, -100, 0) };
    [loop] for (int i = 0; i < 5; ++i) {
        const float3 half_ = i == 2 ? float3(28, 28, 300) : float3(60, 60, 300);
        if (box(o, d, at[i] - half_, at[i] + half_, tn, tf) && tn > 0 && tn < best) { best = tn; p = o + d * tn; colour = paint(p, float3(0.9, 0.5, 0.42)); before = p; }
    }
    const float3 m = mover(t);
    if (box(o, d, m - 70.0, m + 70.0, tn, tf) && tn > 0 && tn < best) { best = tn; p = o + d * tn; colour = paint(p - m, float3(0.95, 0.9, 0.3)); before = p - m + mover(t_prev); }
    return best;
}
bool weapon_at(float2 p) {  // (latewarp_mask_tests.cpp inside_weapon_point)
    const float bx = p.x - 0.68, by = p.y - 0.72, rx = bx * 0.898794 + by * 0.438371, ry = -bx * 0.438371 + by * 0.898794;
    const bool barrel = rx >= -0.22 && rx <= 0.24 && ry >= -0.045 && ry <= 0.055;
    const bool grip = p.x >= 0.64 && p.x <= 0.90 && p.y >= 0.72 && p.y <= 0.99;
    const bool hand = p.x >= 0.56 && p.x <= 0.72 && p.y >= 0.80 && p.y <= 0.98 && (p.y - 0.80) >= 0.45 * (0.64 - p.x);
    if (flags & 4u) {  // aiming: a sight's ring round the centre with a mount under it - and a stray gap of its own beside it
        const float2 e = (p - 0.5) * float2(aspect, 1.0);
        const float r = length(e);
        if ((r > 0.13 && r < 0.17) || (abs(e.x) < 0.05 && e.y > 0.15 && e.y < 0.5)) return true;
        if (max(abs(e.x), abs(e.y)) < 0.21 && max(abs(e.x), abs(e.y)) > 0.19) return true;
    }
    const float ox = (p.x - 0.67) * (16.0 / 9.0), oy = p.y - 0.57, o2 = ox * ox + oy * oy;
    return barrel || grip || hand || (o2 <= 0.068 * 0.068 && o2 >= 0.038 * 0.038) || (p.x >= 0.65 && p.x <= 0.69 && p.y >= 0.62 && p.y <= 0.69);
}
float cover_at(uint2 px, uint2 sz) {
    if (!(flags & 1u)) return 0.0;
    static const float2 o[8] = { float2(0.0625,0.1875), float2(0.3125,0.0625), float2(0.5625,0.3125), float2(0.8125,0.1875),
                                 float2(0.1875,0.5625), float2(0.4375,0.8125), float2(0.6875,0.6875), float2(0.9375,0.9375) };
    uint n = 0;
    [unroll] for (int i = 0; i < 8; ++i) n += weapon_at((float2(px) + o[i]) / float2(sz)) ? 1u : 0u;
    return float(n) / 8.0;
}
float4 hud_at(uint2 px) {  // straight alpha
    if (flags & 2u) return 0.0;
    const float2 p = (float2(px) + 0.5) / float2(size);
    const int2 g = int2(px / max(1u, size.y / 240u));
    float4 c = 0.0;
    if (p.x > 0.74 && p.x < 0.92 && p.y > 0.06 && p.y < 0.20) c = float4(0.1, 0.3, 0.45, 0.5);
    const bool text1 = p.x > 0.04 && p.x < 0.20 && p.y > 0.05 && p.y < 0.14, text2 = p.x > 0.78 && p.x < 0.94 && p.y > 0.86 && p.y < 0.94;
    if ((text1 || text2) && h3(int3(g / 2, text2 ? int(frame / 8u) : 7)) > 0.45) c = float4(0.98, 0.92, 0.75, 1.0);
    if (p.x > 0.04 && p.x < 0.24 && p.y > 0.88 && p.y < 0.92) c = p.x < 0.10 + 0.0015 * float(frame % 60u) ? float4(0.9, 0.2, 0.12, 1.0) : float4(0.05, 0.05, 0.05, 0.75);
    const int2 k = abs(int2(px) - int2(size / 2u)); const int u = int(size.y / 360u);
    if ((k.x < u && k.y > 3 * u && k.y < 9 * u) || (k.y < u && k.x > 3 * u && k.x < 9 * u)) c = float4(0.2, 1.0, 0.3, 1.0);
    return c;
}
float3 ray(uint2 px, uint2 sz) {
    const float2 n = (float2(px) + 0.5) / float2(sz) * float2(2, -2) + float2(-1, 1);
    return F + R * (n.x * aspect) + U * n.y;
}
[numthreads(8, 8, 1)] void picture(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    float3 c, b;
    trace(pos, ray(id.xy, size), c, b);
    const float a = cover_at(id.xy, size);
    const float2 q = (float2(id.xy) + 0.5) / float2(size);
    c = lerp(c, float3(0.16, 0.2, 0.17) + 0.35 * vn(float3(q * float2(aspect, 1.0) * 70.0, 3.0)), a);
    o_scene[id.xy] = float4(c * 0.92 + 0.015, 1.0);
    o_hudless[id.xy] = float4(c, 1.0);
    o_cover[id.xy] = a;
    const float4 h = hud_at(id.xy);
    o_ui[id.xy] = h;
    o_back[id.xy] = float4(lerp(c, h.rgb, h.a), 1.0);
}
[numthreads(8, 8, 1)] void surfaces(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= dsize)) return;
    if (cover_at(id.xy, dsize) >= 0.5) { o_depth[id.xy] = 0.5; o_motion[id.xy] = 0.0; return; }
    float3 c, before;
    const float s = trace(pos, ray(id.xy, dsize), c, before);  // (F's part of the ray is 1: s is the view depth)
    o_depth[id.xy] = znear / s;
    const float3 v = before - ppos;
    const float z = dot(v, pF);
    const float2 n = float2(dot(v, pR) / (z * aspect), dot(v, pU) / z);
    const float2 prev = (n * float2(1, -1) + 1.0) * 0.5 * float2(dsize);
    o_motion[id.xy] = z > 1.0 ? prev - (float2(id.xy) + 0.5) : 0.0;  // render pixels, towards the previous frame
}
)";

constexpr double kDeg = 3.14159265358979323846 / 180.0;
constexpr float kNear = 10.0f;
const Vec3 kUp{0, 0, 1};

struct View { double yaw = 0, pitch = 0; Vec3 pos; double t = 0; };
CameraBasis basis_of(const View& v) {
    CameraBasis b = apply_rotation({{0, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 0}}, kUp, v.yaw * kDeg, v.pitch * kDeg, {0, 0, 0});
    b.pos = v.pos;
    return b;
}
// The walk every scenario takes: a slow sweep left and right with some pitch, strafing.
View walk(double n) {
    return {9.0 * std::sin(n * 0.11), 3.0 * std::sin(n * 0.17 + 0.6), {-600.0 + 5.0 * n, 60.0 * std::sin(n * 0.09), 20.0}, n / 40.0};
}

struct GpuGame {
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    std::uint64_t fence_value = 0;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> picture, surfaces;

    bool init() {
        ComPtr<IDXGIFactory6> factory;
        if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) return false;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
            DXGI_ADAPTER_DESC1 d{};
            adapter->GetDesc1(&d);
            if (d.VendorId == 0x10DE) break;
            adapter.Reset();
        }
        if (!adapter || FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) return false;
        D3D12_COMMAND_QUEUE_DESC qd{}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) || FAILED(device->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(&alloc))) ||
            FAILED(device->CreateCommandList(0, qd.Type, alloc.Get(), nullptr, IID_PPV_ARGS(&list))) ||
            FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return false;
        list->Close();
        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 7, 0, 0, 0};
        D3D12_ROOT_PARAMETER p[2]{};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[0].Constants = {0, 0, 36};
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[1].DescriptorTable = {1, &range};
        const D3D12_ROOT_SIGNATURE_DESC rd{2, p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ComPtr<ID3DBlob> blob, err;
        if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err)) ||
            FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)))) return false;
        for (int i = 0; i < 2; ++i) {
            ComPtr<ID3DBlob> code;
            err.Reset();
            if (FAILED(D3DCompile(kGameShader, sizeof(kGameShader) - 1, "game", nullptr, nullptr, i ? "surfaces" : "picture", "cs_5_1", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
                std::printf("game shader: %s\n", err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
                return false;
            }
            D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
            cd.pRootSignature = root.Get();
            cd.CS = {code->GetBufferPointer(), code->GetBufferSize()};
            if (FAILED(device->CreateComputePipelineState(&cd, IID_PPV_ARGS(i ? &surfaces : &picture)))) return false;
        }
        return true;
    }
    void run() {
        list->Close();
        ID3D12CommandList* l[] = {list.Get()};
        queue->ExecuteCommandLists(1, l);
    }
    void wait() {
        queue->Signal(fence.Get(), ++fence_value);
        while (fence->GetCompletedValue() < fence_value) Sleep(0);
    }
};

// What the game gives with a frame.
struct Gives {
    bool motion = true, hudless = false, cover = false, ui_tag = false, ui_layer = false, scene = false;
    bool estimated = false, weapon = true, no_hud = false, cut = false, sight = false;
    std::uint32_t probe = 0;  // HUD learning's candidate (0: none)
    bool probe_use = false;
    bool generate = false;    // the game calls its own frame generation
};

struct Screen { std::uint32_t w, h, dw, dh; DXGI_FORMAT fmt; std::uint32_t space; };
Screen screen(std::uint32_t w, std::uint32_t h, double part = 2.0 / 3.0) {
    return {w, h, std::uint32_t(w * part), std::uint32_t(h * part), DXGI_FORMAT_R8G8B8A8_UNORM, 0};
}

struct GameTextures {
    enum { kBack, kNoHud, kCoverT, kUiT, kSceneT, kDepthT, kMotionT, kN };
    ComPtr<ID3D12Resource> tex[kN];
    ComPtr<ID3D12DescriptorHeap> heap;
    Screen s{};
    void create(GpuGame& g, const Screen& to) {
        s = to;
        const DXGI_FORMAT f[kN] = {s.fmt, s.fmt, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R16G16_FLOAT};
        D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kN, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        g.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(heap.ReleaseAndGetAddressOf()));
        const UINT step = g.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        for (int i = 0; i < kN; ++i) {
            D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC d{}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            d.Width = i >= kDepthT ? s.dw : s.w; d.Height = i >= kDepthT ? s.dh : s.h;
            d.DepthOrArraySize = 1; d.MipLevels = 1; d.Format = f[i]; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            EXPECT(SUCCEEDED(g.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(tex[i].ReleaseAndGetAddressOf()))), "game texture %d", i);
            auto h = heap->GetCPUDescriptorHandleForHeapStart();
            h.ptr += SIZE_T(i) * step;
            g.device->CreateUnorderedAccessView(tex[i].Get(), nullptr, nullptr, h);
        }
    }
};

struct Producing {  // the game with the add-on's producer in it
    GpuGame& g;
    Producer producer;
    GameTextures tex;
    HWND window = nullptr;
    std::uint64_t frame_id = 100;

    Producing(GpuGame& game, const Screen& s) : g(game) {
        window = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, L"FwParity", L"FrameWarp parity", WS_POPUP, 0, 0, int(s.w), int(s.h), nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        EXPECT(window && producer.attach(g.device.Get()), "window and producer");
        choose_nvidia(0, producer.shared()->settings);
        report_latewarp(0, producer.shared()->presenter);  // main:3890 - with it the add-on leaves generated images (Producer::generation_wanted)
        resize(s);
    }
    ~Producing() { g.wait(); if (window) DestroyWindow(window); }
    Shared& sh() { return *producer.shared(); }
    void resize(const Screen& s) {
        g.wait();
        tex.create(g, s);
        producer.set_swapchain(window, s.w, s.h, s.fmt, s.space);
    }

    // Renders and publishes one frame seen from `now` (the frame before from `before`); its id, 0 when nothing was published.
    std::uint64_t frame(const View& now, const View& before, const Gives& gives) {
        const Screen& s = tex.s;
        const std::uint64_t id = ++frame_id;
        const CameraBasis c = basis_of(now), p = basis_of(before);
        const float aspect = float(s.w) / float(s.h);
        struct { std::uint32_t size[4]; float v[32]; } k{{s.w, s.h, s.dw, s.dh}, {}};
        auto put = [&](int row, const Vec3& a, float w) { k.v[row * 4] = float(a.x); k.v[row * 4 + 1] = float(a.y); k.v[row * 4 + 2] = float(a.z); k.v[row * 4 + 3] = w; };
        auto bits = [](std::uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; };
        put(0, c.pos, aspect); put(1, c.right, kNear); put(2, c.up, float(now.t)); put(3, c.fwd, float(before.t));
        put(4, p.pos, bits(std::uint32_t(id - 100))); put(5, p.right, bits((gives.weapon ? 1u : 0u) | (gives.no_hud ? 2u : 0u) | (gives.sight ? 4u : 0u))); put(6, p.up, 0); put(7, p.fwd, 0);

        g.alloc->Reset();
        g.list->Reset(g.alloc.Get(), nullptr);
        D3D12_RESOURCE_BARRIER b[GameTextures::kN]{};
        for (int i = 0; i < GameTextures::kN; ++i) {
            b[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b[i].Transition = {tex.tex[i].Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        }
        g.list->ResourceBarrier(GameTextures::kN, b);
        ID3D12DescriptorHeap* heaps[] = {tex.heap.Get()};
        g.list->SetDescriptorHeaps(1, heaps);
        g.list->SetComputeRootSignature(g.root.Get());
        g.list->SetComputeRoot32BitConstants(0, 36, &k, 0);
        g.list->SetComputeRootDescriptorTable(1, tex.heap->GetGPUDescriptorHandleForHeapStart());
        g.list->SetPipelineState(g.picture.Get());
        g.list->Dispatch((s.w + 7) / 8, (s.h + 7) / 8, 1);
        g.list->SetPipelineState(g.surfaces.Get());
        g.list->Dispatch((s.dw + 7) / 8, (s.dh + 7) / 8, 1);
        for (auto& x : b) std::swap(x.Transition.StateBefore, x.Transition.StateAfter);
        g.list->ResourceBarrier(GameTextures::kN, b);

        Camera cam{};
        cam.depth_inverted = 1; cam.valid = 1; cam.reset = gives.cut ? 1 : 0;
        cam.mvec_scale[0] = cam.mvec_scale[1] = 1.0f; cam.near_plane = kNear;
        if (gives.estimated) {
            cam.estimated = 1;
            if (!gives.motion) { cam.mvec_scale[0] = float(s.dw); cam.mvec_scale[1] = float(s.dh); }  // (reshade_feed.cpp:372)
        }
        else {
            const Mat4 proj{1.0f / aspect, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, kNear, 0};
            const Mat4 back = clip_source_to_target(proj, view_matrix(c, c.pos), view_matrix(p, c.pos));
            std::memcpy(cam.view_to_clip, proj.data(), 64);
            std::memcpy(cam.clip_to_prev_clip, back.data(), 64);
            auto v3 = [](float* f, const Vec3& v) { f[0] = float(v.x); f[1] = float(v.y); f[2] = float(v.z); };
            v3(cam.pos, c.pos); v3(cam.right, c.right); v3(cam.up, c.up); v3(cam.fwd, c.fwd);
            cam.fov = 1.5707964f; cam.aspect = aspect;
        }
        producer.on_constants(id, cam);
        ID3D12GraphicsCommandList* l = g.list.Get();
        const auto common = D3D12_RESOURCE_STATE_COMMON;
        producer.on_tag(id, kDepth, tex.tex[GameTextures::kDepthT].Get(), common, 0, 0, s.dw, s.dh, l);
        if (gives.motion) producer.on_tag(id, kMotion, tex.tex[GameTextures::kMotionT].Get(), common, 0, 0, s.dw, s.dh, l);
        if (gives.hudless) producer.on_tag(id, kHudless, tex.tex[GameTextures::kNoHud].Get(), common, 0, 0, s.w, s.h, l);
        if (gives.ui_tag) producer.on_tag(id, kUi, tex.tex[GameTextures::kUiT].Get(), common, 0, 0, s.w, s.h, l);
        if (gives.scene) producer.on_tag(id, kScene, tex.tex[GameTextures::kSceneT].Get(), common, 0, 0, s.w, s.h, l);
        if (gives.cover) producer.on_tag(id, kViewmodel, tex.tex[GameTextures::kCoverT].Get(), common, 0, 0, s.w, s.h, l);
        if (gives.ui_layer) producer.on_ui_layer(tex.tex[GameTextures::kUiT].Get(), common, l);
        if (gives.probe) producer.on_hud_probe(tex.tex[GameTextures::kNoHud].Get(), common, l, gives.probe, false, gives.probe_use);
        if (gives.generate) {  // (2x: one image a frame - the frame's own picture stands in for it)
            InterlockedIncrement(&sh().generation_calls);
            producer.on_generated(id, 1, 1, tex.tex[GameTextures::kBack].Get(), common, tex.tex[GameTextures::kBack].Get(), common, l);
        }
        const auto token = producer.begin_present(tex.tex[GameTextures::kBack].Get(), l);
        g.run();
        if (token) producer.finish_present(g.queue.Get(), token);
        g.wait();
        for (auto& m : sh().slots)
            if (m.state == kReady && m.frame_id == id) {
                if (gives.cover) { m.fp_depth[0] = 0.4f; m.fp_depth[1] = 0.6f; }  // (a game adapter's first-person depth slice)
                return id;
            }
        return 0;
    }
};

// ------------------------------------------------------------------------------------------------------ the presenter
// The scale of the game's motion vectors, learned from the fits (main:833 MotionVectorScale, for vectors in render pixels alone).
struct Scale {
    bool valid = false, unit = false;  // unit: XPAR's own vectors, uv as they are (main:2126)
    int agree = 0;
    void add(const MotionFit& f, double w, double h) {
        if (valid || f.samples < 1000 || (f.cc[0] + f.cc[1]) / f.samples < 1e-8 || f.gg[0] <= 0 || f.gg[1] <= 0 || f.cc[0] <= 0 || f.cc[1] <= 0) return;
        const double px = f.gc[0] / f.gg[0] * w, py = f.gc[1] / f.gg[1] * h;
        agree = std::fabs(px - 1) < 0.03 && std::fabs(py - 1) < 0.03 ? agree + 1 : 0;
        if (agree >= 3) valid = true;
    }
    float of(double size) const { return !valid ? 0.0f : unit ? 1.0f : float(1.0 / size); }
};

struct Pose { double yaw = 0, pitch = 0, side = 0, ahead = 0; };

class Presenter {
public:
    Presenter(Producing& game, std::string scenario, bool paced = true) : game_(game), scenario_(std::move(scenario)), paced_(paced) {
        Shared& sh = game_.sh();
        const Screen& s = game_.tex.s;
        SetEnvironmentVariableA("FW_PARITY_SCENE", scenario_.c_str());  // (for temporary instrumentation: which scenario runs)
        std::string error;
        const bool ok = renderer_.init(sh.adapter, game_.window, s.w, s.h, static_cast<DXGI_FORMAT>(sh.backbuffer_format), sh.color_space, error);  // main:1119
        EXPECT(ok, "%s: renderer.init: %s", scenario_.c_str(), error.c_str());
        EXPECT(renderer_.shader_report().find(" 0 from the cache, 0 compiled") != std::string::npos, "every shader built in: %s", renderer_.shader_report().c_str());
        opt_set_camera_scenery(renderer_, true);   // main:1207
        opt_set_log_stamps(renderer_, false);      // main:3734 (diagnostics off)
        // main:1258-1330: the runtime checked on disk, then loaded
        expect_.expected_dll = fs::absolute(g_opt.latewarp_dir) / L"nvngx_latewarp.dll";
        expect_.expected_sha256 = kLatewarp310_7Sha256;
        expect_.min_major = 310; expect_.min_minor = 7;
        // (one NGX session for the whole run - its start takes 5 s; each scenario has a Latewarp feature of its own)
        EXPECT(!g_ngx_device || g_ngx_device == renderer_.device(), "%s: another device than NGX was started with", scenario_.c_str());
        g_ngx_device = renderer_.device();
        alive_ = ok && latewarp_.initialize(renderer_.device(), g_opt.latewarp_dir, g_opt.out / L"ngx");
        EXPECT(alive_, "%s: latewarp: %s", scenario_.c_str(), latewarp_.status().c_str());
        event("begin", format("\"w\":%u,\"h\":%u,\"dw\":%u,\"dh\":%u,\"format\":%d", s.w, s.h, s.dw, s.dh, int(s.fmt)));
    }
    ~Presenter() {  // main:4064-4070
        renderer_.wait_idle();
        event("end", format("\"unallocated\":%.0f,\"allocators_replaced\":%.0f,\"removed\":%d", get_intakes_unallocated(renderer_), get_allocators_replaced(renderer_),
                            int(renderer_.device_removed_reason())));
        latewarp_.release_feature();
    }

    // One turn of the loop with a new game frame ready (0: none) shown at `pose` from its own camera.
    void frame(std::uint64_t id, const Pose& pose, bool keep = false) {
        if (!alive_) return;
        session();
        if (paced_ && id) take_in_paced(id);   // main:2749-2774
        refresh(pose, paced_ ? 0 : id, keep);
    }
    void again(const Pose& pose, bool keep = false) { frame(0, pose, keep); }
    // main:2977-3030: the game's frame generation on in NVIDIA mode - nothing taken in, nothing shown, the frames passed over.
    void step_aside() {
        aside_ = true;
        source_frame_ = std::uint64_t(game_.sh().latest_ready_frame);
        event("aside", "\"has_frames\":false");
    }
    void back() { if (aside_) { aside_ = false; renderer_.set_frame_latency(1); } }  // main:3036-3045
    // The game's own picture, not warped (what is shown where there is no warp).
    void unwarped() {
        renderer_.begin_frame();
        arm_presented();
        renderer_.finish_frame(false, 0, paced_);
        renderer_.wait_idle();
        event("unwarped", presented());
    }
    bool viewmodel = false, hud_learn = false;
    bool follow_share = true, hold_characters = false;  // (settings at their defaults; hold_characters runs where follow_share is off)

private:
    void event(const char* kind, const std::string& body) {
        std::fprintf(g_results, "{\"scenario\":\"%s\",\"n\":%d,\"kind\":\"%s\",%s}\n", scenario_.c_str(), n_++, kind, body.c_str());
    }
    void session() {
        Shared& sh = game_.sh();
        if (!renderer_.session_open(sh.session)) {  // main:2850
            std::string error;
            EXPECT(renderer_.open_session(sh.producer_pid, sh.session, error), "open_session: %s", error.c_str());
        }
        if (sh.backbuffer_width != renderer_.width() || sh.backbuffer_height != renderer_.height())
            renderer_.resize(sh.backbuffer_width, sh.backbuffer_height);  // main:2858
        renderer_.set_output(static_cast<DXGI_FORMAT>(sh.backbuffer_format), sh.color_space);  // main:2861
        renderer_.set_frame_latency(paced_ ? 2 : 1);  // main:2696
    }
    void take_in_paced(std::uint64_t id) {
        renderer_.begin_intake();
        opt_set_intake_piece(renderer_, 0);
        const bool taken = take_in_start(id);
        if (taken && sampled_) {
            renderer_.submit_work();
            const std::uint64_t fence = renderer_.intake_submitted();
            renderer_.wait_for_intake(fence);
            renderer_.begin_intake();
            opt_set_intake_piece(renderer_, 1);
            const bool valid = take_in_finish();
            renderer_.submit_work(true);
            if (valid) opt_mark_intake_complete(renderer_);
        } else {
            const bool valid = taken && take_in_finish();
            renderer_.submit_work();
            if (valid) opt_mark_intake_complete(renderer_);
        }
        renderer_.wait_idle();  // (here only: the results read back frames later come at the same frame every run)
    }
    bool take_in_start(std::uint64_t id) {  // main:1666-1706
        Shared& sh = game_.sh();
        const Settings& st = sh.settings;
        slot_ = -1;
        for (int i = 0; i < kSlots; ++i) if (sh.slots[i].state == kReady && sh.slots[i].frame_id == id) slot_ = i;
        if (slot_ < 0 || InterlockedCompareExchange(&sh.slots[slot_].state, kReading, kReady) != kReady) { EXPECT(false, "%s: frame %llu not published", scenario_.c_str(), static_cast<unsigned long long>(id)); return false; }
        const SlotMeta& m = sh.slots[slot_];
        const bool hud_from_output = st.hud_from_scene == 1 && m.tex[kScene].valid;
        renderer_.set_keep_previous_colour((st.no_warp_mask != 0 && !game_has_hud_layers_ && !hud_from_output) || (st.hold_reticles != 0 && st.keep_attached != 0));
        opt_set_ui_from_hudless(renderer_, st.use_ui_tags != 0);
        opt_set_mem_resolution(renderer_, 2u);
        renderer_.set_viewmodel(viewmodel, 0);  // EDIT (main:1683; the view is a debug picture of XPAR's own warp)
        opt_set_frames_consecutive(renderer_, m.frame_id == taken_before_ + 1);
        taken_before_ = m.frame_id;
        sampled_ = false;
        const bool wants_samples = m.camera.estimated != 0;
        s_ = renderer_.ingest(sh, slot_, [&](const IngestedSource& early) {
            if (wants_samples && early.has_depth && early.has_motion) sampled_ = renderer_.record_motion_samples(early, 80, 45);
        });
        return true;
    }
    bool take_in_finish() {  // main:1721-2458
        Shared& sh = game_.sh();
        const Settings& st = sh.settings;
        const SlotMeta& m = sh.slots[slot_];
        const IngestedSource s = s_;
        const bool sampled = sampled_ && renderer_.read_motion_samples(raw_);
        std::string note = format("\"valid\":%d,\"hudless\":%d,\"ui\":%d,\"depth\":%d,\"scene\":%d,\"ui_from_hudless\":%d,\"derived\":%d,\"motion\":%d,\"estimated\":%d,\"viewmodel\":%d,\"learned\":%u,\"probe\":%u",
                                  s.valid, s.has_hudless, s.has_ui, s.has_depth, s.has_scene, s.ui_from_hudless, s.scene_derived, s.has_motion, s.motion_estimated, s.has_viewmodel,
                                  s.hud_learned, s.hud_candidate);
        note += format(",\"generated\":%u", m.generated);
        if (!s.valid) { event("intake", note); return false; }
        Camera cam = m.camera;
        if (have_kind_ && ((cam.estimated != 0) != was_estimated_ || s.motion_estimated != was_own_motion_)) {  // main:1821-1836
            estimator_.reset();
            scale_ = Scale{};
            renderer_.reset_hud_detection();
            if (!s.motion_estimated) opt_release_own_motion(renderer_);
            note += ",\"source_switched\":true";
        }
        have_kind_ = true; was_estimated_ = cam.estimated != 0; was_own_motion_ = s.motion_estimated;
        if (cam.estimated && s.has_depth && s.has_motion && sampled) {  // main:1858-2016
            constexpr std::uint32_t gw = 80, gh = 45;
            const double rw = s.depth_rect.w, rh = s.depth_rect.h;
            std::vector<MotionSample> samples;
            for (std::uint32_t y = 0; y < gh; ++y)
                for (std::uint32_t x = 0; x < gw; ++x) {
                    const float* v = &raw_[(y * gw + x) * 4];
                    MotionSample p{};
                    p.x = float(std::floor((x + 0.5) * rw / gw) + 0.5); p.y = float(std::floor((y + 0.5) * rh / gh) + 0.5);
                    p.mx = v[0] * m.camera.mvec_scale[0]; p.my = v[1] * m.camera.mvec_scale[1];
                    p.depth = m.camera.depth_inverted ? v[2] : 1.0f - v[2];
                    p.valid = v[3] > 0.5f && std::isfinite(p.mx) && std::isfinite(p.my) && std::fabs(p.mx) < 1e4f ? 1.0f : 0.0f;
                    samples.push_back(p);
                }
            cam = estimator_.update(samples, rw, rh, m.camera, s.motion_estimated, sh.motion_found != 0);
            const double e[3] = {estimator_.last_residual(), estimator_.vertical_fov(), double(estimator_.last_rejected())};
            note += format(",\"samples\":\"%016llx\",\"estimate\":", static_cast<unsigned long long>(hash_bytes(reinterpret_cast<const std::uint8_t*>(raw_.data()), raw_.size() * 4))) + hex(e, 3);
        }
        if (s.motion_estimated) { scale_.valid = true; scale_.unit = true; }  // main:2126-2132
        note += ",\"camera\":" + hex(cam.view_to_clip, 16) + ",\"reprojection\":" + hex(cam.clip_to_prev_clip, 16);
        const float sx = scale_.of(s.depth_rect.w), sy = scale_.of(s.depth_rect.h);
        const bool inverted = cam.depth_inverted != 0;

        game_has_hud_layers_ = s.has_hudless && s.has_ui && st.use_ui_tags;                                  // main:2181
        const bool skip_generic = game_has_hud_layers_;                                                      // main:2184 (hybrid eligible, no frame generation)
        const bool hud_mask = st.no_warp_mask && !game_has_hud_layers_ && s.has_depth;                       // main:2187
        const bool attached_mask = !skip_generic && st.keep_attached && s.has_depth && s.has_motion;         // main:2194
        const bool mask = hud_mask || attached_mask;
        const bool fit_only = skip_generic && module_logged_ && !mask;                                       // main:2199
        opt_set_motion_reference(renderer_, false);
        opt_set_rig_check(renderer_, true);
        renderer_.analyze_motion(s, cam.clip_to_prev_clip, sx, sy, scale_.valid, inverted, st.near_camera_rule != 0, st.turn_rule != 0, m.frame_id, 0.0f, fit_only);  // EDIT (main:2221)
        renderer_.score_hud_probe(s, cam.clip_to_prev_clip, cam.reset != 0);                                 // main:2266
        const bool sharing = follow_share && attached_mask;                                                  // main:2276-2307
        if (sharing) {
            if (!was_sharing_) renderer_.reset_share();
            opt_set_share_whole(renderer_, true);
            const float px = cam.view_to_clip[0], py = cam.view_to_clip[5];
            opt_set_projection_changed(renderer_, prev_px_ != 0.0f && (std::fabs(px - prev_px_) > 1e-5f * std::fabs(prev_px_) || std::fabs(py - prev_py_) > 1e-5f * std::fabs(prev_py_)));
            prev_px_ = px; prev_py_ = py;
            renderer_.follow_share(s, cam.clip_to_prev_clip, scale_.valid, inverted, false, st.share_from_input ? 1 : 0);  // EDIT
        }
        was_sharing_ = sharing;
        const bool holding = !sharing && hold_characters && attached_mask && scale_.valid;                   // main:2317-2323
        if (holding) {
            if (!was_holding_) renderer_.reset_still();
            renderer_.hold_characters(s, cam.clip_to_prev_clip, cam.view_to_clip, scale_.valid, inverted);
        }
        was_holding_ = holding;
        opt_intake_break(renderer_, 2);                                                                      // main:2340
        if (mask) {                                                                                          // main:2341-2351
            IngestedSource for_mask = s;
            if (!st.hud_from_scene) for_mask.has_scene = false;
            if (!st.game_hud_layers) renderer_.reset_layer_trust();
            renderer_.build_no_warp_mask(for_mask, cam.clip_to_prev_clip, hud_mask, s.has_motion && scale_.valid, attached_mask, inverted, st.hud_from_scene == 2,
                                         false /* fill: own warp */, 0 /* stretch: own warp */, st.hold_reticles != 0, follow_share);  // EDIT
            sh.presenter.layer_trust = std::uint32_t(std::max(0.0, get_layer_trust(renderer_)));             // main:2407
        }
        note += format(",\"mask\":%d,\"hud_mask\":%d,\"fit_only\":%d,\"scale\":%d,\"character\":%.0f,\"trust\":%.0f,\"pick\":%.0f,\"fail\":%.0f,\"stalled\":%.0f,\"fits\":%.0f,\"linear\":%.0f",
                       mask, hud_mask, fit_only, scale_.valid, get_character_source(renderer_), get_layer_trust(renderer_), get_hud_learn_pick(renderer_),
                       get_hud_learn_fail(renderer_), get_learning_stalled(renderer_), get_layer_fits(renderer_), get_blend_linear(renderer_));
        event("intake", note);
        // main:2458, commit_incoming
        source_ = s; camera_ = cam; masked_ = mask; first_eval_ = true; source_frame_ = m.frame_id;
        return true;
    }
    void refresh(const Pose& pose, std::uint64_t id, bool keep) {  // main:3048-3523
        auto* list = renderer_.begin_frame();
        if (id && take_in_start(id)) {  // (not paced: taken in on the refresh's own list)
            if (sampled_) { renderer_.flush_and_wait(); }
            take_in_finish();
        }
        Shared& sh = game_.sh();
        const Settings& st = sh.settings;
        std::string note;
        bool warped = false;
        const std::string stem = format("%s_%03d", scenario_.c_str(), n_);
        if (source_.valid && st.enabled) {
            const CameraBasis from = basis(camera_);
            CameraBasis to = apply_rotation(from, kUp, pose.yaw * kDeg, pose.pitch * kDeg, from.pos);
            to.pos = to.pos + to.right * pose.side + to.fwd * pose.ahead;
            Mat4 projection;
            std::memcpy(projection.data(), camera_.view_to_clip, sizeof(projection));
            LatewarpInputs in = renderer_.latewarp_inputs(source_, st.use_ui_tags != 0, true);  // EDIT (main:3264)
            in.depth_inverted = camera_.depth_inverted != 0;
            if (masked_) { in.no_warp_mask = renderer_.no_warp_mask(); in.mask_rect = source_.color_rect; }
            const double z = view_z_sign(camera_.view_to_clip);
            NvidiaFramePrepInput np{};  // main:3427-3449 (what is not set here is off in NVIDIA mode, as the struct has it)
            np.opt_in = true;
            np.latewarp_ready = latewarp_.ready();
            np.trusted_hud_layers = source_.has_hudless && source_.has_ui && st.use_ui_tags != 0;
            np.viewmodel_enabled = viewmodel;
            np.source_masked = masked_;
            np.source_ui_from_hudless = source_.ui_from_hudless;
            np.module_verified = module_ok_;
            np.exact_viewmodel_mask = renderer_.viewmodel_cover_mask(source_);
            np.standard_no_warp_mask = masked_ ? renderer_.no_warp_mask() : nullptr;
            np.color_rect = source_.color_rect;
            const NvidiaFramePrepResult prep = prepare_nvidia_frame(in, np, log_state_);
            NvidiaSubmitInput si{};  // main:3456-3469
            si.list = list; si.inputs = &in; si.first_eval = first_eval_;
            si.target_view = view_matrix(to, from.pos, z); si.source_view = view_matrix(from, from.pos, z); si.projection = projection;
            si.verify_module = true; si.module_logged = module_logged_; si.module_expect = &expect_;
            const fs::path none;
            si.presenter_dir = &none;
            // (submit_nvidia_frame with the evaluation wrapped: exactly what it is called with is recorded, and what it wrote)
            const NvidiaSubmitResult sub = submit_nvidia_frame_with(si,
                [&](ID3D12GraphicsCommandList* l, const LatewarpInputs& x, bool first, const Mat4& target, const Mat4& src, const Mat4& proj) {
                    record_inputs(l, x, stem);
                    auto rect = [](const Rect2& r) { return format("[%u,%u,%u,%u]", r.x, r.y, r.w, r.h); };
                    note = format("\"first\":%d,\"mode\":%d,\"vm_used\":%d,\"inverted\":%d,\"premul\":%d,\"hudless_is_back\":%d,", first, int(prep.decision.mask_mode), prep.hybrid_vm_used,
                                  x.depth_inverted, x.ui_premultiplied, x.hudless == x.backbuffer) +
                           "\"color_rect\":" + rect(x.color_rect) + ",\"depth_rect\":" + rect(x.depth_rect) + ",\"mask_rect\":" + (x.no_warp_mask ? rect(x.mask_rect) : "null") +
                           ",\"target\":" + hex(target.data(), 16) + ",\"source\":" + hex(src.data(), 16) + ",\"projection\":" + hex(proj.data(), 16);
                    const bool ok = latewarp_.evaluate(l, x, first, target, src, proj);
                    if (ok) out_.add(renderer_.device(), l, "out", x.output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, keep ? stem + "_out.raw" : "");
                    return ok;
                },
                [] { return Latewarp12::inspect_loaded_module(); });
            warped = sub.warped;
            module_logged_ = sub.module_logged;
            if (sub.module_rejected) module_ok_ = false;
            EXPECT(warped, "%s: not warped: %s %s", stem.c_str(), latewarp_.status().c_str(), sub.reject_reason.c_str());
            if (warped) first_eval_ = false;
        }
        opt_set_fps_counter(renderer_, 2u, 57u, 119u, 1u);                       // main:3500 (its numbers fixed here)
        opt_set_latency_rows(renderer_, false, true, 17.5f, false, 0.0f);
        opt_set_generated_row(renderer_, false, false, 0.0f);
        arm_presented();
        renderer_.finish_frame(warped, 0, paced_);                               // main:3523
        renderer_.wait_idle();
        const std::string in = in_.finish(), out = out_.finish();
        // (slots back to the game once the GPU is past them: main:2950)
        for (auto& slot : sh.slots) InterlockedCompareExchange(&slot.state, kFree, kReading);
        note += (note.empty() ? "" : ",") + format("\"warped\":%d,\"in\":{", warped) + in + "},\"result\":{" + out + "}," + presented();
        MotionFit fit;                                                           // main:3822 -> 2475
        if (renderer_.take_motion_fit(fit)) {
            if (!source_.motion_estimated) scale_.add(fit, source_.depth_rect.w, source_.depth_rect.h);
            const double f[8] = {fit.gc[0], fit.gc[1], fit.gg[0], fit.gg[1], fit.cc[0], fit.cc[1], fit.samples, fit.moving};
            note += format(",\"fit_of\":%llu,\"fit\":", static_cast<unsigned long long>(fit.frame)) + hex(f, 8);
        }
        const HudStats hs = renderer_.take_hud_stats();                          // main:2362
        if (hs.frames || hs.scene_frames) {
            const double h[5] = {hs.evidence_sum, hs.changed_sum, hs.share_sum, hs.scene_share_sum, double(hs.scene_frames)};
            note += format(",\"hud\":[%d,%d,%d,%d],\"hud_sums\":", hs.frames, hs.learned, hs.too_little, hs.guarded) + hex(h, 5);
        }
        event("eval", note);
    }
    static CameraBasis basis(const Camera& c) {  // main:927 to_basis
        auto v = [](const float* f) { return Vec3{f[0], f[1], f[2]}; };
        return {v(c.pos), normalize(v(c.right)), normalize(v(c.up)), normalize(v(c.fwd))};
    }
    void record_inputs(ID3D12GraphicsCommandList* l, const LatewarpInputs& x, const std::string& stem) {
        auto add = [&](const char* name, ID3D12Resource* r) {
            if (r) in_.add(renderer_.device(), l, name, r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, g_opt.dump.count(name) ? stem + "_" + name + ".raw" : "");
        };
        add("colour", x.backbuffer);
        if (x.hudless != x.backbuffer) add("hudless", x.hudless);
        add("ui", x.ui); add("depth", x.depth); add("motion", x.motion); add("mask", x.no_warp_mask);
    }
    // The picture as it goes to the screen (Renderer::set_bench_copy, development): the final pass and the frame counter too.
    void arm_presented() {
        ID3D12Device* d = renderer_.device();
        if (!bench_fence_) {
            d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&bench_fence_));
            D3D12_COMMAND_QUEUE_DESC q{}; q.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            d->CreateCommandQueue(&q, IID_PPV_ARGS(&own_queue_));
            d->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&own_alloc_));
            d->CreateCommandList(0, q.Type, own_alloc_.Get(), nullptr, IID_PPV_ARGS(&own_list_));
            own_list_->Close();
        }
        if (!bench_ || bench_->GetDesc().Width != renderer_.width() || bench_->GetDesc().Height != renderer_.height() || bench_->GetDesc().Format != renderer_.swap_format()) {
            D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC r{}; r.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; r.Width = renderer_.width(); r.Height = renderer_.height();
            r.DepthOrArraySize = 1; r.MipLevels = 1; r.Format = renderer_.swap_format(); r.SampleDesc.Count = 1;
            EXPECT(SUCCEEDED(d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &r, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(bench_.ReleaseAndGetAddressOf()))), "presented copy");
        }
        opt_set_bench_copy(renderer_, bench_.Get(), bench_fence_.Get(), ++bench_value_);
    }
    std::string presented() {
        if (bench_fence_->GetCompletedValue() < bench_value_) { --bench_value_; return "\"presented\":null"; }  // (this build has no such copy)
        own_alloc_->Reset();
        own_list_->Reset(own_alloc_.Get(), nullptr);
        shown_.add(renderer_.device(), own_list_.Get(), "presented", bench_.Get(), D3D12_RESOURCE_STATE_COMMON, "");
        own_list_->Close();
        ID3D12CommandList* l[] = {own_list_.Get()};
        own_queue_->ExecuteCommandLists(1, l);
        own_queue_->Signal(bench_fence_.Get(), ++bench_value_);
        while (bench_fence_->GetCompletedValue() < bench_value_) Sleep(0);
        return shown_.finish();
    }

    Producing& game_;
    std::string scenario_;
    bool paced_ = true, alive_ = false, aside_ = false;
    int n_ = 0;
    ComPtr<ID3D12Resource> bench_;
    ComPtr<ID3D12Fence> bench_fence_;
    std::uint64_t bench_value_ = 0;
    ComPtr<ID3D12CommandQueue> own_queue_;
    ComPtr<ID3D12CommandAllocator> own_alloc_;
    ComPtr<ID3D12GraphicsCommandList> own_list_;
    Snapshot in_, out_, shown_;
    Renderer renderer_;
    Latewarp12& latewarp_ = g_latewarp;
    ModuleExpectation expect_{};
    NvidiaHybridLogState log_state_{};
    CameraEstimator estimator_;
    Scale scale_;
    IngestedSource s_{}, source_{};
    Camera camera_{};
    std::vector<float> raw_;
    std::uint64_t source_frame_ = 0, taken_before_ = 0;
    int slot_ = -1;
    float prev_px_ = 0, prev_py_ = 0;
    bool module_logged_ = false, module_ok_ = true, sampled_ = false, masked_ = false, first_eval_ = true, game_has_hud_layers_ = false;
    bool have_kind_ = false, was_estimated_ = false, was_own_motion_ = false, was_sharing_ = false, was_holding_ = false;
};

// ---------------------------------------------------------------------------------------------------------- scenarios
struct Run {  // one game, one presenter, the walk
    Producing game;
    Presenter p;
    int n = 0;
    Run(GpuGame& g, const Screen& s, const std::string& name, bool paced = true) : game(g, s), p(game, name, paced) {}
    // `count` frames, each shown once a little ahead of its camera; every `keep`th picture written out.
    void frames(int count, const Gives& gives, int keep = 0) {
        for (int i = 0; i < count; ++i, ++n) {
            Gives now = gives;
            now.cut = gives.cut && i == 0;
            const std::uint64_t id = game.frame(walk(n), walk(n - 1), now);
            const Pose pose{0.9 * std::cos(n * 0.11), 0.4 * std::cos(n * 0.17 + 0.6), 2.0, 1.0};
            p.frame(id, pose, keep && (i + 1) % keep == 0);
        }
    }
};
Gives adapter() { Gives g; g.hudless = g.cover = true; return g; }
Gives hudless_only() { Gives g; g.hudless = true; return g; }

struct Scenario { const char* name; bool small_only; std::function<void(GpuGame&, const Screen&, const std::string&)> run; };
int q(int full, int quick) { return g_opt.quick ? quick : full; }

const std::vector<Scenario>& scenarios() {
    static const std::vector<Scenario> all = {
        {"trusted_vm", false, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n); r.p.viewmodel = true;
            r.frames(8, adapter(), 4);
        }},
        {"trusted_hud", false, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n);
            r.frames(6, hudless_only(), 3);
        }},
        // The adapter there, no first-person model drawn this frame (holstered).
        {"vm_not_drawn", true, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n); r.p.viewmodel = true;
            Gives bare = hudless_only(); bare.weapon = false;
            r.frames(3, adapter()); r.frames(3, bare, 3); r.frames(3, adapter(), 3);
        }},
        // HUD-less picture and UI layer both tagged by the game (Streamline, no adapter).
        {"trusted_tags", true, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n);
            Gives t = hudless_only(); t.ui_tag = true;
            r.frames(5, t, 5);
        }},
        // No adapter: the HUD learned from what stays put, the weapon from the motion.
        {"generic", false, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n);
            r.frames(s.w > 2000 ? q(24, 10) : q(48, 12), Gives{}, 12);
        }},
        // ...with the upscaler's output (the combined detection).
        {"generic_upscaler", false, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n);
            Gives u; u.scene = true;
            r.frames(s.w > 2000 ? 12 : q(28, 10), u, 14);
            Gives cut = u; cut.cut = true;
            r.frames(4, cut, 4);
        }},
        // ...and a HUD layer the add-on found: checked against the upscaler's output, then without that output, then hidden.
        {"generic_layer", true, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n);
            Gives u; u.scene = true; u.ui_layer = true;
            r.frames(12, u, 12);
            Gives alone; alone.ui_layer = true;
            r.frames(8, alone, 8);
            r.frames(4, Gives{}, 4);
        }},
        // HUD learning: the picture just before the HUD offered as a candidate, then taken as the learned point.
        {"generic_learned_point", true, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n);
            Gives a; a.probe = 0x1234;
            r.frames(q(40, 12), a);
            a.probe_use = true;
            r.frames(8, a, 8);
        }},
        // Aiming down a sight: hip, 32 frames through a ring round the centre (cs_ret_enclose's window; the layers follow after 12 of
        // 16 frames with one, and with them cs_ret_shift's edit of the mask), hip again.
        {"generic_sight", false, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n);
            r.frames(6, Gives{});
            Gives aim; aim.sight = true;
            for (int i = 0; i < 32; ++i) { r.frames(1, aim, i == 31 ? 1 : 0); Sleep(15); }  // (the layers are made on a thread of their own)
            r.frames(4, Gives{}, 4);
        }},
        // Characters held whole (follow_share off): the setting's other half, also part of the generic mask.
        {"generic_hold", true, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n); r.p.follow_share = false; r.p.hold_characters = true;
            r.frames(q(20, 10), Gives{}, 10);
        }},
        {"generic_still_then_move", true, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n);
            for (int i = 0; i < 4; ++i) r.p.frame(r.game.frame(walk(0), walk(0), Gives{}), Pose{});
            r.frames(8, Gives{}, 8);
        }},
        // The adapter lost (nothing trusted any more) and back; then the coverage alone lost.
        {"loss_recovery", false, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n); r.p.viewmodel = true;
            r.frames(4, adapter());
            r.p.viewmodel = false; r.frames(8, Gives{}, 8);
            r.p.viewmodel = true; r.frames(4, adapter(), 4);
            r.p.viewmodel = false; r.frames(3, hudless_only(), 3);
            r.p.viewmodel = true; r.frames(3, adapter(), 3);
            Gives cover_alone; cover_alone.cover = true;  // (coverage without a trusted HUD: the standard mask, the character from the coverage)
            r.frames(6, cover_alone, 6);
        }},
        {"resize", false, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n); r.p.viewmodel = true;
            r.frames(3, adapter());
            r.game.resize(screen(s.w * 3 / 4, s.h * 3 / 4));
            r.p.again({1.0, 0.0, 0.0, 0.0});  // (a refresh before the first frame at the new size)
            r.frames(3, adapter(), 3);
            r.p.viewmodel = false; r.frames(5, Gives{}, 5);
            r.game.resize(screen(s.w, s.h, 0.5));  // (and another upscaler preset)
            r.frames(5, Gives{}, 5);
            r.game.resize(screen(s.w, s.h, 0.75));
            r.frames(4, Gives{}, 4);
            r.p.viewmodel = true; r.frames(3, adapter(), 3);
        }},
        // No upscaler: no motion vectors, no camera - both estimated from the picture.
        {"no_motion_vectors", false, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n);
            Gives e; e.motion = false; e.estimated = true;
            r.frames(s.w > 2000 ? 8 : q(16, 8), e, 8);
            e.hudless = true;
            r.frames(4, e, 4);
        }},
        // The game's camera, no motion vectors.
        {"no_motion_vectors_camera", true, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n);
            Gives e; e.motion = false;
            r.frames(5, e, 5);
            r.frames(6, Gives{}, 6);
            r.frames(3, e, 3);
        }},
        // Motion vectors, no camera; then the source switches to the game's own camera.
        {"estimated_camera", true, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n);
            Gives e; e.estimated = true;
            r.frames(12, e, 12);
            r.frames(6, Gives{}, 6);
        }},
        // One game frame on screen for many refreshes: the same camera, then others.
        {"repeated", false, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n); r.p.viewmodel = true;
            r.frames(2, adapter());
            for (int i = 0; i < 5; ++i) r.p.again({2.0, 0.5, 0.0, 0.0}, true);
            r.p.again({}, true);
            r.p.viewmodel = false; r.frames(6, Gives{});
            for (int i = 0; i < 4; ++i) r.p.again({0.5 * i, 0.0, 0.0, 0.0});
        }},
        {"turns", false, [](GpuGame& g, const Screen& s, const std::string& n) {
            static const Pose poses[] = {{1, 0, 0, 0}, {-1, 0, 0, 0}, {4, 0, 0, 0}, {-4, 0, 0, 0}, {8, 0, 0, 0}, {0, 2, 0, 0}, {0, -4, 0, 0},
                                         {3, 2, 0, 0}, {-3, 2, 0, 0}, {2, -3, 10, 0}, {0, 0, 30, 0}, {0, 0, -20, 40}};
            Run r(g, s, n); r.p.viewmodel = true;
            r.frames(2, adapter());
            for (const Pose& p : poses) r.p.again(p, true);
        }},
        {"turns_generic", true, [](GpuGame& g, const Screen& s, const std::string& n) {
            static const Pose poses[] = {{2, 0, 0, 0}, {-4, 0, 0, 0}, {0, 3, 0, 0}, {3, -2, 0, 0}, {0, 0, 20, 10}};
            Run r(g, s, n);
            r.frames(10, Gives{});
            for (const Pose& p : poses) r.p.again(p, true);
        }},
        // The game generates frames: in NVIDIA mode the add-on takes none of its images (Producer::generation_wanted), the presenter
        // warps on until it has noticed (about a second) and then steps aside until it is off.
        {"frame_generation", true, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n); r.p.viewmodel = true;
            Gives fg = adapter(); fg.generate = true;
            r.frames(2, adapter());
            r.frames(4, fg, 4);
            r.p.step_aside();
            for (int i = 0; i < 4; ++i, ++r.n) {
                r.game.frame(walk(r.n), walk(r.n - 1), fg);
                r.p.step_aside();
                for (auto& slot : r.game.sh().slots) InterlockedCompareExchange(&slot.state, kFree, kReady);
            }
            r.p.back();
            r.frames(4, adapter(), 4);
            r.p.viewmodel = false;
            Gives plain; plain.generate = true;
            r.frames(4, plain, 4);
        }},
        {"unwarped", true, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n);
            r.frames(2, Gives{});
            r.p.unwarped();
            r.frames(1, adapter());
            r.p.unwarped();
        }},
        {"hdr10", true, [](GpuGame& g, const Screen& s, const std::string& n) {
            Screen h = s; h.fmt = DXGI_FORMAT_R10G10B10A2_UNORM; h.space = 12;
            Run r(g, h, n); r.p.viewmodel = true;
            Gives tagged = adapter(); tagged.ui_tag = true;  // (an 8-bit UI layer on an HDR picture: left out)
            r.frames(4, tagged, 4);
            r.p.viewmodel = false; r.frames(8, Gives{}, 8);
            Gives layer; layer.ui_layer = true;
            r.frames(4, layer, 4);
        }},
        // Frames taken in on the refresh itself (no pacing: main:3057).
        {"unpaced", true, [](GpuGame& g, const Screen& s, const std::string& n) {
            Run r(g, s, n, false); r.p.viewmodel = true;
            r.frames(4, adapter(), 4);
            r.p.viewmodel = false; r.frames(6, Gives{}, 6);
            Gives e; e.motion = false; e.estimated = true;
            r.frames(4, e, 4);
        }},
    };
    return all;
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    auto narrow = [](const wchar_t* w) { return fs::path(w).u8string(); };
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        const bool more = i + 1 < argc;
        if (a == L"--latewarp-dir" && more) g_opt.latewarp_dir = argv[++i];
        else if (a == L"--out" && more) g_opt.out = argv[++i];
        else if (a == L"--scenario" && more) g_opt.scenario = narrow(argv[++i]);
        else if (a == L"--size" && more) { if (swscanf_s(argv[++i], L"%ux%u", &g_opt.only_w, &g_opt.only_h) != 2) { std::printf("bad --size\n"); return 2; } }
        else if (a == L"--quick") g_opt.quick = true;
        else if (a == L"--dump" && more) {
            std::string names = narrow(argv[++i]) + ",";
            for (std::size_t at = 0, end; (end = names.find(',', at)) != std::string::npos; at = end + 1) g_opt.dump.insert(names.substr(at, end - at));
        }
        else if (a == L"--list") { for (const auto& s : scenarios()) std::printf("%s%s\n", s.name, s.small_only ? " (small size only)" : ""); return 0; }
        else { std::printf("unknown argument %ls\n", argv[i]); return 2; }
    }
    if (g_opt.latewarp_dir.empty() || g_opt.out.empty()) { std::printf("usage: latewarp_parity_harness --latewarp-dir <310.7 folder> --out <folder>\n"); return 2; }
    std::error_code ec;
    if (fs::exists(g_opt.out / "results.jsonl", ec)) { std::printf("%s already holds results\n", g_opt.out.u8string().c_str()); return 2; }
    fs::create_directories(g_opt.out, ec);
    std::string sha;
    if (!sha256_file(g_opt.latewarp_dir / L"nvngx_latewarp.dll", sha) || sha != kLatewarp310_7Sha256) { std::printf("FAIL: not the 310.7 runtime: %s\n", sha.c_str()); return 1; }
    if (_wfopen_s(&g_results, (g_opt.out / "results.jsonl").c_str(), L"wb") != 0 || !g_results) { std::printf("FAIL: cannot write results\n"); return 1; }

    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"FwParity";
    RegisterClassW(&wc);
    GpuGame game;
    if (!game.init()) { std::printf("FAIL: no NVIDIA adapter, or its device could not be made\n"); return 1; }

    int ran = 0;
    const auto start = std::chrono::steady_clock::now();
    for (const Screen& s : {screen(1280, 720), screen(3440, 1440)}) {
        if (g_opt.only_w && (s.w != g_opt.only_w || s.h != g_opt.only_h)) continue;
        for (const auto& sc : scenarios()) {
            if ((sc.small_only && s.w > 2000) || (!g_opt.scenario.empty() && g_opt.scenario != sc.name)) continue;
            const auto t0 = std::chrono::steady_clock::now();
            sc.run(game, s, format("%s_%u", sc.name, s.w));
            std::fflush(g_results);
            ++ran;
            std::printf("%-28s %4ux%-4u %5.1f s\n", sc.name, s.w, s.h, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        }
    }
    g_latewarp.shutdown();
    std::string missing;
    for (const auto& m : g_missing) missing += (missing.empty() ? "\"" : ",\"") + m + "\"";
    std::fprintf(g_results, "{\"scenario\":\"\",\"n\":0,\"kind\":\"summary\",\"ran\":%d,\"quick\":%d,\"failures\":%d,\"missing\":[%s]}\n", ran, g_opt.quick, g_failures, missing.c_str());
    std::fclose(g_results);
    if (!missing.empty()) std::printf("calls this build no longer has (left out): %s\n", missing.c_str());
    std::printf("%s: %d scenarios, %d failures, %.1f s\n", g_failures || !ran ? "FAILED" : "DONE", ran, g_failures,
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    return g_failures || !ran ? 1 : 0;
}
