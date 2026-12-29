#include "presenter/render/world_marks.hpp"
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace fw {
namespace {
const char kShaderMarks[] = R"(
cbuffer C : register(b0) {
    row_major float4x4 to_prev;     // the picture's clip space -> that of the frame before (row vectors)
    row_major float3x4 to_scene;    // pixels: the view the HUD was drawn for -> the picture's (rows 0-2, xyz)
    row_major float3x4 to_hud;      // ...and back
    row_major float3x4 was_to_hud;  // ...in the frame before
    uint2 size;                     // the picture's
    uint flags;                     // 1 a frame before to read, 2 the two views are one, 4 the hands' coverage given; cs_mark_lay: 8 out of the
                                    // layer altogether, 16 onto the hands' layer instead
    uint unused;
    uint4 ext;                      // the frame's area in the depth
};
Texture2D<float4> hud_t : register(t0);
Texture2D<float2> small_t : register(t1);      // the layer in cells of 4x4: coverage, brightness
Texture2D<float2> was_small_t : register(t2);
Texture2D<uint> votes_t : register(t3);        // a tile of 8x8 cells: votes for "moves with the scenery", kStill, kDrawn
Texture2D<uint> was_votes_t : register(t4);
Texture2D<float> depth_t : register(t5);
Texture2D<float> cover_t : register(t6);
Texture2D<uint> marks_t : register(t7);
RWTexture2D<unorm float2> small_u : register(u0);
RWTexture2D<uint> votes_u : register(u1);
RWTexture2D<uint> marks_u : register(u2);
RWTexture2D<float4> lifted_u : register(u3);   // the marks alone, where their objects are in the picture
RWTexture2D<float4> scene_u : register(u4);
RWTexture2D<float4> layer_u : register(u5);

static const uint kStill = 256, kDrawn = 512, kNeeded = 2, kMost = 6;
float2 at(row_major float3x4 m, float2 p) { const float3 r = p.x * m[0].xyz + p.y * m[1].xyz + m[2].xyz; return r.xy / r.z; }

[numthreads(8, 8, 1)] void cs_mark_shrink(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy * 4 >= size)) return;
    float2 s = 0;
    [loop] for (uint k = 0; k < 16; ++k) {
        const float4 c = hud_t.Load(int3(id.xy * 4 + uint2(k % 4, k / 4), 0));
        s += float2(c.a, dot(c.rgb, float3(0.299, 0.587, 0.114)));
    }
    small_u[id.xy] = s / 16;
}

float2 was_at(int2 p) { return was_small_t.Load(int3(p, 0)); }  // (outside: 0)
[numthreads(1, 1, 1)] void cs_mark_judge(uint3 id : SV_DispatchThreadID) {
    const int2 first = int2(id.xy) * 8;
    float drawn = 0;
    float2 middle = 0;
    [loop] for (int k = 0; k < 64; ++k) {
        const int2 c = first + int2(k % 8, k / 8);
        const float a = dot(small_t.Load(int3(c, 0)), 1);
        drawn += a; middle += a * (float2(c) + 0.5);
    }
    if (drawn < 0.25) { votes_u[id.xy] = 0; return; }
    votes_u[id.xy] = kDrawn;
    if (!(flags & 1)) return;
    const float2 here = middle / drawn * 4;
    // where the scenery behind it was in the frame before, and what the HUD of that frame had there
    const float2 seen = at(to_scene, here), uv = seen / float2(size);
    if (any(uv < 0) || any(uv >= 1)) return;
    if ((flags & 4) && cover_t.Load(int3(seen, 0)) > 0) return;  // (over the hands: nothing to go by)
    const float d = depth_t.Load(int3(ext.xy + uint2(uv * float2(ext.zw)), 0));
    const float4 p = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, d, 1), to_prev);
    if (p.w <= 0) return;
    const float2 before = at(was_to_hud, float2(p.x / p.w * 0.5 + 0.5, 0.5 - p.y / p.w * 0.5) * float2(size));
    const float2 moved = (before - here) / 4;  // (cells)
    const int2 step = int2(round(moved));
    const int2 was_tile = int2(floor(before / 32));
    const uint was = was_votes_t.Load(int3(was_tile, 0)) & 255;
    if (dot(moved, moved) < 1.5 * 1.5) { votes_u[id.xy] = kDrawn | was; return; }  // (too little to tell them apart: as it was)
    float all_ = 0, still = 0, with[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
    [loop] for (int y = -2; y < 10; ++y)
        [loop] for (int x = -2; x < 10; ++x) {
            const int2 c = first + int2(x, y);
            const float2 now = small_t.Load(int3(max(c, 0), 0));
            const float2 then = was_at(c);
            all_ += dot(now, 1);
            still += dot(abs(now - then), 1);
            [unroll] for (int k = 0; k < 9; ++k) with[k] += dot(abs(now - was_at(c + step + int2(k % 3, k / 3) - 1)), 1);
        }
    float best = with[0];
    [unroll] for (int n = 1; n < 9; ++n) best = min(best, with[n]);
    if (still > 0.3 * all_ && best < 0.5 * still) votes_u[id.xy] = kDrawn | min(was + 1, kMost);
    else if (best > 0.1 * all_ && still < 0.5 * best) votes_u[id.xy] = kDrawn | kStill;
    else votes_u[id.xy] = kDrawn | was;  // (a flat plate, or something new: as it was)
}

