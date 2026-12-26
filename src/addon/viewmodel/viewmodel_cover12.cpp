#include "addon/viewmodel/viewmodel_cover12.hpp"
#include <windows.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

namespace fw::viewmodel_cover12 {
namespace {
using Microsoft::WRL::ComPtr;

const char kShader[] = R"(
cbuffer C : register(b0) {
    row_major float4x4 clip_to_prev;
    float2 mv_scale; float2 jitter;      // (jitter: times its sign)
    uint4 ext;                           // the frame's area in the plane, depth and motion
    uint4 pic;                           // the picture's rectangle in the coverage
    uint channel, mask, value, seq;
    float near_depth; uint flags; float2 distance;  // flags: 1 depth inverted, 2 motion given, 4 picture given, 8 by depth, 16 the plane read as colour,
                                                       // 32 count by distance too, 64 cover the near marks only, 128 this frame's tiles are known
    float guard_depth; uint guard_limit; uint most; float margin;  // (margin: rendered pixels the marks are grown by)
};
Texture2D<uint4> id_t : register(t0);
Texture2D<float> depth_t : register(t1);
Texture2D<float2> motion_t : register(t2);
Texture2D<float4> pic_t : register(t3);
Texture2D<float4> colour_t : register(t4);  // (the plane, in a format Direct3D does not read as integers: 8 bits a channel)
RWTexture2D<unorm float> cover_u : register(u0);
RWByteAddressBuffer m_u : register(u1);
RWByteAddressBuffer tiles_u : register(u2);  // (cs_measure's groups, row by row: whether anything in one is covered - covers())
uint tiles_across() { return (ext.z + 15) / 16; }

bool nearer(float d, float than) { return (flags & 1) ? d >= than : d <= than; }
uint marked(int2 p) {
    p = clamp(p, 0, int2(ext.zw) - 1);
    if (flags & 8) return near_depth > 0 && nearer(depth_t.Load(int3(p + int2(ext.xy), 0)), near_depth) ? 1 : 0;
    if (flags & 16) return (uint(colour_t.Load(int3(p + int2(ext.xy), 0))[channel] * 255.0 + 0.5) & mask) == value ? 1 : 0;
    return (id_t.Load(int3(p + int2(ext.xy), 0))[channel] & mask) == value ? 1 : 0;
}

// (what cs_cover covers)
uint covers(int2 p) {
    if (!(flags & 64)) return marked(p);
    p = clamp(p, 0, int2(ext.zw) - 1);
    [branch] if (!nearer(depth_t.Load(int3(p + int2(ext.xy), 0)), near_depth)) return 0;  // (nearly all of a picture: the plane is not read there)
    return marked(p);
}

[numthreads(1, 1, 1)] void cs_begin() {
    m_u.Store4(0, uint4(seq, 0, 0, 0));
    m_u.Store4(16, uint4(0xffffffffu, 0, 0, 0));
    m_u.Store4(32, uint4(0, 0, 0, 0));
    m_u.Store4(48, uint4(0, 0, 0, 0));
    for (uint i = 0; i < 48; ++i) m_u.Store3(64 + i * 12, uint3(0, 0, 0));
    m_u.Store(640, seq);
}

groupshared uint g_n[8];
groupshared uint g_lo, g_hi, g_guard, g_covers;
groupshared uint g_bin[48];  // (pixels, carried, world: 10 bits each - at most 256 of a group)
[numthreads(16, 16, 1)] void cs_measure(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint gi : SV_GroupIndex) {
    if (gi < 8) g_n[gi] = 0;
    if (gi < 48) g_bin[gi] = 0;
    if (gi == 0) { g_lo = 0xffffffffu; g_hi = 0; g_guard = 0; g_covers = 0; }
    GroupMemoryBarrierWithGroupSync();
    if (all(id.xy < ext.zw)) {
        const float d = depth_t.Load(int3(id.xy + ext.xy, 0));
        const bool near = near_depth > 0 && nearer(d, near_depth);
        const bool m = marked(int2(id.xy)) != 0;
        uint ignored, bin = 48;
        if (flags & 40) {
            const float z = abs(distance.x / (d + distance.y));
            if (z < 256) bin = uint(clamp(log2(max(z, 1.0)) * 6, 0, 47));
            if ((flags & 8) && !near && nearer(d, guard_depth)) InterlockedAdd(g_guard, 1, ignored);
        }
        uint sort = 1;
        if (m) InterlockedAdd(g_n[0], 1, ignored);
        if (m && (near || !(flags & 64))) InterlockedOr(g_covers, 1, ignored);
        if (near) InterlockedAdd(g_n[2], 1, ignored);
        if (m && near) {
            InterlockedAdd(g_n[1], 1, ignored);
            InterlockedMin(g_lo, asuint(d), ignored);
            InterlockedMax(g_hi, asuint(d), ignored);
        }
        if ((flags & 2) && (m || near || bin < 48)) {
            const float2 uv = (float2(id.xy) + 0.5) / float2(ext.zw);
            const float4 prev = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, d, 1), clip_to_prev);
            const float2 v = motion_t.Load(int3(id.xy + ext.xy, 0)) * mv_scale * float2(ext.zw);
            if (prev.w > 0 && all(abs(v) < 1e4)) {
                const float2 cam = (float2(prev.x / prev.w * 0.5 + 0.5, 0.5 - prev.y / prev.w * 0.5) - uv) * float2(ext.zw);
                const float len = length(cam);
                if (len >= 2) {
                    const bool carried = length(v) < 0.4 * len, world = length(v - cam) < 0.4 * len;
                    sort += (carried ? 1u << 10 : 0) + (world ? 1u << 20 : 0);
                    if (m) {
                        InterlockedAdd(g_n[3], 1, ignored);
                        if (carried) InterlockedAdd(g_n[4], 1, ignored);
                        if (world) InterlockedAdd(g_n[5], 1, ignored);
                    } else if (near) {
                        InterlockedAdd(g_n[6], 1, ignored);
                        if (carried) InterlockedAdd(g_n[7], 1, ignored);
                    }
                }
            }
        }
        if (bin < 48) InterlockedAdd(g_bin[bin], sort, ignored);
    }
    GroupMemoryBarrierWithGroupSync();
    if (gi < 48 && g_bin[gi]) {
        uint ignored;
        m_u.InterlockedAdd(64 + gi * 12, g_bin[gi] & 1023, ignored);
        m_u.InterlockedAdd(68 + gi * 12, g_bin[gi] >> 10 & 1023, ignored);
        m_u.InterlockedAdd(72 + gi * 12, g_bin[gi] >> 20, ignored);
    }
    if (gi == 0) {
        uint ignored;
        tiles_u.Store((group.y * tiles_across() + group.x) * 4, g_covers);
        m_u.InterlockedAdd(4, g_n[0], ignored);
        m_u.InterlockedAdd(8, g_n[1], ignored);
        m_u.InterlockedAdd(12, g_n[2], ignored);
        m_u.InterlockedMin(16, g_lo, ignored);
        m_u.InterlockedMax(20, g_hi, ignored);
        m_u.InterlockedAdd(24, g_n[3], ignored);
        m_u.InterlockedAdd(28, g_n[4], ignored);
        m_u.InterlockedAdd(32, g_n[5], ignored);
        m_u.InterlockedAdd(36, g_n[6], ignored);
        m_u.InterlockedAdd(40, g_n[7], ignored);
        m_u.InterlockedAdd(44, g_guard, ignored);
    }
}

