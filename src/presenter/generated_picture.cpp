#include "presenter/generated_picture.hpp"
#include <cstring>
#include <memory>
#include <vector>

namespace fw {
namespace {
const char kShaderGenerated[] = R"(
cbuffer C : register(b0) {
    uint4 ext;           // the frame's area in depth and motion
    uint2 size;          // the picture's
    float2 mv_scale;     // motion -> shares of the picture, towards the frame before
    float back;
    uint flags;          // 1 depth inverted, 2 hands on the screen
};
Texture2D<float4> picture_t : register(t0);
Texture2D<float4> hudless_t : register(t1);
Texture2D<float4> ui_t : register(t2);
Texture2D<float> depth_t : register(t3);
Texture2D<float2> motion_t : register(t4);
Texture2D<float> cover_t : register(t5);
Texture2D<float4> tiles_t : register(t6);
Texture2D<float4> spread_t : register(t7);
Texture2D<float2> offset_t : register(t8);
RWTexture2D<float4> tiles_u : register(u0);
RWTexture2D<float4> spread_u : register(u1);
RWTexture2D<float2> offset_u : register(u2);
RWTexture2D<float> depth_u : register(u3);
RWTexture2D<float4> hudless_u : register(u4);
RWTexture2D<unorm float> cover_u : register(u5);
SamplerState lin : register(s0);

static const uint kTile = 16;  // (rendered pixels)
uint2 tiles() { return (ext.zw + kTile - 1) / kTile; }
float2 motion_at(int2 p) { return motion_t.Load(int3(int2(ext.xy) + p, 0)) * mv_scale; }
bool hand_at(int2 p) { return (flags & 2) && cover_t.Load(int3((float2(p) + 0.5) / float2(ext.zw) * float2(size), 0)) > 0; }

// Well inside the hands: S.T.A.L.K.E.R. 2's motion vectors have the scenery's motion - on a fast turn a hundred times theirs - up to 8
// pixels inside the outline. What is thinner than that (sights) takes the motion of the parts next to it.
bool inside(int2 p) {
    static const int2 ring[8] = {int2(9, 0), int2(-9, 0), int2(0, 9), int2(0, -9), int2(7, 7), int2(-7, 7), int2(7, -7), int2(-7, -7)};
    bool all_in = hand_at(p);
    [loop] for (int i = 0; i < 16 && all_in; ++i) {
        const int2 q = p + (i < 8 ? ring[i & 7] : ring[i & 7] / 2);  // (and halfway: a fork would pass between)
        if (all(q >= 0) && all(q < int2(ext.zw))) all_in = hand_at(q);  // (they go on past the picture's edge)
    }
    return all_in;
}

// The hands' motion, a tile at a time (their outline reaches a little past them: moved by the scenery's motion there, it would tear off),
// and whether the HUD is near.
groupshared float4 g_sum[64];
[numthreads(8, 8, 1)] void cs_gen_tiles(uint3 tile : SV_GroupID, uint3 at : SV_GroupThreadID, uint gi : SV_GroupIndex) {
    float4 sum = 0;
    [unroll] for (uint k = 0; k < 4; ++k) {
        const uint2 p = tile.xy * kTile + at.xy * 2 + uint2(k & 1, k >> 1);
        if (any(p >= ext.zw)) continue;
        const int2 out_at = int2((float2(p) + 0.5) / float2(ext.zw) * float2(size));
        if (inside(p)) sum += float4(motion_at(p), 0, 1);
        if (any(ui_t.Load(int3(out_at, 0)) > 0) || any(ui_t.Load(int3(out_at + 1, 0)) > 0)) sum.z += 1;  // (its thinnest lines are two pixels)
    }
    g_sum[gi] = sum;
    GroupMemoryBarrierWithGroupSync();
    if (gi) return;
    [loop] for (uint i = 1; i < 64; ++i) sum += g_sum[i];
    tiles_u[tile.xy] = sum.w >= 64 ? float4(sum.xy / sum.w, sum.z, sum.w / (kTile * kTile)) : float4(0, 0, sum.z, 0);
}
[numthreads(8, 8, 1)] void cs_gen_spread(uint3 id : SV_DispatchThreadID) {
    const int2 n = int2(tiles()), at = int2(id.xy);
    if (any(at >= n)) return;
    const float4 own = tiles_t.Load(int3(at, 0));
    float3 sum = 0;
    float hud = 0;
    [loop] for (int y = -6; y <= 6; ++y)
        [loop] for (int x = -6; x <= 6; ++x) {
            const int2 q = at + int2(x, y);
            if (any(q < 0) || any(q >= n)) continue;
            const float4 t = tiles_t.Load(int3(q, 0));
            const float d = dot(float2(x, y), float2(x, y));
            sum += float3(t.xy, 1) * (t.w / (d * d + 0.05));
            if (max(abs(x), abs(y)) <= 2) hud = max(hud, t.z);
        }
    spread_u[id.xy] = own.w >= 0.5 ? float4(own.xy, hud > 0, 1) : sum.z > 0 ? float4(sum.xy / sum.z, hud > 0, 1) : float4(0, 0, hud > 0, 0);
}
// Where the hands' pixel at uv in the made picture is in the real one. false: no hands near.
bool hand_from(float2 uv, out float2 there) {
    const float4 s = spread_t.SampleLevel(lin, uv * float2(ext.zw) / float2(tiles() * kTile), 0);
    there = uv - back * s.xy / max(s.w, 1e-3);
    return (flags & 2) && s.w > 0.01;
}

// Depth, and where in the real frame each point of the made picture is: p with p + back * motion(p) = q, looked for from q. Of the points
// looked at the one that lands nearest; none within two pixels - scenery the real frame has covered - the farthest looked at. The hands
// have their own motion and are left out of the search.
[numthreads(8, 8, 1)] void cs_gen_depth(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= ext.zw)) return;
    const float2 full = float2(ext.zw), q = (float2(id.xy) + 0.5) / full;
    const int2 top = int2(ext.zw) - 1;
    float2 there;
    if (hand_from(q, there) && cover_t.SampleLevel(lin, there, 0) > 0.5) {
        offset_u[id.xy] = there - q;
        depth_u[ext.xy + id.xy] = depth_t.Load(int3(int2(ext.xy) + clamp(int2(there * full), 0, top), 0));
        return;
    }
    const bool inverted = (flags & 1) != 0;
    float2 m = 0, uv = q;
    if (hand_at(clamp(int2(uv * full), 0, top))) {  // (behind the hands in the real frame: started off with the motion of what is beside them)
        bool found = false;
        [loop] for (int r = 12; r <= 96 && !found; r *= 2)
            [loop] for (int k = 0; k < 8 && !found; ++k) {
                static const int2 ring[8] = {int2(1, 0), int2(-1, 0), int2(0, -1), int2(0, 1), int2(1, -1), int2(-1, -1), int2(1, 1), int2(-1, 1)};
                const int2 p = int2(id.xy) + ring[k] * r;
                if (all(p >= 0) && all(p <= top) && !hand_at(p)) { m = motion_at(p); found = true; }
            }
        uv = q - back * m;
    }
    float best = 1e30, best_z = depth_t.Load(int3(ext.xy + id.xy, 0)), far_z = inverted ? 1e30 : -1e30;
    float2 best_uv = uv;
    [loop] for (int i = 0; i < 7; ++i) {
        const int2 p = clamp(int2(floor(uv * full)), 0, top);
        if (!hand_at(p)) {
            m = motion_at(p);
            const float d = depth_t.Load(int3(int2(ext.xy) + p, 0));
            const float2 at = (float2(p) + 0.5) / full;
            const float miss = length((at + back * m - q) * full);
            if (miss < best) { best = miss; best_z = d; best_uv = q - back * m; }
            far_z = inverted ? min(far_z, d) : max(far_z, d);
            if (miss < 0.75) break;
        }
        uv = q - back * m;
    }
    depth_u[ext.xy + id.xy] = best <= 2 || abs(far_z) > 1e29 ? best_z : far_z;
    offset_u[id.xy] = best_uv - q;
}

