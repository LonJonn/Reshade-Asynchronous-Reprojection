#include "presenter/render/edge_fill.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include "shared/camera_motion.hpp"

namespace fw {
namespace {
const char kShaderEdges[] = R"(
cbuffer C : register(b0) {
    row_major float4x4 to_frame;     // the shown view's clip space -> the frame's (row vectors)
    row_major float4x4 from_frame;
    uint2 size;                      // the picture's
    uint flags;                      // 1 depth inverted, 2 a depth, 4 a UI layer, 8 premultiplied, 16 a mask
    uint unused;
    uint4 ext;                       // the frame's area in the depth
    uint2 first, count;              // the pixels to look at
};
Texture2D<float4> scene_t : register(t0);
Texture2D<float4> ui_t : register(t1);
Texture2D<float> mask_t : register(t2);
Texture2D<float> depth_t : register(t3);
RWTexture2D<float4> out_u : register(u0);

static const float kBand = 1.5, kMost = 0.4;

// Along one line of the picture (clip -1 to 1): where on it the frame ends. at0, slope: the frame's clip position and w there, linear in v.
// past < 0: not short of anything on that side.
float strip(float4 at0, float4 slope, int axis, float side) {
    const float a = side * at0[axis] - at0.w, b = side * slope[axis] - slope.w;   // (above 0: past the frame's edge)
    if (a + b * side <= 0 || b * side <= 0) return 0;                              // (at the picture's own edge)
    return 1 + side * a / b;                                                       // (clip units from there to where it is 0)
}
// v moved inwards: the band of kBand strips and the strip itself get what the band alone holds. how: 0 at its start, 1 well inside.
float stretched(float v, float at_low, float at_high, float px, inout float how) {
    [unroll] for (int i = 0; i < 2; ++i) {
        const float side = i ? 1 : -1;
        float s = i ? at_high : at_low;
        if (s <= 0 || s > 2 * kMost) continue;
        s += min(s, 3 * px);                      // (the frame's outermost pixels are not used: the upscaler has least to go on there)
        const float b = kBand * s, all = b + s, u = side * v - (1 - all);
        if (u <= 0) continue;
        const float k = u / all;
        how = max(how, smoothstep(0, 0.35, u / b));
        return side * (1 - all + all * k * (1 - k * s / all));
    }
    return v;
}
[numthreads(8, 8, 1)] void cs_edge_stretch(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= count)) return;
    const int3 p = int3(id.xy + first, 0);
    if ((flags & 16) && mask_t.Load(p) > 0) return;
    const float2 clip = (float2(p.xy) + 0.5) / size * float2(2, -2) + float2(-1, 1);
    const float far_z = (flags & 1) ? 0 : 1;
    const float4 base = to_frame[2] * far_z + to_frame[3], row = base + to_frame[1] * clip.y, column = base + to_frame[0] * clip.x;
    float how = 0;
    float2 v = clip;
    v.x = stretched(clip.x, strip(row, to_frame[0], 0, -1), strip(row, to_frame[0], 0, 1), 2.0 / size.x, how);
    v.y = stretched(clip.y, strip(column, to_frame[1], 1, -1), strip(column, to_frame[1], 1, 1), 2.0 / size.y, how);
    if (how <= 0) return;
    // Where that point of the view is in the frame: as if far away, then with the depth found there.
    float z = far_z;
    float2 uv = 0;
    [loop] for (int i = 0; i < 4; ++i) {
        const float4 q = mul(float4(v, z, 1), to_frame);
        if (q.w <= 0) return;
        uv = saturate(q.xy / q.w * float2(0.5, -0.5) + 0.5);
        if (!(flags & 2) || i == 3) break;
        const float there = depth_t.Load(int3(ext.xy + min(uint2(uv * ext.zw), ext.zw - 1), 0));
        const float4 r = mul(float4(uv * float2(2, -2) + float2(-1, 1), there, 1), from_frame);
        if (r.w <= 0) break;
        z = saturate(r.z / r.w);
    }
    const float2 s = clamp(uv * size - 0.5, 0, float2(size) - 1);
    const int2 a = int2(s), b = min(a + 1, int2(size) - 1);
    const float2 f = s - a;
    if ((flags & 16) && mask_t.Load(int3(a, 0)) + mask_t.Load(int3(b, 0)) > 0) return;   // (what stays where it is, is no scenery to stretch)
    float3 c = lerp(lerp(scene_t.Load(int3(a, 0)).rgb, scene_t.Load(int3(b.x, a.y, 0)).rgb, f.x),
                    lerp(scene_t.Load(int3(a.x, b.y, 0)).rgb, scene_t.Load(int3(b, 0)).rgb, f.x), f.y);
    if (flags & 4) {
        const float4 ui = ui_t.Load(p);
        c = c * (1 - saturate(ui.a)) + ui.rgb * ((flags & 8) ? 1 : ui.a);
    }
    const float4 was = out_u[p.xy];
    out_u[p.xy] = float4(lerp(was.rgb, c, how), was.a);
}
)";

