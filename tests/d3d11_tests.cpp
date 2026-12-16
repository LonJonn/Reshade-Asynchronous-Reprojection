// Direct3D 11 games (Producer::attach_d3d11): the textures and the fence the presenter opens are created on a
// D3D12 device and opened in the game's D3D11 device, which copies into them and signals the fence. This
// checks that path end to end on this machine's GPU: a D3D11 texture (colour, and a depth-like R32F one)
// copied into the shared textures, the fence signalled from the D3D11 immediate context, and what the D3D12
// side reads back after the fence.
#include "addon/viewmodel_cover.hpp"
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;
static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// A shared texture as Producer::ensure_texture makes it.
static ComPtr<ID3D12Resource> shared_texture(ID3D12Device* d12, DXGI_FORMAT format, UINT w, UINT h, HANDLE& handle) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = w; desc.Height = h; desc.DepthOrArraySize = 1; desc.MipLevels = 1;
    desc.Format = format; desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    ComPtr<ID3D12Resource> r;
    if (FAILED(d12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&r)))) {
        desc.Flags = D3D12_RESOURCE_FLAG_NONE;
        if (FAILED(d12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&r)))) return nullptr;
    }
    if (FAILED(d12->CreateSharedHandle(r.Get(), nullptr, GENERIC_ALL, nullptr, &handle))) return nullptr;
    return r;
}

// Reads a shared texture back on the D3D12 side, once `fence` has reached `value`.
static bool read_back(ID3D12Device* d12, ID3D12CommandQueue* queue, ID3D12Fence* fence, UINT64 value, ID3D12Resource* tex,
                      UINT bytes_per_pixel, std::vector<std::uint8_t>& out) {
    const auto desc = tex->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT64 total = 0;
    d12->GetCopyableFootprints(&desc, 0, 1, 0, &fp, nullptr, nullptr, &total);
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = total; bd.Height = 1;
    bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> buffer;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(d12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buffer))) ||
        FAILED(d12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))) ||
        FAILED(d12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list)))) return false;
    // (as the presenter does: its queue waits for the game's fence before touching the textures)
    queue->Wait(fence, value);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {tex, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &b);
    D3D12_TEXTURE_COPY_LOCATION dst{buffer.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    dst.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION src{tex, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    list->ResourceBarrier(1, &b);
    list->Close();
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    ComPtr<ID3D12Fence> done;
    d12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done));
    queue->Signal(done.Get(), 1);
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    done->SetEventOnCompletion(1, ev);
    const bool ok = WaitForSingleObject(ev, 5000) == WAIT_OBJECT_0;
    CloseHandle(ev);
    if (!ok) return false;
    std::uint8_t* mapped = nullptr;
    if (FAILED(buffer->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) return false;
    out.resize(std::size_t(desc.Width) * desc.Height * bytes_per_pixel);
    for (UINT y = 0; y < desc.Height; ++y)
        std::memcpy(&out[std::size_t(y) * desc.Width * bytes_per_pixel], mapped + fp.Offset + std::size_t(y) * fp.Footprint.RowPitch,
                    std::size_t(desc.Width) * bytes_per_pixel);
    buffer->Unmap(0, nullptr);
    return true;
}

static void test_adapter(IDXGIAdapter1* adapter);