// The HUD out of the picture, and the hands' outline in it.
[numthreads(8, 8, 1)] void cs_gen_picture(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    const float2 q = (float2(id.xy) + 0.5) / float2(size);
    float2 there;
    const float cover = hand_from(q, there) ? cover_t.SampleLevel(lin, there, 0) : 0;
    if (flags & 2) cover_u[id.xy] = cover;
    const float4 c = picture_t.Load(int3(id.xy, 0));
    const uint2 r = min(uint2(q * float2(ext.zw)), ext.zw - 1);
    if (spread_t.Load(int3(r / kTile, 0)).z <= 0) { hudless_u[id.xy] = c; return; }
    // c = scene * (1 - a) + ui, solved for the scene where the HUD lets enough through; the real frame's from where that point is there
    // where it covers it - and where the made picture has something else near the HUD: a part of it that moves (a compass) is drawn in between.
    const float4 ui = ui_t.Load(int3(id.xy, 0));
    const float2 from = q + offset_t.Load(int3(r, 0));
    const float3 under = hudless_t.SampleLevel(lin, from, 0).rgb;
    float3 scene = ui.a < 0.97 ? max((c.rgb - ui.rgb) / (1 - ui.a), 0) : under;
    scene = lerp(scene, under, saturate((ui.a - 0.1) / 0.3));
    const float3 off = abs(scene - under);
    // (not seen in the real frame: the hands are before it there, or it has left the picture)
    const bool seen = all(from >= 0) && all(from <= 1) && (!(flags & 2) || cover_t.SampleLevel(lin, from, 0) <= 0);
    if (!seen) scene = ui.a < 0.97 ? max((c.rgb - ui.rgb) / (1 - ui.a), 0) : c.rgb;
    else if (cover <= 0) scene = lerp(scene, under, saturate((max(off.r, max(off.g, off.b)) - 0.06) / 0.06));
    hudless_u[id.xy] = float4(scene, c.a);
}
)";
const char* const kEntries[] = {"cs_gen_tiles", "cs_gen_spread", "cs_gen_depth", "cs_gen_picture"};
struct Constants { std::uint32_t ext[4], size[2]; float mv_scale[2], back; std::uint32_t flags; };
constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
}  // namespace