struct Constants {
    float to_frame[16], from_frame[16];
    std::uint32_t size[2], flags, unused, ext[4], first[2], count[2];
};
static_assert(sizeof(Constants) == 44 * 4);
}  // namespace

const char* EdgeFill::shaders() { return kShaderEdges; }

bool EdgeFill::prepare(ID3D12Device* device, const Compile& compile) {
    if (heap_) return true;
    if (failed_ || !device) return false;
    failed_ = true;  // (tried once)
    const auto fail = [&](std::string why) { note_ = std::move(why); return false; };
    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kSrvs, 0, 0, 0};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, kSrvs};
    D3D12_ROOT_PARAMETER p[2]{};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p[0].Constants = {0, 0, sizeof(Constants) / 4};
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p[1].DescriptorTable = {2, ranges};
    const D3D12_ROOT_SIGNATURE_DESC rd{2, p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    Microsoft::WRL::ComPtr<ID3DBlob> blob, errors;
    if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
        FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_)))) return fail("root signature");
    std::string error;
    const auto code = compile("cs_edge_stretch", error);
    if (!code) return fail(std::move(error));
    D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root_.Get();
    d.CS = {code->GetBufferPointer(), code->GetBufferSize()};
    if (FAILED(device->CreateComputePipelineState(&d, IID_PPV_ARGS(pso_.ReleaseAndGetAddressOf())))) return fail("cs_edge_stretch pipeline");
    const D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kTables * kViews, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap_)))) return fail("descriptors");
    note_.clear();
    failed_ = false;
    return true;
}

bool EdgeFill::between(const float shown_view[16], const float frame_view[16], const float projection[16], float out[16]) {
    const M4 proj = m4_from(projection), view = m4_from(frame_view);
    M4 from_proj{}, from_view{};
    if (!invert(proj, from_proj) || !invert(m4_from(shown_view), from_view)) return false;
    for (int i = 0; i < 4; ++i) {
        const auto row = mul(mul(mul(from_proj[i], from_view), view), proj);
        for (int j = 0; j < 4; ++j) { out[i * 4 + j] = float(row[j]); if (!std::isfinite(out[i * 4 + j])) return false; }
    }
    return true;
}

void EdgeFill::bands(const float m[16], bool depth_inverted, double w, double h, std::uint32_t out[4]) {
    // The shader's strip(), at both ends of the picture's side: what it is widest at (it changes one way along it).
    const double far_z = depth_inverted ? 0 : 1, sizes[2] = {w, h};
    for (int i = 0; i < 4; ++i) out[i] = 0;
    for (int axis = 0; axis < 2; ++axis)
        for (int high = 0; high < 2; ++high) {
            const double side = high ? 1 : -1;
            double widest = 0;
            for (const double other : {-1.0, 1.0}) {
                const auto past = [&](int r) { return side * m[r * 4 + axis] - m[r * 4 + 3]; };
                const double a = past(2) * far_z + past(3) + past(1 - axis) * other, b = past(axis);
                if (a + b * side <= 0 || b * side <= 0) continue;
                const double s = 1 + side * a / b;
                if (std::isfinite(s)) widest = std::max(widest, s);
            }
            if (widest <= 0) continue;
            // (clip y runs up, pixels down)
            const int at = axis == 0 ? high : 2 + (1 - high);
            const double px = std::min(widest, 2 * kMost) * sizes[axis] / 2;
            out[at] = std::uint32_t(std::min(sizes[axis], std::ceil((px + std::min(px, 3.0)) * (1 + kBand)) + 1));
        }
}

