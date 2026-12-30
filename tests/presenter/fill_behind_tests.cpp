// E049: FillBehind on the GPU - a camera turning over a made-up wall with "hands" in front. What went behind them must come back exactly
// where the camera's motion puts it, what was never seen must stay masked, a cut must forget, the frame's own textures must not change.
// --rules-only: when it is used at all, without the GPU.
#include "support/gpu_test_helpers.hpp"
#include "presenter/render/fill_behind.hpp"
#include "shared/fill_rule.hpp"
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;
namespace {
int g_failed = 0;
#define EXPECT(x, what) do { if (!(x)) { ++g_failed; std::printf("FAILED %s:%d %s\n", __FILE__, __LINE__, what); } } while (0)
#define NEED(x) FW_TEST_NEED(x)
constexpr UINT W = 256, H = 128;
constexpr UINT kStep = 8;  // the wall moves this many pixels to the left a frame
constexpr UINT kHand0 = 100, kHand1 = 140;

struct Gpu : fw_test::GpuContext {
    Gpu() { init(nullptr, false, true, false); }
    template <class T, class F> ComPtr<ID3D12Resource> texture(DXGI_FORMAT format, F value_at) {
        return upload_texture<T>(format, W, H, value_at);
    }
    template <class T> std::vector<T> read(ID3D12Resource* t) { return read_texture<T>(t); }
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
    EXPECT(std::fabs(Rule::megabytes(3440, 1440, 4, 4, 1995, 835) - 130.8) < 1, "about 131 MB at 3440x1440 in 8 bits");
}
// E134. The old frame saw a red post. After a short pause the camera turns back, exposing it.
// Use the same output texture and the same hand-fill inputs with and without the trial.
void edge_test(Gpu& g, const fw::FillBehind::Compile& compile, const fw::FillBehind::Retire& retire, bool timing) {
    constexpr auto rgba = DXGI_FORMAT_R8G8B8A8_UNORM;
    constexpr UINT grey = 0xff777777u, red = 0xff0000ffu;
    const UINT w = timing ? 3440 : W, h = timing ? 1440 : H, shift = timing ? 240 : kStep;
    const UINT dw = timing ? 2295 : w, dh = timing ? 961 : h;
    auto scene = g.upload_texture<UINT>(rgba, w, h, [](UINT, UINT) { return grey; });
    auto post = g.upload_texture<UINT>(rgba, w, h, [=](UINT x, UINT) { return x >= shift && x < shift*2 ? red : grey; });
    auto ui = g.upload_texture<UINT>(rgba, w, h, [](UINT x, UINT) { return x == 2 ? 0x80402010u : 0u; });
    auto cover = g.upload_texture<BYTE>(DXGI_FORMAT_R8_UNORM, w, h, [](UINT x, UINT) { return BYTE(x == 4 ? 255 : 0); });
    auto depth = g.upload_texture<float>(DXGI_FORMAT_R32_FLOAT, dw, dh, [](UINT, UINT) { return .01f; });
    auto desc = scene->GetDesc();
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    auto output = g.make(D3D12_HEAP_TYPE_DEFAULT, desc, D3D12_RESOURCE_STATE_COPY_DEST);
    g.barrier(scene.Get(), read, D3D12_RESOURCE_STATE_COPY_SOURCE);
    g.list->CopyResource(output.Get(), scene.Get());
    g.barrier(scene.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, read);
    g.barrier(output.Get(), D3D12_RESOURCE_STATE_COPY_DEST, write);
    g.go();
    float back[16]{};
    fw::FillBehind::Frame f;
    f.ui = ui.Get(); f.cover = cover.Get(); f.depth = depth.Get();
    f.depth_rect[2] = dw; f.depth_rect[3] = dh;
    f.projection_x = f.projection_y = 1;
    for (int i = 0; i < 4; ++i) f.clip_to_prev[i*5] = back[i*5] = 1;
    back[12] = -2.f * shift / w;
    fw::FillBehind memory;
    unsigned index = 0;
    auto intake = [&](bool enabled, unsigned phase, bool cut = false) {
        f.hudless = f.frame = phase ? scene.Get() : post.Get();
        f.edge_time = enabled ? 1.0 + .016 * ++index : 0;
        f.cut = cut;
        f.clip_to_prev[12] = phase == 1 ? -2 * back[12] : 0;
        NEED(memory.run(g.device.Get(), g.list.Get(), f, compile, retire));
    };
    auto draw = [&] { return memory.draw_edges(g.device.Get(), g.list.Get(), output.Get(), back); };
    if (!timing) {
        const auto original = g.read_texture<UINT>(output.Get(), write);
        for (unsigned i = 0; i < 3; ++i) { intake(false, i); g.go(); }
        EXPECT(!draw() && !memory.edges_allocated(), "off leaves no history or dispatch");
        EXPECT(g.read_texture<UINT>(output.Get(), write) == original, "off is bit identical");
        for (unsigned i = 0; i < 3; ++i) { intake(true, i); g.go(); }
        EXPECT(draw(), "two earlier views available");
        g.go();
        const auto pixels = g.read_texture<UINT>(output.Get(), write);
        unsigned changed = 0, wrong = 0;
        for (UINT i = 0; i < w*h; ++i) {
            const UINT x = i % w;
            if (pixels[i] == original[i]) continue;
            ++changed;
            wrong += x >= shift || x == 2 || x == 4 || pixels[i] != red;
        }
        EXPECT(changed >= 4*(h-1) && !wrong, "post restored, middle, HUD and hands identical");
        g.barrier(output.Get(), write, D3D12_RESOURCE_STATE_COPY_DEST);
        g.barrier(scene.Get(), read, D3D12_RESOURCE_STATE_COPY_SOURCE);
        g.list->CopyResource(output.Get(), scene.Get());
        g.barrier(scene.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, read);
        g.barrier(output.Get(), D3D12_RESOURCE_STATE_COPY_DEST, write);
        back[8] = -back[12];  // at the near plane the view no longer leaves the frame
        NEED(draw()); g.go();
        EXPECT(g.read_texture<UINT>(output.Get(), write) == original, "partial-depth misses do not write");
        back[8] = 0;
        back[12] = 0;
        EXPECT(!draw(), "no work with the same camera");
        // Project another retained stripe above the top of the frame. A vertical turn
        // exercises the packed top and bottom bands when neither side band has any tiles.
        auto horizontal = g.upload_texture<UINT>(rgba, w, h, [=](UINT, UINT y) { return y >= shift && y < shift*2 ? red : grey; });
        horizontal.Swap(post);
        intake(true, 0, true); g.go();
        f.clip_to_prev[13] = -4.f * shift / h;
        intake(true, 2); g.go();
        f.clip_to_prev[13] = 0;
        intake(true, 2); g.go();
        back[13] = 2.f * shift / h;
        NEED(draw()); g.go();
        const auto vertical = g.read_texture<UINT>(output.Get(), write);
        changed = wrong = 0;
        for (UINT i = 0; i < w*h; ++i) {
            if (vertical[i] == original[i]) continue;
            ++changed;
            wrong += i/w >= shift || i%w == 2 || i%w == 4 || vertical[i] != red;
        }
        EXPECT(changed >= 4*(w-4) && !wrong, "vertical edge packed without side bands");
        back[13] = 0; back[12] = -2.f * shift / w;
        intake(true, 0, true); g.go();
        EXPECT(!draw(), "no memory on a cut");
        intake(true, 1); g.go();
        EXPECT(!draw(), "no memory through a cut");
        intake(true, 2); g.go();
        EXPECT(draw(), "memory recovers after cut"); g.go();
        f.projection_x = 2;
        intake(true, 0); g.go();
        EXPECT(!draw(), "no memory across zoom");
        intake(false, 0); g.go();
        EXPECT(!draw() && !memory.edges_allocated(), "release on disable or memory pressure");
        return;
    }

    // Timestamp intervals bracket intake and two draws. Subtract draw two (steady state) from draw one
    // to attribute the light estimate to the game frame. Alternate blocks after warming both paths.
    ComPtr<ID3D12QueryHeap> stamps;
    const D3D12_QUERY_HEAP_DESC heap{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 4, 0};
    NEED(SUCCEEDED(g.device->CreateQueryHeap(&heap, IID_PPV_ARGS(&stamps))));
    auto results = g.make(D3D12_HEAP_TYPE_READBACK, g.buffer_desc(32), D3D12_RESOURCE_STATE_COPY_DEST);
    UINT64 hz = 0;
    NEED(SUCCEEDED(g.queue->GetTimestampFrequency(&hz)));
    auto mark = [&](UINT i) { g.list->EndQuery(stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, i); };
    for (int block = 0; block < 8; ++block) {
        const bool enabled = (block % 2) != 0;
        std::vector<double> total, refresh;
        for (unsigned i = 0; i < 100; ++i) {
            mark(0);
            intake(enabled, i % 3);
            mark(1);
            const bool first = draw();
            mark(2);
            const bool again = draw();
            mark(3);
            g.list->ResolveQueryData(stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 4, results.Get(), 0);
            g.go();
            if (i < 10 || i % 3 != 2) continue;
            NEED(first == enabled && again == enabled);
            UINT64* q = nullptr;
            NEED(SUCCEEDED(results->Map(0, nullptr, reinterpret_cast<void**>(&q))));
            const double second = enabled ? double(q[3] - q[2]) * 1000 / hz : 0;
            total.push_back(double(q[enabled ? 2 : 1] - q[0]) * 1000 / hz - second);
            refresh.push_back(second);
            results->Unmap(0, nullptr);
        }
        std::sort(total.begin(), total.end());
        std::sort(refresh.begin(), refresh.end());
        std::printf("block %d edges %d median game %.4f ms, refresh %.4f ms (%zu)\n", block, int(enabled),
                    total[total.size()/2], refresh[refresh.size()/2], total.size());
    }
}
}  // namespace

