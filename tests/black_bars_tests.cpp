// E078 (from E044): black bars, end to end on the GPU - a game with a pillarboxed or letterboxed picture through fw::Producer, the presenter's
// Renderer and Latewarp, judged on the picture as presented (Renderer::set_bench_copy). Uses nothing the renderer did not have before
// E078, so it can be built against an older one: there the bars' cases fail. Without a Latewarp 310.7 nothing is warped here: only the
// places found and what is shown unwarped are checked.
//   black_bars_tests [--latewarp-dir <folder>] [--hashes <file>]   (hashes: the no-bars pictures', to compare two builds)
#include "addon/producer.hpp"
#include "presenter/pose.hpp"
#include "presenter/renderer.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

using namespace fw;
using Microsoft::WRL::ComPtr;

namespace {
int g_failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++g_failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

struct Colour { float r, g, b, a; };
constexpr Colour kBlack{0, 0, 0, 1}, kNone{0, 0, 0, 0}, kDark{0.2f, 0.2f, 0.2f, 1}, kWhite{1, 1, 1, 1}, kRed{1, 0, 0, 1}, kGreen{0, 1, 0, 1}, kBlue{0, 0, 1, 1};
struct Box { LONG x0, y0, x1, y1; Colour c; };

struct Image {
    std::uint32_t w = 0, h = 0;
    std::vector<float> px;  // rgb
    std::vector<std::uint32_t> raw;
    const float* at(std::uint32_t x, std::uint32_t y) const { return &px[(std::size_t(y) * w + x) * 3]; }
};

D3D12_RESOURCE_BARRIER barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
    D3D12_RESOURCE_BARRIER x{}; x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
    return x;
}

// One device's own queue, list and render target views.
struct Gpu {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12DescriptorHeap> rtvs;
    UINT64 value = 0;
    UINT next = 0;
    void make(ID3D12Device* d) {
        device = d;
        D3D12_COMMAND_QUEUE_DESC qd{};
        d->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
        d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
        d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list));
        list->Close();
        d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
        D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 64, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        d->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvs));
    }
    void open() { alloc->Reset(); list->Reset(alloc.Get(), nullptr); next = 0; }
    void submit() { list->Close(); ID3D12CommandList* l[] = {list.Get()}; queue->ExecuteCommandLists(1, l); }
    void wait() {
        queue->Signal(fence.Get(), ++value);
        while (fence->GetCompletedValue() < value) Sleep(0);
    }
    ComPtr<ID3D12Resource> texture(UINT w, UINT h, DXGI_FORMAT f, D3D12_RESOURCE_STATES s, bool uav = false) {
        D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC t{}; t.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; t.Width = w; t.Height = h; t.DepthOrArraySize = 1;
        t.MipLevels = 1; t.Format = f; t.SampleDesc.Count = 1;
        t.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | (uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE);
        ComPtr<ID3D12Resource> r;
        device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &t, s, nullptr, IID_PPV_ARGS(&r));
        return r;
    }
    // (r in the render target state)
    void paint(ID3D12GraphicsCommandList* l, ID3D12Resource* r, Colour all, const std::vector<Box>& boxes) {
        auto rtv = rtvs->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += SIZE_T(next++ % 64) * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        device->CreateRenderTargetView(r, nullptr, rtv);
        l->ClearRenderTargetView(rtv, &all.r, 0, nullptr);
        for (const Box& b : boxes) { const D3D12_RECT rc{b.x0, b.y0, b.x1, b.y1}; if (rc.right > rc.left && rc.bottom > rc.top) l->ClearRenderTargetView(rtv, &b.c.r, 1, &rc); }
    }
    Image read(ID3D12Resource* r, D3D12_RESOURCE_STATES state) {
        Image out;
        const auto d = r->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{}; UINT64 total = 0;
        device->GetCopyableFootprints(&d, 0, 1, 0, &fp, nullptr, nullptr, &total);
        D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = total; bd.Height = 1; bd.DepthOrArraySize = 1;
        bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> buffer;
        device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buffer));
        open();
        if (state != D3D12_RESOURCE_STATE_COPY_SOURCE) { const auto b = barrier(r, state, D3D12_RESOURCE_STATE_COPY_SOURCE); list->ResourceBarrier(1, &b); }
        D3D12_TEXTURE_COPY_LOCATION to{buffer.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}}, from{r, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        to.PlacedFootprint = fp;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        if (state != D3D12_RESOURCE_STATE_COPY_SOURCE) { const auto b = barrier(r, D3D12_RESOURCE_STATE_COPY_SOURCE, state); list->ResourceBarrier(1, &b); }
        submit(); wait();
        out.w = UINT(d.Width); out.h = d.Height;
        out.px.resize(std::size_t(out.w) * out.h * 3); out.raw.resize(std::size_t(out.w) * out.h);
        const std::uint8_t* p = nullptr;
        buffer->Map(0, nullptr, reinterpret_cast<void**>(const_cast<std::uint8_t**>(&p)));
        for (UINT y = 0; y < out.h; ++y)
            for (UINT x = 0; x < out.w; ++x) {
                const UINT bytes = d.Format == DXGI_FORMAT_R8_UNORM ? 1 : 4;
                std::uint32_t v = 0; std::memcpy(&v, p + fp.Offset + SIZE_T(y) * fp.Footprint.RowPitch + x * bytes, bytes);
                const std::size_t i = std::size_t(y) * out.w + x;
                out.raw[i] = v;
                const bool ten = d.Format == DXGI_FORMAT_R10G10B10A2_UNORM;
                for (int c = 0; c < 3; ++c) out.px[i * 3 + c] = ten ? float((v >> (10 * c)) & 1023) / 1023.0f : float((v >> (8 * c)) & 255) / 255.0f;
            }
        buffer->Unmap(0, nullptr);
        return out;
    }
};