// Each output pixel from the 4x4 rendered pixels round it: all alike - that. Else the marks weighed by distance and, with the
// picture, by how alike the picture is here and there; the step made one output pixel wide. With a margin the marks reach that much
// further, whatever the colours say: an upscaler spreads the first-person models' edge over the pixels next to it, and what is not
// marked there moves off with the scenery as a thin second outline (E048: a quarter of the weapon's colour one output pixel outside,
// a sixth at two). The marks round a group are read once, for all of its pixels.
groupshared uint g_count, g_empty;
groupshared uint g_marks[256];  // (16x16: 8 output pixels, at most a rendered one each, and 3 more either side)
int2 marks_size() { return min(16, int2(ceil(8 * float2(ext.zw) / float2(pic.zw))) + 7); }  // (of them needed, and read: 11x11 at half resolution)
int2 marks_from(uint2 group) { return int2(floor((float2(int2(group * 8) - int2(pic.xy)) + 0.5) * float2(ext.zw) / float2(pic.zw) + jitter - 0.5)) - 3; }
uint mark_at(int2 q, int2 from, int2 size) {
    const int2 i = q - from;
    return all(i >= 0) && all(i < size) ? g_marks[i.y * 16 + i.x] : covers(q);
}
[numthreads(8, 8, 1)] void cs_cover(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint gi : SV_GroupIndex) {
    const int2 from = marks_from(group.xy), size = marks_size();
    [branch] if (gi == 0) {
        g_count = 0;
        // (E072: nothing covered in the tiles these marks lie in - nearly every group: none of them is read. At most 16 across: two tiles each way.
        // Not where a rendered pixel is smaller than one of the picture: the marks are looked at again below)
        const int2 top = int2(ext.zw) - 1, a = clamp(from, 0, top) / 16, b = clamp(from + size - 1, 0, top) / 16;
        const uint across = tiles_across();
        g_empty = (flags & 128) && all(ext.zw <= pic.zw) && !(tiles_u.Load((a.y * across + a.x) * 4) | tiles_u.Load((a.y * across + b.x) * 4) | tiles_u.Load((b.y * across + a.x) * 4) | tiles_u.Load((b.y * across + b.x) * 4)) ? 1 : 0;
    }
    GroupMemoryBarrierWithGroupSync();
    uint mine = 0, before;
    const uint area = size.x * size.y;
    for (uint n = g_empty ? area : gi; n < area; n += 64) {
        const int2 i = int2(n % size.x, n / size.x);
        const uint one = covers(from + i);
        g_marks[i.y * 16 + i.x] = one;
        mine += one;
    }
    if (mine) InterlockedAdd(g_count, mine, before);
    GroupMemoryBarrierWithGroupSync();
    uint w, h;
    cover_u.GetDimensions(w, h);
    if (id.x >= w || id.y >= h) return;
    const int2 p = int2(id.xy) - int2(pic.xy);
    // (by depth: this very frame's numbers - something between the weapon and the scenery, or not this frame's: no mask)
    const bool open = !(flags & 8) || (m_u.Load(0) == seq && m_u.Load(44) <= guard_limit && m_u.Load(8) <= most);
    // (near marks only: this frame's numbers too - marks further off as well are not (only) the hands, and nothing of theirs is covered)
    const bool hands = !(flags & 64) || (m_u.Load(0) == seq && m_u.Load(8) >= m_u.Load(4) / 50 * 49 && m_u.Load(8) <= most);
    if (!open || !hands || any(p < 0) || any(p >= int2(pic.zw))) { cover_u[id.xy] = 0; return; }
    const float2 to_render = float2(ext.zw) / float2(pic.zw);
    // (no edge near: nearly every group. Not where a rendered pixel is smaller than one of the picture: the 16 may not reach)
    if (all(to_render <= 1) && (g_count == 0 || g_count == area)) { cover_u[id.xy] = g_count ? 1 : 0; return; }
    const float2 u = (float2(p) + 0.5) * to_render + jitter - 0.5;
    const int2 base = int2(floor(u));
    uint sum = 0;
    float m[16];
    int k;
    for (k = 0; k < 16; ++k) {
        const uint one = mark_at(base + int2(k % 4, k / 4) - 1, from, size);
        sum += one;
        m[k] = one;
    }
    if (sum == 16) { cover_u[id.xy] = 1; return; }
    float grown = 0;
    if (margin > 0) {
        // (a marked rendered pixel reaches half a pixel from its centre, and the margin; the end one output pixel wide)
        float nearest = 1e6;
        for (k = 0; k < 36; ++k) {
            const int2 q = base + int2(k % 6, k / 6) - 2;
            const float2 d = float2(q) - u;
            if (mark_at(q, from, size)) nearest = min(nearest, dot(d, d));
        }
        grown = saturate((min(margin, 1.25) + 0.5 - sqrt(nearest)) / max(to_render.x, 1e-3) + 0.5);
    }
    if (sum == 0 || grown == 1) { cover_u[id.xy] = grown; return; }
    const float3 here = (flags & 4) ? pic_t.Load(int3(id.xy, 0)).rgb : float3(0, 0, 0);
    float total = 1e-6, on = 0;
    for (k = 0; k < 16; ++k) {
        const int2 q = base + int2(k % 4, k / 4) - 1;
        const float2 d = float2(q) - u;
        float weight;
        if (flags & 4) {
            const float2 at = (float2(q) + 0.5 - jitter) / to_render;
            const int2 o = clamp(int2(floor(at)), 0, int2(pic.zw) - 1) + int2(pic.xy);
            const float3 c = pic_t.Load(int3(o, 0)).rgb - here;
            weight = exp(-dot(d, d) * 1.4) * (exp(-dot(c, c) * 200.0) + 0.02);
        } else {
            const float2 t = saturate(1 - abs(d));  // (bilinear)
            weight = t.x * t.y;
        }
        total += weight;
        on += weight * m[k];
    }
    const float sharp = max(1.0, 1.0 / max(to_render.x, 1e-3));
    cover_u[id.xy] = max(grown, saturate((on / total - 0.5) * sharp + 0.5));
}
)";

