// Direct3D 11 viewmodel coverage replay (src/addon/viewmodel/viewmodel_cover.cpp) on this machine's GPU.
#include "addon/diagnostics/constants_probe.hpp"
#include "addon/viewmodel/viewmodel_cover.hpp"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// The viewmodel mask's replay (addon/viewmodel/viewmodel_cover.cpp): a "game" draw (a rectangle whose bottom edge halves a pixel row, and a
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
    // the coverage each pixel should have: the shapes' area in it (16 x 16 points)
    auto inside = [](float x, float y) {
        return (x >= 8 && x < 40 && y >= 10 && y < 20.5f) || (x < 60 && y >= 4 && y < 20 && x - 44 >= y - 4);
    };
    float worst = 0, worst_row = 0, off_step = 0;
    int red_wrong = 0;
    for (UINT y = 0; y < H; ++y)
        for (UINT x = 0; x < W; ++x) {
            int n = 0;
            for (int j = 0; j < 16; ++j)
                for (int i = 0; i < 16; ++i) n += inside(x + (i + 0.5f) / 16, y + (j + 0.5f) / 16) ? 1 : 0;
            const float want = n / 256.0f, got = a[std::size_t(y) * W + x] / 255.0f;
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
    // E118: a laser - an additive draw into the half-size scene, no depth written, tested against the game's depth. Its light counts where it
    // is a good part of the pixel's, the game's own draw is unharmed, and one that writes depth is left out. Both kinds of scene met: a
    // floating-point one alone, and GAMMA's (E119, from its own frames: 8 bits a channel, here with three more targets bound beside it).
    for (const bool gamma : {false, true}) {
        const char* kind = gamma ? "8-bit scene, four targets" : "floating-point scene";
        D3D11_TEXTURE2D_DESC hd = sd; hd.Format = gamma ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R16G16B16A16_FLOAT;
        D3D11_TEXTURE2D_DESC ld = dd; ld.Width = W / 2; ld.Height = H / 2;
        ComPtr<ID3D11Texture2D> scene, near_depth;
        ComPtr<ID3D11RenderTargetView> scene_rtv;
        ComPtr<ID3D11DepthStencilView> near_dsv;
        dev->CreateTexture2D(&hd, nullptr, &scene);
        dev->CreateRenderTargetView(scene.Get(), nullptr, &scene_rtv);
        dev->CreateTexture2D(&ld, nullptr, &near_depth);
        dev->CreateDepthStencilView(near_depth.Get(), nullptr, &near_dsv);
        ComPtr<ID3D11RenderTargetView> beside_rtv[3];
        for (auto& v : beside_rtv) {
            ComPtr<ID3D11Texture2D> t;
            if (gamma) { dev->CreateTexture2D(&hd, nullptr, &t); dev->CreateRenderTargetView(t.Get(), nullptr, &v); }
        }
        D3D11_BLEND_DESC add = bd;
        add.RenderTarget[0].SrcBlend = add.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
        ComPtr<ID3D11BlendState> added;
        dev->CreateBlendState(&add, &added);
        D3D11_DEPTH_STENCIL_DESC rd = dsd; rd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        ComPtr<ID3D11DepthStencilState> reads;
        dev->CreateDepthStencilState(&rd, &reads);
        std::string beam_src(vs_src);
        beam_src.replace(beam_src.find("kPos[id]"), 8, "kPos[id + 6]");
        ComPtr<ID3DBlob> beam_code;
        ComPtr<ID3D11VertexShader> beam_vs;
        D3DCompile(beam_src.c_str(), beam_src.size(), "vs", nullptr, nullptr, "main", "vs_5_0", 0, 0, &beam_code, nullptr);
        if (!beam_code || FAILED(dev->CreateVertexShader(beam_code->GetBufferPointer(), beam_code->GetBufferSize(), nullptr, &beam_vs))) { EXPECT(false, "viewmodel light: test shader"); return; }
        const D3D11_VIEWPORT low_vp{0, 0, W / 2.0f, H / 2.0f, 0.0f, 0.02f};
        // one frame: the triangle (vertices 6-8) as the laser in the scene, the rectangle (0-5) as the weapon at the picture's size
        auto frame = [&](float around, float depth_there, bool writes, std::vector<std::uint8_t>& out) {
            const float grey[4] = {around, around, around, 1};
            ctx->ClearRenderTargetView(scene_rtv.Get(), grey);
            ctx->ClearDepthStencilView(near_dsv.Get(), D3D11_CLEAR_DEPTH, depth_there, 0);
            bind_game(rtv.Get());
            ID3D11RenderTargetView* r = scene_rtv.Get();
            ID3D11RenderTargetView* const bound[4] = {r, beside_rtv[0].Get(), beside_rtv[1].Get(), beside_rtv[2].Get()};
            ctx->OMSetRenderTargets(gamma ? 4 : 1, bound, near_dsv.Get());
            ctx->OMSetBlendState(added.Get(), factor, 0xffffffffu);
            ctx->OMSetDepthStencilState(writes ? dss.Get() : reads.Get(), 3);
            ctx->RSSetViewports(1, &low_vp);
            ctx->VSSetShader(beam_vs.Get(), nullptr, 0);
            vc::before_draw(native, {false, 3, 1, 0, 0, 0, true});
            ID3D11RenderTargetView* back_rtv[4] = {};
            ComPtr<ID3D11DepthStencilView> back_dsv;
            ctx->OMGetRenderTargets(4, back_rtv, &back_dsv);
            EXPECT(std::equal(back_rtv, back_rtv + 4, bound) && back_dsv.Get() == near_dsv.Get(), "viewmodel light (%s): the game's targets put back", kind);
            for (auto* v : back_rtv) if (v) v->Release();
            ctx->Draw(3, 0);
            bind_game(rtv.Get());
            vc::before_draw(native, {false, 6, 1, 0, 0, 0});
            const std::uint64_t c = vc::present(native, W, H, nullptr);
            EXPECT(c != 0, "viewmodel light: handed over");
            if (c) read(reinterpret_cast<ID3D11Texture2D*>(c), 1, out);
        };
        std::vector<std::uint8_t> seen;
        const std::size_t on_beam = 10 * W + 57, on_gun = 14 * W + 20, beside = 26 * W + 50;
        frame(0.2f, 1.0f, false, seen);  // (the first frame after one without the models: not looked for yet, or already)
        frame(0.2f, 1.0f, false, seen);
        EXPECT(vc::stats().lights == 1 && vc::stats().timing_pairs == 3, "viewmodel light (%s): one draw of light (%u, %u pairs)", kind, vc::stats().lights, vc::stats().timing_pairs);
        if (seen.empty()) return;
        EXPECT(seen[on_beam] > 250 && seen[on_gun] == 255 && seen[beside] == 0, "viewmodel light (%s): beam %u, weapon %u, beside %u", kind, seen[on_beam], seen[on_gun], seen[beside]);
        std::vector<std::uint8_t> half;  // (the game's picture has the beam once - red 0.2 + 1, in half floats; green left as it was)
        read(scene.Get(), gamma ? 4 : 8, half);
        const std::uint8_t* texel = &half[(5 * (W / 2) + 28) * (gamma ? 4 : 8)];
        const std::uint16_t red = gamma ? texel[0] : *reinterpret_cast<const std::uint16_t*>(texel);
        EXPECT(gamma ? red == 255 : red >= 0x3CC0 && red <= 0x3CD5, "viewmodel light (%s): the game's own beam drawn once (red %04x)", kind, red);
        if (!gamma) {
            frame(20.0f, 1.0f, false, seen);
            EXPECT(seen[on_beam] == 0 && seen[on_gun] == 255, "viewmodel light: next to nothing on a bright wall (%u)", seen[on_beam]);
        }
        frame(0.2f, 0.0f, false, seen);
        EXPECT(seen[on_beam] == 0, "viewmodel light: not where the game's depth hides it (%u)", seen[on_beam]);
        frame(0.2f, 1.0f, true, seen);
        EXPECT(vc::stats().lights == 0 && vc::stats().lights_refused == 1 && std::strstr(vc::stats().light_refused, "depth") && seen[on_beam] == 0, "viewmodel light: a draw that writes depth is no light");
    }
    ctx->ClearState();
    vc::reset();
}