// Centre of the pixels `is` holds for, along x or y, within a box.
double centre(const Image& im, bool columns, const Box& in, const std::function<bool(const float*)>& is) {
    double sum = 0, n = 0;
    for (LONG y = in.y0; y < in.y1; ++y)
        for (LONG x = in.x0; x < in.x1; ++x)
            if (is(im.at(x, y))) { sum += (columns ? x : y) + 0.5; ++n; }
    return n ? sum / n : -1;
}
bool white(const float* p) { return p[0] > 0.6f && p[1] > 0.6f && p[2] > 0.6f; }
bool red(const float* p) { return p[0] > 0.6f && p[1] < 0.3f && p[2] < 0.3f; }
bool green(const float* p) { return p[1] > 0.6f && p[0] < 0.3f && p[2] < 0.3f; }

// The game's screen and what it renders.
struct Setup {
    std::uint32_t w, h;            // back buffer
    std::uint32_t px, py, pw, ph;  // the picture in it
    std::uint32_t dw, dh;          // depth
    DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
};
struct Extra {
    bool hud_pair = false;   // a HUD-less picture and a UI layer, at the picture's size
    bool layer = false;      // the HUD layer alone, as the add-on finds it, at the picture's size
    bool wide = false;       // ...that layer at the back buffer's size, one more patch of it in the bar
    bool black = false;      // the picture is black
    std::vector<Box> boxes;  // drawn over the back buffer
};

// A game adapter's hands: their coverage, a patch at the same place of the picture whatever the texture's size.
struct Hands : FrameTap {
    ID3D12Resource* cover = nullptr;
    void tagged(std::uint64_t, Tex, ID3D12Resource*, D3D12_RESOURCE_STATES, const TexInfo&, ID3D12GraphicsCommandList*) override {}
    bool presenting(const Present&, Cover& c) override { c = {cover, 0.0f, 0.02f}; return cover != nullptr; }
};

struct Test {
    Hands hands;
    Gpu game, own;
    Producer producer;
    Renderer renderer;
    Latewarp12 latewarp;
    HWND window = nullptr;
    Setup s{};
    ComPtr<ID3D12Resource> backbuffer, depth, hudless, layer, wide, bench;
    ComPtr<ID3D12Fence> bench_fence;
    UINT64 bench_value = 0;
    std::uint64_t frame = 1;
    IngestedSource src;
    Mat4 projection{};
    const CameraBasis basis{{0, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 0}};
    static constexpr LONG kHud[4] = {64, 48, 160, 112};  // (the HUD patch, in the picture)