struct Constants {
    float clip_to_prev[16];
    float mv_scale[2], jitter[2];
    std::uint32_t ext[4], pic[4];
    std::uint32_t channel, mask, value, seq;
    float near_depth;
    std::uint32_t flags;
    float distance[2];
    float guard_depth;
    std::uint32_t guard_limit, most;
    float margin;
};
static_assert(sizeof(Constants) == 40 * 4);

constexpr unsigned kFrames = 4;     // (planes held: a game records a frame or two ahead)
constexpr unsigned kRing = 8;       // (dispatches in flight: descriptors, numbers coming back)
constexpr unsigned kViews = 8;      // (5 read, 3 written)
constexpr unsigned kStamps = 2 * kFrames + 4 * kRing;
constexpr UINT kNumbers = 656;       // (cs_begin's layout: 64 bytes, the bins, the frame's number again)
constexpr UINT64 kSlotBytes = 1024, kStampsAt = 704;  // (of the readback buffer: the numbers, then the time stamps)
static_assert(kBins == 48 && kBinsPerOctave == 6 && 64 + kBins * 12 == 640);  // (as the shader has them)
constexpr int kKeep = 32;           // (presents a replaced texture is kept: past any frame in flight)

struct Plane {
    std::uint64_t frame = 0;
    ComPtr<ID3D12Resource> texture;
    Rect ext;
    bool whole = false, stamped = false;
    bool area_open = false;  // (ext not said when it was copied: the whole texture until the depth says)
};
struct Back {
    std::uint32_t seq = 0;  // 0: nothing on its way
    std::uint64_t frame = 0;
    std::uint32_t pixels = 0;
    bool took = false, covered = false, by_depth = false, bins = false;
};
struct State {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> begin, measure, cover;
    ComPtr<ID3D12DescriptorHeap> heap;
    ComPtr<ID3D12QueryHeap> stamps;
    ComPtr<ID3D12Resource> numbers, tiles, readback, coverage;
    const std::uint8_t* mapped = nullptr;
    UINT step = 0;
    bool failed = false;
    Plane planes[kFrames];
    unsigned next_plane = 0;
    Back back[kRing];
    unsigned ring = 0;
    std::uint32_t seq = 0;
    Frame tiles_of;  // (what the tiles were measured with: good for a coverage of the very same)
    std::vector<std::pair<ComPtr<ID3D12Resource>, int>> old;
    std::uint64_t frequency = 0;
    std::vector<float> ms[3];
    const char* reason = "no plane taken yet";
    bool by_depth = false;
    std::uint32_t taken = 0, covered = 0;
};
State g;
std::mutex g_mutex;

