#include "presenter/render/picture_watch.hpp"
#include <algorithm>
#include <cstring>
#include <utility>

namespace fw {
namespace {
constexpr char kShaderWatch[] = R"(
cbuffer K : register(b0) {
    row_major float4x4 to_prev;  // clip -> the frame before's clip (row vectors)
    uint2 size, tiles;           // the small picture; 32 pixel tiles of it
    uint4 ext;                   // the frame's area in the depth
    uint flags, turn;            // 1 linear light, 2 something is held; which of four pixels
    float further, less;
};
Texture2D<float4> picture_t : register(t0);
Texture2D<float> held_t : register(t1);
Texture2D<float> depth_t : register(t2);
Texture2D<float4> now_t : register(t3);      // brightness, held, red and blue less the brightness
Texture2D<float> now_mean_t : register(t4);  // brightness of blocks of 8
Texture2D<float4> before_t : register(t5);
Texture2D<float> before_mean_t : register(t6);
RWTexture2D<float4> now_u : register(u0);
RWTexture2D<float> mean_u : register(u1);
RWStructuredBuffer<uint> sums_u : register(u2);
RWStructuredBuffer<uint> show_u : register(u3);
SamplerState linear_s : register(s0);

groupshared float g_light[64];
[numthreads(8, 8, 1)] void cs_pw_small(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint at : SV_GroupIndex) {
    const uint2 p = min(id.xy, size - 1);
    const float2 uv = (float2(p) + 0.5) / float2(size);
    float3 c = max(picture_t.SampleLevel(linear_s, uv, 0).rgb, 0);
    if (flags & 1) c = pow(c, 1 / 2.2);
    const float light = min(dot(c, float3(0.299, 0.587, 0.114)), 2);
    // (the largest of what the small pixel stands for: a thin sight is held as a whole)
    float held = 0;
    if (flags & 2) {
        uint w, h;
        held_t.GetDimensions(w, h);
        const float2 step = 0.25 / float2(size);
        for (int k = 0; k < 4; ++k) held = max(held, held_t.Load(int3((uv + step * float2(k & 1 ? 1 : -1, k & 2 ? 1 : -1)) * float2(w, h), 0)));
    }
    if (all(id.xy < size)) now_u[id.xy] = float4(light, held > 0.5 ? 1 : 0, c.r - light, c.b - light);
    g_light[at] = light;
    GroupMemoryBarrierWithGroupSync();
    if (at == 0) {
        float sum = 0;
        for (uint k = 0; k < 64; ++k) sum += g_light[k];
        mean_u[group.xy] = sum / 64;
    }
}

static const uint kValues = 9;
static const float kScale = 1024;
groupshared uint g_sum[kValues];
float2 mean_at(float2 p) { return p / 8 / float2((size + 7) / 8); }   // (small picture position -> uv in the blocks)
bool outside(float2 uv) { return any(uv < 0) || any(uv > 1); }

// What the image before shows at uv, against what the new one has: its detail, and in part its brightness (light changes by itself).
float off(float2 uv, float light, float detail) {
    const float b = before_t.SampleLevel(linear_s, uv, 0).x;
    return abs(b - before_mean_t.SampleLevel(linear_s, mean_at(uv * float2(size)), 0) - detail) + 0.35 * abs(b - light);
}
bool held_at(float2 uv) { return before_t.SampleLevel(linear_s, uv, 0).y > 0.05; }
float2 place(float4 q) { return float2(q.x / q.w * 0.5 + 0.5, 0.5 - q.y / q.w * 0.5); }

[numthreads(16, 16, 1)] void cs_pw_judge(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint at : SV_GroupIndex) {
    if (at < kValues) g_sum[at] = 0;
    GroupMemoryBarrierWithGroupSync();
    const uint2 p = id.xy * 2 + uint2(turn & 1, turn >> 1);
    if (all(p < size)) {
        const float2 uv = (float2(p) + 0.5) / float2(size);
        const float d = depth_t.Load(int3(int2(ext.xy) + min(int2(uv * float2(ext.zw)), int2(ext.zw) - 1), 0));
        const float4 here = float4(uv.x * 2 - 1, 1 - uv.y * 2, d, 1), q = mul(here, to_prev);
        const bool held = before_t.Load(int3(p, 0)).y > 0.5;
        InterlockedAdd(g_sum[6], held ? 1u : 0u);
        const float4 more = lerp(here, q, further), little = lerp(here, q, less);
        if (q.w > 0 && more.w > 0 && little.w > 0) {
            const float2 from = place(q), a = place(more), b = place(little);
            // (not in the image before: past its edge, or behind what was held there)
            if (outside(from) || outside(a) || (!held && held_at(from))) InterlockedAdd(g_sum[7], 1);
            else {
                const float light = now_t.Load(int3(p, 0)).x, detail = light - now_mean_t.SampleLevel(linear_s, mean_at(float2(p) + 0.5), 0);
                const float turned = off(from, light, detail), still = off(uv, light, detail);
                const float v[5] = {held ? still : turned, turned, still, off(a, light, detail), off(b, light, detail)};
                InterlockedAdd(g_sum[0], 1);
                for (uint k = 0; k < 5; ++k) InterlockedAdd(g_sum[1 + k], uint(min(v[k], 4) * kScale + 0.5));
                InterlockedAdd(g_sum[8], uint(min(length((from - uv) * float2(size)), 1000) * 16 + 0.5));
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (at < kValues && all(group.xy < tiles)) sums_u[(group.y * tiles.x + group.x) * kValues + at] = g_sum[at];
}

uint packed(float4 t, uint flag) {
    const float r = t.x + t.z, b = t.x + t.w, g = (t.x - 0.299 * r - 0.114 * b) / 0.587;
    const uint3 v = uint3(saturate(float3(r, g, b)) * 255 + 0.5);
    return v.r | v.g << 8 | v.b << 16 | flag << 24;
}
[numthreads(8, 8, 1)] void cs_pw_show(uint3 id : SV_DispatchThreadID) {
    const uint2 p = id.xy;
    if (any(p >= size)) return;
    const float2 uv = (float2(p) + 0.5) / float2(size);
    const float d = depth_t.Load(int3(int2(ext.xy) + min(int2(uv * float2(ext.zw)), int2(ext.zw) - 1), 0));
    const float4 q = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, d, 1), to_prev), own = before_t.Load(int3(p, 0));
    const float2 from = q.w > 0 ? place(q) : float2(-1, -1);
    const bool held = own.y > 0.5, unknown = !held && (outside(from) || held_at(from));
    show_u[p.y * size.x + p.x] = unknown ? 2u << 24 : packed(held ? own : before_t.SampleLevel(linear_s, from, 0), held ? 1 : 0);
    show_u[(p.y + size.y) * size.x + p.x] = packed(now_t.Load(int3(p, 0)), 0);
}
)";
const char* const kEntries[] = {"cs_pw_small", "cs_pw_judge", "cs_pw_show"};
enum Pass { kSmall, kJudge, kShow, kPassCount };
static_assert(PictureJudge::kValues == 9 && PictureJudge::kScale == 1024 && PictureJudge::kHeld == 6 && PictureJudge::kLost == 7 && PictureJudge::kShift == 8);
static_assert(PictureWatch::kTile == 32);

D3D12_RESOURCE_BARRIER change(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
    D3D12_RESOURCE_BARRIER x{};
    x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
    return x;
}
constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
               kFrom = D3D12_RESOURCE_STATE_COPY_SOURCE, kTo = D3D12_RESOURCE_STATE_COPY_DEST;
}  // namespace

const char* PictureWatch::shaders() { return kShaderWatch; }

bool PictureWatch::prepare(ID3D12Device* device, const Compile& compile) {
    if (!device) { note_ = "missing device"; return false; }
    return pipelines(device, compile);
}

bool PictureWatch::pipelines(ID3D12Device* device, const Compile& compile) {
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
    const D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kTables * kViews, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap_)))) return fail("descriptors");
    pipeline_note_.clear();
    note_.clear();
    failed_ = false;
    return true;
}

