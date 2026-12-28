#include "presenter/render/object_motion.hpp"
#include <cstring>
#include <utility>
#include <vector>

namespace fw {
namespace {
constexpr UINT kTile = 32;  // (the shaders')

constexpr char kShaderObjects[] = R"(
cbuffer K : register(b0) {
    row_major float4x4 to_prev;  // clip -> the frame before's clip (row vectors)
    uint2 size, tiles;           // the picture; 32 pixel tiles of it
    uint4 ext;                   // the frame's area in depth and vectors
    float2 mv_scale;
    float t, ratio;              // game frames to move on by; this frame's time over the one before's
    uint flags;                  // 1 near is 1 in depth, 2 the frame before is known
    uint3 unused;
};
Texture2D<float4> hudless_t : register(t0);
Texture2D<float> depth_t : register(t1);
Texture2D<float2> motion_t : register(t2);
Texture2D<float> cover_t : register(t3);
Texture2D<float2> before_t : register(t4);
Texture2D<float4> frame_t : register(t5);
RWTexture2D<float2> own_u : register(u0);     // picture pixels a game frame, forward; 0: moves with the scenery
RWTexture2D<float2> sure_u : register(u1);    // ...the part of it that is sure
RWTexture2D<uint> claim_u : register(u2);     // what comes to a depth pixel: nearness (10 bits), its pixel + 1 (22 bits)
RWTexture2D<uint> touched_u : register(u3);   // tiles something moves in or into
RWTexture2D<float4> shown_u : register(u4);
RWTexture2D<float> depth_u : register(u5);
RWStructuredBuffer<uint> movers_u : register(u6);
RWStructuredBuffer<uint> list_u : register(u7);
RWStructuredBuffer<uint> args_u : register(u8);  // 0-2 dispatch over movers_u, 3-5 over list_u, 6 moving pixels, 8-10 over the tiles to look at (list_u, second half)
RWTexture2D<float4> framed_u : register(u9);
RWTexture2D<uint> busy_u : register(u10);        // blocks of 8 depth pixels with motion of their own in them or next to them
RWTexture2D<uint> count_u : register(u11);       // a tile's sure depth pixels, and all with motion of their own << 16
SamplerState linear_s : register(s0);

static const float kFastest = 96;   // picture pixels a game frame: faster is left alone
float2 per_grid() { return float2(size) / float2(ext.zw); }
bool in_grid(int2 p) { return all(p >= 0) && all(p < int2(ext.zw)); }
int2 grid_at(float2 pos) { return int2(floor(pos / per_grid())); }   // (picture position -> the depth pixel there)
float depth_at(int2 p) { return depth_t.Load(int3(int2(ext.xy) + clamp(p, 0, int2(ext.zw) - 1), 0)); }
float nearness(float d) { return (flags & 1) ? d : 1 - d; }
bool same(float2 a, float2 b) { return length(a - b) < 0.25 * length(b) + 0.5; }
bool hand_at(float2 pos) { return cover_t.Load(int3(clamp(int2(pos), 0, int2(size) - 1), 0)) > 0; }

[numthreads(8, 8, 1)] void cs_om_start(uint3 id : SV_DispatchThreadID) {
    touched_u[id.xy] = 0;  // (writes past a texture's end are dropped)
    busy_u[id.xy] = 0;
    count_u[id.xy] = 0;
    if (all(id.xy == 0)) { args_u[0] = 0; args_u[1] = 1; args_u[2] = 1; args_u[3] = 0; args_u[4] = 1; args_u[5] = 1; args_u[6] = 0; args_u[7] = 0; args_u[8] = 0; args_u[9] = 1; args_u[10] = 1; }
}

// How far the camera's own motion puts what is at a depth pixel from where it was a frame ago (picture pixels, backward). false: behind it then.
bool camera_at(int2 p, out float2 cam) {
    const float2 uv = (float2(p) + 0.5) / float2(ext.zw);
    const float4 prev = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, depth_at(p), 1), to_prev);
    cam = prev.w > 0 ? (float2(prev.x / prev.w * 0.5 + 0.5, 0.5 - prev.y / prev.w * 0.5) - uv) * float2(size) : float2(0, 0);
    return prev.w > 0;
}
// Each depth pixel's own motion.
[numthreads(8, 8, 1)] void cs_om_own(uint3 id : SV_DispatchThreadID, uint3 block : SV_GroupID) {
    if (any(id.xy >= ext.zw)) return;
    float2 v = 0, cam;
    const float2 g = motion_t.Load(int3(ext.xy + id.xy, 0));
    if (camera_at(id.xy, cam) && all(abs(g) < 1e4)) {
        v = cam - g * mv_scale * float2(size);
        // (still scenery is off by up to 1 px at 229 px of turn a frame, by 0.05 px standing: S.T.A.L.K.E.R. 2)
        const float speed = length(v);
        if (!(speed > 0.75 + 0.01 * length(cam)) || speed > kFastest) v = 0;
        const float2 pos = (float2(id.xy) + 0.5) * per_grid(), e = per_grid() * 0.5 + 1;
        if (any(v) && (hand_at(pos) || hand_at(pos + e) || hand_at(pos - e) || hand_at(pos + float2(e.x, -e.y)) || hand_at(pos + float2(-e.x, e.y)))) v = 0;
    }
    own_u[id.xy] = v;
    if (any(v)) for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
        busy_u[int2(block.xy) + int2(x, y)] = 1;
        count_u[int2((float2(int2(id.xy) + 3 * int2(x, y)) + 0.5) * per_grid()) >> 5] = 1;  // (a tile to look at)
    }
}