// The same bits as unsigned integers (UNKNOWN: Direct3D has no such view of the format).
DXGI_FORMAT bits_format(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R8_TYPELESS: case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_R8_UINT: case DXGI_FORMAT_R8_SNORM: case DXGI_FORMAT_R8_SINT: return DXGI_FORMAT_R8_UINT;
        case DXGI_FORMAT_R8G8_TYPELESS: case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_R8G8_UINT: case DXGI_FORMAT_R8G8_SNORM: return DXGI_FORMAT_R8G8_UINT;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_UINT: case DXGI_FORMAT_R8G8B8A8_SNORM: return DXGI_FORMAT_R8G8B8A8_UINT;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R10G10B10A2_UINT: return DXGI_FORMAT_R10G10B10A2_UINT;
        case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_UINT: case DXGI_FORMAT_R16_FLOAT: return DXGI_FORMAT_R16_UINT;
        case DXGI_FORMAT_R16G16_TYPELESS: case DXGI_FORMAT_R16G16_UNORM: case DXGI_FORMAT_R16G16_UINT: case DXGI_FORMAT_R16G16_FLOAT: return DXGI_FORMAT_R16G16_UINT;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16B16A16_UINT:
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return DXGI_FORMAT_R16G16B16A16_UINT;
        case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_R32_UINT: case DXGI_FORMAT_R32_FLOAT: return DXGI_FORMAT_R32_UINT;
        // (no integer view: 8 bits a channel come back exactly from the colour)
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM;
        default: return DXGI_FORMAT_UNKNOWN;
    }
}
bool has_stencil(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_R32G8X24_TYPELESS || f == DXGI_FORMAT_D32_FLOAT_S8X24_UINT || f == DXGI_FORMAT_R24G8_TYPELESS || f == DXGI_FORMAT_D24_UNORM_S8_UINT;
}
DXGI_FORMAT read_format(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R32G8X24_TYPELESS: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        case DXGI_FORMAT_R24G8_TYPELESS: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        case DXGI_FORMAT_R32_TYPELESS: return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R16_TYPELESS: return DXGI_FORMAT_R16_UNORM;
        case DXGI_FORMAT_R16G16_TYPELESS: return DXGI_FORMAT_R16G16_FLOAT;
        case DXGI_FORMAT_R32G32_TYPELESS: return DXGI_FORMAT_R32G32_FLOAT;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        default: return f;
    }
}

void release_all() {
    // (the readback buffer let go mapped, as Direct3D 12 allows. ReShade hooks Unmap and takes a reference on its device for it: from
    // AddonUninit, called while that device is being destroyed, giving it back destroyed the device a second time - the crash on exit, E050)
    g = State{};
}
bool make_texture(ComPtr<ID3D12Resource>& t, UINT64 w, UINT h, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags) {
    if (t) {
        const auto d = t->GetDesc();
        if (d.Width == w && d.Height == h && d.Format == format) return true;
        g.old.emplace_back(std::move(t), kKeep);
        t.Reset();
    }
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1; d.Format = format; d.SampleDesc.Count = 1; d.Flags = flags;
    return SUCCEEDED(g.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&t)));
}
bool make_buffer(ComPtr<ID3D12Resource>& b, UINT64 bytes, D3D12_HEAP_TYPE type, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state) {
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = type;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = bytes; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1; d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; d.Flags = flags;
    return SUCCEEDED(g.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&b)));
}
bool ensure_stamps() {
    if (g.stamps) return true;
    const D3D12_QUERY_HEAP_DESC d{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kStamps, 0};
    return SUCCEEDED(g.device->CreateQueryHeap(&d, IID_PPV_ARGS(&g.stamps)));
}
bool ensure_pass() {
    if (g.cover) return true;
    if (g.failed) return false;
    g.failed = true;  // (until it succeeds: tried once a device)
    ComPtr<ID3DBlob> code[3], errors, blob;
    const char* entries[3] = {"cs_begin", "cs_measure", "cs_cover"};
    for (int i = 0; i < 3; ++i)
        if (FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "viewmodel_cover12", nullptr, nullptr, entries[i], "cs_5_1", 0, 0, &code[i], errors.ReleaseAndGetAddressOf()))) {
            if (errors) OutputDebugStringA(static_cast<const char*>(errors->GetBufferPointer()));
            return false;
        }
    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 5, 0, 0, 0};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 3, 0, 0, 5};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = {0, 0, sizeof(Constants) / 4};
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {2, ranges};
    const D3D12_ROOT_SIGNATURE_DESC rd{2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, errors.ReleaseAndGetAddressOf())) ||
        FAILED(g.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g.root)))) return false;
    ComPtr<ID3D12PipelineState> pso[3];
    for (int i = 0; i < 3; ++i) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = g.root.Get();
        pd.CS = {code[i]->GetBufferPointer(), code[i]->GetBufferSize()};
        if (FAILED(g.device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pso[i])))) return false;
    }
    const D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kViews * 2 * kRing, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    void* mapped = nullptr;
    if (FAILED(g.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g.heap))) || !ensure_stamps() ||
        !make_buffer(g.numbers, kNumbers, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON) ||
        !make_buffer(g.readback, kSlotBytes * kRing, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST) ||
        FAILED(g.readback->Map(0, nullptr, &mapped))) return false;
    g.mapped = static_cast<const std::uint8_t*>(mapped);
    g.step = g.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    g.begin = pso[0]; g.measure = pso[1]; g.cover = pso[2];
    g.failed = false;
    return true;
}

