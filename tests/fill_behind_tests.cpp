// E049: FillBehind on the GPU - a camera turning over a made-up wall with "hands" in front. What went behind them must come back exactly
// where the camera's motion puts it, what was never seen must stay masked, a cut must forget, the frame's own textures must not change.
#include "presenter/fill_behind.hpp"
#include "presenter/generated_picture.hpp"
#include "presenter/pose.hpp"
#include "shared/fill_rule.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <d3dcompiler.h>
#include <dxgi1_6.h>

using Microsoft::WRL::ComPtr;
namespace {
int g_failed = 0;
#define EXPECT(x, what) do { if (!(x)) { ++g_failed; std::printf("FAILED %s:%d %s\n", __FILE__, __LINE__, what); } } while (0)
#define NEED(x) do { if (!(x)) { std::printf("FAILED %s:%d %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)
constexpr UINT W = 256, H = 128;
constexpr UINT kStep = 8;  // the wall moves this many pixels to the left a frame
constexpr UINT kHand0 = 100, kHand1 = 140;
constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

struct Gpu {
    ComPtr<ID3D12Device> device; ComPtr<ID3D12CommandQueue> queue; ComPtr<ID3D12CommandAllocator> alloc; ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence; UINT64 value = 0;
    Gpu() {
        NEED(SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))));
        const D3D12_COMMAND_QUEUE_DESC q{};
        NEED(SUCCEEDED(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue))));
        NEED(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))));
        NEED(SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list))));
        NEED(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))));
    }
    void go() {
        NEED(SUCCEEDED(list->Close()));
        ID3D12CommandList* l[] = {list.Get()};
        queue->ExecuteCommandLists(1, l);
        queue->Signal(fence.Get(), ++value);
        NEED(SUCCEEDED(fence->SetEventOnCompletion(value, nullptr)));
        alloc->Reset(); list->Reset(alloc.Get(), nullptr);
    }
    ComPtr<ID3D12Resource> make(D3D12_HEAP_TYPE type, const D3D12_RESOURCE_DESC& d, D3D12_RESOURCE_STATES s) {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = type;
        ComPtr<ID3D12Resource> r;
        NEED(SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, s, nullptr, IID_PPV_ARGS(&r))));
        return r;
    }
    static D3D12_RESOURCE_DESC buffer(UINT64 n) {
        D3D12_RESOURCE_DESC d{}; d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = n; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; return d;
    }
    void barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
        D3D12_RESOURCE_BARRIER x{}; x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b}; list->ResourceBarrier(1, &x);
    }
    template <class T, class F> ComPtr<ID3D12Resource> texture(DXGI_FORMAT format, F value_at) {
        D3D12_RESOURCE_DESC d{}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = W; d.Height = H; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.Format = format; d.SampleDesc.Count = 1;
        auto t = make(D3D12_HEAP_TYPE_DEFAULT, d, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{}; UINT64 n = 0;
        device->GetCopyableFootprints(&d, 0, 1, 0, &fp, nullptr, nullptr, &n);
        auto up = make(D3D12_HEAP_TYPE_UPLOAD, buffer(n), D3D12_RESOURCE_STATE_GENERIC_READ);
        char* p = nullptr; NEED(SUCCEEDED(up->Map(0, nullptr, reinterpret_cast<void**>(&p))));
        for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) reinterpret_cast<T*>(p + y * fp.Footprint.RowPitch)[x] = value_at(x, y);
        up->Unmap(0, nullptr);
        D3D12_TEXTURE_COPY_LOCATION to{t.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}}, from{up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        from.PlacedFootprint = fp;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        barrier(t.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kRead);
        go();
        return t;
    }
    template <class T> std::vector<T> read(ID3D12Resource* t) {
        const auto d = t->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{}; UINT64 n = 0;
        device->GetCopyableFootprints(&d, 0, 1, 0, &fp, nullptr, nullptr, &n);
        auto back = make(D3D12_HEAP_TYPE_READBACK, buffer(n), D3D12_RESOURCE_STATE_COPY_DEST);
        barrier(t, kRead, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION from{t, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}}, to{back.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        to.PlacedFootprint = fp;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        barrier(t, D3D12_RESOURCE_STATE_COPY_SOURCE, kRead);
        go();
        std::vector<T> out(W * H);
        char* p = nullptr; NEED(SUCCEEDED(back->Map(0, nullptr, reinterpret_cast<void**>(&p))));
        for (UINT y = 0; y < H; ++y) std::memcpy(&out[y * W], p + y * fp.Footprint.RowPitch, W * sizeof(T));
        back->Unmap(0, nullptr);
        return out;
    }
};
bool hand(UINT x) { return x >= kHand0 && x < kHand1; }
std::uint32_t wall(UINT x, UINT y, UINT n) { const UINT s = x + n * kStep; return 0xFF000000u | ((s * 5 + y) & 255) | (((s >> 3) * 37 & 255) << 8) | ((y * 2 & 255) << 16); }
constexpr std::uint32_t kHandColour = 0xFF1020E0u;