bool PictureWatch::textures(ID3D12Device* device, const Retire& retire, bool show) {
    // One a call: all six at once kept a refresh waiting for up to 2 ms, and a look of the light check starts with that in the middle of play.
    bool made = false, more = false;
    const auto create = [&](Texture& t, D3D12_HEAP_TYPE type, const D3D12_RESOURCE_DESC& d, D3D12_RESOURCE_STATES state) {
        if (made) { more = true; return false; }
        made = true;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = type;
        have_ = false;
        return SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(t.ReleaseAndGetAddressOf())));
    };
    const auto make = [&](Texture& t, UINT w, UINT h, DXGI_FORMAT format) {
        if (t) {
            const auto d = t->GetDesc();
            if (d.Width == w && d.Height == h) return true;
            retire(t);
            t.Reset();
        }
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = format; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        return create(t, D3D12_HEAP_TYPE_DEFAULT, d, kRead);
    };
    const auto buffer = [&](Texture& t, UINT64 bytes, bool back) {
        if (t && t->GetDesc().Width == bytes) return true;
        if (t) { retire(t); t.Reset(); }
        if (std::addressof(t) == std::addressof(readback_)) { mapped_ = nullptr; for (bool& p : pending_) p = false; }
        if (std::addressof(t) == std::addressof(show_back_)) show_slot_ = -1;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = bytes; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; d.Flags = back ? D3D12_RESOURCE_FLAG_NONE : D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        return create(t, back ? D3D12_HEAP_TYPE_READBACK : D3D12_HEAP_TYPE_DEFAULT, d, back ? kTo : D3D12_RESOURCE_STATE_COMMON);
    };
    const UINT w = k_.size[0], h = k_.size[1];
    const UINT64 bytes = UINT64(k_.tiles[0]) * k_.tiles[1] * PictureJudge::kValues * 4;
    const bool ok = make(small_[0], w, h, DXGI_FORMAT_R16G16B16A16_FLOAT) && make(small_[1], w, h, DXGI_FORMAT_R16G16B16A16_FLOAT) &&
                    make(mean_[0], (w + 7) / 8, (h + 7) / 8, DXGI_FORMAT_R16_FLOAT) && make(mean_[1], (w + 7) / 8, (h + 7) / 8, DXGI_FORMAT_R16_FLOAT) &&
                    buffer(sums_, bytes, false) && buffer(readback_, bytes * kSlots, true);
    if (!ok && more) { for (bool& p : pending_) p = false; note_.clear(); return false; }  // (sums of another size are no use)
    if (!ok) { release(retire); note_ = "its textures could not be made"; return false; }
    // (some megabytes, only once something was found; without them it judges on)
    if (show) {
        const bool had = have_;
        if ((!buffer(show_, UINT64(w) * h * 8, false) || !buffer(show_back_, UINT64(w) * h * 8, true)) && !more) for (Texture* t : {std::addressof(show_), std::addressof(show_back_)}) if (*t) { retire(*t); t->Reset(); }
        have_ = had;
    }
    if (!mapped_) {
        void* p = nullptr;
        if (SUCCEEDED(readback_->Map(0, nullptr, &p))) mapped_ = static_cast<const std::uint32_t*>(p);
    }
    return true;
}