static const int2 kRing[9] = {int2(2, 0), int2(-2, 0), int2(0, 2), int2(0, -2), int2(2, 2), int2(-2, 2), int2(2, -2), int2(-2, -2), int2(0, 0)};
// Inside something that moves: most around it moves alike. An outline whose vector is its neighbour's, a blade of grass do not.
bool inside(int2 p, out float2 v) {
    v = in_grid(p) ? own_u[p] : float2(0, 0);
    uint alike = 0;
    [branch] if (any(v)) {
        [unroll] for (uint i = 0; i < 8; ++i) { const int2 q = p + kRing[i]; if (in_grid(q) && any(own_u[q]) && same(own_u[q], v)) ++alike; }
    }
    return alike >= 6;  // (5 let some grass through)
}
[numthreads(8, 8, 1)] void cs_om_sure(uint3 id : SV_DispatchThreadID, uint3 g : SV_GroupID) {
    if (any(id.xy >= ext.zw)) return;
    if (!busy_u[g.xy]) { sure_u[id.xy] = 0; return; }
    const int2 p = int2(id.xy);
    float2 v = 0;
    if (flags & 2) {
        // (inside() leaves out its edge: two pixels on from there, so what the game blended with the scenery goes along)
        int2 at = p;
        bool is = inside(at, v);
        [loop] for (uint i = 0; i < 8 && !is; ++i) { at = p + kRing[i]; is = inside(at, v); }
        if (is) {
            // As a frame ago? Where it was then, and around there.
            float2 cam;
            camera_at(at, cam);
            const float2 was = float2(at) + (cam - v) / per_grid();
            float2 sum = 0;
            float n = 0;
            [unroll] for (uint k = 0; k < 9; ++k) {
                const int2 q = int2(round(was)) + kRing[k];
                if (in_grid(q)) { const float2 b = before_t.Load(int3(q, 0)); if (any(b)) { sum += b; n += 1; } }
            }
            const float2 b = n >= 5 ? sum / n * ratio : float2(0, 0);
            v *= saturate(2 - 4 * max(length(v - b) - 0.5, 0) / length(v));
            if (length(v) < 0.25) v = 0;
        } else v = 0;
    }
    sure_u[id.xy] = v;
}