// The viewmodel mask's replay (addon/viewmodel_cover.cpp): a "game" draw (a rectangle whose bottom edge halves a pixel row, and a
// triangle with a 45 degree edge) drawn again into the coverage before the game's own draw: the resolved coverage in 1/samples
// steps and as the shapes cover each pixel; the game's bound state as it was, and its own draw unharmed.
static void test_viewmodel_cover(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    namespace vc = fw::viewmodel_cover;
    constexpr UINT W = 64, H = 32;
    vc::reset();
    const char vs_src[] = R"(
static const float2 kPos[9] = {float2(8, 10), float2(40, 10), float2(8, 20.5), float2(40, 10), float2(40, 20.5), float2(8, 20.5),
                               float2(44, 4), float2(60, 4), float2(60, 20)};
float4 main(uint id : SV_VertexID) : SV_Position { const float2 p = kPos[id]; return float4(p.x / 64.0 * 2 - 1, 1 - p.y / 32.0 * 2, 0.5, 1); })";
    const char ps_src[] = "float4 main() : SV_Target { return float4(1, 0, 0, 1); }";
    ComPtr<ID3DBlob> vsb, psb, err;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    if (FAILED(D3DCompile(vs_src, sizeof(vs_src) - 1, "vs", nullptr, nullptr, "main", "vs_5_0", 0, 0, &vsb, &err)) ||
        FAILED(D3DCompile(ps_src, sizeof(ps_src) - 1, "ps", nullptr, nullptr, "main", "ps_5_0", 0, 0, &psb, &err)) ||
        FAILED(dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs)) ||
        FAILED(dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps))) {
        ++failures; std::printf("FAIL: viewmodel cover: test shaders\n"); return;
    }
    // The game's frame: a back-buffer-sized target with a depth buffer, its own pixel shader, alpha blending, a depth test.
    D3D11_TEXTURE2D_DESC td{};
    td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> target, depth, low;
    ComPtr<ID3D11RenderTargetView> rtv, low_rtv;
    ComPtr<ID3D11DepthStencilView> dsv;
    dev->CreateTexture2D(&td, nullptr, &target);
    dev->CreateRenderTargetView(target.Get(), nullptr, &rtv);
    D3D11_TEXTURE2D_DESC sd = td; sd.Width = W / 2; sd.Height = H / 2;
    dev->CreateTexture2D(&sd, nullptr, &low);
    dev->CreateRenderTargetView(low.Get(), nullptr, &low_rtv);
    D3D11_TEXTURE2D_DESC dd = td; dd.Format = DXGI_FORMAT_D32_FLOAT; dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    dev->CreateTexture2D(&dd, nullptr, &depth);
    dev->CreateDepthStencilView(depth.Get(), nullptr, &dsv);
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ComPtr<ID3D11BlendState> blend;
    dev->CreateBlendState(&bd, &blend);
    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = TRUE; dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; dsd.DepthFunc = D3D11_COMPARISON_LESS;
    ComPtr<ID3D11DepthStencilState> dss;
    dev->CreateDepthStencilState(&dsd, &dss);
    const float factor[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    const D3D11_VIEWPORT vp{0, 0, float(W), float(H), 0.0f, 0.02f};
    auto bind_game = [&](ID3D11RenderTargetView* r) {
        ctx->OMSetRenderTargets(1, &r, r == rtv.Get() ? dsv.Get() : nullptr);
        ctx->OMSetBlendState(blend.Get(), factor, 0x00ffffffu);
        ctx->OMSetDepthStencilState(dss.Get(), 3);
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(ps.Get(), nullptr, 0);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->RSSetViewports(1, &vp);
    };
    const float black[4] = {0, 0, 0, 1};
    ctx->ClearRenderTargetView(rtv.Get(), black);
    ctx->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    const std::uint64_t native = reinterpret_cast<std::uint64_t>(ctx);
    EXPECT(vc::present(native, W, H, nullptr) == 0, "viewmodel cover: nothing before the first present's size");
    bind_game(rtv.Get());
    vc::before_draw(native, {false, 9, 1, 0, 0, 0});
    // the game's state, as it bound it
    ID3D11RenderTargetView* got_rtv = nullptr;
    ID3D11DepthStencilView* got_dsv = nullptr;
    ctx->OMGetRenderTargets(1, &got_rtv, &got_dsv);
    ComPtr<ID3D11PixelShader> got_ps;
    ctx->PSGetShader(&got_ps, nullptr, nullptr);
    ComPtr<ID3D11BlendState> got_blend;
    float got_factor[4] = {};
    UINT got_mask = 0;
    ctx->OMGetBlendState(&got_blend, got_factor, &got_mask);
    ComPtr<ID3D11DepthStencilState> got_dss;
    UINT got_ref = 0;
    ctx->OMGetDepthStencilState(&got_dss, &got_ref);
    EXPECT(got_rtv == rtv.Get() && got_dsv == dsv.Get() && got_ps.Get() == ps.Get() && got_blend.Get() == blend.Get() &&
               std::memcmp(got_factor, factor, sizeof(factor)) == 0 && got_mask == 0x00ffffffu && got_dss.Get() == dss.Get() && got_ref == 3,
           "viewmodel cover: the game's targets, pixel shader, blend and depth state put back");
    if (got_rtv) got_rtv->Release();
    if (got_dsv) got_dsv->Release();
    ctx->Draw(9, 0);  // (the game's own draw)
    const std::uint64_t cover = vc::present(native, W, H, nullptr);
    const vc::Stats st = vc::stats();
    std::printf("viewmodel cover: %ux%u, %u samples, %u draw(s) again, handed over: %s (%s)\n", st.width, st.height, st.samples, st.draws,
                cover ? "yes" : "no", st.reason);
    EXPECT(cover && st.in_use && st.draws == 1 && st.samples >= 2, "viewmodel cover: the frame's coverage handed over");
    if (!cover) return;
    // read back the coverage and the game's picture
    auto read = [&](ID3D11Texture2D* tex, UINT bpp, std::vector<std::uint8_t>& out) {
        D3D11_TEXTURE2D_DESC d{};
        tex->GetDesc(&d);
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
        ComPtr<ID3D11Texture2D> staging;
        dev->CreateTexture2D(&d, nullptr, &staging);
        ctx->CopyResource(staging.Get(), tex);
        D3D11_MAPPED_SUBRESOURCE m{};
        out.assign(std::size_t(d.Width) * d.Height * bpp, 0);
        if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
        for (UINT y = 0; y < d.Height; ++y) std::memcpy(&out[std::size_t(y) * d.Width * bpp], static_cast<std::uint8_t*>(m.pData) + y * m.RowPitch, d.Width * bpp);
        ctx->Unmap(staging.Get(), 0);
    };
    std::vector<std::uint8_t> a, pic;
    read(reinterpret_cast<ID3D11Texture2D*>(cover), 1, a);
    read(target.Get(), 4, pic);
    // the coverage each pixel should have: the shapes' area in it (64 x 64 points)
    auto inside = [](float x, float y) {
        return (x >= 8 && x < 40 && y >= 10 && y < 20.5f) || (x < 60 && y >= 4 && y < 20 && x - 44 >= y - 4);
    };
    float worst = 0, worst_row = 0, off_step = 0;
    int red_wrong = 0;
    for (UINT y = 0; y < H; ++y)
        for (UINT x = 0; x < W; ++x) {
            int n = 0;
            for (int j = 0; j < 64; ++j)
                for (int i = 0; i < 64; ++i) n += inside(x + (i + 0.5f) / 64, y + (j + 0.5f) / 64) ? 1 : 0;
            const float want = n / 4096.0f, got = a[std::size_t(y) * W + x] / 255.0f;
            const float steps = got * float(st.samples);
            off_step = std::max(off_step, std::fabs(steps - std::round(steps)) / float(st.samples));
            worst = std::max(worst, std::fabs(got - want));
            if (y == 20 && x >= 9 && x < 39) worst_row = std::max(worst_row, std::fabs(got - want));
            // (the game's own draw: red where its shapes cover the pixel's centre)
            const bool centre = inside(x + 0.5f, y + 0.5f);
            if ((pic[(std::size_t(y) * W + x) * 4] > 128) != centre) ++red_wrong;
        }
    std::printf("viewmodel cover: half-covered row off its area by %.3f at most, every pixel by %.3f at most (1/%u steps, off them by %.4f); "
                "the game's draw wrong at %d pixels\n", worst_row, worst, st.samples, off_step, red_wrong);
    EXPECT(off_step < 0.6f / 255.0f + 1e-4f, "viewmodel cover: the coverage in 1/samples steps");
    EXPECT(worst_row <= 1.0f / float(st.samples) + 0.01f, "viewmodel cover: the half-covered row as covered within 1/samples (%.3f)", worst_row);
    EXPECT(worst <= 2.0f / float(st.samples) + 0.01f, "viewmodel cover: every pixel as covered within 2/samples (%.3f)", worst);
    EXPECT(red_wrong == 0, "viewmodel cover: the game's own draw as without the replay (%d pixels wrong)", red_wrong);
    // A first-person draw at another size (the rendered resolution's): not taken. Not wanted: nothing, and why.
    bind_game(low_rtv.Get());
    vc::before_draw(native, {false, 9, 1, 0, 0, 0});
    EXPECT(vc::present(native, W, H, nullptr) == 0 && vc::stats().skipped == 1 && !vc::stats().in_use, "viewmodel cover: a draw at another size not taken");
    bind_game(rtv.Get());
    vc::before_draw(native, {false, 9, 1, 0, 0, 0});
    EXPECT(vc::present(native, W, H, "off") == 0 && std::strcmp(vc::stats().reason, "off") == 0, "viewmodel cover: not wanted, nothing handed over");
    // Fail-safe: stream output bound - not drawn again (the game's buffer written once), the frame not handed over; more than 256
    // first-person draws - not trusted for the frame; then a plain frame handed over again.
    {
        D3D11_BUFFER_DESC sob{};
        sob.ByteWidth = 4096; sob.Usage = D3D11_USAGE_DEFAULT; sob.BindFlags = D3D11_BIND_STREAM_OUTPUT;
        ComPtr<ID3D11Buffer> so;
        dev->CreateBuffer(&sob, nullptr, &so);
        ID3D11Buffer* sos[1] = {so.Get()};
        const UINT offs[1] = {0};
        bind_game(rtv.Get());
        ctx->SOSetTargets(1, sos, offs);
        vc::before_draw(native, {false, 9, 1, 0, 0, 0});
        ID3D11Buffer* got_so = nullptr;
        ctx->SOGetTargets(1, &got_so);
        EXPECT(got_so == so.Get(), "viewmodel cover: the game's stream output left bound");
        if (got_so) got_so->Release();
        ctx->SOSetTargets(0, nullptr, nullptr);
        vc::before_draw(native, {false, 9, 1, 0, 0, 0});  // (a plain one after it: the frame is still not whole)
        const std::uint64_t c = vc::present(native, W, H, nullptr);
        EXPECT(c == 0 && vc::stats().draws == 0 && std::strstr(vc::stats().reason, "stream output"),
               "viewmodel cover: a draw with stream output bound - not drawn again, nothing handed over (%u, %s)", vc::stats().draws, vc::stats().reason);
        bind_game(rtv.Get());
        for (int i = 0; i < 256; ++i) vc::before_draw(native, {false, 9, 1, 0, 0, 0});
        EXPECT(vc::present(native, W, H, nullptr) && vc::stats().timing_pairs == 257,
               "all 256 draws and the resolve timed (%u pairs)", vc::stats().timing_pairs);
        vc::before_draw(native, {false, 9, 1, 0, 0, 0});
        EXPECT(!vc::present(native, W + 1, H, nullptr) && !vc::stats().timing_pairs, "discard stale size and timing on resize");
        vc::present(native, W, H, nullptr);
        for (int i = 0; i < 257; ++i) vc::before_draw(native, {false, 9, 1, 0, 0, 0});
        EXPECT(vc::present(native, W, H, nullptr) == 0 && vc::stats().draws == 256 && !vc::stats().timing_pairs && std::strstr(vc::stats().reason, "256"),
               "viewmodel cover: more than 256 first-person draws - not trusted for the frame (%u, %s)", vc::stats().draws, vc::stats().reason);
        vc::before_draw(native, {false, 9, 1, 0, 0, 0});
        EXPECT(vc::present(native, W, H, nullptr) != 0 && vc::stats().in_use, "viewmodel cover: the next plain frame handed over again");
    }
    ctx->ClearState();
    vc::reset();
}