    void use(const Setup& n) {
        renderer.wait_idle(); game.wait();
        s = n;
        producer.set_swapchain(window, s.w, s.h, s.format, 0);
        renderer.resize(s.w, s.h);
        renderer.set_output(s.format, 0);
        backbuffer = game.texture(s.w, s.h, s.format, D3D12_RESOURCE_STATE_PRESENT);
        depth = game.texture(s.dw, s.dh, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        hudless = game.texture(s.pw, s.ph, s.format, D3D12_RESOURCE_STATE_RENDER_TARGET);
        layer = game.texture(s.pw, s.ph, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const float aspect = float(s.pw) / float(s.ph);
        const float p[16] = {1.0f / aspect, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 10.0f, 0};
        std::memcpy(projection.data(), p, sizeof(p));
        D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC t{}; t.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; t.Width = s.w; t.Height = s.h; t.DepthOrArraySize = 1;
        t.MipLevels = 1; t.Format = renderer.swap_format(); t.SampleDesc.Count = 1;
        bench.Reset();
        renderer.device()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &t, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&bench));
    }
    // The picture: grey, a red line across the middle, a white one down it.
    std::vector<Box> scene(LONG x, LONG y) const {
        const LONG w = LONG(s.pw), h = LONG(s.ph);
        return {{x, y, x + w, y + h, kDark}, {x, y + h / 2 - 4, x + w, y + h / 2 + 4, kRed}, {x + w / 2 - 4, y, x + w / 2 + 4, y + h, kWhite}};
    }
    // One game frame rendered, published and taken in; not presented yet.
    void step(const Extra& e) {
        const Shared& sh = *producer.shared();
        for (int i = 0; i < kSlots; ++i) const_cast<Shared&>(sh).slots[i].state = kFree;
        const std::uint64_t id = frame++;
        game.open();
        auto* l = game.list.Get();
        auto b = barrier(backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        l->ResourceBarrier(1, &b);
        const LONG x = LONG(s.px), y = LONG(s.py);
        std::vector<Box> all = e.black ? std::vector<Box>{} : scene(x, y);
        const Box hud{kHud[0], kHud[1], kHud[2], kHud[3], kGreen};
        if (e.hud_pair || e.layer) all.push_back({x + hud.x0, y + hud.y0, x + hud.x1, y + hud.y1, kGreen});
        all.insert(all.end(), e.boxes.begin(), e.boxes.end());
        game.paint(l, backbuffer.Get(), kBlack, all);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        l->ResourceBarrier(1, &b);
        game.paint(l, depth.Get(), {0.01f, 0, 0, 0}, {});
        Camera cam{};
        std::memcpy(cam.view_to_clip, projection.data(), sizeof(cam.view_to_clip));
        cam.right[1] = 1; cam.up[2] = 1; cam.fwd[0] = 1;
        cam.near_plane = 10.0f; cam.fov = 1.5708f; cam.aspect = float(s.pw) / float(s.ph); cam.depth_inverted = 1;
        for (int i = 0; i < 16; i += 5) cam.clip_to_prev_clip[i] = 1.0f;
        producer.on_constants(id, cam);
        producer.on_tag(id, kDepth, depth.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, 0, 0, s.dw, s.dh, l);
        if (e.hud_pair || e.layer) game.paint(l, layer.Get(), kNone, {hud});
        if (e.hud_pair) {
            game.paint(l, hudless.Get(), kBlack, scene(0, 0));
            producer.on_tag(id, kHudless, hudless.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, 0, 0, s.pw, s.ph, l);
            producer.on_tag(id, kUi, layer.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, 0, 0, s.pw, s.ph, l);
        } else if (e.layer) {
            if (e.wide) {
                wide = game.texture(s.w, s.h, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_STATE_RENDER_TARGET);
                game.paint(l, wide.Get(), kNone, {{x + hud.x0, y + hud.y0, x + hud.x1, y + hud.y1, kGreen}, {0, 0, 50, 50, kGreen}});
            }
            producer.on_ui_layer(e.wide ? wide.Get() : layer.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, l);
        }
        const auto token = producer.begin_present(backbuffer.Get(), l);
        game.submit();
        producer.finish_present(game.queue.Get(), token);
        game.wait();
        int slot = -1;
        for (int i = 0; i < kSlots; ++i) if (sh.slots[i].state == kReady && sh.slots[i].frame_id == id) slot = i;
        EXPECT(token && slot >= 0, "frame %llu published", static_cast<unsigned long long>(id));
        list_of_step = renderer.begin_frame();
        src = slot >= 0 ? renderer.ingest(sh, slot) : IngestedSource{};
        EXPECT(src.valid && src.has_depth, "frame %llu taken in", static_cast<unsigned long long>(id));
    }
    void run(int n, const Extra& e) {
        for (int i = 0; i < n; ++i) { step(e); renderer.finish_frame(false, 0); }
        renderer.wait_idle();
        for (const auto& note : renderer.take_notes()) if (note.find("opened shared") == std::string::npos) std::printf("  note: %s\n", note.c_str());
    }
    // A new frame shown from a turned / moved camera, as presented.
    Image show(const Extra& e, double yaw, double pitch, double side = 0) {
        step(e);
        CameraBasis target = apply_rotation(basis, {0, 0, 1}, yaw, pitch, basis.pos);
        target.pos = target.pos + target.right * side;
        auto in = renderer.latewarp_inputs(src, true);
        in.depth_inverted = true;
        // (Renderer's list, open since step's begin_frame, is what latewarp records on)
        const bool ok = warps && latewarp.evaluate(list_of_step, in, true, view_matrix(target, {}), view_matrix(basis, {}), projection);
        EXPECT(ok || !warps, "evaluate: %s", latewarp.status().c_str());
        renderer.set_bench_copy(bench.Get(), bench_fence.Get(), ++bench_value);
        renderer.finish_frame(ok, 0);
        renderer.wait_idle();
        return own.read(bench.Get(), D3D12_RESOURCE_STATE_COMMON);
    }
    ID3D12GraphicsCommandList* list_of_step = nullptr;
    bool warps = false;
};

// The displacement of the picture's lines when the camera turns, and everything outside the picture as the game drew it.
void check_turns(Test& t, const char* name, const Extra& e) {
    const Setup& s = t.s;
    if (!t.warps) return;
    const Box pic{LONG(s.px), LONG(s.py), LONG(s.px + s.pw), LONG(s.py + s.ph), {}};
    // (looked for away from the other line and the HUD patch)
    const Box low{pic.x0, pic.y0 + LONG(s.ph) * 3 / 4, pic.x1, pic.y1 - 8, {}}, right{pic.x0 + LONG(s.pw) * 3 / 4, pic.y0, pic.x1 - 8, pic.y1, {}};
    const double turn = 5.0 * 3.14159265358979 / 180.0, aspect = double(s.pw) / s.ph;
    const Image still = t.show(e, 0, 0);
    const double x0 = centre(still, true, low, white), y0 = centre(still, false, right, red);
    EXPECT(std::fabs(x0 - (s.px + s.pw / 2.0)) < 1.0 && std::fabs(y0 - (s.py + s.ph / 2.0)) < 1.0, "%s: still, the lines stay (%.1f, %.1f)", name, x0, y0);
    const Image yawed = t.show(e, turn, 0), pitched = t.show(e, 0, turn), moved = t.show(e, 0, 0, 50.0);
    const double dx = centre(yawed, true, low, white) - x0, dy = centre(pitched, false, right, red) - y0, dm = centre(moved, true, low, white) - x0;
    const double ex = std::tan(turn) / aspect * s.pw / 2.0, ey = std::tan(turn) * s.ph / 2.0, em = 0.05 / aspect * s.pw / 2.0;
    std::printf("%s: yaw 5 deg %.1f px (expected -%.1f), pitch 5 deg %.1f px (expected %.1f), sideways %.1f px (expected -%.1f)\n", name, dx, ex, dy, ey, dm, em);
    EXPECT(std::fabs(dx + ex) < 1.5, "%s: yaw moves the picture by %.1f px, expected -%.1f", name, dx, ex);
    EXPECT(std::fabs(dy - ey) < 1.5, "%s: pitch moves the picture by %.1f px, expected %.1f", name, dy, ey);
    EXPECT(std::fabs(dm + em) < 1.5, "%s: a sideways move moves the picture by %.1f px, expected -%.1f", name, dm, em);
    const Image own = t.game.read(t.backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT);
    for (const Image* im : {&still, &yawed, &pitched, &moved}) {
        std::uint32_t outside = 0;
        for (std::uint32_t y = 0; y < s.h; ++y)
            for (std::uint32_t x = 0; x < s.w; ++x) {
                if (LONG(x) >= pic.x0 && LONG(x) < pic.x1 && LONG(y) >= pic.y0 && LONG(y) < pic.y1) continue;
                const float *a = im->at(x, y), *b = own.at(x, y);
                outside += std::fabs(a[0] - b[0]) + std::fabs(a[1] - b[1]) + std::fabs(a[2] - b[2]) > 0.001f;
            }
        EXPECT(outside == 0, "%s: %u pixels outside the picture are not the game's", name, outside);
    }
}

std::uint64_t hash(const Image& im) {
    std::uint64_t h = 1469598103934665603ull;
    for (const std::uint32_t v : im.raw) { h ^= v; h *= 1099511628211ull; }
    return h;
}

#if __has_include("presenter/black_bars.hpp")
// The rule alone (presenter/black_bars.hpp): a 3440x1440 screen, `n` frames with this much of each strip lit.
struct Rule {
    BlackBars b;
    int changes = 0;
    bool run(int n, double aspect, double in_lo, double in_hi, double out_lo, double out_hi, double bar) {
        for (int i = 0; i < n; ++i) {
            const PictureArea before = b.area();
            b.update(3440, 1440, aspect);
            changes += !(b.area() == before);
            if (!b.due()) continue;
            const double k = 1000;
            const std::uint32_t c[BlackBars::kCounts] = {std::uint32_t(in_lo * k), std::uint32_t(in_hi * k), std::uint32_t(out_lo * k), std::uint32_t(out_hi * k), std::uint32_t(bar * k)};
            b.feed(c, b.id(), k, k);
        }
        return b.has_bars();
    }
};
void rule() {
    const double k169 = 16.0 / 9, k219 = 3440.0 / 1440;
    Rule r;
    EXPECT(!r.run(100, k219, 1, 1, 0, 0, 0) && !r.b.due(), "the screen's own shape: nothing looked at");
    {   // a picture as large as before in a screen of another width (found in review: it was still looked for at its old corner)
        BlackBars b;
        b.update(1920, 1080, k169);
        b.update(2560, 1080, k169);
        EXPECT(b.place().x == 320 && b.due(), "1920x1080 to 2560x1080: the picture is looked for in the middle (%u)", b.place().x);
        b.update(1920, 1080, k169);
        EXPECT(b.place().x == 0 && !b.due(), "back again: nothing looked for");
    }
    EXPECT(!r.run(100, k169, 0.01, 0.01, 0, 0, 0), "a dark scene says nothing");
    EXPECT(!r.run(100, k169, 1, 0.01, 0, 0, 0), "nor one lit at one edge only");
    EXPECT(!r.run(100, k169, 1, 1, 0.2, 0, 0.05), "nor a picture that runs on past an edge");
    EXPECT(r.run(12, k169, 0.6, 0.6, 0.0, 0.01, 0.03), "bars, a HUD in one: found");
    EXPECT(r.b.area() == (PictureArea{440, 0, 2560, 1440}), "Requiem's picture");
    r.changes = 0;
    EXPECT(r.run(100, k169, 0, 0, 0, 0, 0) && r.run(100, 0, 1, 1, 0, 0, 0) && r.run(100, k169, 1, 1, 0.5, 0, 0.2) && !r.changes,
           "kept in the dark, without depth, with subtitles in one bar");
    EXPECT(r.run(5, 1708.0 / 960, 1, 1, 0, 0, 0) && !r.changes, "a render size's rounding is the same picture");
    EXPECT(!r.run(1, k219, 1, 1, 0, 0, 0) && r.run(1, k169, 1, 1, 0, 0, 0), "a cutscene's bars go and come back at once");
    EXPECT(!r.run(16, k169, 1, 1, 1, 1, 1), "stretched over the bars: given up");
    EXPECT(!r.run(100, k169, 1, 1, 1, 1, 1), "and not found again");
}
#else
void rule() {}
#endif
}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::filesystem::path dir = std::filesystem::path(exe).parent_path(), logs = dir / L"logs";
    const char* hashes = nullptr;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--latewarp-dir")) dir = argv[i + 1];
        else if (!std::strcmp(argv[i], "--hashes")) hashes = argv[i + 1];
    }
    ComPtr<IDXGIFactory6> factory;
    CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d; adapter->GetDesc1(&d);
        if (d.VendorId == 0x10DE) break;
        adapter.Reset();
    }
    rule();
    if (!adapter) { std::printf("SKIP: no NVIDIA adapter\n"); return g_failures ? 1 : 0; }
    auto owned = std::make_unique<Test>();
    Test& t = *owned;
    ComPtr<ID3D12Device> device;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) { std::printf("FAIL device\n"); return 1; }
    t.game.make(device.Get());
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"FwBarsTest";
    RegisterClassW(&wc);
    // 21:9 and 16:9 screens; 16:9 and 21:9 pictures
    const Setup pillar{1720, 720, 220, 0, 1280, 720, 640, 360}, letter{1280, 720, 0, 92, 1280, 536, 640, 268},
                plain{1280, 720, 0, 0, 1280, 720, 640, 360}, wide{1720, 720, 0, 0, 1720, 720, 860, 360};
    t.window = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, wc.lpszClassName, L"FrameWarp black bars test", WS_POPUP, 0, 0, 1720, 720, nullptr, nullptr, wc.hInstance, nullptr);
    EXPECT(t.producer.attach(device.Get()), "producer attach");
    t.producer.set_swapchain(t.window, pillar.w, pillar.h, pillar.format, 0);
    const Shared& sh = *t.producer.shared();
    std::string error;
    if (!t.renderer.init(sh.adapter, t.window, pillar.w, pillar.h, pillar.format, 0, error)) { std::printf("FAIL renderer: %s\n", error.c_str()); return 1; }
    EXPECT(t.renderer.shader_report().find(" 0 from the cache, 0 compiled") != std::string::npos, "every shader built in");
    EXPECT(t.renderer.open_session(sh.producer_pid, sh.session, error), "open session: %s", error.c_str());
    t.renderer.set_ui_from_hudless(true);
    t.own.make(t.renderer.device());
    t.renderer.device()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&t.bench_fence));
    t.warps = std::filesystem::exists(dir / L"nvngx_latewarp.dll") && t.latewarp.initialize(t.renderer.device(), dir, logs);
    if (!t.warps) std::printf("no Latewarp (--latewarp-dir): nothing warped here\n");

    // Pillarbox and letterbox, 8 and 10 bits, a subtitle in one bar.
    for (const DXGI_FORMAT f : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM}) {
        Setup s = pillar; s.format = f;
        t.use(s);
        Extra e; e.boxes = {{20, 600, 120, 640, {0.5f, 0.5f, 0.5f, 1}}};
        t.run(16, e);
        EXPECT(t.src.color_w == 1280 && t.src.color_h == 720, "pillarbox: the picture is 1280x720 (%ux%u)", t.src.color_w, t.src.color_h);
        check_turns(t, f == DXGI_FORMAT_R8G8B8A8_UNORM ? "pillarbox" : "pillarbox, 10 bits", e);
        s = letter; s.format = f;
        t.use(s);
        e.boxes = {{500, 660, 780, 690, {0.8f, 0.8f, 0.8f, 1}}};
        t.run(16, e);
        EXPECT(t.src.color_w == 1280 && t.src.color_h == 536, "letterbox: the picture is 1280x536 (%ux%u)", t.src.color_w, t.src.color_h);
        check_turns(t, f == DXGI_FORMAT_R8G8B8A8_UNORM ? "letterbox" : "letterbox, 10 bits", e);
    }
    {   // the HUD at the picture's size: a HUD-less picture and a UI layer - split, the HUD stays while the picture turns
        t.use(pillar);
        Extra e; e.hud_pair = true;
        t.run(16, e);
        EXPECT(t.src.has_hudless && t.src.has_ui, "a HUD-less picture and a UI layer of the picture's size are taken (%d, %d)", t.src.has_hudless, t.src.has_ui);
        const Image im = t.show(e, 5.0 * 3.14159265358979 / 180.0, 0);
        const Box all{0, 0, LONG(t.s.w), LONG(t.s.h), {}};
        const double gx = centre(im, true, all, green), gy = centre(im, false, all, green);
        std::printf("HUD of the picture's size: its patch at %.1f, %.1f after a turn (drawn at %.1f, %.1f)\n", gx, gy, 220 + 112.0, 80.0);
        if (t.warps) EXPECT(std::fabs(gx - 332.0) < 0.5 && std::fabs(gy - 80.0) < 0.5, "the HUD stays where the game drew it (%.1f, %.1f)", gx, gy);
        check_turns(t, "pillarbox with a HUD", e);
        // the HUD layer alone, as the add-on finds Resident Evil Requiem's
        Extra l; l.layer = true;
        t.run(4, l);
        EXPECT(t.src.has_ui, "a HUD layer of the picture's size is taken");
        std::vector<std::uint16_t> px; std::uint32_t w = 0, h = 0;
        double sum = 0, n = 0;
        for (const bool wide : {false, true}) {  // (its own size, then the back buffer's)
        l.wide = wide; t.run(4, l); sum = n = 0;
        const bool read = t.renderer.read_back(26, px, w, h);
        if (read) for (std::uint32_t y = 0; y < h; ++y) for (std::uint32_t x = 0; x < w; ++x) if (px[(std::size_t(y) * w + x) * 4 + 3] >= 0x3800) { sum += x + 0.5; ++n; }
        EXPECT(read && w == 1280 && h == 720 && n == 96 * 64 && std::fabs(sum / n - 112.0) < 0.5, "the layer lies on the picture as drawn (%ux%u, %.0f px, centre %.1f)",
               w, h, n, n ? sum / n : -1);
        }
        // the hands' coverage, at both sizes: on the picture where the game drew them
        t.renderer.set_viewmodel(true);
        t.producer.set_frame_tap(0, &t.hands);
#if __has_include("presenter/black_bars.hpp")
        // (what the presenter's loop tells the add-on: take_in_start)
        const_cast<Shared&>(sh).presenter.pid = 1; const_cast<Shared&>(sh).settings.black_bars = 1; const_cast<Shared&>(sh).presenter.picture_w = 1280; const_cast<Shared&>(sh).presenter.picture_h = 720;
#endif
        for (const bool wide : {false, true}) {
            const LONG at = wide ? 220 : 0;
            auto cover = t.game.texture(wide ? 1720 : 1280, 720, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_STATE_RENDER_TARGET);
            t.game.open();
            t.game.paint(t.game.list.Get(), cover.Get(), kNone, {{at + 600, 500, at + 700, 720, kWhite}});
            const auto b = barrier(cover.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
            t.game.list->ResourceBarrier(1, &b);
            t.game.submit(); t.game.wait();
            t.hands.cover = cover.Get();
            t.run(2, e);
            ID3D12Resource* const mask = t.renderer.viewmodel_cover_mask(t.src);
            EXPECT(mask, "hands %s: taken", wide ? "over the back buffer" : "of the picture's size");
            if (!mask) continue;
            const Image im = t.own.read(mask, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            const auto covered = [](const float* p) { return p[0] > 0.5f; };
            const Box all{0, 0, LONG(im.w), LONG(im.h), {}};
            const double cx = centre(im, true, all, covered), cy = centre(im, false, all, covered);
            EXPECT(im.w == 1280 && im.h == 720 && std::fabs(cx - 650) < 0.1 && std::fabs(cy - 610) < 0.1, "hands: at %.1f, %.1f of %ux%u", cx, cy, im.w, im.h);
        }
        t.hands.cover = nullptr; t.producer.set_frame_tap(0, nullptr); t.renderer.set_viewmodel(false);
    }
    {   // once found, dark frames change nothing; the game goes full screen and back
        Extra black; black.black = true;
        int changes = 0; std::uint32_t last = t.src.color_w;
        for (int i = 0; i < 60; ++i) {
            t.step(i % 20 < 15 ? black : Extra{}); t.renderer.finish_frame(false, 0);
            changes += t.src.color_w != last; last = t.src.color_w;
        }
        EXPECT(changes == 0 && last == 1280, "dark frames do not change the picture (%d changes, %u wide)", changes, last);
        // (a cutscene: each right from its first frame on, Latewarp given two to start over)
        for (int i = 0; i < 2; ++i) {
            t.use(wide); t.step({}); t.renderer.finish_frame(false, 0);
            EXPECT(t.src.color_w == 1720, "full screen at once (%u wide)", t.src.color_w);
            check_turns(t, "full 21:9 after bars", {});
            t.use(pillar); t.step({}); t.renderer.finish_frame(false, 0);
            EXPECT(t.src.color_w == 1280, "bars again at once (%u wide)", t.src.color_w);
            check_turns(t, "pillarbox again", {});
        }
    }
#if __has_include("presenter/black_bars.hpp")
    for (const std::uint32_t on : {0u, 1u}) {  // the switch, at once each way
        const_cast<Shared&>(sh).settings.black_bars = on;
        t.step({}); t.renderer.finish_frame(false, 0);
        EXPECT(t.src.color_w == (on ? 1280u : 1720u), "BlackBars=%u: %u wide", on, t.src.color_w);
    }
#endif
    {   // stretched to fill: the same shapes as the pillarbox, no bars - and dark
        const Setup stretched{1720, 720, 0, 0, 1280, 720, 640, 360};
        const auto whole = [&](const char* name, const Extra& e, int frames) {
            t.use(plain); t.run(1, {});
            t.use(stretched);
            for (int i = 0; i < frames; ++i) { t.step(e); t.renderer.finish_frame(false, 0); if (t.src.color_w != 1720) break; }
            EXPECT(t.src.color_w == 1720 && t.src.color_h == 720, "%s: the whole back buffer (%ux%u)", name, t.src.color_w, t.src.color_h);
        };
        Extra e; e.boxes = {{0, 0, 1720, 720, kDark}, {856, 0, 864, 720, kWhite}};
        whole("stretched to fill", e, 60);
        const Image im = t.show(e, 0, 0), own = t.game.read(t.backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT);
        EXPECT(std::fabs(centre(im, true, {0, 0, 1720, 720, {}}, white) - 860.0) < 1.0 && im.w == own.w, "stretched to fill: shown over the whole screen");
        e = {}; e.black = true;
        whole("stretched and black", e, 60);
        e.boxes = {{700, 200, 1000, 500, kDark}};
        whole("stretched and dark, a lamp in the middle", e, 60);
        e.boxes = {{220, 0, 900, 720, kDark}};
        whole("stretched and dark, lit up to one edge", e, 60);
    }
    {   // no bars: nothing between the renderer's picture and the one presented; the hashes to compare with another build
        FILE* f = hashes ? std::fopen(hashes, "w") : nullptr;
        for (const Setup& base : {plain, wide})
            for (const DXGI_FORMAT format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM})
                for (int hud = 0; hud < 2; ++hud) {
                    Setup s = base; s.format = format;
                    t.use(s);
                    Extra e; e.hud_pair = hud != 0;
                    t.run(12, e);
                    EXPECT(t.src.color_w == s.w && t.src.color_h == s.h && t.src.color_rect.x == 0 && t.src.color_rect.w == s.w, "no bars: the whole back buffer");
                    int n = 0;
                    for (const auto [yaw, pitch, side] : {std::array<double, 3>{0, 0, 0}, {0.05, 0, 0}, {0, 0.05, 0}, {0.03, -0.02, 40.0}}) {
                        const Image im = t.show(e, yaw, pitch, side);
                        if (yaw == 0 && pitch == 0) {
                            const Image own = t.game.read(t.backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT);
                            std::uint32_t off = 0;
                            for (std::size_t i = 0; i < im.px.size(); ++i) off += std::fabs(im.px[i] - own.px[i]) > 1.5f / 255.0f;
                            EXPECT(off == 0, "no bars, still: the game's frame (%u values off)", off);
                        }
                        char line[128];
                        std::snprintf(line, sizeof(line), "%ux%u format %d hud %d pose %d %016llx", s.w, s.h, int(format), hud, n++, static_cast<unsigned long long>(hash(im)));
                        if (f) std::fprintf(f, "%s\n", line); else std::printf("%s\n", line);
                    }
                }
        if (f) std::fclose(f);
    }
    EXPECT(t.renderer.device_removed_reason() == S_OK, "the device survived");
    t.renderer.wait_idle();
    t.latewarp.shutdown();
    DestroyWindow(t.window);
    std::printf("black_bars_tests: %d failures\n", g_failures);
    return g_failures ? 1 : 0;
}
