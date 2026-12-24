// E049: FillBehind on the GPU - a camera turning over a made-up wall with "hands" in front. What went behind them must come back exactly
// where the camera's motion puts it, what was never seen must stay masked, a cut must forget, the frame's own textures must not change.
#include "presenter/fill_behind.hpp"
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
}  // namespace

int main() {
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
    fw::FillBehind::Frame none;
    EXPECT(!fill.run(g.device.Get(), g.list.Get(), none, compile, retire) && !fill.note().empty(), "nothing without its inputs");
    std::printf(g_failed ? "%d FAILED\n" : "all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
