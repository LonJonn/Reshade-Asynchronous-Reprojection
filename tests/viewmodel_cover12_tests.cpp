// The first-person plane on Direct3D 12 (E044), on frames drawn here: a silhouette known exactly, its stencil as a game renders it (one
// sample per rendered pixel, jittered), the picture as an upscaler hands it over. The copy, the measurement, the coverage's edge and GPU
// time; then the whole way - Producer::on_tag to the slot's kViewmodel - through trust; and the probe's file.
//   viewmodel_cover12_tests --replay <captures> <out>: the add-on's own capture_<i>_*.f16 of a game through the mark by depth, as they are and
//     with a wall or grass put in, or the weapon made longer; the masks as .pgm in <out>. No verdict: read the numbers.
//   viewmodel_cover12_tests --marked <folder> <out>: shots of the first-person probe (<n>.txt and its planes, as E052's export.py writes them)
//     through the game's own mark, as they are and with walls, a post or a body put in as near as the weapon.
//   viewmodel_cover12_tests [folder]: the probe files stay there, for tools/fp_probe_report.py.
#include "addon/adapters/plane_source.hpp"
#include "addon/adapters/stalker2.hpp"
#include "addon/fp_capture.hpp"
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
    // One frame as the game renders it. turn: the camera's motion in render pixels.
    void draw(Gpu& g, Look look, float turn, float jx, float jy) {
        jitter[0] = camera.jitter[0] = jx; jitter[1] = camera.jitter[1] = jy;
        camera.clip_to_prev_clip[12] = 2 * turn / RW;
        std::vector<D3D12_RECT> all, part;
        count = 0;
        for (UINT y = 0; y < RH; ++y)
            for (UINT x = 0; x < RW;) {
                auto in = [&](UINT at) { return hands((at + 0.5 - jx) * PW / RW, (y + 0.5 - jy) * PH / RH) < 0; };
                if (!in(x)) { ++x; continue; }
                const UINT from = x;
                while (x < RW && in(x)) ++x;
                count += x - from;
                (y < 480 ? part : all).push_back({LONG(from), LONG(y), LONG(x), LONG(y + 1)});
            }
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
        for (auto* rects : {&all, &part}) {
            const UINT8 mark = look == kGround || (look == kPart && rects == &part) ? 0x02 : 0x42;
            for (std::size_t i = 0; i < rects->size(); i += 32) {  // (hundreds in one call bring the runtime down)
                const UINT n = UINT(std::min<std::size_t>(32, rects->size() - i));
                g.list->ClearDepthStencilView(dsv, both, 0.01f / (rects == &part ? z * 1.4f : z), mark, n, rects->data() + i);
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
        for (int j = 0; j < 4; ++j) {
            s.draw(g, kFirst, 12, kJitter[j * 2 + 1][0], kJitter[j * 2 + 1][1]);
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
            errors[c] += edge_error(px, outside) / 4;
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
    for (int j = 0; j < 4; ++j) {
        s.draw(g, kFirst, 12, kJitter[j * 2][0], kJitter[j * 2][1]);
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
    // GPU time, at rest and alone
    for (int i = 0; i < 40; ++i) {
        vc::take(++id, s.depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, g.list.Get(), true, {0, 0, RW, RH});
        g.barrier(s.depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COMMON);
        g.barrier(s.motion.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
        const auto f = frame_of(s, id, s.depth.Get(), s.motion.Get(), s.picture[0].Get(), 1);
        vc::measure(f, g.list.Get());
        vc::cover(f, g.list.Get());
        g.barrier(s.depth.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        g.barrier(s.motion.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
        g.run();
        for (vc::Measured m; vc::poll(m);) {}
    }
    const auto st = vc::stats();
    std::printf("GPU, %ux%u to %ux%u: copy %.3f ms, measure %.3f ms, cover %.3f ms\n", st.plane_w, st.plane_h, st.width, st.height, st.take_ms, st.measure_ms, st.cover_ms);
    EXPECT(st.cover_ms > 0 && st.take_ms + st.measure_ms + st.cover_ms < 2.0, "timed, and small");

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

struct Seen { int given = 0, first = -1; float lo = 0, hi = 0; Health::State state = Health::kProbation; };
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
    {
        Way w(g, s);
        EXPECT(w.frames(40, kFirst, 0) == 0 && w.host.first_health() == Health::kProbation, "the camera at rest proves nothing");
        EXPECT(w.frames(25, kFirst, 12) == 0, "being checked");
        w.frames(15, kFirst, 12);
        EXPECT(w.host.first_health() == Health::kHealthy, "trusted after 30 turning frames");
        EXPECT(w.frame(kFirst, 12), "handed over: %s", vc::stats().reason);
        const Shared& sh = *w.producer.shared();
        const auto& m = sh.slots[w.slot];
        const TexInfo& t = m.tex[kViewmodel];
        EXPECT(t.width == OW && t.height == OH && t.format == DXGI_FORMAT_R8_UNORM, "%ux%u format %u", t.width, t.height, t.format);
        EXPECT(m.fp_depth[0] < 0.01f / 0.42f && m.fp_depth[0] > 0.01f / 1.2f && m.fp_depth[1] > 0.01f / 0.3f && m.fp_depth[1] <= 1, "the range %.4f..%.4f", m.fp_depth[0], m.fp_depth[1]);
        HANDLE h = nullptr;
        ComPtr<ID3D12Resource> shared;
        EXPECT(SUCCEEDED(g.device->OpenSharedHandleByName(object_name(GetCurrentProcessId(), sh.session, L"tex", w.slot, kViewmodel, t.generation).c_str(), GENERIC_ALL, &h)) &&
                   SUCCEEDED(g.device->OpenSharedHandle(h, IID_PPV_ARGS(&shared))), "the presenter's view of it");
        if (h) CloseHandle(h);
        double outside = 1;
        if (shared) {
            const double e = edge_error(g.read(shared.Get(), 1), outside);
            // (out by the margin, one rendered pixel, and no more)
            EXPECT(std::abs(e - double(PW) / RW) < 0.5 && outside == 0, "the slot holds that frame's coverage (edge %.3f px off, %.0f wrong)", e, outside);
        }
        EXPECT(w.frames(10, kFirst, 0) == 10, "...and at rest, once trusted");
        // third person: the last hands' judgement is a few frames old - then nothing, and no harm to the trust
        const int late = w.frames(30, kBody, 12);
        EXPECT(late <= 4 && !w.frame(kBody, 12), "third person: nothing (%d frames late)", late);
        std::printf("hands gone (third person): coverage of the marked body for %d more frames\n", late);
        const int none = w.frames(20, kNothing, 12);
        EXPECT(none == 0 && w.host.first_health() == Health::kHealthy, "no hands: nothing, still trusted");
        w.frames(6, kFirst, 12);
        EXPECT(w.frame(kFirst, 12), "back with the hands");
        EXPECT(!w.frame(kFirst, 12, false), "a frame without the game's depth has none");
        w.frames(40, kPart, 12);
        EXPECT(!w.frame(kPart, 12) && w.host.first_health() == Health::kDetached, "part of the weapon not marked: let go");
        EXPECT(w.frames(40, kFirst, 12) == 0, "...for good");
    }
    {
        Way w(g, s);
        EXPECT(w.frames(60, kGround, 12) == 0 && w.host.first_health() == Health::kDetached, "marks on the scenery: let go, never handed over");
    }
    {
        Way w(g, s, false);
        EXPECT(w.frames(60, kFirst, 12) == 0 && w.host.first_health() == Health::kHealthy, "bars of unknown place round the picture: nothing");
    }
}

// By depth (E048): the same hands with no mark of the game's. The scene's depths read a third as far (9 and 12.6 cm; the ground 60, the
// rest 150), as this game's weapon lies.
void test_by_depth(Gpu& g, Scene& s) {
    s.camera.view_to_clip[14] = 0.3f;
    const auto covered = [](const std::vector<std::uint8_t>& c) { return std::count_if(c.begin(), c.end(), [](std::uint8_t v) { return v != 0; }); };
    {
        Way w(g, s, true, "depth");
        EXPECT(w.frames(40, kFirst, 0) == 0 && w.host.first_health() == Health::kProbation, "by depth: at rest proves nothing");
        w.frames(40, kFirst, 12);
        EXPECT(w.host.first_health() == Health::kHealthy && w.frame(kFirst, 12), "trusted after turning: %s (%s)", w.host.first_person_note().c_str(), vc::stats().reason);
        double outside = 1;
        const auto c = w.coverage();
        EXPECT(!c.empty(), "the slot's coverage");
        if (c.empty()) return;
        const double e = edge_error(c, outside);
        std::printf("by depth: edge %.3f output px off, %.0f wrong away from it; %s\n", e, outside, w.host.first_person_note().c_str());
        EXPECT(std::abs(e - double(PW) / RW) < 0.9 && outside == 0, "the hands, whole and the margin (edge %.3f px off, %.0f wrong)", e, outside);
        const auto& m = w.producer.shared()->slots[w.slot];
        EXPECT(m.fp_depth[0] < 0.01f / 0.42f && m.fp_depth[0] > 0.01f / 2 && m.fp_depth[1] == 1, "the slice %.4f..%.4f", m.fp_depth[0], m.fp_depth[1]);
        // The very frame a wall is there, before any number is back: whatever goes out holds nothing.
        for (const Look look : {kWall, kStep}) {
            w.frame(look, 12);
            EXPECT(covered(w.coverage()) == 0, "%s: nothing marked in that frame", look == kWall ? "a wall nearer than the mark" : "a wall in the gap");
            EXPECT(w.frames(10, look, 12) <= 3 && !w.frame(look, 12), "...and no mask after: %s", w.host.first_person_note().c_str());
            EXPECT(w.host.first_health() == Health::kHealthy, "...not held against it");
            w.frames(10, kFirst, 12);
            EXPECT(w.frame(kFirst, 12) && covered(w.coverage()) > 100000, "back with the gap");
        }
        w.frames(6, kNothing, 12);
        EXPECT(!w.frame(kNothing, 12), "no hands: no mask");
    }
    s.camera.view_to_clip[14] = 1;
}

// The game's mark, with depth to stand in (E052; the stencil here for the game's target: the way after the copy is the same).
void test_marked(Gpu& g, Scene& s) {
    s.camera.view_to_clip[14] = 0.3f;
    const auto covered = [](const std::vector<std::uint8_t>& c) { return std::count_if(c.begin(), c.end(), [](std::uint8_t v) { return v != 0; }); };
    struct Both : Way {
        Both(Gpu& g, Scene& s) : Way(g, s) {
            StubAdapter::signal.depth_too = true;  // (init again, with it)
            static const std::vector<AdapterDescriptor> table = {{"stub", "Stub", [](const GameInfo&) { return true; }, [] { return std::unique_ptr<GameAdapter>(std::make_unique<StubAdapter>()); }}};
            host.init(table, GameInfo{L"stub.exe"}, [](const std::string&) { return std::string(); }, events);
        }
    };
    {
        Both w(g, s);
        EXPECT(w.frames(8, kFirst, 0) == 0, "marked: at rest proves nothing");
        w.frames(34, kFirst, 12);
        EXPECT(w.host.first_health() == Health::kHealthy && w.frame(kFirst, 12), "marked: trusted after turning: %s (%s)", w.host.first_person_note().c_str(), vc::stats().reason);
        double outside = 1;
        double e = edge_error(w.coverage(), outside);
        std::printf("marked: edge %.3f output px off, %.0f wrong away from it; %s\n", e, outside, w.host.first_person_note().c_str());
        EXPECT(std::abs(e - double(PW) / RW) < 0.9 && outside == 0 && !vc::stats().by_depth, "the hands, whole and the margin (edge %.3f px off, %.0f wrong)", e, outside);
        // A wall as near as the weapon, or in the gap behind it: the same mask, from the first frame on.
        for (const Look look : {kWall, kStep})
            for (int i = 0; i < 8; ++i) {
                const bool given = w.frame(look, i < 5 ? 12.0f : 0.0f);
                e = given ? edge_error(w.coverage(), outside) : 99;
                EXPECT(given && std::abs(e - double(PW) / RW) < 0.9 && outside == 0, "beside a wall, frame %d: whole, and nothing of the wall (edge %.3f, %.0f wrong)", i, e, outside);
            }
        // It comes and goes with the hands, in their very frame.
        for (int i = 0; i < 3; ++i) {
            for (int k = 0; k < 6; ++k) { w.frame(kNothing, 12); EXPECT(covered(w.coverage()) == 0, "no hands, frame %d: nothing", k); }
            EXPECT(w.frame(kFirst, 12) && covered(w.coverage()) > 100000, "...and whole in the frame they come back");
        }
        // Marks further off than hands reach (somebody else's): nothing.
        w.frame(kBody, 12);
        EXPECT(covered(w.coverage()) == 0, "a marked body two metres off: nothing in the first frame");
        w.frames(6, kBody, 12);
        EXPECT(covered(w.coverage()) == 0, "...nor after");
        w.frames(8, kFirst, 12);
        // A frame whose copy is missing goes by depth, with no gap in the mask.
        w.no_copy = true;
        for (int i = 0; i < 6; ++i) {
            const bool given = w.frame(kFirst, 12);
            e = given ? edge_error(w.coverage(), outside) : 99;
            EXPECT(given && vc::stats().by_depth && std::abs(e - double(PW) / RW) < 0.9 && outside == 0, "no copy, frame %d: by depth (edge %.3f, %.0f wrong)", i, e, outside);
        }
        w.frames(6, kWall, 12);
        EXPECT(covered(w.coverage()) == 0, "no copy and a wall as near: nothing marked");
        w.no_copy = false;
        EXPECT(w.frame(kWall, 12) && covered(w.coverage()) > 100000, "the copy back: the mask with it");
        EXPECT(w.host.first_health() == Health::kHealthy, "trusted all along");
    }
    {
        Both w(g, s);
        int bad = 0;
        for (int i = 0; i < 40; ++i) { w.frame(kGround, 12); double outside = 0; const auto c = w.coverage(); if (!c.empty()) { edge_error(c, outside); bad += outside > 0; } }
        EXPECT(bad == 0 && w.host.first_health() != Health::kDetached, "marks on the scenery: never covered (%d frames), the marks given up", bad);
        PlaneSignal now;
        EXPECT(w.host.first_person_plane(now) && now.source == PlaneSignal::kDepth, "...for depth");
        w.frames(34, kFirst, 12);
        EXPECT(w.frame(kFirst, 12) && vc::stats().by_depth && covered(w.coverage()) > 100000, "...which goes on alone");
    }
    s.camera.view_to_clip[14] = 1;
}

void test_capture(Gpu& g, Scene& s, const std::wstring& folder) {
    struct Shot { const wchar_t* name; Look look; float turn; } shots[] = {{L"pistol_turning", kFirst, 12}, {L"pistol_still", kFirst, 0}, {L"holstered", kNothing, 12}, {L"third_person", kBody, 12}};
    int n = 0;
    for (const Shot& shot : shots) {
        FpCapture c;
        EXPECT(c.begin(g.device.Get(), 96ull << 20), "the block");
        const auto& j = kJitter[(n * 2 + 1) % 8];
        s.draw(g, shot.look, shot.turn, j[0], j[1]);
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
        const std::wstring path = folder + L"\\fp_probe_" + shot.name + L".fwp";
        EXPECT(c.write(path, notes), "the file");
        WIN32_FILE_ATTRIBUTE_DATA a{};
        GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a);
        // (the header, the JSON, a query of 8 bytes, depth and motion of 4 bytes and the stencil of 1, the picture)
        const std::uint64_t blobs = 8 + std::uint64_t(RW) * RH * 9 + std::uint64_t(OW) * OH * 4;
        EXPECT(a.nFileSizeLow > blobs + 1000 && a.nFileSizeLow < blobs + 6000, "%lu bytes for %llu of data", a.nFileSizeLow, static_cast<unsigned long long>(blobs));
        ++n;
    }
}
struct Half4 { UINT w = 0, h = 0; std::vector<std::uint16_t> v; };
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
bool load(const std::wstring& path, Half4& t) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") || !f) return false;
    bool ok = std::fread(&t.w, 4, 1, f) == 1 && std::fread(&t.h, 4, 1, f) == 1 && t.w <= 16384 && t.h <= 16384;
    if (ok) { t.v.resize(std::size_t(t.w) * t.h * 4); ok = std::fread(t.v.data(), 2, t.v.size(), f) == t.v.size(); }
    std::fclose(f);
    return ok;
}
float half(std::uint16_t h) {
    const int e = h >> 10 & 31, m = h & 1023;
    const float v = e == 0 ? std::ldexp(float(m), -24) : std::ldexp(float(m + 1024), e - 25);
    return h & 0x8000 ? -v : v;
}
void replay(Gpu& g, const std::wstring& from, const std::wstring& to) {
    vc::set_device(g.device.Get());
    std::uint64_t id = 0;
    for (int shot = 1; shot <= 9; ++shot)
        for (const wchar_t* which : {L"prev2_", L"prev_", L""}) {
            const std::wstring name = L"capture_" + std::to_wstring(shot) + L"_" + which;
            Half4 depth, motion, picture;
            FILE* cameras = nullptr;
            if (_wfopen_s(&cameras, (from + L"\\capture_" + std::to_wstring(shot) + L"_cameras.txt").c_str(), L"r") || !cameras) continue;  // (no such capture)
            float jitter[2] = {};
            for (char line[1024]; std::fgets(line, sizeof line, cameras);) {
                const std::string start = std::string(!*which ? "current" : which[4] == L'2' ? "prev2" : "prev") + " view_to_clip";
                float m[10] = {};
                if (std::strncmp(line, start.c_str(), start.size()) == 0 && std::sscanf(line + start.size(), "%f %f %f %f %f %f %f %f %f %f", m, m + 1, m + 2, m + 3, m + 4, m + 5, m + 6, m + 7, m + 8, m + 9) == 10)
                    { jitter[0] = m[8] / 2; jitter[1] = -m[9] / 2; }  // (of the picture: rendered pixels below)
            }
            std::fclose(cameras);
            if (!load(from + L"\\" + name + L"depth.f16", depth) || !load(from + L"\\" + name + L"motion.f16", motion) || !load(from + L"\\" + name + L"frame.f16", picture)) {
                EXPECT(false, "%ls not read", name.c_str());
                continue;
            }
            const UINT w = depth.w, h = depth.h, n = w * h;
            std::vector<float> d(n);
            for (UINT i = 0; i < n; ++i) d[i] = half(depth.v[std::size_t(i) * 4]);
            const auto mt = upload(g, motion.v.data(), w, h, 8, DXGI_FORMAT_R16G16B16A16_FLOAT), pt = upload(g, picture.v.data(), picture.w, picture.h, 8, DXGI_FORMAT_R16G16B16A16_FLOAT);
            struct Change { const char* what; float wall, tilt, longer, grass, post = 0; };
            std::vector<Change> changes = {{"as captured", 0, 0, 1, 0}};
            if (!*which && shot <= 2) {
                for (const float cm : {150.f, 100.f, 80.f, 60.f, 50.f, 45.f, 40.f, 35.f, 30.f, 25.f, 20.f}) changes.push_back({"wall ahead", cm, 0, 1, 0});
                for (const float cm : {100.f, 60.f, 50.f, 40.f, 30.f}) changes.push_back({"wall at the side", cm, 2, 1, 0});
                for (const float x : {1.5f, 2.f, 3.f, 4.f, 6.f}) changes.push_back({"longer weapon", 0, 0, x, 0});
                for (const float cm : {60.f, 45.f, 38.f, 33.f, 30.f}) changes.push_back({"post, open behind", 0, 0, 1, 0, cm});
                for (const float share : {0.0001f, 0.002f, 0.02f}) changes.push_back({"grass at 20-90 cm", 0, 0, 1, share});
            }
            for (const Change& c : changes) {
                std::vector<float> z(n);
                std::vector<std::uint8_t> weapon(n);
                for (UINT i = 0; i < n; ++i) {
                    const bool mine = d[i] > 0.01f;  // (nearer than a metre: in these captures nothing else is)
                    float v = mine ? d[i] / (1 + (c.longer - 1) * std::clamp((1 / d[i] - 3.5f) / 12, 0.0f, 1.0f)) : d[i];
                    const float side = float(i % w) / float(w);
                    if (c.wall > 0) { const float at = 1 / (c.wall * (1 + c.tilt * side)); weapon[i] = mine && v >= at; v = std::max(v, at); }
                    else weapon[i] = mine;
                    if (c.grass > 0 && !mine && (i % w * 2654435761u ^ (i / w / 90) * 40503u) % 100000 < std::uint32_t(c.grass * 100000)) v = 1 / (20 + 70 * float(i / w % 90) / 90);
                    if (c.post > 0 && !mine && i % w > w / 5 && i % w < w * 2 / 5) v = std::max(v, 1 / (c.post * (1 + 0.2f * float(i / w) / float(h))));
                    z[i] = v;
                }
                const auto dt = upload(g, z.data(), w, h, 4, DXGI_FORMAT_R32_FLOAT);
                vc::Frame f;
                f.depth = dt.Get(); f.motion = mt.Get(); f.picture = pt.Get();
                f.depth_ext = {0, 0, w, h}; f.out_w = picture.w; f.out_h = picture.h; f.picture_rect = {0, 0, picture.w, picture.h};
                for (int i = 0; i < 4; ++i) f.clip_to_prev[i * 5] = 1;  // (nothing turns in these: the judgement by motion is not tried here)
                f.jitter[0] = jitter[0] * w; f.jitter[1] = jitter[1] * h;
                f.by_depth = true; f.distance[0] = 1; f.guard_limit = n / kGapStray;
                toolkit::FirstPersonPlane first{PlaneSignal{PlaneSignal::kDepth}};
                PlaneSignal s;
                ID3D12Resource* cover = nullptr;
                float lo, hi;
                for (int k = 0; k < 9; ++k) {
                    f.frame = ++id;
                    EXPECT(vc::measure(f, g.list.Get()), "measured: %s", vc::stats().reason);
                    first.plane(s);
                    if (first.depth(lo, hi)) {
                        f.near_depth = 1 / s.near_distance; f.guard_depth = 1 / s.gap; f.most = s.most;
                        f.jitter_sign = s.jitter_sign; f.margin = s.margin;
                        if (k == 8) cover = vc::cover(f, g.list.Get());
                    } else f.near_depth = 0;
                    g.run();
                    for (vc::Measured m; vc::poll(m);) {
                        PlaneMeasure pm;
                        pm.pixels = m.pixels;
                        for (unsigned i = 0; i < vc::kBins; ++i) pm.bins[i] = {m.bins[i].pixels, m.bins[i].carried, m.bins[i].world};
                        first.measured(pm);
                    }
                }
                std::printf("%ls %-17s", name.c_str(), c.what);
                if (c.wall + c.post > 0) std::printf(" %3.0f cm", c.wall + c.post); else if (c.longer > 1) std::printf(" x%.1f   ", c.longer); else if (c.grass > 0) std::printf(" %.2f%% ", c.grass * 100); else std::printf("       ");
                if (!cover) { std::printf(" NO MASK  %s\n", first.note()); continue; }
                const auto px = g.read(cover, 1);
                std::uint32_t of = 0, missed = 0, wrong = 0, any = 0;
                for (UINT i = 0; i < n; ++i) {
                    const std::size_t o = std::size_t(i / w * picture.h / h + picture.h / h / 2) * picture.w + i % w * picture.w / w + picture.w / w / 2;
                    const bool on = px[o] >= 128;
                    of += weapon[i]; any += on; missed += weapon[i] && !on; wrong += !weapon[i] && on;
                }
                std::printf(any ? " mask, %u of %u weapon px missed, %u others marked  %s\n" : " EMPTY MASK (%u of %u, %u)  %s\n", missed, of, wrong, first.note());
                if (c.wall + c.post > 0 || c.longer > 1 || c.grass > 0) continue;
                FILE* out = nullptr;
                if (_wfopen_s(&out, (to + L"\\" + name + L"mask.pgm").c_str(), L"wb") || !out) continue;
                std::fprintf(out, "P5 %u %u 255\n", picture.w, picture.h);
                std::fwrite(px.data(), 1, px.size(), out);
                std::fclose(out);
            }
        }
    vc::reset();
}
std::uint16_t to_half(float v) {
    int e = 0;
    const float m = std::frexp(std::abs(v), &e);  // (0.5 .. 1; nothing here is past a half's range)
    const std::uint16_t sign = v < 0 ? 0x8000 : 0;
    return e < -13 ? std::uint16_t(sign | std::uint16_t(std::ldexp(std::abs(v), 24) + 0.5f)) : std::uint16_t(sign | (std::uint32_t((e + 14) << 10) + std::uint32_t((m * 2 - 1) * 1024 + 0.5f)));
}
// Probe shots through the game's own mark, by the calls of the add-on. Each: <n>.txt "w h out_w out_h jitter_x jitter_y mv_scale_x mv_scale_y" and
// the 16 of clip_to_prev; <n>_depth (floats), _plane (BGRA8), _motion (2 halves), _picture (10 10 10 2).
void marked(Gpu& g, const std::wstring& from, const std::wstring& to) {
    vc::set_device(g.device.Get());
    std::uint64_t frequency = 0, id = 0;
    g.queue->GetTimestampFrequency(&frequency);
    vc::set_timestamp_frequency(frequency);
    const auto read = [&](const std::wstring& name, std::size_t bytes) {
        std::vector<std::uint8_t> v(bytes);
        FILE* f = nullptr;
        if (_wfopen_s(&f, (from + L"\\" + name).c_str(), L"rb") || !f) { EXPECT(false, "%ls not read", name.c_str()); return v; }
        EXPECT(std::fread(v.data(), 1, bytes, f) == bytes, "%ls is short", name.c_str());
        std::fclose(f);
        return v;
    };
    for (int shot = 1; shot <= 9; ++shot) {
        FILE* t = nullptr;
        if (_wfopen_s(&t, (from + L"\\" + std::to_wstring(shot) + L".txt").c_str(), L"r") || !t) continue;
        UINT w = 0, h = 0, ow = 0, oh = 0;
        float jitter[2] = {}, scale[2] = {}, prev[16] = {};
        bool ok = std::fscanf(t, "%u %u %u %u %f %f %f %f", &w, &h, &ow, &oh, jitter, jitter + 1, scale, scale + 1) == 8;
        for (float& v : prev) ok = ok && std::fscanf(t, "%f", &v) == 1;
        std::fclose(t);
        if (!ok) { EXPECT(false, "shot %d not read", shot); continue; }
        const std::wstring name = std::to_wstring(shot);
        const UINT n = w * h;
        const auto depth = read(name + L"_depth", n * 4ull), plane = read(name + L"_plane", n * 4ull), motion = read(name + L"_motion", n * 4ull), picture = read(name + L"_picture", ow * 4ull * oh);
        std::vector<float> d(n);
        std::memcpy(d.data(), depth.data(), depth.size());
        const auto pt = upload(g, picture.data(), ow, oh, 4, DXGI_FORMAT_R10G10B10A2_UNORM);
        struct Change { const char* what; float cm; bool post; };
        for (const Change& c : {Change{"as captured", 0, false}, Change{"wall", 40, false}, Change{"wall", 20, false}, Change{"wall", 10, false}, Change{"wall", 5, false}, Change{"post", 30, true}, Change{"post", 8, true}}) {
            std::vector<float> z = d;
            std::vector<std::uint8_t> marks = plane, moves = motion, weapon(n);
            for (UINT i = 0; i < n; ++i) {
                const bool there = c.cm > 0 && (!c.post || (i % w > w * 2 / 5 && i % w < w * 3 / 5));
                if (there && 1 / c.cm > z[i]) {  // (marked and moving as the scenery: the weapon behind it is hidden)
                    z[i] = 1 / c.cm;
                    marks[i * 4 + 3] = 0x21;
                    const float u = (float(i % w) + 0.5f) / float(w), v = (float(i / w) + 0.5f) / float(h), at[4] = {u * 2 - 1, 1 - v * 2, z[i], 1};
                    float p[4] = {};
                    for (int a = 0; a < 4; ++a) for (int b = 0; b < 4; ++b) p[a] += at[b] * prev[b * 4 + a];
                    const std::uint16_t mv[2] = {to_half((p[0] / p[3] * 0.5f + 0.5f - u) / scale[0]), to_half((0.5f - p[1] / p[3] * 0.5f - v) / scale[1])};
                    std::memcpy(&moves[i * 4], mv, 4);
                }
                weapon[i] = z[i] > 1.0f / 64 && z[i] == d[i];
            }
            const auto mt = upload(g, moves.data(), w, h, 4, DXGI_FORMAT_R16G16_FLOAT), dt = upload(g, z.data(), w, h, 4, DXGI_FORMAT_R32_FLOAT), at = upload(g, marks.data(), w, h, 4, DXGI_FORMAT_B8G8R8A8_UNORM);
            toolkit::FirstPersonPlane first{stalker2_hands()};
            PlaneSignal s;
            ID3D12Resource* cover = nullptr;
            for (int k = 0; k < 24; ++k) {
                first.plane(s);
                vc::Frame f;
                f.frame = ++id;
                f.depth = dt.Get(); f.motion = mt.Get(); f.picture = pt.Get();
                f.depth_ext = {0, 0, w, h}; f.out_w = ow; f.out_h = oh; f.picture_rect = {0, 0, ow, oh};
                std::copy(prev, prev + 16, f.clip_to_prev);
                for (int i = 0; i < 2; ++i) { f.jitter[i] = jitter[i]; f.mv_scale[i] = scale[i]; }
                f.jitter_sign = s.jitter_sign; f.margin = s.margin; f.mark = {s.channel, s.mask, s.value};
                f.distance[0] = 1; f.bins = f.near_only = true; f.near_depth = 1 / s.near_distance; f.most = s.most;
                EXPECT(vc::take(id, at.Get(), D3D12_RESOURCE_STATE_COMMON, g.list.Get(), false, {}) && vc::whole(id, f.depth_ext, w, h), "taken: %s", vc::stats().reason);
                EXPECT(vc::measure(f, g.list.Get()), "measured: %s", vc::stats().reason);
                float lo, hi;
                cover = first.depth(lo, hi) && s.use_marks && s.depth_too ? vc::cover(f, g.list.Get()) : nullptr;
                g.run();
                for (vc::Measured m; vc::poll(m);) {
                    PlaneMeasure pm{m.pixels, m.marked, m.marked_near, m.near_all, m.depth_min, m.depth_max, m.marked_tested, m.marked_carried, m.marked_world, m.rest_tested, m.rest_carried};
                    for (unsigned i = 0; i < vc::kBins; ++i) pm.bins[i] = {m.bins[i].pixels, m.bins[i].carried, m.bins[i].world};
                    first.measured(pm);
                }
            }
            std::printf("shot %d %-11s %2.0f cm", shot, c.what, c.cm);
            if (!cover) { std::printf(" NO MASK  %s\n", first.note()); continue; }
            const auto px = g.read(cover, 1);
            std::uint32_t of = 0, missed = 0, wrong = 0, far_off = 0;
            for (UINT i = 0; i < n; ++i) {
                const int x = int(i % w), y = int(i / w);
                const bool on = px[std::size_t(y * oh / h + oh / h / 2) * ow + x * ow / w + ow / w / 2] >= 128;
                of += weapon[i]; missed += weapon[i] && !on; wrong += !weapon[i] && on;
                if (weapon[i] || !on) continue;
                bool beside = false;  // (the margin: next to one of the weapon's)
                for (int b = -2; b <= 2; ++b) for (int a = -2; a <= 2; ++a)
                    if (x + a >= 0 && x + a < int(w) && y + b >= 0 && y + b < int(h)) beside |= weapon[std::size_t(y + b) * w + x + a] != 0;
                far_off += !beside;
            }
            const auto st = vc::stats();
            std::printf(" %u of %u weapon px missed, %u others marked (%u not beside it); copy %.3f measure %.3f cover %.3f ms  %s\n", missed, of, wrong, far_off, st.take_ms, st.measure_ms, st.cover_ms, first.note());
            EXPECT(missed == 0 && far_off == 0, "shot %d, %s at %.0f cm: exact", shot, c.what, c.cm);
            if (c.cm > 0) continue;
            FILE* out = nullptr;
            if (_wfopen_s(&out, (to + L"\\" + name + L"_mask.pgm").c_str(), L"wb") || !out) continue;
            std::fprintf(out, "P5 %u %u 255\n", ow, oh);
            std::fwrite(px.data(), 1, px.size(), out);
            std::fclose(out);
        }
    }
    // GPU time, the two ways by turns on one frame (the clocks move between runs): a picture with hands, 60 of each.
    {
        const UINT w = 1720, h = 720, ow = 3440, oh = 1440;
        const auto dt = upload(g, read(L"1_depth", w * 4ull * h).data(), w, h, 4, DXGI_FORMAT_R32_FLOAT), at = upload(g, read(L"1_plane", w * 4ull * h).data(), w, h, 4, DXGI_FORMAT_B8G8R8A8_UNORM);
        const auto mt = upload(g, read(L"1_motion", w * 4ull * h).data(), w, h, 4, DXGI_FORMAT_R16G16_FLOAT), pt = upload(g, read(L"1_picture", ow * 4ull * oh).data(), ow, oh, 4, DXGI_FORMAT_R10G10B10A2_UNORM);
        for (int round = 0; round < 6; ++round) {
            const bool marks = round % 2 != 0;
            vc::reset();
            vc::set_device(g.device.Get());
            vc::set_timestamp_frequency(frequency);
            for (int k = 0; k < 60; ++k) {
                vc::Frame f;
                f.frame = ++id;
                f.depth = dt.Get(); f.motion = mt.Get(); f.picture = pt.Get();
                f.depth_ext = {0, 0, w, h}; f.out_w = ow; f.out_h = oh; f.picture_rect = {0, 0, ow, oh};
                for (int i = 0; i < 4; ++i) f.clip_to_prev[i * 5] = 1;
                f.margin = 1; f.distance[0] = 1; f.most = w * h; f.mark = {3, 0x40, 0x40};
                f.by_depth = !marks; f.bins = f.near_only = marks;
                f.near_depth = marks ? 1 / 64.0f : 1 / 20.0f; f.guard_depth = 1 / 25.0f; f.guard_limit = 200;
                if (marks) vc::take(id, at.Get(), D3D12_RESOURCE_STATE_COMMON, g.list.Get(), false, {});
                vc::measure(f, g.list.Get());
                EXPECT(vc::cover(f, g.list.Get()) != nullptr, "timed: %s", vc::stats().reason);
                g.run();
                for (vc::Measured m; vc::poll(m);) {}
            }
            const auto st = vc::stats();
            std::printf("GPU time, %s: copy %.3f measure %.3f cover %.3f, together %.3f ms\n", marks ? "by the mark " : "by distance ", st.take_ms, st.measure_ms, st.cover_ms, st.take_ms + st.measure_ms + st.cover_ms);
        }
    }
    vc::reset();
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Gpu g;
    if (!g.make()) { std::printf(failures ? "FAIL device\n" : "SKIP: no NVIDIA adapter\n"); return failures ? 1 : 0; }
    if (argc == 4 && std::wstring(argv[1]) == L"--marked") { marked(g, argv[2], argv[3]); return failures ? 1 : 0; }
    if (argc == 4 && std::wstring(argv[1]) == L"--replay") { replay(g, argv[2], argv[3]); return failures ? 1 : 0; }
    Scene s;
    s.make(g);
    const auto lap = [last = GetTickCount64()](const char* what) mutable { const auto t = GetTickCount64(); std::printf("(%s: %.1f s)\n", what, double(t - last) / 1000); last = t; };
    auto timed = lap;
    test_cover(g, s);
    timed("cover");
    EXPECT(g.complaints() == 0, "Direct3D has nothing to say against the coverage");
    test_way(g, s);
    timed("way");
    test_by_depth(g, s);
    timed("by depth");
    test_marked(g, s);
    timed("marked");
    test_padded(g);
    EXPECT(g.complaints() == 0, "Direct3D has nothing to say against padded textures");
    timed("padded");
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    const std::wstring folder = argc > 1 ? argv[1] : std::wstring(temp) + L"fw_cover12_" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(folder.c_str(), nullptr);
    test_capture(g, s, folder);
    EXPECT(g.complaints() == 0, "...nor against the rest");
    if (argc <= 1) {
        for (const wchar_t* n : {L"pistol_turning", L"pistol_still", L"holstered", L"third_person"}) DeleteFileW((folder + L"\\fp_probe_" + n + L".fwp").c_str());
        RemoveDirectoryW(folder.c_str());
    }
    std::printf(failures ? "%d failure(s)\n" : "viewmodel cover (Direct3D 12): all passed\n", failures);
    return failures ? 1 : 0;
}