bool EdgeFill::draw(ID3D12Device* device, ID3D12GraphicsCommandList* list, const Frame& f, const Compile& compile) {
    if (!f.scene || !f.output) return false;
    const auto o = f.output->GetDesc();
    const auto same = [&](ID3D12Resource* r) { const auto d = r->GetDesc(); return d.Width == o.Width && d.Height == o.Height; };
    if (!same(f.scene) || (f.ui && !same(f.ui)) || (f.mask && !same(f.mask)) || !(o.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) { note_ = "sizes"; return false; }
    std::uint32_t band[4];
    bands(f.to_frame, f.depth_inverted, double(o.Width), double(o.Height), band);
    if (!(band[0] | band[1] | band[2] | band[3])) return false;
    Constants k{};
    std::memcpy(k.to_frame, f.to_frame, sizeof(k.to_frame));
    M4 back{};
    if (!invert(m4_from(f.to_frame), back)) return false;
    for (int i = 0; i < 16; ++i) k.from_frame[i] = float(back[i / 4][i % 4]);
    if (!prepare(device, compile)) return false;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT s{o.Format, {}, {}};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &s, sizeof(s))) || !(s.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD)) { note_ = "the picture's format cannot be read back"; return false; }
    bool depth = f.depth && f.depth_rect[2] && f.depth_rect[3];
    if (depth) { const auto z = f.depth->GetDesc(); depth = z.Format == DXGI_FORMAT_R32_FLOAT && f.depth_rect[0] + f.depth_rect[2] <= z.Width && f.depth_rect[1] + f.depth_rect[3] <= z.Height; }
    k.size[0] = UINT(o.Width); k.size[1] = o.Height;
    k.flags = (f.depth_inverted ? 1u : 0u) | (depth ? 2u : 0u) | (f.ui ? 4u : 0u) | (f.premultiplied ? 8u : 0u) | (f.mask ? 16u : 0u);
    std::memcpy(k.ext, f.depth_rect, sizeof(k.ext));

    // (a table per refresh in flight)
    table_ = (table_ + 1) % kTables;
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto cpu = heap_->GetCPUDescriptorHandleForHeapStart();
    auto gpu = heap_->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += SIZE_T(table_) * kViews * step;
    gpu.ptr += UINT64(table_) * kViews * step;
    for (ID3D12Resource* r : {f.scene, f.ui ? f.ui : f.scene, f.mask ? f.mask : f.scene, depth ? f.depth : f.scene}) { device->CreateShaderResourceView(r, nullptr, cpu); cpu.ptr += step; }
    device->CreateUnorderedAccessView(f.output, nullptr, nullptr, cpu);
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root_.Get());
    list->SetComputeRootDescriptorTable(1, gpu);
    list->SetPipelineState(pso_.Get());
    D3D12_RESOURCE_BARRIER done{};
    done.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    done.UAV.pResource = f.output;
    list->ResourceBarrier(1, &done);  // (the warp's writes)
    // The sides from top to bottom, then what is left of the top and the bottom between them: every pixel once.
    const UINT w = k.size[0], h = k.size[1], left = std::min(band[0], w), right = std::min(band[1], w - left), top = std::min(band[2], h), bottom = std::min(band[3], h - top);
    const UINT rects[4][4] = {{0, 0, left, h}, {w - right, 0, right, h}, {left, 0, w - left - right, top}, {left, h - bottom, w - left - right, bottom}};
    for (const auto& r : rects) {
        if (!r[2] || !r[3]) continue;
        k.first[0] = r[0]; k.first[1] = r[1]; k.count[0] = r[2]; k.count[1] = r[3];
        list->SetComputeRoot32BitConstants(0, sizeof(k) / 4, &k, 0);
        list->Dispatch((r[2] + 7) / 8, (r[3] + 7) / 8, 1);
    }
    list->ResourceBarrier(1, &done);
    note_.clear();
    return true;
}

}  // namespace fw