// E064: when it is used at all.
void rule() {
    using Rule = fw::FillRule;
    Rule::Frame good;
    good.wanted = good.outline = good.depth = good.hudless = good.layer = good.own_camera = good.camera_proven = good.hands = true;
    const auto start = [&](Rule& r) { int n = 1; while (!r.step(good) && n < 1000) ++n; return n; };
    Rule r;
    EXPECT(start(r) == Rule::kProve && r.why() == Rule::kOn, "starts by itself after its proof");
    auto f = good;
    f.hands = false;
    for (int i = 0; i < 500; ++i) EXPECT(!r.step(f) && r.why() == Rule::kNoHands && !r.let_go(), "no hands: a pause");
    EXPECT(r.step(good), "...and straight on with them");
    f = good; f.room = false;
    EXPECT(r.step(f), "its own memory does not end it");
    const struct { bool Rule::Frame::*what; bool value; Rule::Why why; bool at_once; } ends[] = {
        {&Rule::Frame::wanted, false, Rule::kOff, true}, {&Rule::Frame::outline, false, Rule::kNoOutline, false}, {&Rule::Frame::memory_short, true, Rule::kMemory, true},
        {&Rule::Frame::generated, true, Rule::kGenerated, false}, {&Rule::Frame::depth, false, Rule::kNoDepth, false}, {&Rule::Frame::hudless, false, Rule::kNoHudless, false},
        {&Rule::Frame::layer, false, Rule::kNoLayer, false}, {&Rule::Frame::own_camera, false, Rule::kEstimated, false}, {&Rule::Frame::camera_proven, false, Rule::kCameraUnproven, false}};
    for (const auto& e : ends) {
        f = good; f.*e.what = e.value;
        EXPECT(!r.step(f) && r.why() == e.why && *Rule::text(e.why), "ends without any one of them, and says which");
        EXPECT(r.let_go() == e.at_once, "the memory back at once when switched off or short, not for a frame's gap");
        EXPECT(start(r) == Rule::kProve, "and proves itself again");
        for (int i = 0; i < Rule::kKeep; ++i) r.step(f);
        EXPECT(r.let_go(), "the memory back after a while without it");
        EXPECT(start(r) == Rule::kProve, "back");
    }
    Rule tight;
    f = good; f.room = false;
    for (int i = 0; i < 100; ++i) EXPECT(!tight.step(f) && tight.why() == Rule::kMemory, "not started without room");
    r.failed();
    int n = 0;
    while (!r.step(good) && n < 5000) ++n;
    EXPECT(n >= Rule::kRest - 1, "a failure is not tried again at once");
    EXPECT(std::fabs(Rule::megabytes(3440, 1440, 4, 4, 1995, 835) - 111.9) < 1, "about 112 MB at 3440x1440 in 8 bits");
}
// E070: a picture frame generation makes between two frames, `q` parts of `parts` back from the later one (2x: 1 of 2; 4x: 3, 2, 1 of 4). The
// wall goes `parts` of its steps to the left a frame, the hands as many pixels; a see-through HUD stands still. The game's motion vectors
// have the wall's motion a little inside the hands. after: made ready once the frame itself is remembered (all but the first of 3x, 4x).
void generated(Gpu& g, UINT parts, UINT q, bool after) {
    const auto compile_with = [](const char* source) {
        return [source](const char* entry, std::string& error) {
            ComPtr<ID3DBlob> code, errors;
            if (FAILED(D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr, entry, "cs_5_1", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)) && errors)
                error.assign(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
            return code;
        };
    };
    std::vector<ComPtr<ID3D12Resource>> old;
    const auto retire = [&](ComPtr<ID3D12Resource>& t) { old.push_back(t); };
    constexpr UINT h0 = 80, h1 = 160;
    const auto hands = [](UINT x) { return x >= h0 && x < h1; };
    const auto hud = [](UINT x, UINT y) { return x >= 20 && x < 32 && y >= 40 && y < 52; };
    const auto over = [&](std::uint32_t c, UINT x, UINT y) {  // (half of white over it)
        if (!hud(x, y)) return c;
        std::uint32_t v = 0xFF000000u;
        for (int k = 0; k < 24; k += 8) v |= std::uint32_t(((c >> k & 255) * 127 + 128 * 255) / 255.0 + 0.5) << k;
        return v;
    };
    fw::GeneratedPicture made;
    fw::FillBehind with, without;
    const UINT last = 6;
    for (UINT n = 0; n <= last; ++n) {
        const auto scene = [&](UINT x, UINT y) { return hands(x) ? kHandColour : wall(x, y, parts * n); };
        const auto between = [&](UINT x, UINT y) { return x >= q && hands(x - q) ? kHandColour : wall(x, y, parts * n - q); };
        const auto real = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, [&](UINT x, UINT y) { return over(scene(x, y), x, y); });
        const auto hudless = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, scene);
        const auto half = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, [&](UINT x, UINT y) { return over(between(x, y), x, y); });
        const auto ui = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, [&](UINT x, UINT y) { return hud(x, y) ? 0x80808080u : 0u; });
        const auto depth = g.texture<float>(DXGI_FORMAT_R32_FLOAT, [&](UINT x, UINT) { return hands(x) ? 0.5f : 0.001f; });
        const auto cover = g.texture<std::uint8_t>(DXGI_FORMAT_R8_UNORM, [&](UINT x, UINT) { return std::uint8_t(hands(x) ? 255 : 0); });
        struct Two { float x, y; };
        const auto motion = g.texture<Two>(DXGI_FORMAT_R32G32_FLOAT, [&](UINT x, UINT) { return Two{x >= h0 + 5 && x < h1 - 5 ? float(parts) : float(parts) * kStep, 0}; });
        fw::GeneratedPicture::Frame f;
        f.picture = half.Get(); f.hudless = hudless.Get(); f.ui = ui.Get(); f.depth = depth.Get(); f.motion = motion.Get(); f.cover = cover.Get();
        f.depth_rect[2] = W; f.depth_rect[3] = H;
        f.motion_scale[0] = 1.0f / W; f.motion_scale[1] = 1.0f / H;
        f.back = float(q) / float(parts);
        fw::FillBehind::Frame b;
        b.ui = ui.Get(); b.depth_rect[2] = W; b.depth_rect[3] = H;
        for (int i = 0; i < 4; ++i) b.clip_to_prev[i * 5] = 1;
        const auto fill = [&](fw::FillBehind& into, bool aside) {
            b.hudless = aside ? made.hudless() : hudless.Get(); b.frame = aside ? half.Get() : real.Get();
            b.depth = aside ? made.depth() : depth.Get(); b.cover = aside ? made.cover() : cover.Get();
            b.clip_to_prev[12] = 2.0f * (!aside ? float(parts) : after ? -float(q) : float(parts - q)) * kStep / W;
            b.cut = n == 0;
            const bool ok = into.run(g.device.Get(), g.list.Get(), b, compile_with(fw::FillBehind::shaders()), retire, aside);
            g.go();
            return ok;
        };
        if (n) {
            const bool ok = made.run(g.device.Get(), g.list.Get(), f, compile_with(fw::GeneratedPicture::shaders()), retire);
            if (!ok) std::printf("%s\n", made.note().c_str());
            NEED(ok);
            g.go();
            if (!after) NEED(fill(with, true));
        } else {
            EXPECT(!with.run(g.device.Get(), g.list.Get(), b, compile_with(fw::FillBehind::shaders()), retire, true), "nothing remembered: nothing filled in the made one");
        }
        NEED(fill(with, false));
        if (n && after) NEED(fill(with, true));
        NEED(fill(without, false));
        if (n != last) continue;
        const auto scenery = g.read<std::uint32_t>(made.hudless());
        const auto outline = g.read<std::uint8_t>(made.cover());
        const auto far_near = g.read<float>(made.depth());
        int off_outline = 0, off_depth = 0, off_scene = 0, off_hud = 0, unknown = 0, off_behind = 0;
        const auto shown = g.read<std::uint32_t>(with.hudless(true));
        const auto unseen = g.read<std::uint8_t>(with.unseen(true));
        const auto differ = [](std::uint32_t a, std::uint32_t c) { int d = 0; for (int k = 0; k < 24; k += 8) d = std::max(d, std::abs(int(a >> k & 255) - int(c >> k & 255))); return d; };
        for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W - parts * kStep; ++x) {
            const UINT i = y * W + x;
            const bool in = hands(x - q);
            off_outline += (outline[i] > 127) != in;
            off_depth += std::fabs(far_near[i] - (in ? 0.5f : 0.001f)) > 1e-4f;
            if (hud(x, y)) off_hud += differ(scenery[i], between(x, y)) > 2;
            else off_scene += differ(scenery[i], between(x, y)) > 0;
            if (in && unseen[i]) ++unknown;
            else if (in) off_behind += differ(shown[i], wall(x, y, parts * n - q)) > 2;
        }
        std::printf("generated picture, %u of %u back%s: outline %d, depth %d, scenery %d, under the HUD %d pixels off; behind the hands %d not known, %d off\n", q, parts, after ? ", after the frame" : "", off_outline, off_depth, off_scene, off_hud, unknown, off_behind);
        EXPECT(!off_outline && !off_depth, "the hands' outline and the depth where the made picture has them");
        EXPECT(!off_scene && !off_hud, "its scenery as made, the HUD out of it");
        EXPECT(unknown < int((h1 - h0) * H / 2) && !off_behind, "what is remembered fills it, half a step from the frame before");
        EXPECT(g.read<std::uint32_t>(with.hudless()) == g.read<std::uint32_t>(without.hudless()) && g.read<std::uint8_t>(with.unseen()) == g.read<std::uint8_t>(without.unseen()),
               "the frames are filled the same with it as without");
    }
    with.release_aside(retire);
    EXPECT(with.allocated() && !with.hudless(true) && with.hudless(), "its textures go on their own");
    // the camera in between
    const auto turned = [](double yaw, fw::Vec3 pos) { return fw::apply_rotation(fw::CameraBasis{pos, {0, -1, 0}, {0, 0, 1}, {1, 0, 0}}, {0, 0, 1}, yaw, 0, pos); };
    const fw::CameraBasis a = turned(0.0, {0, 0, 0}), c = turned(0.2, {4, 2, 0}), m = fw::camera_between(a, c, 0.5), right = turned(0.1, {2, 1, 0});
    EXPECT(length(m.fwd - right.fwd) < 1e-9 && length(m.right - right.right) < 1e-9 && length(m.up - right.up) < 1e-9 && length(m.pos - right.pos) < 1e-9, "the camera halfway");
}
}  // namespace