D3D12_RESOURCE_BARRIER change(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to, UINT sub = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {r, sub, from, to};
    return b;
}
void put_back(ID3D12GraphicsCommandList* list, D3D12_RESOURCE_BARRIER* b, UINT n) {
    for (UINT i = 0; i < n; ++i) std::swap(b[i].Transition.StateBefore, b[i].Transition.StateAfter);
    list->ResourceBarrier(n, b);
}

bool same_size(const Rect& a, const Rect& b) { return a.w == b.w && a.h == b.h; }
bool same_area(const Rect& a, const Rect& b) { return a.x == b.x && a.y == b.y && same_size(a, b); }
// (E060: Unreal rounds its scene textures up to 4 pixels - DLSS Quality renders 2295x961 into 2296x964 - and says how much of them is the
// frame's only with the depth it hands on)
void say_area(Plane& p, const Rect& ext, std::uint64_t depth_w, std::uint32_t depth_h) {
    if (!p.area_open || !p.texture) return;
    const auto d = p.texture->GetDesc();
    if (d.Width == depth_w && d.Height == depth_h) p.ext = ext;
}
Plane* plane_of(const Frame& f) {
    for (Plane& p : g.planes)
        if (p.texture && p.frame == f.frame) {
            if (f.depth) { const auto d = f.depth->GetDesc(); say_area(p, f.depth_ext, d.Width, d.Height); }
            return p.whole ? &p : nullptr;
        }
    return nullptr;
}