// The depth pixels a 32 x 32 tile of the picture covers.
void grid_of(uint2 tile, out int2 from, out int2 to) {
    from = grid_at(float2(tile * 32));
    to = min(int2(ceil(float2(tile * 32 + 32) / per_grid())), int2(ext.zw));
}
uint2 tile_of(uint v) { return uint2(v & 0xFFFF, v >> 16); }
uint2 looked_at(uint n) { return tile_of(list_u[tiles.x * tiles.y + n]); }
[numthreads(8, 8, 1)] void cs_om_look(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= tiles) || !count_u[id.xy]) return;
    uint at;
    InterlockedAdd(args_u[8], 1, at);
    list_u[tiles.x * tiles.y + at] = id.x | id.y << 16;
}
groupshared uint gs_n, gs_any;
[numthreads(32, 32, 1)] void cs_om_count(uint3 group : SV_GroupID, uint3 l : SV_GroupThreadID, uint i : SV_GroupIndex) {
    const uint2 g = looked_at(group.x);
    if (i == 0) { gs_n = 0; gs_any = 0; }
    GroupMemoryBarrierWithGroupSync();
    int2 from, to;
    grid_of(g.xy, from, to);
    const int2 p = from + int2(l.xy);
    if (all(p < to)) {
        if (any(sure_u[p])) InterlockedAdd(gs_n, 1);
        if (any(own_u[p])) InterlockedAdd(gs_any, 1);
    }
    GroupMemoryBarrierWithGroupSync();
    if (i == 0) count_u[g] = gs_n | gs_any << 16;
}
// A solid thing is sure nearly all over. Where most of what moves is not (grass, leaves, the outlines of scenery passing by), the odd
// spot that looks sure is left alone as well.
bool solid(int2 tile) {
    uint sure = 0, any_ = 0;
    [unroll] for (int y = -1; y <= 1; ++y) [unroll] for (int x = -1; x <= 1; ++x) {
        const int2 q = tile + int2(x, y);
        if (all(q >= 0) && all(q < int2(tiles))) { const uint c = count_u[q]; sure += c & 0xFFFF; any_ += c >> 16; }
    }
    return sure * 10 >= any_ * 7;
}
groupshared int gs_x0, gs_x1, gs_y0, gs_y1;
[numthreads(32, 32, 1)] void cs_om_tiles(uint3 group : SV_GroupID, uint3 l : SV_GroupThreadID, uint i : SV_GroupIndex) {
    const uint2 g = looked_at(group.x);
    if (i == 0) { gs_n = 0; gs_x0 = gs_y0 = 0; gs_x1 = gs_y1 = 0; }
    GroupMemoryBarrierWithGroupSync();
    const bool here = (count_u[g.xy] & 0xFFFF) != 0, keep = here && solid(int2(g.xy));
    int2 from, to;
    grid_of(g.xy, from, to);
    const int2 p = from + int2(l.xy);
    if (here && all(p < to)) {
        const float2 v = sure_u[p];
        if (!keep) sure_u[p] = 0;
        else if (any(v)) {
            InterlockedAdd(gs_n, 1);
            InterlockedMin(gs_x0, int(floor(v.x))); InterlockedMax(gs_x1, int(ceil(v.x)));
            InterlockedMin(gs_y0, int(floor(v.y))); InterlockedMax(gs_y1, int(ceil(v.y)));
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (i != 0 || gs_n == 0) return;
    uint at;
    InterlockedAdd(args_u[6], gs_n);
    InterlockedAdd(args_u[0], 1, at);
    movers_u[at] = g.x | g.y << 16;
    const int2 a = clamp((int2(g.xy) * 32 + int2(gs_x0, gs_y0) - 4) >> 5, 0, int2(tiles) - 1);
    const int2 b = clamp((int2(g.xy) * 32 + 32 + int2(gs_x1, gs_y1) + 4) >> 5, 0, int2(tiles) - 1);
    for (int y = a.y; y <= b.y; ++y) for (int x = a.x; x <= b.x; ++x) touched_u[int2(x, y)] = 1;
}
[numthreads(8, 8, 1)] void cs_om_list(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= tiles) || !touched_u[id.xy]) return;
    uint at;
    InterlockedAdd(args_u[3], 1, at);
    list_u[at] = id.x | id.y << 16;
}
// Most of the picture on the move is no thing in it: a cut, a zoom, a camera not known well enough.
[numthreads(1, 1, 1)] void cs_om_judge() {
    if (args_u[6] > ext.z * ext.w * 3 / 10) { args_u[0] = 0; args_u[3] = 0; args_u[6] = 0; }
}