int main(int argc, char** argv) {
    rule();
    if (argc == 2 && !std::strcmp(argv[1], "--rules-only")) {
        std::printf("rules only: the fill itself was not tested\n%s\n", g_failed ? "FAILED" : "all passed");
        return g_failed ? 1 : 0;
    }
    Gpu g;
    fw::FillBehind fill;
    const auto compile = [](const char* entry, std::string& error) {
        ComPtr<ID3DBlob> code, messages;
        const char* s = fw::FillBehind::shaders();
        if (FAILED(D3DCompile(s, std::strlen(s), "fill", nullptr, nullptr, entry, "cs_5_1", 0, 0, &code, &messages))) error = messages ? static_cast<const char*>(messages->GetBufferPointer()) : "?";
        return code;
    };
    const auto retire = [](ComPtr<ID3D12Resource>&) {};  // (the list is always finished here)
    const bool timing = argc == 2 && !std::strcmp(argv[1], "--edge-cost");
    edge_test(g, compile, retire, timing);
    if (timing) return 0;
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
    for (const int kind : {0, 1, 2}) {  // (2: the layer from the two pictures)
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
        EXPECT(!off && !scenery && !unknown && !stray && !through, "the HUD over the remembered scenery");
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
    fw::FillBehind::Frame none;
    EXPECT(!fill.run(g.device.Get(), g.list.Get(), none, compile, retire) && !fill.note().empty(), "nothing without its inputs");
    std::printf(g_failed ? "%d FAILED\n" : "all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