void PictureWatch::release(const Retire& retire) {
    for (Texture* t : {small_, small_ + 1, mean_, mean_ + 1, std::addressof(sums_), std::addressof(readback_), std::addressof(show_), std::addressof(show_back_)})
        if (*t) { retire(*t); t->Reset(); }
    mapped_ = nullptr;
    show_slot_ = -1;
    for (bool& p : pending_) p = false;
    forget();
}

const std::uint32_t* PictureWatch::read(unsigned slot) {
    if (slot >= kSlots || !std::exchange(pending_[slot], false) || !mapped_) return nullptr;
    return mapped_ + std::size_t(slot) * k_.tiles[0] * k_.tiles[1] * PictureJudge::kValues;
}

bool PictureWatch::shown(unsigned slot, std::vector<std::uint32_t>& px) {
    if (show_slot_ != int(slot) || !show_back_) return false;
    show_slot_ = -1;
    const std::size_t n = std::size_t(k_.size[0]) * k_.size[1] * 2;
    const D3D12_RANGE all{0, n * 4}, none{0, 0};
    void* p = nullptr;
    if (show_back_->GetDesc().Width != n * 4 || FAILED(show_back_->Map(0, &all, &p))) return false;
    px.assign(static_cast<const std::uint32_t*>(p), static_cast<const std::uint32_t*>(p) + n);
    show_back_->Unmap(0, &none);
    return true;
}