[numthreads(32, 32, 1)] void cs_om_clear(uint3 g : SV_GroupID, uint3 l : SV_GroupThreadID) {
    int2 from, to;
    grid_of(tile_of(list_u[g.x]), from, to);
    const int2 p = from + int2(l.xy);
    if (all(p < to)) claim_u[p] = 0;
}
[numthreads(32, 32, 1)] void cs_om_move(uint3 g : SV_GroupID, uint3 l : SV_GroupThreadID) {
    int2 from, to;
    grid_of(tile_of(movers_u[g.x]), from, to);
    const int2 p = from + int2(l.xy);
    if (any(p >= to)) return;
    const float2 v = sure_u[p];
    if (!any(v)) return;
    const float near_ = saturate(nearness(depth_at(p)));
    const uint key = uint(clamp(1023 + 48 * log2(max(near_, 1e-6)), 0, 1023)) << 22 | (uint(p.y) * ext.z + uint(p.x) + 1);
    const int2 q = int2(floor(float2(p) + v * t / per_grid()));
    [unroll] for (uint i = 0; i < 4; ++i) {
        const int2 c = q + int2(i & 1, i >> 1);
        if (in_grid(c)) InterlockedMax(claim_u[c], key);
    }
}

// Where in the frame the picture position `pos` is to be taken from: itself, a thing moved on to it, or beside one that has gone.
float2 source(float2 pos) {
    const int2 at = clamp(grid_at(pos), 0, int2(ext.zw) - 1);
    if (hand_at(pos)) return pos;
    const float2 here = sure_u[at];
    const uint c = claim_u[at] & 0x3FFFFF;
    if (c) {
        const int2 from = int2((c - 1) % ext.z, (c - 1) / ext.z);
        const float2 v = sure_u[from], s = pos - v * t;
        const int2 sg = grid_at(s);
        // (nearer scenery stays in front of it)
        const bool behind = !any(here) && nearness(depth_at(at)) > nearness(depth_at(from)) * 1.02;
        if (in_grid(sg) && any(sure_u[sg]) && same(sure_u[sg], v) && !hand_at(s)) return behind ? pos : s;
    }
    if (!any(here)) return pos;
    // Uncovered: the scenery behind it mirrored at the edge it left, unless that is something nearer it came out from.
    const float2 back = -here * t;
    const float reach = length(back) + 3 * per_grid().x;
    const float2 dir = back / max(length(back), 1e-3);
    [loop] for (float d = 0.5; d <= reach; d += 1) {
        const int2 e = grid_at(pos + dir * d);
        if (!in_grid(e)) break;
        if (any(sure_u[e])) continue;
        const float2 m = pos + dir * (2 * d + 1);
        const int2 mg = grid_at(m);
        const float2 s = in_grid(mg) && !any(sure_u[mg]) && !hand_at(m) ? m : pos + dir * (d + 1);
        if (hand_at(s) || nearness(depth_at(grid_at(s))) > nearness(depth_at(at)) * 1.02) break;
        return s;
    }
    return pos;
}
[numthreads(32, 32, 1)] void cs_om_show(uint3 g : SV_GroupID, uint3 l : SV_GroupThreadID) {
    const uint2 p = tile_of(list_u[g.x]) * 32 + l.xy;
    if (any(p >= size)) return;
    const float2 pos = float2(p) + 0.5, s = source(pos);
    const float4 was = hudless_t.Load(int3(p, 0)), with = frame_t.Load(int3(p, 0)), now = all(s == pos) ? was : hudless_t.SampleLevel(linear_s, s / float2(size), 0);
    shown_u[p] = now;
    framed_u[p] = all(abs(with - was) < 0.004) ? now : with;  // (the HUD, or the hands left out of `hudless`: as they are)
}
[numthreads(32, 32, 1)] void cs_om_depth(uint3 g : SV_GroupID, uint3 l : SV_GroupThreadID) {
    int2 from, to;
    grid_of(tile_of(list_u[g.x]), from, to);
    const int2 p = from + int2(l.xy);
    if (any(p >= to)) return;
    depth_u[int2(ext.xy) + p] = depth_at(grid_at(source((float2(p) + 0.5) * per_grid())));
}
)";