// (a tile that cannot tell, or has next to nothing in it, goes with a mark beside it: a prompt is wider than a tile)
[numthreads(8, 8, 1)] void cs_mark_spread(uint3 id : SV_DispatchThreadID) {
    uint2 tiles;
    marks_u.GetDimensions(tiles.x, tiles.y);
    if (any(id.xy >= tiles)) return;
    const uint v = votes_t.Load(int3(id.xy, 0));
    bool on = (v & 255) >= kNeeded;
    if (!on && !(v & kStill))
        [loop] for (int k = 0; k < 9; ++k) if ((votes_t.Load(int3(int2(id.xy) + int2(k % 3, k / 3) - 1, 0)) & 255) >= kNeeded) on = true;
    marks_u[id.xy] = on ? 1 : 0;
}

float4 mark(int2 p) { return any(p < 0) || any(p >= int2(size)) || !marks_t.Load(int3(p / 32, 0)) ? 0 : hud_t.Load(int3(p, 0)); }
[numthreads(8, 8, 1)] void cs_mark_lift(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    if (flags & 2) { lifted_u[id.xy] = mark(int2(id.xy)); return; }
    const float2 p = at(to_hud, float2(id.xy) + 0.5) - 0.5, f = frac(p);
    const int2 c = int2(floor(p));
    lifted_u[id.xy] = lerp(lerp(mark(c), mark(c + int2(1, 0)), f.x), lerp(mark(c + int2(0, 1)), mark(c + int2(1, 1)), f.x), f.y);
}
Texture2D<float4> lifted_t : register(t0);  // (cs_mark_lay's)
[numthreads(8, 8, 1)] void cs_mark_lay(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    const float4 m = lifted_t.Load(int3(id.xy, 0));
    if (flags & 16) {
        if (any(m > 0) && (flags & 4) && cover_t.Load(int3(id.xy, 0)) > 0) scene_u[id.xy] = scene_u[id.xy] * (1 - m.a) + m;
        return;
    }
    if (any(m > 0)) { const float4 s = scene_u[id.xy]; scene_u[id.xy] = float4(s.rgb * (1 - m.a) + m.rgb, s.a); }
    // (over the hands it stays in the layer, with them)
    if (marks_t.Load(int3(id.xy / 32, 0)) && ((flags & 8) || !(flags & 4) || cover_t.Load(int3(id.xy, 0)) == 0)) layer_u[id.xy] = 0;
}
)";

const char* const kEntries[] = {"cs_mark_shrink", "cs_mark_judge", "cs_mark_spread", "cs_mark_lift", "cs_mark_lay"};
enum Pass { kShrink, kJudge, kSpread, kLift, kLay };

struct Constants {
    float to_prev[16], to_scene[12], to_hud[12], was_to_hud[12];
    std::uint32_t size[2], flags, unused, ext[4];
};
static_assert(sizeof(Constants) == 60 * 4);
constexpr float kSame[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

D3D12_RESOURCE_BARRIER change(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
    D3D12_RESOURCE_BARRIER x{};
    x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
    return x;
}
constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
double dot3(const float* a, const float* b) { return double(a[0]) * b[0] + double(a[1]) * b[1] + double(a[2]) * b[2]; }
}  // namespace

const char* WorldMarks::shaders() { return kShaderMarks; }

void WorldMarks::turn(const ViewAxes& from, const ViewAxes& to, const float scale[2], double w, double h, float out[12]) {
    std::memcpy(out, kSame, sizeof(kSame));
    const float* const a[3] = {from.right, from.up, from.fwd};
    const float* const b[3] = {to.right, to.up, to.fwd};
    for (int i = 0; i < 3; ++i)
        if (!(std::fabs(dot3(a[i], a[i]) - 1) < 0.01) || !(std::fabs(dot3(b[i], b[i]) - 1) < 0.01)) return;
    if (!(scale[0] > 0 && scale[1] > 0 && w > 0 && h > 0)) return;
    // pixel -> direction in `from` -> direction in `to` -> pixel (times its depth)
    const double in[3][3] = {{2 / (w * scale[0]), 0, 0}, {0, -2 / (h * scale[1]), 0}, {-1 / scale[0], 1 / scale[1], 1}};
    const double back[3][3] = {{w * scale[0] / 2, 0, 0}, {0, -h * scale[1] / 2, 0}, {w / 2, h / 2, 1}};
    double r[3][3], s[3][3] = {}, m[3][3] = {};
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) r[i][j] = dot3(a[i], b[j]);
    if (!(r[2][2] > 0.5)) return;  // (never turned ahead by that much)
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) for (int k = 0; k < 3; ++k) s[i][j] += in[i][k] * r[k][j];
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) for (int k = 0; k < 3; ++k) m[i][j] += s[i][k] * back[k][j];
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) out[i * 4 + j] = float(m[i][j]);
}