int main() {
    ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) { std::printf("no DXGI\n"); return 1; }
    // Every hardware GPU in the machine (a game can run on any of them).
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, &adapter)); ++i) {
        DXGI_ADAPTER_DESC1 ad{};
        adapter->GetDesc1(&ad);
        if (ad.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        std::printf("GPU %u:\n", i);
        test_adapter(adapter.Get());
    }
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::printf("d3d11 tests passed\n");
    return 0;
}

static void test_adapter(IDXGIAdapter1* adapter) {
    ComPtr<ID3D12Device> d12;
    ComPtr<ID3D11Device> d11_base;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d12))) ||
        FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d11_base, nullptr, &context))) {
        ++failures; std::printf("FAIL: no devices\n"); return;
    }
    ComPtr<ID3D11Device5> d11;
    ComPtr<ID3D11DeviceContext4> context4;
    EXPECT(SUCCEEDED(d11_base.As(&d11)) && SUCCEEDED(context.As(&context4)), "Direct3D 11.4 (shared fences) available");
    test_viewmodel_cover(d11_base.Get(), context.Get());
    if (!d11 || !context4) return;

    D3D12_COMMAND_QUEUE_DESC qd{}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue;
    d12->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
    ComPtr<ID3D12Fence> fence;
    HANDLE fence_handle = nullptr;
    EXPECT(SUCCEEDED(d12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence))) &&
           SUCCEEDED(d12->CreateSharedHandle(fence.Get(), nullptr, GENERIC_ALL, nullptr, &fence_handle)), "shared fence created");
    ComPtr<ID3D11Fence> fence11;
    EXPECT(SUCCEEDED(d11->OpenSharedFence(fence_handle, IID_PPV_ARGS(&fence11))), "the fence opens in D3D11");

    const UINT w = 320, h = 180;
    struct Case { const char* name; DXGI_FORMAT format; UINT bpp; UINT samples; };
    const Case cases[] = {{"colour", DXGI_FORMAT_R8G8B8A8_UNORM, 4, 1}, {"colour, 10-bit", DXGI_FORMAT_R10G10B10A2_UNORM, 4, 1},
                          {"depth (R32F)", DXGI_FORMAT_R32_FLOAT, 4, 1}, {"multisampled colour (resolved)", DXGI_FORMAT_R8G8B8A8_UNORM, 4, 4}};
    UINT64 value = 0;
    for (const Case& k : cases) {
        HANDLE handle = nullptr;
        auto shared = shared_texture(d12.Get(), k.format, w, h, handle);
        ComPtr<ID3D11Texture2D> opened;
        EXPECT(shared && SUCCEEDED(d11->OpenSharedResource1(handle, IID_PPV_ARGS(&opened))), "%s: the shared texture opens in D3D11", k.name);
        if (!opened) continue;
        // The game's texture: a pattern (written through a default texture, as a game renders it).
        std::vector<std::uint32_t> pattern(std::size_t(w) * h);
        for (UINT y = 0; y < h; ++y)
            for (UINT x = 0; x < w; ++x) pattern[std::size_t(y) * w + x] = (k.format == DXGI_FORMAT_R32_FLOAT)
                ? [&] { float f = 0.001f * float(x + y); std::uint32_t u; std::memcpy(&u, &f, 4); return u; }()
                : (x * 7u) | ((y * 5u) << 8) | (((x ^ y) & 0xFFu) << 16) | 0xC0000000u;
        D3D11_TEXTURE2D_DESC gd{};
        gd.Width = w; gd.Height = h; gd.MipLevels = 1; gd.ArraySize = 1; gd.Format = k.format;
        gd.SampleDesc.Count = 1; gd.Usage = D3D11_USAGE_DEFAULT; gd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{pattern.data(), w * 4, 0};
        ComPtr<ID3D11Texture2D> game;
        EXPECT(SUCCEEDED(d11->CreateTexture2D(&gd, &init, &game)), "%s: game texture", k.name);
        ComPtr<ID3D11Texture2D> source = game;
        if (k.samples > 1) {
            // A multisampled backbuffer: the pattern drawn into every sample (a copy from the single-sampled
            // texture is not allowed, so a clear to one colour stands in; the resolve must give that colour).
            D3D11_TEXTURE2D_DESC md = gd;
            md.SampleDesc.Count = k.samples; md.BindFlags = D3D11_BIND_RENDER_TARGET;
            ComPtr<ID3D11Texture2D> ms;
            ComPtr<ID3D11RenderTargetView> rtv;
            EXPECT(SUCCEEDED(d11->CreateTexture2D(&md, nullptr, &ms)) && SUCCEEDED(d11->CreateRenderTargetView(ms.Get(), nullptr, &rtv)), "%s: target", k.name);
            if (!rtv) continue;
            const float colour[4] = {1.0f, 0.5f, 0.0f, 1.0f};
            context->ClearRenderTargetView(rtv.Get(), colour);
            source = ms;
            context->ResolveSubresource(opened.Get(), 0, source.Get(), 0, k.format);
            for (auto& p : pattern) p = 0xFF0080FFu;  // (R 255, G 128, B 0, A 255)
        } else {
            context->CopySubresourceRegion(opened.Get(), 0, 0, 0, 0, source.Get(), 0, nullptr);
        }
        EXPECT(SUCCEEDED(context4->Signal(fence11.Get(), ++value)), "%s: fence signalled from D3D11", k.name);
        context->Flush();
        std::vector<std::uint8_t> back;
        EXPECT(read_back(d12.Get(), queue.Get(), fence.Get(), value, shared.Get(), k.bpp, back), "%s: read back after the fence", k.name);
        std::size_t wrong = 0;
        for (std::size_t i = 0; i < pattern.size() && back.size() >= pattern.size() * 4; ++i) {
            std::uint32_t got;
            std::memcpy(&got, &back[i * 4], 4);
            const std::uint32_t want = pattern[i];
            // (a resolve may round the clear colour's 0.5 either way: one step per channel)
            bool same = true;
            for (int ch = 0; ch < 4; ++ch) {
                const int a = int((got >> (8 * ch)) & 0xFF), b = int((want >> (8 * ch)) & 0xFF);
                if (k.samples > 1 ? std::abs(a - b) > 1 : a != b) same = false;
            }
            if (!same && wrong == 0) std::printf("  first difference at pixel %zu: got %08x, expected %08x\n", i, got, want);
            if (!same) ++wrong;
        }
        std::printf("%s: %zu of %zu pixels differ, fence at %llu\n", k.name, wrong, pattern.size(), static_cast<unsigned long long>(fence->GetCompletedValue()));
        EXPECT(wrong == 0, "%s: the D3D12 side sees what D3D11 copied", k.name);
        CloseHandle(handle);
    }
    CloseHandle(fence_handle);
}