const char* const kEntries[] = {"cs_om_start", "cs_om_own", "cs_om_sure", "cs_om_look", "cs_om_count", "cs_om_tiles", "cs_om_list", "cs_om_judge", "cs_om_clear", "cs_om_move", "cs_om_show", "cs_om_depth"};
enum Pass { kStart, kOwn, kSure, kLook, kCount, kTiles, kList, kJudge, kClear, kMove, kShow, kDepth, kPassCount };

D3D12_RESOURCE_BARRIER change(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
    D3D12_RESOURCE_BARRIER x{};
    x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
    return x;
}
void settle(ID3D12GraphicsCommandList* list) {
    D3D12_RESOURCE_BARRIER x{};
    x.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    list->ResourceBarrier(1, &x);
}
constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
               kFrom = D3D12_RESOURCE_STATE_COPY_SOURCE, kTo = D3D12_RESOURCE_STATE_COPY_DEST, kArgs = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
}  // namespace

const char* ObjectMotion::shaders() { return kShaderObjects; }

bool ObjectMotion::prepare(ID3D12Device* device, const Compile& compile) {
    if (!device) { note_ = "missing device"; return false; }
    return pipelines(device, compile);
}

bool ObjectMotion::pipelines(ID3D12Device* device, const Compile& compile) {
    if (heap_) return true;
    if (failed_) { note_ = pipeline_note_; return false; }
    failed_ = true;  // (tried once)
    const auto fail = [&](std::string why) { pipeline_note_ = std::move(why); note_ = pipeline_note_; return false; };
    static_assert(kPassCount == kPasses);
    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kSrvs, 0, 0, 0};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, kUavs, 0, 0, kSrvs};
    D3D12_ROOT_PARAMETER p[2]{};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p[0].Constants = {0, 0, sizeof(Constants) / 4};
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p[1].DescriptorTable = {2, ranges};
    D3D12_STATIC_SAMPLER_DESC s{};
    s.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    s.MaxLOD = D3D12_FLOAT32_MAX;
    const D3D12_ROOT_SIGNATURE_DESC rd{2, p, 1, &s, D3D12_ROOT_SIGNATURE_FLAG_NONE};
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
    D3D12_INDIRECT_ARGUMENT_DESC a{};
    a.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
    const D3D12_COMMAND_SIGNATURE_DESC cd{12, 1, &a, 0};
    if (FAILED(device->CreateCommandSignature(&cd, nullptr, IID_PPV_ARGS(&indirect_)))) return fail("command signature");
    const D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kTables * kViews, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap_)))) return fail("descriptors");
    pipeline_note_.clear();
    note_.clear();
    failed_ = false;
    return true;
}