// Descriptors, constants and pipeline-independent state for one dispatch.
bool tiles_known(const Frame& f) {
    const Frame& t = g.tiles_of;
    return t.frame == f.frame && t.depth == f.depth && same_area(t.depth_ext, f.depth_ext) && t.near_depth == f.near_depth && t.depth_inverted == f.depth_inverted &&
           t.by_depth == f.by_depth && t.near_only == f.near_only && t.mark.channel == f.mark.channel && t.mark.mask == f.mark.mask && t.mark.value == f.mark.value;
}
void bind(ID3D12GraphicsCommandList* list, const Frame& f, const Plane& p, unsigned set, std::uint32_t seq, ID3D12Resource* target) {
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = g.heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = g.heap->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += SIZE_T(set) * kViews * g.step;
    gpu.ptr += UINT64(set) * kViews * g.step;
    auto view = [&](ID3D12Resource* r, DXGI_FORMAT format) {
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = format;
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Texture2D.MipLevels = 1;
        g.device->CreateShaderResourceView(r, &sv, cpu);
        cpu.ptr += g.step;
    };
    const DXGI_FORMAT plane = p.texture ? p.texture->GetDesc().Format : DXGI_FORMAT_R8_UINT;
    const bool colour = plane == DXGI_FORMAT_B8G8R8A8_UNORM;
    view(colour ? nullptr : p.texture.Get(), colour ? DXGI_FORMAT_R8_UINT : plane);
    view(f.depth, read_format(f.depth->GetDesc().Format));
    view(f.motion, f.motion ? read_format(f.motion->GetDesc().Format) : DXGI_FORMAT_R16G16_FLOAT);
    view(f.picture, f.picture ? read_format(f.picture->GetDesc().Format) : DXGI_FORMAT_R8G8B8A8_UNORM);
    view(colour ? p.texture.Get() : nullptr, DXGI_FORMAT_B8G8R8A8_UNORM);
    D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
    uv.Format = DXGI_FORMAT_R8_UNORM;
    uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    g.device->CreateUnorderedAccessView(target, nullptr, &uv, cpu);
    cpu.ptr += g.step;
    uv = {};
    uv.Format = DXGI_FORMAT_R32_TYPELESS;
    uv.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uv.Buffer.NumElements = kNumbers / 4;
    uv.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    g.device->CreateUnorderedAccessView(g.numbers.Get(), nullptr, &uv, cpu);
    cpu.ptr += g.step;
    uv.Buffer.NumElements = UINT(g.tiles->GetDesc().Width / 4);
    g.device->CreateUnorderedAccessView(g.tiles.Get(), nullptr, &uv, cpu);
    Constants c{};
    std::memcpy(c.clip_to_prev, f.clip_to_prev, sizeof(c.clip_to_prev));
    for (int i = 0; i < 2; ++i) {
        c.mv_scale[i] = f.mv_scale[i];
        c.jitter[i] = f.jitter[i] * float(f.jitter_sign);
    }
    const std::uint32_t ext[4] = {p.ext.x, p.ext.y, p.ext.w, p.ext.h}, pic[4] = {f.picture_rect.x, f.picture_rect.y, f.picture_rect.w, f.picture_rect.h};
    std::memcpy(c.ext, ext, sizeof(ext));
    std::memcpy(c.pic, pic, sizeof(pic));
    c.channel = f.mark.channel & 3; c.mask = f.mark.mask; c.value = f.mark.value; c.seq = seq;
    c.near_depth = f.near_depth;
    c.flags = (f.depth_inverted ? 1u : 0u) | (f.motion ? 2u : 0u) | (f.picture ? 4u : 0u) | (f.by_depth ? 8u : 0u) | (colour ? 16u : 0u) | (f.bins ? 32u : 0u) | (f.near_only ? 64u : 0u) | (target && tiles_known(f) ? 128u : 0u);
    c.distance[0] = f.distance[0]; c.distance[1] = f.distance[1];
    c.guard_depth = f.guard_depth; c.guard_limit = f.guard_limit; c.most = f.most; c.margin = f.margin;
    ID3D12DescriptorHeap* heaps[] = {g.heap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(g.root.Get());
    list->SetComputeRoot32BitConstants(0, sizeof(c) / 4, &c, 0);
    list->SetComputeRootDescriptorTable(1, gpu);
}

bool usable(const Frame& f, const Plane* p) {
    if (!p) { g.reason = "no whole copy of the plane for this frame"; return false; }
    if (!f.depth || !same_area(p->ext, f.depth_ext)) {
        g.reason = "the plane and the depth are not of one size";
        return false;
    }
    const auto dd = f.depth->GetDesc();
    if (f.depth_ext.x + f.depth_ext.w > dd.Width || f.depth_ext.y + f.depth_ext.h > dd.Height) { g.reason = "the plane and the depth are not of one size"; return false; }
    if (f.motion) {
        const auto md = f.motion->GetDesc();
        const Rect& e = f.depth_ext;
        // (read at the depth's pixels: of its size, or - padded otherwise - filling the very same area)
        const bool as_depth = md.Width == dd.Width && md.Height == dd.Height;
        if (!as_depth && (!same_area(f.motion_ext, e) || e.x + e.w > md.Width || e.y + e.h > md.Height)) { g.reason = "motion vectors at another size"; return false; }
    }
    if (!ensure_pass()) { g.reason = "the pass could not be made"; return false; }
    const UINT64 tiles = UINT64((f.depth_ext.w + 15) / 16) * ((f.depth_ext.h + 15) / 16) * 4;
    if (!g.tiles || g.tiles->GetDesc().Width < tiles) {
        if (g.tiles) g.old.emplace_back(std::move(g.tiles), kKeep);
        g.tiles.Reset();
        g.tiles_of = {};
        if (!tiles || !make_buffer(g.tiles, tiles, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON)) { g.reason = "the tiles could not be made"; return false; }
    }
    return true;
}
void add_ms(int kind, std::uint64_t a, std::uint64_t b) {
    if (!g.frequency || b <= a || b - a > g.frequency) return;
    auto& v = g.ms[kind];
    v.push_back(float(double(b - a) * 1000.0 / double(g.frequency)));
    if (v.size() > 120) v.erase(v.begin());
}
float median(std::vector<float> v) {
    if (v.empty()) return 0;
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(v.size() / 2), v.end());
    return v[v.size() / 2];
}
constexpr UINT measure_stamp(unsigned ring) { return 2 * kFrames + 4 * ring; }

}  // namespace

