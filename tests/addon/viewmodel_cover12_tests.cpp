// The first-person plane on Direct3D 12 (E044), on frames drawn here: a silhouette known exactly, its stencil as a game renders it (one
// sample per rendered pixel, jittered), the picture as an upscaler hands it over. The copy, the measurement, the coverage's edge; then the
// whole way - Producer::on_tag to the slot's kViewmodel - through trust, padded textures, and the probe's file.
#include "addon/adapters/plane_source.hpp"
#include "addon/adapters/unreal5/stalker2.hpp"
#include "addon/diagnostics/fp_capture.hpp"
#include <dxgi1_6.h>
#include <d3d12sdklayers.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace fw;
using namespace fw::adapters;
using Microsoft::WRL::ComPtr;
namespace vc = fw::viewmodel_cover12;

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

namespace {
constexpr UINT RW = 1280, RH = 720, OW = 3440, OH = 1440, PX = 440, PW = 2560, PH = 1440;
constexpr std::uint32_t kMask = 0xC0, kHand = 0x40;

// The hands: signed distance (picture pixels) to two thick arms and a weapon.
double capsule(double x, double y, double ax, double ay, double bx, double by, double r) {
    const double dx = bx - ax, dy = by - ay, t = std::clamp(((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy), 0.0, 1.0);
    return std::hypot(x - ax - t * dx, y - ay - t * dy) - r;
}
double hands(double x, double y) {
    return std::min({capsule(x, y, 1900, 1500, 1430, 980, 95), capsule(x, y, 1050, 1500, 1330, 1010, 80), capsule(x, y, 1400, 960, 1340, 760, 33)});
}

struct Gpu {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12InfoQueue> info;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12DescriptorHeap> rtvs, dsvs;
    std::uint64_t value = 0;

    bool make() {
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
        ComPtr<IDXGIFactory6> factory;
        CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
            DXGI_ADAPTER_DESC1 d; adapter->GetDesc1(&d);
            if (d.VendorId == 0x10DE) break;
            adapter.Reset();
        }
        if (!adapter) return false;
        if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) { ++failures; return false; }
        device.As(&info);
        const D3D12_COMMAND_QUEUE_DESC qd{};
        device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
        device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
        device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list));
        device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
        D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvs));
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&dsvs));
        std::printf("debug layer: %s\n", info ? "on" : "not installed (resource states not checked by it)");
        return true;
    }
    void submit() {
        EXPECT(SUCCEEDED(list->Close()), "the list closes");
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
    }
    void wait() {
        queue->Signal(fence.Get(), ++value);
        const HANDLE e = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        fence->SetEventOnCompletion(value, e);
        EXPECT(WaitForSingleObject(e, 20000) == WAIT_OBJECT_0, "the GPU finishes");
        CloseHandle(e);
        alloc->Reset();
        list->Reset(alloc.Get(), nullptr);
    }
    void run() { submit(); wait(); }
    ComPtr<ID3D12Resource> texture(UINT w, UINT h, DXGI_FORMAT f, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1; d.Format = f; d.SampleDesc.Count = 1; d.Flags = flags;
        ComPtr<ID3D12Resource> t;
        EXPECT(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&t))), "a texture");
        return t;
    }
    ComPtr<ID3D12Resource> buffer(UINT64 bytes, D3D12_HEAP_TYPE type) {
        D3D12_HEAP_PROPERTIES heap{}; heap.Type = type;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = bytes; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1; d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> b;
        EXPECT(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST,
                                                         nullptr, IID_PPV_ARGS(&b))), "a buffer");
        return b;
    }
    void barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
        D3D12_RESOURCE_BARRIER b{};
        b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
        list->ResourceBarrier(1, &b);
    }
    std::vector<std::uint8_t> read(ID3D12Resource* t, UINT bpp) {  // (from COMMON)
        const auto d = t->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT64 total = 0;
        device->GetCopyableFootprints(&d, 0, 1, 0, &fp, nullptr, nullptr, &total);
        auto b = buffer(total, D3D12_HEAP_TYPE_READBACK);
        barrier(t, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION dst{b.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}}, src{t, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        dst.PlacedFootprint = fp;
        src.SubresourceIndex = 0;
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        barrier(t, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        run();
        std::vector<std::uint8_t> out(std::size_t(d.Width) * d.Height * bpp);
        std::uint8_t* p = nullptr;
        b->Map(0, nullptr, reinterpret_cast<void**>(&p));
        for (UINT y = 0; y < d.Height; ++y) std::copy_n(p + y * fp.Footprint.RowPitch, d.Width * bpp, out.data() + std::size_t(y) * d.Width * bpp);
        b->Unmap(0, nullptr);
        return out;
    }
    int complaints() {
        if (!info) return 0;
        int bad = 0;
        for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
            SIZE_T n = 0;
            info->GetMessage(i, nullptr, &n);
            std::vector<char> mem(n);
            auto* m = reinterpret_cast<D3D12_MESSAGE*>(mem.data());
            info->GetMessage(i, m, &n);
            if (m->Severity > D3D12_MESSAGE_SEVERITY_ERROR) continue;
            if (++bad <= 5) std::printf("  Direct3D: %s\n", m->pDescription);
        }
        info->ClearStoredMessages();
        return bad;
    }
};