bool WorldMarks::prepare(ID3D12Device* device, const Compile& compile) {
    if (!device) { note_ = "missing device"; return false; }
    return pipelines(device, compile);
}

bool WorldMarks::pipelines(ID3D12Device* device, const Compile& compile) {
    if (heap_) return true;
    if (failed_) { note_ = pipeline_note_; return false; }
    failed_ = true;  // (tried once)
    const auto fail = [&](std::string why) { pipeline_note_ = std::move(why); note_ = pipeline_note_; return false; };
    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kSrvs, 0, 0, 0};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, kUavs, 0, 0, kSrvs};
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
    // (tables a frame: cs_mark_lay reads what cs_mark_lift wrote, on up to three pictures)
    const D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kTables * kTableSets * kViews, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap_)))) return fail("descriptors");
    pipeline_note_.clear();
    note_.clear();
    failed_ = false;
    return true;
}

bool WorldMarks::textures(ID3D12Device* device, const Frame& f, const Retire& retire) {
    const auto c = f.scene->GetDesc();
    auto make = [&](Texture& t, UINT64 w, UINT h, DXGI_FORMAT format) {
        if (t) {
            const auto d = t->GetDesc();
            if (d.Width == w && d.Height == h && d.Format == format) return true;
            retire(t);
            t.Reset();
        }
        have_ = false;
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = format; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        return SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, kRead, nullptr, IID_PPV_ARGS(t.ReleaseAndGetAddressOf())));
    };
    const UINT64 cw = (c.Width + 3) / 4, tw = (c.Width + 31) / 32;
    const UINT ch = (c.Height + 3) / 4, th = (c.Height + 31) / 32;
    bool ok = make(marks_, tw, th, DXGI_FORMAT_R32_UINT) && make(lifted_, c.Width, c.Height, f.hud->GetDesc().Format);
    for (int i = 0; i < 2 && ok; ++i) ok = make(small_[i], cw, ch, DXGI_FORMAT_R8G8_UNORM) && make(votes_[i], tw, th, DXGI_FORMAT_R32_UINT);
    if (!ok) { release(retire); note_ = "its textures could not be made"; }
    return ok;
}

void WorldMarks::release(const Retire& retire) {
    Texture* const all[] = {small_, small_ + 1, votes_, votes_ + 1, std::addressof(marks_), std::addressof(lifted_)};
    for (Texture* t : all) if (*t) { retire(*t); t->Reset(); }
    have_ = false;
}