// The constants probe: what the vertex shader's buffers hold at the draw, by kind of draw, and nothing while it does not record.
static void test_constants_probe(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    namespace cp = fw::constants_probe;
    const char src[] = "cbuffer C : register(b12) { float4 v; } float4 main() : SV_Position { return v; }";
    ComPtr<ID3DBlob> code, err;
    ComPtr<ID3D11VertexShader> vs;
    D3DCompile(src, sizeof(src) - 1, "vs", nullptr, nullptr, "main", "vs_5_0", 0, 0, &code, &err);
    dev->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs);
    D3D11_TEXTURE2D_DESC td{};
    td.Width = 8; td.Height = 4; td.MipLevels = td.ArraySize = 1; td.Format = DXGI_FORMAT_D32_FLOAT; td.SampleDesc.Count = 1; td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ComPtr<ID3D11Texture2D> depth;
    ComPtr<ID3D11DepthStencilView> dsv;
    dev->CreateTexture2D(&td, nullptr, &depth);
    dev->CreateDepthStencilView(depth.Get(), nullptr, &dsv);
    const float zero[4]{};
    const D3D11_BUFFER_DESC bd{16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    const D3D11_SUBRESOURCE_DATA init{zero, 0, 0};
    ComPtr<ID3D11Buffer> cb;
    dev->CreateBuffer(&bd, &init, &cb);
    ctx->ClearState();
    ctx->VSSetShader(vs.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(12, 1, cb.GetAddressOf());
    ctx->OMSetRenderTargets(0, nullptr, dsv.Get());
    wchar_t dir[MAX_PATH];
    GetTempPathW(MAX_PATH, dir);
    const std::wstring folder = std::wstring(dir) + L"fw_constants_probe", file = folder + L"\\constants_1.bin";
    DeleteFileW(file.c_str());
    const auto c = reinterpret_cast<std::uint64_t>(ctx);
    std::string said;
    cp::draw(c, 3);
    EXPECT(!cp::on_present(c, folder, said), "recorded without a press");
    cp::press();
    bool done = false;
    for (int f = 0; f < cp::kFrames; ++f) {
        EXPECT(!done, "done after %d frames", f);
        for (int d = 0; d < 8; ++d) {
            const D3D11_VIEWPORT vp{0, 0, 8, 4, 0.0f, d < 4 ? 0.01f : 1.0f};
            ctx->RSSetViewports(1, &vp);
            const float v[4] = {float(f), float(d), 0, 1};
            ctx->UpdateSubresource(cb.Get(), 0, nullptr, v, 0, 0);
            cp::draw(c, 3);
        }
        const float r[12] = {float(f)}, at[3]{}, fr[6]{};
        cp::camera(r, r, at, fr);
        done = cp::on_present(c, folder, said);
    }
    EXPECT(done && !cp::g_recording, "not finished: %s", said.c_str());
    FILE* in = nullptr;
    _wfopen_s(&in, file.c_str(), L"rb");
    EXPECT(in != nullptr, "no file");
    if (!in) return;
    std::uint32_t head[2]{}, n = 0;
    fread(head, 4, 2, in);
    EXPECT(head[1] == cp::kFrames, "%u cameras", head[1]);
    fseek(in, long(head[1] * (4 + sizeof(cp::Camera))), SEEK_CUR);
    fread(&n, 4, 1, in);
    EXPECT(n == cp::kFrames * 4, "%u draws (two of the first-person kind and two of the other, each frame)", n);
    for (std::uint32_t i = 0; i < n; ++i) {
        std::uint32_t r[7], copies = 0, c4[4];
        float range[2], v[4];
        std::uint64_t shader;
        fread(r, 4, 7, in); fread(range, 4, 2, in); fread(&shader, 8, 1, in); fread(&copies, 4, 1, in);
        EXPECT(copies == 1, "%u buffers", copies);
        if (copies != 1) break;
        fread(c4, 4, 4, in); fread(v, 4, 4, in);
        const std::uint32_t order = i % 4 + (i % 4 > 1 ? 2 : 0);
        EXPECT(c4[0] == 12 && c4[3] == 16 && r[0] == i / 4 && r[1] == order && v[0] == float(i / 4) && v[1] == float(order), "draw %u: slot %u, frame %u, order %u, holds %.0f %.0f", i, c4[0], r[0], r[1], v[0], v[1]);
    }
    fclose(in);
    DeleteFileW(file.c_str());
}

int main() {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) {
        std::printf("FAIL: no D3D11 hardware device\n");
        return 1;
    }
    test_viewmodel_cover(dev.Get(), ctx.Get());
    test_constants_probe(dev.Get(), ctx.Get());
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::printf("d3d11 tests passed\n");
    return 0;
}