enum Look { kFirst, kNothing, kBody, kPart, kGround, kWall, kStep };  // (kWall, kStep: the ground come close at once)  first person; no hands; a third-person body; part of the hands unmarked; the marks on the scenery
struct Scene {
    ComPtr<ID3D12Resource> depth, motion, picture[2];  // picture: 0 the hands stand out, 1 they look like what is behind them
    float jitter[2] = {0, 0};
    std::uint32_t count = 0;  // rendered pixels of the hands
    Camera camera{};

    void make(Gpu& g) {
        depth = g.texture(RW, RH, DXGI_FORMAT_R32G8X24_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        motion = g.texture(RW, RH, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET);
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT; dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        g.device->CreateDepthStencilView(depth.Get(), &dv, g.dsvs->GetCPUDescriptorHandleForHeapStart());
        g.device->CreateRenderTargetView(motion.Get(), nullptr, g.rtvs->GetCPUDescriptorHandleForHeapStart());
        for (int k = 0; k < 2; ++k) {
            picture[k] = g.texture(OW, OH, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
            const UINT pitch = (OW * 4 + 255) & ~255u;
            auto up = g.buffer(UINT64(pitch) * OH, D3D12_HEAP_TYPE_UPLOAD);
            std::uint8_t* p = nullptr;
            up->Map(0, nullptr, reinterpret_cast<void**>(&p));
            for (UINT y = 0; y < OH; ++y)
                for (UINT x = 0; x < OW; ++x) {
                    std::uint8_t* c = p + std::size_t(y) * pitch + x * 4;
                    c[0] = c[1] = c[2] = 0; c[3] = 255;
                    if (x < PX || x >= PX + PW) continue;
                    const double u = x - PX + 0.5, a = std::clamp(0.5 - hands(u, y + 0.5), 0.0, 1.0);
                    const int grain = int((x * 7919u ^ y * 104729u) >> 3 & 15) - 8;
                    const double back = 120 + 40 * std::sin(u / 90) + grain, front = k ? back : 45 + grain * 0.5;
                    for (int i = 0; i < 3; ++i) c[i] = std::uint8_t(std::clamp(back * (1 - a) + front * a + i * 6, 0.0, 255.0));
                }
            up->Unmap(0, nullptr);
            D3D12_TEXTURE_COPY_LOCATION dst{picture[k].Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}}, src{up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
            dst.SubresourceIndex = 0;
            src.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, OW, OH, 1, pitch};
            g.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            g.barrier(picture[k].Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
            g.run();
        }
        camera.view_to_clip[0] = 1; camera.view_to_clip[5] = 16.0f / 9; camera.view_to_clip[11] = -1; camera.view_to_clip[14] = 1;  // (centimetres)
        camera.valid = 1; camera.depth_inverted = 1; camera.mvec_scale[0] = camera.mvec_scale[1] = 1;
        for (int i = 0; i < 4; ++i) camera.clip_to_prev_clip[i * 5] = 1;
    }
    struct CachedRects { float jx = 0, jy = 0; std::uint32_t count = 0; std::vector<D3D12_RECT> all, part; };
    std::vector<CachedRects> rect_cache;

    const CachedRects& rects_for(float jx, float jy) {
        for (const auto& e : rect_cache) if (e.jx == jx && e.jy == jy) return e;
        CachedRects e{jx, jy, 0, {}, {}};
        for (UINT y = 0; y < RH; ++y)
            for (UINT x = 0; x < RW;) {
                auto in = [&](UINT at) { return hands((at + 0.5 - jx) * PW / RW, (y + 0.5 - jy) * PH / RH) < 0; };
                if (!in(x)) { ++x; continue; }
                const UINT from = x;
                while (x < RW && in(x)) ++x;
                e.count += x - from;
                (y < 480 ? e.part : e.all).push_back({LONG(from), LONG(y), LONG(x), LONG(y + 1)});
            }
        rect_cache.push_back(std::move(e));
        return rect_cache.back();
    }
    // One frame as the game renders it. turn: the camera's motion in render pixels.
    void draw(Gpu& g, Look look, float turn, float jx, float jy) {
        jitter[0] = camera.jitter[0] = jx; jitter[1] = camera.jitter[1] = jy;
        camera.clip_to_prev_clip[12] = 2 * turn / RW;
        const auto& cached = rects_for(jx, jy);
        count = cached.count;
        const auto dsv = g.dsvs->GetCPUDescriptorHandleForHeapStart();
        const auto rtv = g.rtvs->GetCPUDescriptorHandleForHeapStart();
        const auto both = D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL;
        const float world[4] = {turn / RW, 0, 0, 0}, still[4] = {};
        const D3D12_RECT ground{0, 500, LONG(RW), LONG(RH)};
        g.list->ClearDepthStencilView(dsv, both, 0.01f / 5, 0x01, 0, nullptr);
        g.list->ClearRenderTargetView(rtv, world, 0, nullptr);
        g.list->ClearDepthStencilView(dsv, both, look == kWall ? 0.01f / 0.5f : look == kStep ? 0.01f / 0.75f : 0.01f / 2, look == kGround ? 0x41 : 0x81, 1, &ground);
        if (look == kNothing) return;
        const float z = look == kBody ? 2.5f : 0.3f;
        for (const auto* rects : {&cached.all, &cached.part}) {
            const UINT8 mark = look == kGround || (look == kPart && rects == &cached.part) ? 0x02 : 0x42;
            for (std::size_t i = 0; i < rects->size(); i += 32) {  // (hundreds in one call bring the runtime down)
                const UINT n = UINT(std::min<std::size_t>(32, rects->size() - i));
                g.list->ClearDepthStencilView(dsv, both, 0.01f / (rects == &cached.part ? z * 1.4f : z), mark, n, rects->data() + i);
                g.list->ClearRenderTargetView(rtv, still, n, rects->data() + i);
            }
        }
    }
};

const float kJitter[8][2] = {{0, -0.1667f}, {-0.25f, 0.1667f}, {0.25f, -0.3889f}, {-0.375f, -0.0556f}, {0.125f, 0.2778f}, {-0.125f, -0.2778f}, {0.375f, 0.0556f}, {-0.4375f, 0.3889f}};

vc::Frame frame_of(const Scene& s, std::uint64_t id, ID3D12Resource* depth, ID3D12Resource* motion, ID3D12Resource* picture, int sign) {
    vc::Frame f;
    f.frame = id; f.depth = depth; f.motion = motion; f.picture = picture;
    f.depth_ext = {0, 0, RW, RH};
    f.out_w = OW; f.out_h = OH; f.picture_rect = {PX, 0, PW, PH};
    std::copy(s.camera.clip_to_prev_clip, s.camera.clip_to_prev_clip + 16, f.clip_to_prev);
    f.mv_scale[0] = f.mv_scale[1] = 1;
    f.jitter[0] = s.jitter[0]; f.jitter[1] = s.jitter[1]; f.jitter_sign = sign;
    f.near_depth = 0.01f / 1.2f;
    f.mark = {0, kMask, kHand};
    return f;
}
// Mean distance of the coverage's edge from the true one, in output pixels: the area they differ in over the edge's length.
double edge_error(const std::vector<std::uint8_t>& c, double& outside) {
    static std::vector<float> truth;
    static double length = 0;
    if (truth.empty()) {
        truth.resize(std::size_t(OW) * OH);
        for (UINT y = 0; y < OH; ++y)
            for (UINT x = 0; x < PW; ++x) {
                const double d = hands(x + 0.5, y + 0.5);
                double a = d < 0;
                if (std::abs(d) < 1.5) {
                    int n = 0;
                    for (int k = 0; k < 64; ++k) n += hands(x + (k % 8 + 0.5) / 8, y + (k / 8 + 0.5) / 8) < 0;
                    a = n / 64.0;
                }
                if (std::abs(d) < 0.5) length += 1;
                truth[std::size_t(y) * OW + PX + x] = float(a);
            }
    }
    double area = 0;
    outside = 0;
    for (std::size_t i = 0; i < truth.size(); ++i) {
        const double e = std::abs(c[i] / 255.0 - truth[i]);
        area += e;
        const double x = double(i % OW) - PX + 0.5, y = double(i / OW) + 0.5;
        if (e > 0.02 && (x < 0 || x >= PW || std::abs(hands(x, y)) > 4)) outside += 1;
    }
    return area / length;
}

ComPtr<ID3D12Resource> upload(Gpu& g, const void* data, UINT w, UINT h, UINT bpp, DXGI_FORMAT format) {
    auto t = g.texture(w, h, format, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    const UINT pitch = (w * bpp + 255) & ~255u;
    auto up = g.buffer(UINT64(pitch) * h, D3D12_HEAP_TYPE_UPLOAD);
    std::uint8_t* p = nullptr;
    up->Map(0, nullptr, reinterpret_cast<void**>(&p));
    for (UINT y = 0; y < h; ++y) std::memcpy(p + std::size_t(y) * pitch, static_cast<const std::uint8_t*>(data) + std::size_t(y) * w * bpp, std::size_t(w) * bpp);
    up->Unmap(0, nullptr);
    D3D12_TEXTURE_COPY_LOCATION dst{t.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}}, src{up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    dst.SubresourceIndex = 0;
    src.PlacedFootprint.Footprint = {format, w, h, 1, pitch};
    g.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    g.barrier(t.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    g.run();
    return t;
}
void test_cover(Gpu& g, Scene& s) {
    std::uint64_t frequency = 0;
    g.queue->GetTimestampFrequency(&frequency);
    vc::set_timestamp_frequency(frequency);
    EXPECT(!vc::take(1, s.depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, g.list.Get(), true, {}), "nothing before the device is told");
    vc::set_device(g.device.Get());
    // The slot's copies stand in COMMON; here the scene's own textures are taken there for the present.
    struct Case { const char* name; int picture, sign; double limit; } cases[] = {
        {"jitter known, picture stands out", 0, 1, 0.5}, {"jitter known, no picture", -1, 1, 0.6}, {"jitter known, hands look like the background", 1, 1, 0.8},
        {"jitter not known, picture stands out", 0, 0, 0.8}, {"jitter not known, no picture", -1, 0, 1.0}, {"jitter the wrong way, picture stands out", 0, -1, 2.0}};
    std::uint64_t id = 100;
    double errors[6] = {};
    std::uint32_t counts[32] = {};
    for (int c = 0; c < 6; ++c)
        for (int j = 0; j < 2; ++j) {
            s.draw(g, kFirst, 12, kJitter[j * 4 + 1][0], kJitter[j * 4 + 1][1]);
            counts[(id + 1) % 32] = s.count;
            EXPECT(vc::take(++id, s.depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, g.list.Get(), true, {0, 0, RW, RH}), "the stencil is taken: %s", vc::stats().reason);
            g.barrier(s.depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COMMON);
            g.barrier(s.motion.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
            const auto f = frame_of(s, id, s.depth.Get(), s.motion.Get(), cases[c].picture < 0 ? nullptr : s.picture[cases[c].picture].Get(), cases[c].sign);
            EXPECT(vc::measure(f, g.list.Get()), "measured: %s", vc::stats().reason);
            ID3D12Resource* cover = vc::cover(f, g.list.Get());
            EXPECT(cover != nullptr, "covered: %s", vc::stats().reason);
            g.barrier(s.depth.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_DEPTH_WRITE);
            g.barrier(s.motion.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
            if (!cover) return;
            const auto px = g.read(cover, 1);
            double outside = 0;
            errors[c] += edge_error(px, outside) / 2;
            EXPECT(outside == 0, "%s: %.0f pixels wrong away from the edge", cases[c].name, outside);
            vc::Measured m;
            while (vc::poll(m)) {
                EXPECT(m.pixels == RW * RH && m.marked == counts[m.frame % 32] && m.marked_near == m.marked && m.near_all == m.marked, "counted: %u marked of %u, %u near, %u near in all", m.marked, counts[m.frame % 32], m.marked_near, m.near_all);
                EXPECT(m.marked_tested == m.marked && m.marked_carried == m.marked && m.marked_world == 0, "standing with the camera: %u of %u, %u as the world", m.marked_carried, m.marked_tested, m.marked_world);
                EXPECT(std::abs(m.depth_max - 0.01f / 0.3f) < 1e-5f && std::abs(m.depth_min - 0.01f / 0.42f) < 1e-5f, "the range %.5f..%.5f", m.depth_min, m.depth_max);
            }
        }
    for (int c = 0; c < 6; ++c) {
        std::printf("edge, %-46s mean %.3f output px off\n", cases[c].name, errors[c]);
        EXPECT(errors[c] < cases[c].limit, "%s: the edge %.3f px off", cases[c].name, errors[c]);
    }
    EXPECT(errors[0] < errors[5], "the right jitter sign is the better one");
    // A margin (E048): everything within it is covered, whatever its colour, and nothing much further is.
    for (int j = 0; j < 2; ++j) {
        s.draw(g, kFirst, 12, kJitter[j * 4][0], kJitter[j * 4][1]);
        vc::take(++id, s.depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, g.list.Get(), true, {0, 0, RW, RH});
        g.barrier(s.depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COMMON);
        g.barrier(s.motion.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
        auto f = frame_of(s, id, s.depth.Get(), s.motion.Get(), s.picture[0].Get(), 1);
        f.margin = 1;
        vc::measure(f, g.list.Get());
        ID3D12Resource* cover = vc::cover(f, g.list.Get());
        g.barrier(s.depth.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        g.barrier(s.motion.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
        EXPECT(cover != nullptr, "covered with a margin: %s", vc::stats().reason);
        if (!cover) return;
        const auto px = g.read(cover, 1);
        const double scale = double(PW) / RW;
        int inside = 0, beyond = 0, missed = 0, wrong = 0;
        for (UINT y = 4; y + 4 < OH; ++y)
            for (UINT x = 4; x + 4 < PW; ++x) {
                const double d = hands(x + 0.5, y + 0.5) / scale;  // (rendered pixels outside the outline)
                const int c = px[std::size_t(y) * OW + PX + x];
                if (d < 0.5) { ++inside; missed += c < 250; }
                if (d > 2.5) { ++beyond; wrong += c > 0; }
            }
        EXPECT(inside > 1000 && missed <= inside / 1000, "margin: %d of %d pixels within half a rendered pixel left out", missed, inside);
        EXPECT(beyond > 1000 && wrong <= beyond / 10000, "margin: %d of %d pixels past 2.5 rendered pixels marked", wrong, beyond);
        for (vc::Measured m; vc::poll(m);) {}
    }
    const auto st = vc::stats();
    EXPECT(st.cover_ms > 0, "GPU timing recorded (%.3f ms)", st.cover_ms);

    // What cannot be whole gives nothing.
    auto f = frame_of(s, id + 50, s.depth.Get(), s.motion.Get(), nullptr, 1);
    EXPECT(!vc::cover(f, g.list.Get()) && *vc::stats().reason, "no copy of that frame: none");
    f.frame = id; f.picture_rect = {};
    EXPECT(!vc::cover(f, g.list.Get()), "the picture's place not known: none");
    f = frame_of(s, id, s.depth.Get(), s.motion.Get(), nullptr, 1);
    f.depth_ext = {0, 0, RW / 2, RH};
    EXPECT(!vc::measure(f, g.list.Get()), "plane and depth of two sizes: none");
    EXPECT(!vc::take(id, s.motion.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, g.list.Get(), true, {}), "no stencil in it: refused");
    f = frame_of(s, id, s.depth.Get(), s.motion.Get(), nullptr, 1);
    EXPECT(!vc::cover(f, g.list.Get()), "...and the frame's earlier copy no longer counts");
    // A G-buffer target's bits are the same thing.
    EXPECT(vc::take(id + 1, s.motion.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, g.list.Get(), false, {}), "a colour target's bits");
    g.run();
    // ...in a format Direct3D does not read as integers too (Unreal's G-buffer: BGRA): red 0x45 in a third of the columns, 0x05 elsewhere.
    {
        std::vector<std::uint8_t> texels(std::size_t(RW) * RH * 4, 0xFF);
        for (std::size_t i = 0; i < texels.size() / 4; ++i) texels[i * 4 + 2] = i % RW % 3 ? 0x05 : 0x45;
        const auto bgra = upload(g, texels.data(), RW, RH, 4, DXGI_FORMAT_B8G8R8A8_UNORM);
        EXPECT(vc::take(id + 2, bgra.Get(), D3D12_RESOURCE_STATE_COMMON, g.list.Get(), false, {}), "a BGRA target: %s", vc::stats().reason);
        g.barrier(s.depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COMMON);
        auto b = frame_of(s, id + 2, s.depth.Get(), nullptr, nullptr, 1);
        vc::Measured m;
        bool seen = false;
        for (int i = 0; i < 6; ++i) {
            EXPECT(vc::measure(b, g.list.Get()), "measured: %s", vc::stats().reason);
            g.run();
            while (vc::poll(m)) if (m.frame == id + 2) { seen = true; EXPECT(m.marked == (RW + 2) / 3 * RH, "BGRA bits: %u marked", m.marked); }
        }
        EXPECT(seen, "the BGRA numbers come back");
        g.barrier(s.depth.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        g.run();
    }
    vc::reset();
    EXPECT(vc::stats().taken == 0, "reset");
}

struct StubAdapter final : GameAdapter {
    static inline PlaneSignal signal;
    toolkit::FirstPersonPlane first{signal};
    std::uint32_t capabilities() const override { return first.capability(); }
    void on_event(const AdapterEvent&, Output&) override {}
    Verdict end_frame() override { return Verdict::kNotSeen; }
    void reset() override { first.reset(); }
    bool first_person_plane(PlaneSignal& s) const override { return first.plane(s); }
    Verdict first_person_measured(const PlaneMeasure& m) override { return first.measured(m); }
    bool first_person_depth(float& lo, float& hi) const override { return first.depth(lo, hi); }
    const char* first_person_note() const override { return first.note(); }
};
struct NoEvents final : Registrar { void register_events() override {} void unregister_events() override {} };

struct Way {  // the add-on's, from the depth's tag to the slot
    Gpu& g; Scene& s;
    Producer producer;
    HostCore host;
    NoEvents events;
    std::unique_ptr<PlaneSource> source;
    std::uint64_t id = 0;
    int slot = -1;
    bool no_copy = false;  // (the frame's plane taken back: a refused second copy)
    Way(Gpu& gpu, Scene& scene, bool place = true, const char* mark = "stencil:0xC0:0x40:1") : g(gpu), s(scene) {
        StubAdapter::signal = {};
        EXPECT(toolkit::parse_plane_signal(mark, StubAdapter::signal, 7), "the signal reads");
        static const std::vector<AdapterDescriptor> table = {{"stub", "Stub", [](const GameInfo&) { return true; }, [] { return std::unique_ptr<GameAdapter>(std::make_unique<StubAdapter>()); }}};
        host.init(table, GameInfo{L"stub.exe"}, [](const std::string&) { return std::string(); }, events);
        source = std::make_unique<PlaneSource>(host, [](const std::function<void()>& f) { f(); return true; }, [] { return true; },
                                               place ? std::function<vc::Rect(const SlotMeta&)>([](const SlotMeta&) { return vc::Rect{PX, 0, PW, PH}; }) : nullptr);
        EXPECT(producer.attach(g.device.Get()), "the producer attaches");
        producer.set_swapchain(GetDesktopWindow(), OW, OH, DXGI_FORMAT_R8G8B8A8_UNORM, 0);
        vc::set_device(g.device.Get());
        producer.set_frame_tap(0, source.get());
    }
    ~Way() { producer.set_frame_tap(0, nullptr); g.run(); vc::reset(); }
    bool frame(Look look, float turn, bool tag_depth = true) {  // true: this frame went out with a coverage
        ++id;
        s.draw(g, look, turn, kJitter[id % 8][0], kJitter[id % 8][1]);
        producer.on_constants(id, s.camera);
        if (tag_depth) producer.on_tag(id, kDepth, s.depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, 0, 0, RW, RH, g.list.Get());
        if (no_copy) vc::take(id, s.motion.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, g.list.Get(), true, {});
        producer.on_tag(id, kMotion, s.motion.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, 0, 0, RW, RH, g.list.Get());
        const auto token = producer.begin_present(s.picture[0].Get(), g.list.Get());
        g.submit();
        producer.finish_present(g.queue.Get(), token);
        g.wait();
        const Shared& sh = *producer.shared();
        slot = -1;
        for (int i = 0; i < kSlots; ++i) if (sh.slots[i].frame_id == id && sh.slots[i].tex[kBackbuffer].valid) slot = i;
        EXPECT(slot >= 0, "frame %llu published", static_cast<unsigned long long>(id));
        return slot >= 0 && sh.slots[slot].tex[kViewmodel].valid;
    }
    std::vector<std::uint8_t> coverage() {  // (the slot's, as the presenter opens it; empty: none)
        const Shared& sh = *producer.shared();
        const TexInfo& t = sh.slots[slot].tex[kViewmodel];
        HANDLE h = nullptr;
        ComPtr<ID3D12Resource> shared;
        if (!t.valid) return {};
        if (SUCCEEDED(g.device->OpenSharedHandleByName(object_name(GetCurrentProcessId(), sh.session, L"tex", slot, kViewmodel, t.generation).c_str(), GENERIC_ALL, &h)))
            g.device->OpenSharedHandle(h, IID_PPV_ARGS(&shared));
        if (h) CloseHandle(h);
        return shared ? g.read(shared.Get(), 1) : std::vector<std::uint8_t>{};
    }
    int frames(int n, Look look, float turn) { int given = 0; for (int i = 0; i < n; ++i) given += frame(look, turn); return given; }
};

void test_way(Gpu& g, Scene& s) {
    Way w(g, s);
    EXPECT(w.frames(6, kFirst, 0) == 0 && w.host.first_health() == Health::kProbation, "the camera at rest proves nothing");
    EXPECT(w.frames(25, kFirst, 12) == 0, "being checked");
    w.frames(15, kFirst, 12);
    EXPECT(w.host.first_health() == Health::kHealthy && w.frame(kFirst, 12), "trusted after 30 turning frames: %s", vc::stats().reason);
    const Shared& sh = *w.producer.shared();
    const auto& m = sh.slots[w.slot];
    const TexInfo& t = m.tex[kViewmodel];
    EXPECT(t.width == OW && t.height == OH && t.format == DXGI_FORMAT_R8_UNORM, "%ux%u format %u", t.width, t.height, t.format);
    EXPECT(m.fp_depth[0] < 0.01f / 0.42f && m.fp_depth[0] > 0.01f / 1.2f && m.fp_depth[1] > 0.01f / 0.3f && m.fp_depth[1] <= 1, "the range %.4f..%.4f", m.fp_depth[0], m.fp_depth[1]);
    double outside = 1;
    const auto cov = w.coverage();
    EXPECT(!cov.empty(), "the presenter's view of kViewmodel");
    if (!cov.empty()) {
        const double e = edge_error(cov, outside);
        EXPECT(std::abs(e - double(PW) / RW) < 0.5 && outside == 0, "the slot holds that frame's coverage (edge %.3f px off, %.0f wrong)", e, outside);
    }
    EXPECT(w.frames(4, kFirst, 0) == 4, "...and at rest, once trusted");
    EXPECT(!w.frame(kFirst, 12, false), "a frame without the game's depth has none");
}

// By depth (E048) and hybrid mark+depth (E052): GPU wiring, immediate-empty shader wall guard, and missing-copy fallback.
void test_by_depth_and_marked(Gpu& g, Scene& s) {
    s.camera.view_to_clip[14] = 0.3f;
    const auto covered = [](const std::vector<std::uint8_t>& c) { return std::count_if(c.begin(), c.end(), [](std::uint8_t v) { return v != 0; }); };
    {
        Way w(g, s, true, "depth");
        EXPECT(w.frames(6, kFirst, 0) == 0 && w.host.first_health() == Health::kProbation, "by depth: at rest proves nothing");
        w.frames(40, kFirst, 12);
        EXPECT(w.host.first_health() == Health::kHealthy && w.frame(kFirst, 12), "by depth: trusted after turning: %s", vc::stats().reason);
        double outside = 1;
        const auto c = w.coverage();
        EXPECT(!c.empty(), "by depth: the slot's coverage");
        if (!c.empty()) {
            const double e = edge_error(c, outside);
            EXPECT(std::abs(e - double(PW) / RW) < 0.9 && outside == 0, "by depth: hands and margin (edge %.3f px off, %.0f wrong)", e, outside);
        }
        const auto& m = w.producer.shared()->slots[w.slot];
        EXPECT(m.fp_depth[0] < 0.01f / 0.42f && m.fp_depth[0] > 0.01f / 2 && m.fp_depth[1] == 1, "by depth slice %.4f..%.4f", m.fp_depth[0], m.fp_depth[1]);
        // The very frame a wall is in the gap, the GPU shader guard outputs an empty mask before readback returns.
        w.frame(kWall, 12);
        EXPECT(covered(w.coverage()) == 0, "by depth: wall nearer than mark produces empty mask immediately");
    }
    struct Both : Way {
        Both(Gpu& gpu, Scene& sc) : Way(gpu, sc) {
            StubAdapter::signal.depth_too = true;
            static const std::vector<AdapterDescriptor> table = {{"stub", "Stub", [](const GameInfo&) { return true; }, [] { return std::unique_ptr<GameAdapter>(std::make_unique<StubAdapter>()); }}};
            host.init(table, GameInfo{L"stub.exe"}, [](const std::string&) { return std::string(); }, events);
        }
    };
    {
        Both w(g, s);
        w.frames(34, kFirst, 12);
        EXPECT(w.host.first_health() == Health::kHealthy && w.frame(kFirst, 12) && !vc::stats().by_depth, "marked: trusted after turning");
        double outside = 1;
        double e = edge_error(w.coverage(), outside);
        EXPECT(std::abs(e - double(PW) / RW) < 0.9 && outside == 0, "marked: hands and margin (edge %.3f px, %.0f wrong)", e, outside);
        // Beside a wall: exact marks still cover the hands cleanly; marked body 2 m off is rejected on its very first frame.
        EXPECT(w.frame(kWall, 12) && std::abs(edge_error(w.coverage(), outside) - double(PW) / RW) < 0.9 && outside == 0, "marked beside a wall: exact");
        w.frame(kBody, 12);
        EXPECT(covered(w.coverage()) == 0, "marked body 2 m off: empty on first frame");
        w.frames(8, kFirst, 12);
        // Missing copy falls back to depth seamlessly; missing copy beside a wall yields empty; returning copy restores marks.
        w.no_copy = true;
        EXPECT(w.frame(kFirst, 12) && vc::stats().by_depth && std::abs(edge_error(w.coverage(), outside) - double(PW) / RW) < 0.9 && outside == 0,
               "no copy: falls back to depth cleanly");
        w.frame(kWall, 12);
        EXPECT(covered(w.coverage()) == 0, "no copy + wall: empty mask");
        w.no_copy = false;
        EXPECT(w.frame(kWall, 12) && covered(w.coverage()) > 100000 && w.host.first_health() == Health::kHealthy, "copy back: exact mask restored");
    }
    s.camera.view_to_clip[14] = 1;
}

void test_capture(Gpu& g, Scene& s, const std::wstring& folder) {
    FpCapture c;
    EXPECT(c.begin(g.device.Get(), 96ull << 20), "the block");
    s.draw(g, kFirst, 12, kJitter[1][0], kJitter[1][1]);
    const int q = c.query_begin(g.list.Get());
    c.query_end(g.list.Get(), q);
    c.texture("depth 0 0 1280 720", s.depth.Get(), 0, D3D12_RESOURCE_STATE_DEPTH_WRITE, g.list.Get(), 7);
    c.texture("stencil tag", s.depth.Get(), 1, D3D12_RESOURCE_STATE_DEPTH_WRITE, g.list.Get(), 7);
    c.texture("motion 0 0 1280 720", s.motion.Get(), 0, D3D12_RESOURCE_STATE_RENDER_TARGET, g.list.Get(), 7);
    EXPECT(c.texture("too much", s.motion.Get(), 0, D3D12_RESOURCE_STATE_RENDER_TARGET, g.list.Get(), 7, 90ull << 20) < 0 && c.refused() == 1, "the budget holds");
    c.texture("picture", s.picture[0].Get(), 0, D3D12_RESOURCE_STATE_COMMON, g.list.Get(), 7);
    c.resolve_queries(g.list.Get());
    g.run();
    char notes[1500];
    const auto& m = s.camera;
    std::snprintf(notes, sizeof(notes),
                  "\"frame\":7,\"complete\":true,\"refused\":1,\n\"camera\":{\"valid\":1,\"estimated\":0,\"inverted\":1,\"jitter\":[%g,%g],\"mv_scale\":[1,1],"
                  "\"projection\":[1,0,0,0,0,1.777778,0,0,0,0,0,-1,0,0,0.01,0],\"clip_to_prev\":[1,0,0,0,0,1,0,0,0,0,1,0,%g,0,0,1]},\n"
                  "\"pipelines\":{\"a\":{\"vs\":\"00000001\",\"ps\":\"00000002\",\"ms\":\"00000000\",\"depth\":1,\"write\":1,\"func\":6,\"stencil\":1,\"read_mask\":255,\"write_mask\":255,"
                  "\"sfunc\":7,\"pass\":2,\"fail\":0,\"zfail\":0,\"blend\":0,\"colour\":\"000fffff\"}},\"signatures\":{\"b\":\"c4 t \"},\"buffers\":{},\n"
                  "\"draws\":[{\"list\":\"1\",\"fresh\":1,\"kind\":\"indexed\",\"n\":3000,\"inst\":1,\"args\":\"0\",\"args_at\":0,\"count\":1,\"pso\":\"a\",\"ref\":66,\"sig\":\"b\",\"targets\":5,"
                  "\"t0\":\"c\",\"depth\":\"d\",\"query\":0,\"constants\":{\"0\":\"0000803f\"},\"buffers\":{},\"tables\":{}}]",
                  m.jitter[0], m.jitter[1], m.clip_to_prev_clip[12]);
    const std::wstring path = folder + L"\\fp_probe_pistol_turning.fwp";
    EXPECT(c.write(path, notes), "the file");
    WIN32_FILE_ATTRIBUTE_DATA a{};
    GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a);
    const std::uint64_t blobs = 8 + std::uint64_t(RW) * RH * 9 + std::uint64_t(OW) * OH * 4;
    EXPECT(a.nFileSizeLow > blobs + 1000 && a.nFileSizeLow < blobs + 6000, "%lu bytes for %llu of data", a.nFileSizeLow, static_cast<unsigned long long>(blobs));
}
// E060: a frame in a corner of larger textures, the motion vectors padded otherwise (S.T.A.L.K.E.R. 2 at DLSS Quality: 2295x961 in 2296x964,
// motion of 2295x961). What lies in the padding is marked, near and moving: none of it may be read as the frame's.
void test_padded(Gpu& g) {
    constexpr UINT W = 1275, H = 717, TW = 1276, TH = 720;
    std::vector<float> depth(TW * TH, 0.5f);
    std::vector<std::uint32_t> plane(TW * TH, 0x40u << 24);
    std::vector<std::uint32_t> motion(W * H, 0);
    std::uint32_t count = 0;
    for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) {
        const bool in = hands((x + 0.5) * PW / W, (y + 0.5) * PH / H) < 0;
        count += in;
        depth[y * TW + x] = in ? 0.01f / 0.3f : 0.01f / 5;
        plane[y * TW + x] = in ? 0x40u << 24 : 0;
    }
    std::vector<std::uint32_t> large(TW * TH, 0);
    const auto dt = upload(g, depth.data(), TW, TH, 4, DXGI_FORMAT_R32_FLOAT), pt = upload(g, plane.data(), TW, TH, 4, DXGI_FORMAT_B8G8R8A8_UNORM);
    const auto mt = upload(g, motion.data(), W, H, 4, DXGI_FORMAT_R16G16_FLOAT);
    const auto odd = upload(g, large.data(), TW / 2, TH / 2, 4, DXGI_FORMAT_R16G16_FLOAT);
    vc::reset();
    vc::set_device(g.device.Get());
    const auto frame = [&](std::uint64_t id) {
        vc::Frame f;
        f.frame = id; f.depth = dt.Get(); f.motion = mt.Get();
        f.depth_ext = f.motion_ext = {0, 0, W, H};
        f.out_w = OW; f.out_h = OH; f.picture_rect = {PX, 0, PW, PH};
        for (int i = 0; i < 4; ++i) f.clip_to_prev[i * 5] = 1;
        f.near_depth = 0.01f / 1.2f; f.mark = {3, 0x40, 0x40};
        return f;
    };
    EXPECT(vc::take(1, pt.Get(), D3D12_RESOURCE_STATE_COMMON, g.list.Get(), false, {}), "padded: the plane copied, its area not said");
    EXPECT(!vc::whole(1, {0, 0, W, H}, TW + 4, TH), "padded: a depth buffer of another size does not say the area");
    EXPECT(vc::whole(1, {0, 0, W, H}, TW, TH), "padded: the depth buffer says it");
    EXPECT(vc::take(9, pt.Get(), D3D12_RESOURCE_STATE_COMMON, g.list.Get(), false, {0, 0, TW, TH}) && !vc::whole(9, {0, 0, W, H}, TW, TH), "padded: an area that was said stands");
    vc::Frame f = frame(1);
    EXPECT(vc::measure(f, g.list.Get()), "padded: measured (%s)", vc::stats().reason);
    ID3D12Resource* c = vc::cover(f, g.list.Get());
    EXPECT(c != nullptr, "padded: covered (%s)", vc::stats().reason);
    g.run();
    double outside = 1;
    const double e = c ? edge_error(g.read(c, 1), outside) : 99;
    std::printf("padded: edge %.3f output px off, %.0f wrong away from it\n", e, outside);
    EXPECT(e < 0.9 && outside == 0, "padded: the hands alone (edge %.3f, %.0f wrong)", e, outside);
    for (std::uint64_t id = 2; id < 6; ++id) {  // (the numbers come back frames later)
        vc::take(id, pt.Get(), D3D12_RESOURCE_STATE_COMMON, g.list.Get(), false, {});
        vc::measure(frame(id), g.list.Get());
        g.run();
    }
    vc::Measured m;
    EXPECT(vc::poll(m) && m.pixels == W * H && m.marked == count && m.marked_near == count, "padded: only the frame's pixels counted (%u of %u)", m.marked, count);
    // Motion of another scale, or of another place, is refused as before.
    f = frame(5); f.motion = odd.Get(); f.motion_ext = {0, 0, TW / 2, TH / 2};
    EXPECT(!vc::measure(f, g.list.Get()), "motion vectors at half size: refused");
    f = frame(5); f.motion_ext = {};
    EXPECT(!vc::measure(f, g.list.Get()), "motion vectors of another size that say no area: refused");
    g.run();
    vc::reset();
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Gpu g;
    if (!g.make()) { std::printf(failures ? "FAIL device\n" : "SKIP: no NVIDIA adapter\n"); return failures ? 1 : 0; }
    Scene s;
    s.make(g);
    test_cover(g, s);
    EXPECT(g.complaints() == 0, "Direct3D has nothing to say against the coverage");
    test_way(g, s);
    test_by_depth_and_marked(g, s);
    test_padded(g);
    EXPECT(g.complaints() == 0, "Direct3D has nothing to say against padded textures");
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    const std::wstring folder = argc > 1 ? argv[1] : std::wstring(temp) + L"fw_cover12_" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(folder.c_str(), nullptr);
    test_capture(g, s, folder);
    EXPECT(g.complaints() == 0, "...nor against the rest");
    if (argc <= 1) {
        DeleteFileW((folder + L"\\fp_probe_pistol_turning.fwp").c_str());
        RemoveDirectoryW(folder.c_str());
    }
    std::printf(failures ? "%d failure(s)\n" : "viewmodel cover (Direct3D 12): all passed\n", failures);
    return failures ? 1 : 0;
}