const char* GeneratedPicture::shaders() { return kShaderGenerated; }

bool GeneratedPicture::pipelines(ID3D12Device* device, const Compile& compile) {
    if (heap_) return true;
    if (failed_) return false;
    failed_ = true;  // (tried once)
    const D3D12_DESCRIPTOR_RANGE ranges[2] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kSrvs, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, kUavs, 0, 0, kSrvs}};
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
        FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_)))) { note_ = "root signature"; return false; }
    for (unsigned i = 0; i < kPasses; ++i) {
        std::string error;
        const auto code = compile(kEntries[i], error);
        if (!code) { note_ = error; return false; }
        D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
        d.pRootSignature = root_.Get();
        d.CS = {code->GetBufferPointer(), code->GetBufferSize()};
        if (FAILED(device->CreateComputePipelineState(&d, IID_PPV_ARGS(pso_[i].ReleaseAndGetAddressOf())))) { note_ = std::string(kEntries[i]) + " pipeline"; return false; }
    }
    const D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kTables * (kSrvs + kUavs), D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap_)))) { note_ = "descriptors"; return false; }
    failed_ = false;
    return true;
}

void GeneratedPicture::release(const Retire& retire) {
    for (Texture* t : {std::addressof(tiles_), std::addressof(spread_), std::addressof(offset_), std::addressof(depth_), std::addressof(hudless_), std::addressof(cover_)})
        if (*t) { retire(*t); t->Reset(); }
    has_cover_ = false;
}