bool ObjectMotion::textures(ID3D12Device* device, const Frame& f, const Retire& retire) {
    const auto c = f.hudless->GetDesc(), z = f.depth->GetDesc();
    auto create = [&](Texture& t, D3D12_HEAP_TYPE type, const D3D12_RESOURCE_DESC& d, D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = type;
        have_ = false;
        return SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(t.ReleaseAndGetAddressOf())));
    };
    auto make = [&](Texture& t, UINT64 w, UINT h, DXGI_FORMAT format, D3D12_RESOURCE_STATES state) {
        if (t) {
            const auto d = t->GetDesc();
            if (d.Width == w && d.Height == h && d.Format == format) return true;
            retire(t);
            t.Reset();
        }
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = format; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        return create(t, D3D12_HEAP_TYPE_DEFAULT, d, state);
    };
    auto buffer = [&](Texture& t, UINT64 bytes, bool back) {
        if (t && t->GetDesc().Width == bytes) return true;
        if (t) { retire(t); t.Reset(); }
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = bytes; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; d.Flags = back ? D3D12_RESOURCE_FLAG_NONE : D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        return create(t, back ? D3D12_HEAP_TYPE_READBACK : D3D12_HEAP_TYPE_DEFAULT, d, back ? kTo : D3D12_RESOURCE_STATE_COMMON);
    };
    const UINT tw = UINT(c.Width + kTile - 1) / kTile, th = (c.Height + kTile - 1) / kTile, gw = f.depth_rect[2], gh = f.depth_rect[3];
    const bool ok = make(own_[0], gw, gh, DXGI_FORMAT_R16G16_FLOAT, kRead) && make(own_[1], gw, gh, DXGI_FORMAT_R16G16_FLOAT, kRead) &&
                    make(sure_, gw, gh, DXGI_FORMAT_R16G16_FLOAT, kWrite) && make(claim_, gw, gh, DXGI_FORMAT_R32_UINT, kWrite) &&
                    make(touched_, tw, th, DXGI_FORMAT_R8_UINT, kWrite) && make(count_, tw, th, DXGI_FORMAT_R32_UINT, kWrite) && make(busy_, (gw + 7) / 8, (gh + 7) / 8, DXGI_FORMAT_R8_UINT, kWrite) &&
                    make(framed_, c.Width, c.Height, c.Format, kRead) && make(shown_, c.Width, c.Height, c.Format, kRead) &&
                    make(depth_, z.Width, z.Height, DXGI_FORMAT_R32_FLOAT, kRead) && buffer(movers_, UINT64(tw) * th * 4, false) &&
                    buffer(touched_list_, UINT64(tw) * th * 8, false) && buffer(args_, 48, false) && buffer(look_, 16, false) && buffer(readback_, 32, true);
    if (!ok) { release(retire); note_ = "its textures could not be made"; return false; }
    if (!seen_) {
        void* p = nullptr;
        if (SUCCEEDED(readback_->Map(0, nullptr, &p))) { std::memset(p, 0, 32); seen_ = static_cast<const volatile std::uint32_t*>(p); }
    }
    return true;
}

void ObjectMotion::release(const Retire& retire) {
    for (Texture* t : {own_, own_ + 1, std::addressof(sure_), std::addressof(claim_), std::addressof(touched_), std::addressof(shown_), std::addressof(framed_), std::addressof(depth_), std::addressof(busy_), std::addressof(count_),
                       std::addressof(movers_), std::addressof(touched_list_), std::addressof(args_), std::addressof(look_), std::addressof(readback_)})
        if (*t) { retire(*t); t->Reset(); }
    seen_ = nullptr;
    moving_ = stay_ = 0;
    forget();
}

void ObjectMotion::bind(ID3D12GraphicsCommandList* list) {
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root_.Get());
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    heap_->GetDevice(IID_PPV_ARGS(&device));
    auto gpu = heap_->GetGPUDescriptorHandleForHeapStart();
    gpu.ptr += UINT64(table_) * kViews * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    list->SetComputeRootDescriptorTable(1, gpu);
    list->SetComputeRoot32BitConstants(0, sizeof(k_) / 4, &k_, 0);
}