int main() {
    rule();
    Gpu g;
    fw::FillBehind fill;
    const auto compile = [](const char* entry, std::string& error) {
        ComPtr<ID3DBlob> code, messages;
        const char* s = fw::FillBehind::shaders();
        if (FAILED(D3DCompile(s, std::strlen(s), "fill", nullptr, nullptr, entry, "cs_5_1", 0, 0, &code, &messages))) error = messages ? static_cast<const char*>(messages->GetBufferPointer()) : "?";
        return code;
    };
    const auto retire = [](ComPtr<ID3D12Resource>&) {};  // (the list is always finished here)
    const auto run = [&](UINT n, bool cut, ID3D12Resource** hudless_out = nullptr) {
        static ComPtr<ID3D12Resource> hudless, frame, ui, depth, cover;
        const auto picture = [&](UINT x, UINT y) { return hand(x) ? kHandColour : wall(x, y, n); };
        hudless = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, picture);
        frame = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, picture);
        ui = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, [](UINT, UINT) { return 0u; });
        depth = g.texture<float>(DXGI_FORMAT_R32_FLOAT, [](UINT x, UINT) { return hand(x) ? 0.5f : 0.001f; });
        cover = g.texture<std::uint8_t>(DXGI_FORMAT_R8_UNORM, [](UINT x, UINT) { return std::uint8_t(hand(x) ? 255 : 0); });
        fw::FillBehind::Frame f;
        f.hudless = hudless.Get(); f.frame = frame.Get(); f.ui = ui.Get(); f.depth = depth.Get(); f.cover = cover.Get();
        f.depth_rect[2] = W; f.depth_rect[3] = H;
        for (int i = 0; i < 4; ++i) f.clip_to_prev[i * 5] = 1;
        f.clip_to_prev[12] = 2.0f * kStep / W;  // (a point here was kStep pixels further right in the frame before)
        f.cut = cut;
        const bool ok = fill.run(g.device.Get(), g.list.Get(), f, compile, retire);
        if (!ok) std::printf("%s\n", fill.note().c_str());
        g.go();
        if (hudless_out) *hudless_out = hudless.Get();
        return ok;
    };
    // The wall behind the hands: unseen on the first frame, then kStep more pixels of it known every frame, from the right.
    const auto check = [&](UINT n, UINT seen_from) {
        const auto colour = g.read<std::uint32_t>(fill.hudless()), ui = g.read<std::uint32_t>(fill.ui());
        const auto unseen = g.read<std::uint8_t>(fill.unseen());
        const auto depth = g.read<float>(fill.depth());
        int wrong = 0, masked = 0, open = 0, layer = 0, outside = 0, far_wrong = 0;
        for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) {
            const UINT i = y * W + x;
            if (!hand(x)) {
                // (the depth of the one pixel next to the hands is looked up as well - see cs_fill_depth: the same to a rounding step a frame)
                const bool next = hand(x + 1) || hand(x - 1);
                outside += colour[i] != wall(x, y, n) || unseen[i] || ui[i] || (next ? std::fabs(depth[i] - 0.001f) > 1e-7f : depth[i] != 0.001f);
                continue;
            }
            layer += ui[i] != kHandColour;
            if (unseen[i]) { ++masked; wrong += x >= seen_from; }
            else {
                ++open;
                wrong += x < seen_from;
                for (int c = 0; c < 24; c += 8) wrong += std::abs(int(colour[i] >> c & 255) - int(wall(x, y, n) >> c & 255)) > 1;
                far_wrong += std::fabs(depth[i] - 0.001f) > 1e-5f;
            }
        }
        std::printf("frame %u: %d behind the hands known, %d not, %d wrong, depth wrong %d\n", n, open, masked, wrong, far_wrong);
        EXPECT(!outside, "the picture beside the hands is as it was");
        EXPECT(!layer, "the hands are in the UI layer");
        EXPECT(!wrong, "known where it was seen, with the colour seen; masked elsewhere");
        EXPECT(!far_wrong, "the depth behind the hands");
    };
    ID3D12Resource* own = nullptr;
    NEED(run(0, false, &own));
    check(0, kHand1);
    { const auto own_px = g.read<std::uint32_t>(own); EXPECT(own_px[kHand0 + 5] == kHandColour, "the frame's own picture is not written"); }
    for (UINT n = 1; n <= 6; ++n) { NEED(run(n, false)); check(n, n * kStep >= kHand1 - kHand0 ? kHand0 : kHand1 - n * kStep); }
    NEED(run(7, true));
    check(7, kHand1);
    NEED(run(8, false));
    check(8, kHand1 - kStep);
    fill.forget();
    NEED(run(9, false));
    check(9, kHand1);
    // E057: a light that goes with the camera, half as bright right of the hands' middle as left of it, and a coverage reaching 3 pixels
    // past the hands. The wall goes from right to left here, so what comes out on the left was remembered in the dark: too dark by half.
    {
        fw::FillBehind lit;
        constexpr UINT kMargin = 3, kLeft = 64, kRight = 192, kMiddle = 128;  // (hands several of its tiles wide)
        const auto palm = [](UINT x) { return x >= kLeft && x < kRight; };
        const auto lamp = [&](UINT x, UINT y, UINT n) {
            const UINT s = x + n * kStep, v = 80 + ((s * 7 + y * 3) & 31);
            return x < kMiddle ? 0xFF000000u | v * 0x010101u * 2 : 0xFF000000u | v * 0x010101u;
        };
        std::vector<std::uint32_t> shown, layer;
        std::vector<std::uint8_t> unseen;
        ComPtr<ID3D12Resource> picture, ui, depth, cover;
        const UINT last = 20;
        for (UINT n = 0; n <= last; ++n) {
            picture = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, [&](UINT x, UINT y) { return palm(x) ? kHandColour : lamp(x, y, n); });
            ui = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, [](UINT, UINT) { return 0u; });
            depth = g.texture<float>(DXGI_FORMAT_R32_FLOAT, [&](UINT x, UINT) { return palm(x) ? 0.5f : 0.001f; });
            cover = g.texture<std::uint8_t>(DXGI_FORMAT_R8_UNORM, [&](UINT x, UINT) { return std::uint8_t(x + kMargin >= kLeft && x < kRight + kMargin ? 255 : 0); });
            fw::FillBehind::Frame f;
            f.hudless = f.frame = picture.Get(); f.ui = ui.Get(); f.depth = depth.Get(); f.cover = cover.Get();
            f.depth_rect[2] = W; f.depth_rect[3] = H;
            for (int i = 0; i < 4; ++i) f.clip_to_prev[i * 5] = 1;
            f.clip_to_prev[12] = 2.0f * kStep / W;
            NEED(lit.run(g.device.Get(), g.list.Get(), f, compile, retire));
            g.go();
        }
        shown = g.read<std::uint32_t>(lit.hudless()); layer = g.read<std::uint32_t>(lit.ui()); unseen = g.read<std::uint8_t>(lit.unseen());
        double out = 0, in = 0, share = 0;
        int whole = 0, n = 0, ring = 0;
        for (UINT y = 16; y < H - 16; ++y) {
            for (UINT x = kLeft; x < kLeft + 6; ++x) { out += (shown[y * W + x] & 255) / double(lamp(x, y, last) & 255); ++n; }
            for (UINT x = kRight - 6, k = 0; k < 6; ++k, ++x) in += (shown[y * W + x] & 255) / double(lamp(x, y, last) & 255);
            for (UINT x = 0; x < kMargin - 1; ++x) { share += (layer[y * W + kLeft - kMargin + x] >> 24) / 255.0; ++ring; }
            for (UINT x = kLeft + 6; x < kRight - 6; ++x) whole += layer[y * W + x] != kHandColour;
        }
        std::printf("in today's light: %.2f where it comes out (0.5 as remembered), %.2f where it goes in; the hands' share of the margin %.2f\n", out / n, in / n, share / ring);
        EXPECT(std::fabs(out / n - 1) < 0.15, "what comes out has the light beside it");
        EXPECT(std::fabs(in / n - 1) < 0.25, "what goes in keeps its own");
        EXPECT(share / ring < 0.35, "the margin's scenery does not go along with the hands");
        EXPECT(!whole, "the hands themselves are whole");
        int off = 0;
        const auto real = g.read<std::uint32_t>(picture.Get());
        for (UINT i = 0; i < W * H; ++i) for (int c = 0; c < 24 && !unseen[i]; c += 8) {
            const double a = (layer[i] >> 24) / 255.0;
            off += std::fabs((layer[i] >> c & 255) + (1 - a) * (shown[i] >> c & 255) - double(real[i] >> c & 255)) > 2;
        }
        EXPECT(!off, "unturned, layer and picture add up to the frame");
    }
    // E064: the game's own HUD layer, its colour straight (not premultiplied) or its coverage alone: a bar half through over scenery and hands.
    for (const int kind : {0, 1, 2}) {  // (2: the layer from the two pictures, only told: the HUD there still counts as light - E064's report)
        const bool coverage = kind == 1;
        fw::FillBehind with;
        const auto bar = [](UINT x, UINT y) { return y >= 40 && y < 70 && x >= 60 && x < 200; };
        ComPtr<ID3D12Resource> hudless, frame, ui, depth, cover;
        const UINT last = 6;  // (all behind the hands known by then)
        const auto scene = [&](UINT x, UINT y, UINT n) { return hand(x) ? kHandColour : wall(x, y, n); };
        const auto blended = [&](UINT x, UINT y, UINT n) {
            const auto s = scene(x, y, n);
            if (!bar(x, y)) return s;
            std::uint32_t v = 0xFF000000u;
            for (int c = 0; c < 24; c += 8) v |= std::uint32_t(((s >> c & 255) * 127 + 200 * 128 + 127) / 255) << c;
            return v;
        };
        for (UINT n = 0; n <= last; ++n) {
            hudless = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, [&](UINT x, UINT y) { return scene(x, y, n); });
            frame = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, [&](UINT x, UINT y) { return blended(x, y, n); });
            if (coverage) ui = g.texture<std::uint8_t>(DXGI_FORMAT_R8_UNORM, [&](UINT x, UINT y) { return std::uint8_t(bar(x, y) ? 128 : 0); });
            else ui = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, [&](UINT x, UINT y) { return bar(x, y) ? kind == 2 ? 0x80646464u : 0x80C8C8C8u : 0u; });
            depth = g.texture<float>(DXGI_FORMAT_R32_FLOAT, [](UINT x, UINT) { return hand(x) ? 0.5f : 0.001f; });
            cover = g.texture<std::uint8_t>(DXGI_FORMAT_R8_UNORM, [](UINT x, UINT) { return std::uint8_t(hand(x) ? 255 : 0); });
            fw::FillBehind::Frame f;
            f.hudless = hudless.Get(); f.frame = frame.Get(); f.ui = ui.Get(); f.own_layer = kind != 2; f.depth = depth.Get(); f.cover = cover.Get();
            f.depth_rect[2] = W; f.depth_rect[3] = H;
            for (int i = 0; i < 4; ++i) f.clip_to_prev[i * 5] = 1;
            f.clip_to_prev[12] = 2.0f * kStep / W;
            NEED(with.run(g.device.Get(), g.list.Get(), f, compile, retire));
            g.go();
        }
        const auto shown = g.read<std::uint32_t>(with.hudless()), layer = g.read<std::uint32_t>(with.ui());
        const auto unseen = g.read<std::uint8_t>(with.unseen());
        int off = 0, scenery = 0, stray = 0, unknown = 0, through = 0, most = 0;
        for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) {
            const UINT i = y * W + x, real = blended(x, y, last), under = wall(x, y, last);
            const double a = (layer[i] >> 24) / 255.0;
            unknown += unseen[i] != 0;
            stray += !hand(x) && !bar(x, y) && layer[i];
            through += !hand(x) && bar(x, y) && std::fabs(a - 0.5) > 0.02;
            for (int c = 0; c < 24; c += 8) {
                off += std::fabs((layer[i] >> c & 255) + (1 - a) * (shown[i] >> c & 255) - double(real >> c & 255)) > 2;
                const int wrong = std::abs(int(shown[i] >> c & 255) - int(under >> c & 255));
                scenery += wrong > 1;
                most = std::max(most, wrong);
            }
        }
        std::printf("the HUD over the hands, %s: %d not as in the frame, %d wrong behind (at most %d of 255), %d not known, %d stray, %d not half through\n", kind == 2 ? "layer from the two pictures" : coverage ? "own layer, coverage" : "own layer, straight colour", off, scenery, most, unknown, stray, through);
        EXPECT(kind == 2 || !off && !scenery && !unknown && !stray && !through, "the HUD from the game's own layer over the remembered scenery");
    }
    // E064: a coverage that ends at the hands' own soft edge, and an upscaler's smear of their colour two pixels past it (Anomaly's captures).
    // The wall goes left, so all that is remembered came in over the hands' right edge, smear and all.
    double worst[2] = {};
    int unknown[2] = {}, sum_off[2] = {};
    for (const bool tight : {false, true}) {
        fw::FillBehind edge;
        const auto part = [](UINT x) { return x == kHand0 - 1 || x == kHand1 ? 0.5 : hand(x) ? 1.0 : 0.0; };
        const auto smear = [&](UINT x) { return x == kHand0 - 2 || x == kHand1 + 1 ? 0.25 : x == kHand0 - 3 || x == kHand1 + 2 ? 0.10 : part(x); };
        const auto flat = [](UINT x, UINT y, UINT n) { return 120.0 + ((x + n * kStep) / 16 + y / 16) % 4 * 5; };
        const auto pixel = [&](UINT x, UINT y, UINT n) {
            std::uint32_t v = 0xFF000000u;
            for (int c = 0; c < 24; c += 8) v |= std::uint32_t(std::lround(flat(x, y, n) + smear(x) * (double(kHandColour >> c & 255) - flat(x, y, n)))) << c;
            return v;
        };
        ComPtr<ID3D12Resource> picture, ui, depth, cover;
        const UINT last = 10;
        for (UINT n = 0; n <= last; ++n) {
            picture = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, [&](UINT x, UINT y) { return pixel(x, y, n); });
            ui = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, [](UINT, UINT) { return 0u; });
            depth = g.texture<float>(DXGI_FORMAT_R32_FLOAT, [](UINT x, UINT) { return hand(x) ? 0.5f : 0.001f; });
            cover = g.texture<std::uint8_t>(DXGI_FORMAT_R8_UNORM, [&](UINT x, UINT) { return std::uint8_t(part(x) * 255 + 0.5); });
            fw::FillBehind::Frame f;
            f.hudless = f.frame = picture.Get(); f.ui = ui.Get(); f.depth = depth.Get(); f.cover = cover.Get(); f.tight = tight;
            f.depth_rect[2] = W; f.depth_rect[3] = H;
            for (int i = 0; i < 4; ++i) f.clip_to_prev[i * 5] = 1;
            f.clip_to_prev[12] = 2.0f * kStep / W;
            NEED(edge.run(g.device.Get(), g.list.Get(), f, compile, retire));
            g.go();
        }
        const auto shown = g.read<std::uint32_t>(edge.hudless()), layer = g.read<std::uint32_t>(edge.ui());
        const auto unseen = g.read<std::uint8_t>(edge.unseen());
        for (UINT y = 0; y < H; ++y) for (UINT x = kHand0 - 3; x < kHand1 + 3; ++x) {
            const UINT i = y * W + x;
            const double a = (layer[i] >> 24) / 255.0;
            if (hand(x)) unknown[tight] += unseen[i] != 0;
            for (int c = 0; c < 24 && !unseen[i]; c += 8) {
                if (hand(x)) worst[tight] = std::max(worst[tight], std::fabs(double(shown[i] >> c & 255) - flat(x, y, last)));
                sum_off[tight] += std::fabs((layer[i] >> c & 255) + (1 - a) * (shown[i] >> c & 255) - double(pixel(x, y, last) >> c & 255)) > 2;
            }
        }
        std::printf("the hands' smear, %s: remembered scenery at most %.0f of 255 off, %d pixels not known, %d not as in the frame\n", tight ? "kept out" : "as it comes", worst[tight], unknown[tight], sum_off[tight]);
    }
    EXPECT(worst[1] <= 6 && worst[0] > 15 && !unknown[1] && !sum_off[1], "the hands' smear is not remembered as scenery");
    generated(g, 2, 1, false);
    generated(g, 4, 3, false);
    generated(g, 4, 2, true);
    generated(g, 4, 1, true);
    fw::FillBehind::Frame none;
    EXPECT(!fill.run(g.device.Get(), g.list.Get(), none, compile, retire) && !fill.note().empty(), "nothing without its inputs");
    std::printf(g_failed ? "%d FAILED\n" : "all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