bool take(std::uint64_t frame, ID3D12Resource* source, D3D12_RESOURCE_STATES state, ID3D12GraphicsCommandList* list, bool stencil, Rect ext) {
    if (!frame || !source || !list) return false;
    std::lock_guard lock(g_mutex);
    if (!g.device) { g.reason = "no device yet"; return false; }
    Plane* p = nullptr;
    for (Plane& x : g.planes) if (x.texture && x.frame == frame) p = &x;
    if (!p) p = &g.planes[g.next_plane++ % kFrames];
    p->frame = frame;
    p->whole = false;  // (until the copy below is recorded: a refused second copy takes the first one's word back too)
    const auto d = source->GetDesc();
    const DXGI_FORMAT format = stencil ? (has_stencil(d.Format) ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_UNKNOWN) : bits_format(d.Format);
    if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.SampleDesc.Count != 1 || format == DXGI_FORMAT_UNKNOWN) {
        g.reason = stencil ? "the depth buffer has no stencil plane" : "the plane's format cannot be read as bits";
        return false;
    }
    if (list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) { g.reason = "the plane is not on a direct command list"; return false; }
    p->area_open = !ext.w || !ext.h;
    if (p->area_open) ext = {0, 0, std::uint32_t(d.Width), d.Height};
    if (ext.x + ext.w > d.Width || ext.y + ext.h > d.Height) { g.reason = "the frame's area is outside the plane"; return false; }
    if (!make_texture(p->texture, d.Width, d.Height, format, D3D12_RESOURCE_FLAG_NONE)) { g.reason = "the plane's copy could not be made"; return false; }
    p->ext = ext;
    const UINT sub = stencil ? UINT(d.MipLevels) * d.DepthOrArraySize : 0;  // (plane 1's first subresource)
    const UINT stamp = UINT(p - g.planes) * 2;
    p->stamped = ensure_stamps();
    if (p->stamped) list->EndQuery(g.stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, stamp);
    D3D12_RESOURCE_BARRIER b[2];
    UINT n = 0;
    b[n++] = change(p->texture.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    if (!(state & D3D12_RESOURCE_STATE_COPY_SOURCE)) b[n++] = change(source, state, D3D12_RESOURCE_STATE_COPY_SOURCE, sub);
    list->ResourceBarrier(n, b);
    D3D12_TEXTURE_COPY_LOCATION dst{p->texture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}}, src{source, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    dst.SubresourceIndex = 0;
    src.SubresourceIndex = sub;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    put_back(list, b, n);
    if (p->stamped) list->EndQuery(g.stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, stamp + 1);
    p->whole = true;
    ++g.taken;
    return true;
}

bool whole(std::uint64_t frame, Rect ext, std::uint32_t depth_w, std::uint32_t depth_h) {
    std::lock_guard lock(g_mutex);
    for (Plane& p : g.planes)
        if (p.texture && p.frame == frame) { say_area(p, ext, depth_w, depth_h); return p.whole && same_area(p.ext, ext); }
    return false;
}