bool ObjectMotion::find(ID3D12Device* device, ID3D12GraphicsCommandList* list, const Frame& f, const Compile& compile, const Retire& retire) {
    found_ = copied_ = dirty_ = false;
    if (!f.hudless || !f.frame || !f.depth || !f.motion || !f.cover || !f.depth_rect[2] || !f.depth_rect[3]) { note_ = "missing inputs"; have_ = false; return false; }
    const auto c = f.hudless->GetDesc(), z = f.depth->GetDesc(), m = f.motion->GetDesc(), h = f.cover->GetDesc(), b = f.frame->GetDesc();
    const std::uint32_t* r = f.depth_rect;
    if (h.Width != c.Width || h.Height != c.Height || b.Width != c.Width || b.Height != c.Height || b.Format != c.Format || z.Format != DXGI_FORMAT_R32_FLOAT || r[2] > c.Width || r[3] > c.Height || UINT64(r[2]) * r[3] >= (1u << 22) - 1 ||
        r[0] + r[2] > z.Width || r[1] + r[3] > z.Height || r[0] + r[2] > m.Width || r[1] + r[3] > m.Height) { note_ = "sizes or formats"; have_ = false; return false; }
    if (!pipelines(device, compile) || !textures(device, f, retire)) { have_ = false; return false; }
    // (written by the GPU a few frames ago; only whether there is anything at all to copy for hangs on it)
    if (seen_) moving_ = *seen_;
    stay_ = moving_ ? kStay : stay_ ? stay_ - 1 : 0;

    const unsigned was = now_;
    now_ ^= 1;
    std::memcpy(k_.to_prev, f.clip_to_prev, sizeof(k_.to_prev));
    k_.size[0] = UINT(c.Width); k_.size[1] = c.Height;
    k_.tiles[0] = UINT(c.Width + kTile - 1) / kTile; k_.tiles[1] = (c.Height + kTile - 1) / kTile;
    std::memcpy(k_.ext, r, sizeof(k_.ext));
    std::memcpy(k_.mv_scale, f.mv_scale, sizeof(k_.mv_scale));
    k_.t = 0;
    k_.ratio = f.interval_ratio;
    k_.flags = (f.depth_inverted ? 1u : 0u) | (have_ && !f.cut ? 2u : 0u);

    // (a table per game frame in flight; its refreshes use it too)
    table_ = (table_ + 1) % kTables;
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto cpu = heap_->GetCPUDescriptorHandleForHeapStart();
    cpu.ptr += SIZE_T(table_) * kViews * step;
    for (ID3D12Resource* t : {f.hudless, f.depth, f.motion, f.cover, own_[was].Get(), f.frame}) { device->CreateShaderResourceView(t, nullptr, cpu); cpu.ptr += step; }
    for (ID3D12Resource* t : {own_[now_].Get(), sure_.Get(), claim_.Get(), touched_.Get(), shown_.Get(), depth_.Get()}) { device->CreateUnorderedAccessView(t, nullptr, nullptr, cpu); cpu.ptr += step; }
    const auto pictures = cpu;  // (these come after the three buffers)
    cpu.ptr += 3 * SIZE_T(step);
    for (ID3D12Resource* t : {framed_.Get(), busy_.Get(), count_.Get()}) { device->CreateUnorderedAccessView(t, nullptr, nullptr, cpu); cpu.ptr += step; }
    cpu = pictures;
    for (ID3D12Resource* t : {movers_.Get(), touched_list_.Get(), args_.Get()}) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
        d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        d.Buffer.NumElements = UINT(t->GetDesc().Width / 4);
        d.Buffer.StructureByteStride = 4;
        device->CreateUnorderedAccessView(t, nullptr, &d, cpu);
        cpu.ptr += step;
    }

    D3D12_RESOURCE_BARRIER x[6] = {change(own_[now_].Get(), kRead, kWrite), change(args_.Get(), D3D12_RESOURCE_STATE_COMMON, kWrite)};
    list->ResourceBarrier(2, x);
    bind(list);
    auto pass = [&](Pass which, UINT w, UINT hh) { list->SetPipelineState(pso_[which].Get()); list->Dispatch(w, hh, 1); settle(list); };
    const UINT gx = (r[2] + 7) / 8, gy = (r[3] + 7) / 8, tx = (k_.tiles[0] + 7) / 8, ty = (k_.tiles[1] + 7) / 8;
    static_assert(kTile >= 8);
    pass(kStart, std::max(tx, (gx + 7) / 8), std::max(ty, (gy + 7) / 8));
    pass(kOwn, gx, gy);
    pass(kSure, gx, gy);
    pass(kLook, tx, ty);
    // (cs_om_tiles writes args_ as well: what it runs by is copied out)
    x[0] = change(args_.Get(), kWrite, kFrom); x[1] = change(look_.Get(), D3D12_RESOURCE_STATE_COMMON, kTo);
    list->ResourceBarrier(2, x);
    list->CopyBufferRegion(look_.Get(), 0, args_.Get(), 32, 12);
    x[0] = change(args_.Get(), kFrom, kWrite); x[1] = change(look_.Get(), kTo, kArgs);
    list->ResourceBarrier(2, x);
    for (const Pass which : {kCount, kTiles}) {
        list->SetPipelineState(pso_[which].Get());
        list->ExecuteIndirect(indirect_.Get(), 1, look_.Get(), 0, nullptr, 0);
        settle(list);
    }
    x[0] = change(look_.Get(), kArgs, D3D12_RESOURCE_STATE_COMMON);
    list->ResourceBarrier(1, x);
    pass(kList, tx, ty);
    pass(kJudge, 1, 1);
    x[0] = change(own_[now_].Get(), kWrite, kRead);
    x[1] = change(args_.Get(), kWrite, kFrom);
    list->ResourceBarrier(2, x);
    list->CopyBufferRegion(readback_.Get(), 0, args_.Get(), 24, 4);
    x[0] = change(args_.Get(), kFrom, kArgs);
    list->ResourceBarrier(1, x);
    if (stay_) {
        ID3D12Resource* const from[3] = {f.hudless, f.frame, f.depth}; ID3D12Resource* const to[3] = {shown_.Get(), framed_.Get(), depth_.Get()};
        const int first = f.frame == f.hudless ? 1 : 0;  // (one texture for both: its change of state once)
        for (int i = 0; i < 3; ++i) { x[i] = change(to[i], kRead, kTo); x[3 + i] = change(from[i], kRead, kFrom); }
        if (first) x[4] = x[5];
        list->ResourceBarrier(6 - first, x);
        for (int i = 0; i < 3; ++i) list->CopyResource(to[i], from[i]);
        for (int i = 0; i < 6 - first; ++i) std::swap(x[i].Transition.StateBefore, x[i].Transition.StateAfter);
        list->ResourceBarrier(6 - first, x);
        copied_ = true;
    }
    x[0] = change(args_.Get(), kArgs, D3D12_RESOURCE_STATE_COMMON);
    list->ResourceBarrier(1, x);
    have_ = found_ = true;
    note_.clear();
    return true;
}