bool PictureWatch::run(ID3D12Device* device, ID3D12GraphicsCommandList* list, const Frame& f, unsigned slot, const Compile& compile, const Retire& retire) {
    if (!f.picture || !f.depth || !f.depth_rect[2] || !f.depth_rect[3] || slot >= kSlots) { note_ = "missing inputs"; have_ = false; return false; }
    const auto c = f.picture->GetDesc(), z = f.depth->GetDesc();
    const std::uint32_t* r = f.depth_rect;
    if (r[0] + r[2] > z.Width || r[1] + r[3] > z.Height) { note_ = "sizes"; have_ = false; return false; }
    if (!pipelines(device, compile)) { have_ = false; return false; }
    const std::uint32_t by = divide(c.Width);
    k_.size[0] = std::max(UINT(c.Width) / by, 1u); k_.size[1] = std::max(c.Height / by, 1u);
    k_.tiles[0] = (k_.size[0] + kTile - 1) / kTile; k_.tiles[1] = (k_.size[1] + kTile - 1) / kTile;
    if (!textures(device, retire, f.show)) return false;
    pending_[slot] = false;
    if (show_slot_ == int(slot)) show_slot_ = -1;
    const unsigned was = now_;
    now_ ^= 1;
    std::memcpy(k_.to_prev, f.clip_to_prev, sizeof(k_.to_prev));
    std::memcpy(k_.ext, r, sizeof(k_.ext));
    k_.flags = (f.linear ? 1u : 0u) | (f.held ? 2u : 0u);
    k_.turn = (k_.turn + 1) & 3;
    k_.further = kFurther; k_.less = kLess;

    table_ = (table_ + 1) % kTables;
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto cpu = heap_->GetCPUDescriptorHandleForHeapStart();
    cpu.ptr += SIZE_T(table_) * kViews * step;
    ID3D12Resource* const held = f.held ? f.held : f.depth;  // (bound, never read)
    for (ID3D12Resource* t : {f.picture, held, f.depth, small_[now_].Get(), mean_[now_].Get(), small_[was].Get(), mean_[was].Get()}) { device->CreateShaderResourceView(t, nullptr, cpu); cpu.ptr += step; }
    for (ID3D12Resource* t : {small_[now_].Get(), mean_[now_].Get()}) { device->CreateUnorderedAccessView(t, nullptr, nullptr, cpu); cpu.ptr += step; }
    D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
    u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    u.Buffer.NumElements = UINT(sums_->GetDesc().Width / 4);
    u.Buffer.StructureByteStride = 4;
    device->CreateUnorderedAccessView(sums_.Get(), nullptr, &u, cpu);
    cpu.ptr += step;
    if (show_) u.Buffer.NumElements = UINT(show_->GetDesc().Width / 4);
    device->CreateUnorderedAccessView(show_.Get(), nullptr, &u, cpu);

    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root_.Get());
    auto gpu = heap_->GetGPUDescriptorHandleForHeapStart();
    gpu.ptr += UINT64(table_) * kViews * step;
    list->SetComputeRootDescriptorTable(1, gpu);
    list->SetComputeRoot32BitConstants(0, sizeof(k_) / 4, &k_, 0);
    D3D12_RESOURCE_BARRIER x[2] = {change(small_[now_].Get(), kRead, kWrite), change(mean_[now_].Get(), kRead, kWrite)};
    list->ResourceBarrier(2, x);
    list->SetPipelineState(pso_[kSmall].Get());
    list->Dispatch((k_.size[0] + 7) / 8, (k_.size[1] + 7) / 8, 1);
    for (auto& b : x) std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    list->ResourceBarrier(2, x);
    if (have_ && !f.cut) {
        x[0] = change(sums_.Get(), D3D12_RESOURCE_STATE_COMMON, kWrite);
        list->ResourceBarrier(1, x);
        list->SetPipelineState(pso_[kJudge].Get());
        list->Dispatch(k_.tiles[0], k_.tiles[1], 1);  // (a group a tile: every second pixel each way)
        x[0] = change(sums_.Get(), kWrite, kFrom);
        list->ResourceBarrier(1, x);
        const UINT64 bytes = sums_->GetDesc().Width;
        list->CopyBufferRegion(readback_.Get(), slot * bytes, sums_.Get(), 0, bytes);
        x[0] = change(sums_.Get(), kFrom, D3D12_RESOURCE_STATE_COMMON);
        list->ResourceBarrier(1, x);
        pending_[slot] = true;
        if (f.show && show_ && show_back_ && show_slot_ < 0) {
            x[0] = change(show_.Get(), D3D12_RESOURCE_STATE_COMMON, kWrite);
            list->ResourceBarrier(1, x);
            list->SetPipelineState(pso_[kShow].Get());
            list->Dispatch((k_.size[0] + 7) / 8, (k_.size[1] + 7) / 8, 1);
            x[0] = change(show_.Get(), kWrite, kFrom);
            list->ResourceBarrier(1, x);
            list->CopyResource(show_back_.Get(), show_.Get());
            x[0] = change(show_.Get(), kFrom, D3D12_RESOURCE_STATE_COMMON);
            list->ResourceBarrier(1, x);
            show_slot_ = int(slot);
        }
    }
    have_ = true;
    note_.clear();
    return true;
}

}  // namespace fw