bool GeneratedPicture::run(ID3D12Device* device, ID3D12GraphicsCommandList* list, const Frame& f, const Compile& compile, const Retire& retire) {
    has_cover_ = false;
    if (!f.picture || !f.hudless || !f.ui || !f.depth || !f.motion || !f.depth_rect[2] || !f.depth_rect[3]) { note_ = "missing inputs"; return false; }
    const auto c = f.picture->GetDesc(), h = f.hudless->GetDesc(), u = f.ui->GetDesc(), z = f.depth->GetDesc(), v = f.motion->GetDesc();
    auto same = [&](const D3D12_RESOURCE_DESC& d) { return d.Width == c.Width && d.Height == c.Height; };
    auto holds = [&](const D3D12_RESOURCE_DESC& d) { return f.depth_rect[0] + f.depth_rect[2] <= d.Width && f.depth_rect[1] + f.depth_rect[3] <= d.Height; };
    if (!same(h) || !same(u) || !holds(z) || !holds(v) || z.Format != DXGI_FORMAT_R32_FLOAT || (f.cover && !same(f.cover->GetDesc()))) { note_ = "sizes or formats"; return false; }
    if (!pipelines(device, compile)) return false;
    auto make = [&](Texture& t, UINT64 w, UINT height, DXGI_FORMAT format) {
        if (t) {
            const auto d = t->GetDesc();
            if (d.Width == w && d.Height == height && d.Format == format) return true;
            retire(t);
            t.Reset();
        }
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = height; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = format; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        return SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, kRead, nullptr, IID_PPV_ARGS(t.ReleaseAndGetAddressOf())));
    };
    const UINT tw = (f.depth_rect[2] + 15) / 16, th = (f.depth_rect[3] + 15) / 16;
    if (!make(tiles_, tw, th, DXGI_FORMAT_R16G16B16A16_FLOAT) || !make(spread_, tw, th, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
        !make(offset_, f.depth_rect[2], f.depth_rect[3], DXGI_FORMAT_R16G16_FLOAT) || !make(depth_, z.Width, z.Height, DXGI_FORMAT_R32_FLOAT) ||
        !make(hudless_, c.Width, c.Height, h.Format) || !make(cover_, c.Width, c.Height, DXGI_FORMAT_R8_UNORM)) { release(retire); note_ = "its textures could not be made"; return false; }

    Constants k{};
    std::memcpy(k.ext, f.depth_rect, sizeof(k.ext));
    k.size[0] = UINT(c.Width); k.size[1] = c.Height;
    k.mv_scale[0] = f.motion_scale[0]; k.mv_scale[1] = f.motion_scale[1];
    k.back = f.back;
    k.flags = (f.depth_inverted ? 1u : 0u) | (f.cover ? 2u : 0u);
    table_ = (table_ + 1) % kTables;
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto cpu = heap_->GetCPUDescriptorHandleForHeapStart();
    auto gpu = heap_->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += SIZE_T(table_) * (kSrvs + kUavs) * step;
    gpu.ptr += UINT64(table_) * (kSrvs + kUavs) * step;
    D3D12_SHADER_RESOURCE_VIEW_DESC none{};  // (no hands: a view of nothing)
    none.Format = DXGI_FORMAT_R8_UNORM; none.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    none.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; none.Texture2D.MipLevels = 1;
    for (ID3D12Resource* r : {f.picture, f.hudless, f.ui, f.depth, f.motion, f.cover, tiles_.Get(), spread_.Get(), offset_.Get()}) { device->CreateShaderResourceView(r, r ? nullptr : &none, cpu); cpu.ptr += step; }
    for (ID3D12Resource* r : {tiles_.Get(), spread_.Get(), offset_.Get(), depth_.Get(), hudless_.Get(), cover_.Get()}) { device->CreateUnorderedAccessView(r, nullptr, nullptr, cpu); cpu.ptr += step; }
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root_.Get());
    list->SetComputeRootDescriptorTable(1, gpu);
    list->SetComputeRoot32BitConstants(0, sizeof(k) / 4, &k, 0);
    auto pass = [&](unsigned which, std::vector<ID3D12Resource*> out, UINT gx, UINT gy) {
        std::vector<D3D12_RESOURCE_BARRIER> b;
        for (ID3D12Resource* r : out) {
            D3D12_RESOURCE_BARRIER x{};
            x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, kRead, kWrite};
            b.push_back(x);
        }
        list->ResourceBarrier(UINT(b.size()), b.data());
        list->SetPipelineState(pso_[which].Get());
        list->Dispatch(gx, gy, 1);
        for (auto& x : b) std::swap(x.Transition.StateBefore, x.Transition.StateAfter);
        list->ResourceBarrier(UINT(b.size()), b.data());
    };
    pass(0, {tiles_.Get()}, tw, th);  // (a group a tile)
    pass(1, {spread_.Get()}, (tw + 7) / 8, (th + 7) / 8);
    pass(2, {offset_.Get(), depth_.Get()}, (k.ext[2] + 7) / 8, (k.ext[3] + 7) / 8);
    pass(3, {hudless_.Get(), cover_.Get()}, (k.size[0] + 7) / 8, (k.size[1] + 7) / 8);
    has_cover_ = f.cover != nullptr;
    note_.clear();
    return true;
}

}  // namespace fw