bool ObjectMotion::carry(ID3D12GraphicsCommandList* list, float t) {
    if (!found_ || !copied_) return false;
    if (std::abs(t) < 0.01f && !dirty_) return false;  // (where the game drew them: its own picture)
    k_.t = t;
    dirty_ = true;
    bind(list);
    D3D12_RESOURCE_BARRIER x[4] = {change(args_.Get(), D3D12_RESOURCE_STATE_COMMON, kArgs), change(shown_.Get(), kRead, kWrite), change(depth_.Get(), kRead, kWrite), change(framed_.Get(), kRead, kWrite)};
    list->ResourceBarrier(4, x);
    auto pass = [&](Pass which, UINT64 at) { list->SetPipelineState(pso_[which].Get()); list->ExecuteIndirect(indirect_.Get(), 1, args_.Get(), at, nullptr, 0); };
    pass(kClear, 12);
    settle(list);
    pass(kMove, 0);
    settle(list);
    pass(kShow, 12);
    pass(kDepth, 12);
    x[0] = change(args_.Get(), kArgs, D3D12_RESOURCE_STATE_COMMON); x[1] = change(shown_.Get(), kWrite, kRead); x[2] = change(depth_.Get(), kWrite, kRead); x[3] = change(framed_.Get(), kWrite, kRead);
    list->ResourceBarrier(4, x);
    return true;
}

}  // namespace fw