bool WorldMarks::run(ID3D12Device* device, ID3D12GraphicsCommandList* list, const Frame& f, const Compile& compile, const Retire& retire) {
    if (!f.scene || !f.layer || !f.hud || !f.depth || !f.depth_rect[2] || !f.depth_rect[3]) { note_ = "missing inputs"; have_ = false; return false; }
    const auto c = f.scene->GetDesc(), z = f.depth->GetDesc();
    auto same = [&](ID3D12Resource* r) { const auto d = r->GetDesc(); return d.Width == c.Width && d.Height == c.Height; };
    if (!same(f.layer) || !same(f.hud) || (f.whole && !same(f.whole)) || (f.hands && !same(f.hands)) || (f.cover && !same(f.cover)) || z.Format != DXGI_FORMAT_R32_FLOAT || f.hud->GetDesc().Format == DXGI_FORMAT_R8_UNORM ||
        f.depth_rect[0] + f.depth_rect[2] > z.Width || f.depth_rect[1] + f.depth_rect[3] > z.Height) { note_ = "sizes or formats"; have_ = false; return false; }
    if (!pipelines(device, compile) || !textures(device, f, retire)) { have_ = false; return false; }

    const unsigned was = now_;
    now_ ^= 1;
    Constants k{};
    std::memcpy(k.to_prev, f.clip_to_prev, sizeof(k.to_prev));
    std::memcpy(k.to_scene, kSame, sizeof(kSame));
    std::memcpy(k.to_hud, kSame, sizeof(kSame));
    if (f.update.active) {
        turn(f.update.game, f.update.render, f.scale, double(c.Width), double(c.Height), k.to_scene);
        turn(f.update.render, f.update.game, f.scale, double(c.Width), double(c.Height), k.to_hud);
    }
    std::memcpy(k.was_to_hud, was_to_hud_, sizeof(k.was_to_hud));
    std::memcpy(was_to_hud_, k.to_hud, sizeof(was_to_hud_));
    k.size[0] = UINT(c.Width); k.size[1] = c.Height;
    k.flags = (have_ && !f.cut ? 1u : 0u) | (std::memcmp(k.to_hud, kSame, sizeof(kSame)) == 0 ? 2u : 0u) | (f.cover ? 4u : 0u);
    std::memcpy(k.ext, f.depth_rect, sizeof(k.ext));

    // (tables per frame in flight)
    table_ = (table_ + 1) % kTables;
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto cpu = heap_->GetCPUDescriptorHandleForHeapStart();
    cpu.ptr += SIZE_T(table_) * kTableSets * kViews * step;
    const UINT64 at = heap_->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(table_) * kTableSets * kViews * step;
    ID3D12Resource* const laid[] = {f.scene, f.scene, f.whole ? f.whole : f.scene, f.hands ? f.hands : f.scene};
    for (unsigned set = 0; set < kTableSets; ++set) {
        const bool second = set > 0;
        for (ID3D12Resource* r : {second ? lifted_.Get() : f.hud, small_[now_].Get(), small_[was].Get(), votes_[now_].Get(), votes_[was].Get(), f.depth,
                                  f.cover ? f.cover : f.depth, marks_.Get()}) { device->CreateShaderResourceView(r, nullptr, cpu); cpu.ptr += step; }
        for (ID3D12Resource* r : {small_[now_].Get(), votes_[now_].Get(), marks_.Get(), lifted_.Get(), laid[set], f.layer}) { device->CreateUnorderedAccessView(r, nullptr, nullptr, cpu); cpu.ptr += step; }
    }
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root_.Get());
    list->SetComputeRootDescriptorTable(1, D3D12_GPU_DESCRIPTOR_HANDLE{at});
    list->SetComputeRoot32BitConstants(0, sizeof(k) / 4, &k, 0);
    auto barriers = [&](std::vector<ID3D12Resource*> r, bool write) {
        std::vector<D3D12_RESOURCE_BARRIER> x;
        for (ID3D12Resource* t : r) x.push_back(write ? change(t, kRead, kWrite) : change(t, kWrite, kRead));
        list->ResourceBarrier(UINT(x.size()), x.data());
    };
    auto pass = [&](Pass which, UINT w, UINT h) { list->SetPipelineState(pso_[which].Get()); list->Dispatch(w, h, 1); };
    const UINT w = k.size[0], h = k.size[1], tw = (w + 31) / 32, th = (h + 31) / 32;
    ID3D12Resource *cells = small_[now_].Get(), *votes = votes_[now_].Get(), *marks = marks_.Get(), *lifted = lifted_.Get();
    barriers({cells}, true);
    pass(kShrink, (w + 31) / 32, (h + 31) / 32);
    barriers({cells}, false); barriers({votes}, true);
    pass(kJudge, tw, th);
    barriers({votes}, false); barriers({marks}, true);
    pass(kSpread, (tw + 7) / 8, (th + 7) / 8);
    barriers({marks}, false); barriers({lifted}, true);
    pass(kLift, (w + 7) / 8, (h + 7) / 8);
    barriers({lifted}, false); barriers({f.scene, f.layer}, true);
    list->SetComputeRootDescriptorTable(1, D3D12_GPU_DESCRIPTOR_HANDLE{at + UINT64(kViews) * step});
    const auto flags = [&](std::uint32_t v) { list->SetComputeRoot32BitConstants(0, 1, &v, UINT(offsetof(Constants, flags) / 4)); };
    if (f.hud_apart) flags(k.flags | 8u);
    pass(kLay, (w + 7) / 8, (h + 7) / 8);
    barriers({f.scene, f.layer}, false);
    for (unsigned set = 2; set < kTableSets; ++set) {
        ID3D12Resource* const onto = set == 2 ? f.whole : f.hands;
        if (!f.hud_apart || !onto || onto == f.scene) continue;
        flags(k.flags | (set == 2 ? 8u : 16u));
        barriers({onto, f.layer}, true);
        list->SetComputeRootDescriptorTable(1, D3D12_GPU_DESCRIPTOR_HANDLE{at + UINT64(set) * kViews * step});
        pass(kLay, (w + 7) / 8, (h + 7) / 8);
        barriers({onto, f.layer}, false);
    }
    have_ = true;
    note_.clear();
    return true;
}

}  // namespace fw