bool measure(const Frame& f, ID3D12GraphicsCommandList* list) {
    std::lock_guard lock(g_mutex);
    for (auto it = g.old.begin(); it != g.old.end();) it = --it->second <= 0 ? g.old.erase(it) : it + 1;
    if (!list) return false;
    if (!g.device) { g.reason = "no device yet"; return false; }
    Plane none;
    none.ext = f.depth_ext;
    Plane* p = f.by_depth ? &none : plane_of(f);
    if (!usable(f, p)) return false;
    g.by_depth = f.by_depth;
    const unsigned ring = g.ring = (g.ring + 1) % kRing;
    if (!++g.seq) ++g.seq;
    Back& back = g.back[ring];
    back = {g.seq, f.frame, p->ext.w * p->ext.h, p->stamped, false, f.by_depth, f.by_depth || f.bins};
    D3D12_RESOURCE_BARRIER b[4];
    UINT n = 0;
    const auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    if (p->texture) b[n++] = change(p->texture.Get(), D3D12_RESOURCE_STATE_COMMON, kRead);
    b[n++] = change(f.depth, D3D12_RESOURCE_STATE_COMMON, kRead);
    if (f.motion) b[n++] = change(f.motion, D3D12_RESOURCE_STATE_COMMON, kRead);
    b[n++] = change(g.numbers.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->EndQuery(g.stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, measure_stamp(ring));
    list->ResourceBarrier(n, b);
    bind(list, f, *p, ring * 2, g.seq, nullptr);
    list->SetPipelineState(g.begin.Get());
    list->Dispatch(1, 1, 1);
    D3D12_RESOURCE_BARRIER uav{};
    uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    uav.UAV.pResource = g.numbers.Get();
    list->ResourceBarrier(1, &uav);
    list->SetPipelineState(g.measure.Get());
    list->Dispatch((p->ext.w + 15) / 16, (p->ext.h + 15) / 16, 1);
    uav.UAV.pResource = g.tiles.Get();
    list->ResourceBarrier(1, &uav);
    g.tiles_of = f;
    D3D12_RESOURCE_BARRIER copy = change(g.numbers.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->ResourceBarrier(1, &copy);
    list->CopyBufferRegion(g.readback.Get(), kSlotBytes * ring, g.numbers.Get(), 0, kNumbers);
    copy = change(g.numbers.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->ResourceBarrier(1, &copy);
    put_back(list, b, n);
    list->EndQuery(g.stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, measure_stamp(ring) + 1);
    list->ResolveQueryData(g.stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, measure_stamp(ring), 2, g.readback.Get(), kSlotBytes * ring + kStampsAt);
    if (p->stamped) list->ResolveQueryData(g.stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, UINT(p - g.planes) * 2, 2, g.readback.Get(), kSlotBytes * ring + kStampsAt + 32);
    return true;
}

ID3D12Resource* cover(const Frame& f, ID3D12GraphicsCommandList* list) {
    std::lock_guard lock(g_mutex);
    if (!list || !g.device) return nullptr;
    Plane none;
    none.ext = f.depth_ext;
    const Plane* p = f.by_depth ? &none : plane_of(f);
    if (!usable(f, p)) return nullptr;
    const bool own_numbers = f.by_depth || f.near_only;
    if (own_numbers && (!(f.near_depth > 0) || !g.back[g.ring].seq || g.back[g.ring].frame != f.frame)) { g.reason = "the frame was not measured"; return nullptr; }
    const Rect& r = f.picture_rect;
    if (!f.out_w || !f.out_h || !r.w || !r.h || r.x + r.w > f.out_w || r.y + r.h > f.out_h) { g.reason = "the picture's place on the back buffer is not known"; return nullptr; }
    if (f.picture) {
        const auto pd = f.picture->GetDesc();
        if (pd.Width != f.out_w || pd.Height != f.out_h) { g.reason = "the picture is not of the back buffer's size"; return nullptr; }
    }
    if (!make_texture(g.coverage, f.out_w, f.out_h, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) { g.reason = "the coverage could not be made"; return nullptr; }
    D3D12_RESOURCE_BARRIER b[5];
    UINT n = 0;
    const auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    if (p->texture) b[n++] = change(p->texture.Get(), D3D12_RESOURCE_STATE_COMMON, kRead);
    if (own_numbers) {
        b[n++] = change(f.depth, D3D12_RESOURCE_STATE_COMMON, kRead);
        b[n++] = change(g.numbers.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    if (f.picture) b[n++] = change(f.picture, D3D12_RESOURCE_STATE_COMMON, kRead);
    b[n++] = change(g.coverage.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const unsigned ring = g.ring;
    const bool timed = g.back[ring].seq && g.back[ring].frame == f.frame && !g.back[ring].covered;  // (with the frame's numbers)
    if (timed) list->EndQuery(g.stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, measure_stamp(ring) + 2);
    list->ResourceBarrier(n, b);
    bind(list, f, *p, ring * 2 + 1, g.back[ring].seq, g.coverage.Get());
    list->SetPipelineState(g.cover.Get());
    list->Dispatch((f.out_w + 7) / 8, (f.out_h + 7) / 8, 1);
    put_back(list, b, n);
    if (timed) {
        list->EndQuery(g.stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, measure_stamp(ring) + 3);
        list->ResolveQueryData(g.stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, measure_stamp(ring) + 2, 2, g.readback.Get(), kSlotBytes * ring + kStampsAt + 64);
        g.back[ring].covered = true;
    }
    ++g.covered;
    g.reason = "";
    return g.coverage.Get();
}

bool poll(Measured& m) {
    std::lock_guard lock(g_mutex);
    if (!g.mapped) return false;
    Back* oldest = nullptr;
    for (Back& b : g.back) if (b.seq && (!oldest || b.seq < oldest->seq)) oldest = &b;
    if (!oldest || g.seq - oldest->seq < 2) return false;  // (the GPU is at least a frame behind: not looked at before)
    const std::uint8_t* at = g.mapped + kSlotBytes * std::size_t(oldest - g.back);
    std::uint32_t v[16];
    std::memcpy(v, at, sizeof(v));
    std::uint32_t last = 0;
    std::memcpy(&last, at + 640, 4);
    if (v[0] != oldest->seq || last != oldest->seq) return false;  // (its own number at both ends: all of it is there)
    std::uint64_t t[6];
    for (int i = 0; i < 3; ++i) std::memcpy(t + 2 * i, at + kStampsAt + 32 * i, 16);
    add_ms(1, t[0], t[1]);
    if (oldest->took) add_ms(0, t[2], t[3]);
    if (oldest->covered) add_ms(2, t[4], t[5]);
    m = {};
    m.frame = oldest->frame;
    m.pixels = oldest->pixels;
    m.marked = v[1]; m.marked_near = v[2]; m.near_all = v[3];
    if (v[2]) { std::memcpy(&m.depth_min, &v[4], 4); std::memcpy(&m.depth_max, &v[5], 4); }
    m.marked_tested = v[6]; m.marked_carried = v[7]; m.marked_world = v[8];
    m.rest_tested = v[9]; m.rest_carried = v[10];
    m.by_depth = oldest->by_depth;
    static_assert(sizeof(m.bins) == 640 - 64);
    if (oldest->bins) std::memcpy(m.bins, at + 64, sizeof(m.bins));
    oldest->seq = 0;
    return true;
}

void set_device(ID3D12Device* device) {
    std::lock_guard lock(g_mutex);
    if (device == g.device.Get()) return;
    const std::uint64_t frequency = g.frequency;
    release_all();
    g.frequency = frequency;
    g.device = device;
}
void set_timestamp_frequency(std::uint64_t f) {
    std::lock_guard lock(g_mutex);
    g.frequency = f;
}
void reset() {
    std::lock_guard lock(g_mutex);
    release_all();
}
Stats stats() {
    std::lock_guard lock(g_mutex);
    Stats s;
    s.reason = g.reason;
    s.by_depth = g.by_depth;
    s.taken = g.taken; s.covered = g.covered;
    if (g.coverage) { const auto d = g.coverage->GetDesc(); s.width = std::uint32_t(d.Width); s.height = d.Height; }
    for (const Plane& p : g.planes) if (p.texture) { s.plane_w = p.ext.w; s.plane_h = p.ext.h; }
    s.take_ms = median(g.ms[0]); s.measure_ms = median(g.ms[1]); s.cover_ms = median(g.ms[2]);
    return s;
}

}  // namespace fw::viewmodel_cover12
