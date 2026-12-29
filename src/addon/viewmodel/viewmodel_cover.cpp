#include "addon/viewmodel/viewmodel_cover.hpp"
#include <windows.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <mutex>
#include <vector>

namespace fw::viewmodel_cover {
namespace {

using Microsoft::WRL::ComPtr;

const char kShader[] = "float4 main() : SV_Target { return 1; }";

enum Reason : int { kRNone, kRNotWanted, kRNoSize, kRNoDraw, kRMultisample, kRTextures, kRShaders, kRTooMany, kRStreamOut };

// (more first-person draws than this in one frame: the adapter's word is not trusted for that frame - a model left out of the
// coverage would be dragged by the warp, so no coverage rather than a partial one. X-Ray draws its hands and weapon in tens)
constexpr std::uint32_t kMaxDraws = 256;
// (a target that could not be made is tried again only at another size, or after this many frames - not at every draw)
constexpr std::uint32_t kRetryFrames = 300;

// GPU time: a pair of timestamps round each piece of the work (each draw again, the resolve), summed per frame, read back frames later.
constexpr int kSets = 4, kStamps = 2 * (kMaxDraws + 1);
struct GpuSet {
    ComPtr<ID3D11Query> disjoint, t[kStamps];
    bool begun = false, ended = false, complete = false;
    int stamps = 0;
};

struct State {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11Texture2D> msaa, cover;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11BlendState> blend;
    ComPtr<ID3D11DepthStencilState> ds;
    bool shaders_failed = false;
    UINT w = 0, h = 0, samples = 0;
    UINT want_w = 0, want_h = 0;  // (the back buffer's size at the last present: the draws taken are at it)
    bool drawn = false;
    bool spoiled = false;  // (this frame's coverage is not whole: kRTooMany, kRStreamOut - nothing handed over)
    std::uint32_t draws = 0, skipped = 0;
    Reason frame = kRNoDraw;
    Reason failed = kRNone;  // (ensure_targets' last failure, at failed_w x failed_h, failed_frames ago)
    UINT failed_w = 0, failed_h = 0;
    std::uint32_t failed_frames = 0;
    GpuSet gpu[kSets];
    int gpu_at = -1, gpu_next = 0;
    std::uint32_t last_pairs = 0;
    std::vector<float> gpu_ms;
    // (the last frame's, for the panel)
    Reason last = kRNoSize;
    const char* why_not = "";
    std::uint32_t last_draws = 0, last_skipped = 0, handed = 0;
};

std::mutex g_mutex;
State g;

const char* reason_text(Reason r) {
    switch (r) {
        case kRNotWanted: return g.why_not;
        case kRNoSize: return "waiting for the first present";
        case kRNoDraw: return "no first-person draw at the picture's size in the last frame (a menu, no weapon out)";
        case kRMultisample: return "8x/4x/2x multisampling of R8 is not supported";
        case kRTextures: return "its textures could not be made";
        case kRShaders: return "its shader could not be made";
        case kRTooMany: return "more than 256 first-person draws in the last frame: not trusted for it";
        case kRStreamOut: return "a first-person draw with stream output bound in the last frame: not drawn again";
        default: return "";
    }
}

void release_all() {
    g.msaa.Reset(); g.cover.Reset(); g.rtv.Reset(); g.ps.Reset(); g.blend.Reset(); g.ds.Reset();
    g.w = g.h = g.samples = 0;
    g.shaders_failed = false;
    for (auto& s : g.gpu) s = GpuSet{};
    g.gpu_at = -1;
    g.device.Reset();
    g.drawn = g.spoiled = false;
    g.failed = kRNone;
    g.failed_w = g.failed_h = g.failed_frames = 0;
}

bool ensure_device(ID3D11DeviceContext* ctx) {
    ComPtr<ID3D11Device> device;
    ctx->GetDevice(&device);
    if (!device) return false;
    if (device.Get() != g.device.Get()) {
        release_all();
        g.device = device;
    }
    return true;
}

bool ensure_shader() {
    if (g.ps && g.blend && g.ds) return true;
    if (g.shaders_failed) return false;
    g.shaders_failed = true;
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "viewmodel_cover", nullptr, nullptr, "main", "ps_5_0", 0, 0, &code, &errors)) ||
        FAILED(g.device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.ps)))
        return false;
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    bd.RenderTarget[0].SrcBlend = bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOp = bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    if (FAILED(g.device->CreateBlendState(&bd, &g.blend)) || FAILED(g.device->CreateDepthStencilState(&dd, &g.ds))) return false;
    g.shaders_failed = false;
    return true;
}

// The multisampled target and the resolved coverage, at this size.
Reason make_targets(UINT w, UINT h);
Reason ensure_targets(UINT w, UINT h) {
    if (g.msaa && g.w == w && g.h == h) return kRNone;
    if (g.failed != kRNone && g.failed_w == w && g.failed_h == h && g.failed_frames < kRetryFrames) return g.failed;
    const Reason r = make_targets(w, h);
    g.failed = r;
    g.failed_w = w; g.failed_h = h; g.failed_frames = 0;
    return r;
}
Reason make_targets(UINT w, UINT h) {
    g.msaa.Reset(); g.cover.Reset(); g.rtv.Reset();
    g.w = g.h = g.samples = 0;
    UINT samples = 8, quality = 0;
    while (samples > 1 && (FAILED(g.device->CheckMultisampleQualityLevels(DXGI_FORMAT_R8_UNORM, samples, &quality)) || !quality)) samples /= 2;
    if (samples < 2) return kRMultisample;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8_UNORM;
    d.SampleDesc.Count = samples;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(g.device->CreateTexture2D(&d, nullptr, &g.msaa)) || FAILED(g.device->CreateRenderTargetView(g.msaa.Get(), nullptr, &g.rtv)))
        return kRTextures;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(g.device->CreateTexture2D(&d, nullptr, &g.cover))) return kRTextures;
    g.w = w; g.h = h; g.samples = samples;
    return kRNone;
}

void gpu_begin(ID3D11DeviceContext* ctx) {
    if (g.gpu_at >= 0) return;
    GpuSet& s = g.gpu[g.gpu_next];
    if (s.begun) return;  // (still waiting for its results: this frame not timed)
    if (!s.disjoint) {
        D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        if (FAILED(g.device->CreateQuery(&d, &s.disjoint))) return;
    }
    s.complete = true;
    ctx->Begin(s.disjoint.Get());
    s.begun = true;
    s.stamps = 0;
    g.gpu_at = g.gpu_next;
    g.gpu_next = (g.gpu_next + 1) % kSets;
}
bool gpu_open(ID3D11DeviceContext* ctx) {
    if (g.gpu_at < 0) return false;
    GpuSet& s = g.gpu[g.gpu_at];
    if (!s.complete || s.stamps + 2 > kStamps) { s.complete = false; return false; }
    // Allocate on demand. A partial sample must never reach the percentiles.
    const D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP, 0};
    for (int i = s.stamps; i < s.stamps + 2; ++i)
        if (!s.t[i] && FAILED(g.device->CreateQuery(&d, &s.t[i]))) { s.complete = false; return false; }
    ctx->End(s.t[s.stamps++].Get());
    return true;
}
void gpu_close(ID3D11DeviceContext* ctx, bool opened) {
    if (opened && g.gpu_at >= 0) ctx->End(g.gpu[g.gpu_at].t[g.gpu[g.gpu_at].stamps++].Get());
}
void gpu_end(ID3D11DeviceContext* ctx) {
    if (g.gpu_at < 0) return;
    ctx->End(g.gpu[g.gpu_at].disjoint.Get());
    g.gpu[g.gpu_at].ended = true;
    g.gpu_at = -1;
}
void gpu_read(ID3D11DeviceContext* ctx) {
    for (auto& s : g.gpu) {
        if (!s.ended) continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        if (ctx->GetData(s.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        if (!s.complete || s.stamps < 2 || !dj.Frequency || dj.Disjoint) { s.begun = s.ended = false; continue; }
        UINT64 sum = 0;
        bool ready = true, sane = true;
        for (int i = 0; i + 1 < s.stamps && ready; i += 2) {
            UINT64 a = 0, b = 0;
            ready = ctx->GetData(s.t[i].Get(), &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
                    ctx->GetData(s.t[i + 1].Get(), &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
            if (ready && b >= a) sum += b - a;
            else if (ready) sane = false;
        }
        if (!ready) continue;  // (not there yet)
        s.begun = s.ended = false;
        if (!sane) continue;
        g.gpu_ms.push_back(float(double(sum) * 1000.0 / double(dj.Frequency)));
        if (g.gpu_ms.size() > 120) g.gpu_ms.erase(g.gpu_ms.begin());
    }
}

// The game's draw about to happen, drawn first into the coverage target; the game's state put back.
void draw_again(ID3D11DeviceContext* ctx, const Draw& a) {
    const UINT uav_slots = g.device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1 ? D3D11_1_UAV_SLOT_COUNT : D3D11_PS_CS_UAV_REGISTER_COUNT;
    ID3D11RenderTargetView* rtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    ID3D11DepthStencilView* dsv = nullptr;
    ID3D11UnorderedAccessView* uav[D3D11_1_UAV_SLOT_COUNT] = {};
    ctx->OMGetRenderTargetsAndUnorderedAccessViews(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtv, &dsv, 0, uav_slots, uav);
    struct Release {
        ID3D11RenderTargetView** rtv; ID3D11UnorderedAccessView** uav; ID3D11DepthStencilView*& dsv;
        ~Release() {
            for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) if (rtv[i]) rtv[i]->Release();
            for (UINT i = 0; i < D3D11_1_UAV_SLOT_COUNT; ++i) if (uav[i]) uav[i]->Release();
            if (dsv) dsv->Release();
        }
    } release{rtv, uav, dsv};
    // (only the draws at the picture's own size: SSS's full-resolution redraw of the hands after DLSS, which the picture's hands
    // are made from - not those at the rendered resolution, before the upscaler)
    UINT tw = 0, th = 0;
    if (rtv[0]) {
        ComPtr<ID3D11Resource> res;
        rtv[0]->GetResource(&res);
        ComPtr<ID3D11Texture2D> tex;
        if (res && SUCCEEDED(res.As(&tex))) {
            D3D11_TEXTURE2D_DESC td{};
            tex->GetDesc(&td);
            tw = td.Width; th = td.Height;
        }
    }
    if (!tw || tw != g.want_w || th != g.want_h) { ++g.skipped; return; }
    if (g.spoiled) return;
    if (g.draws >= kMaxDraws) { g.frame = kRTooMany; g.spoiled = true; return; }
    {
        // (stream output bound: drawn again, the game's buffers would be written twice - left alone, and the frame not whole)
        ID3D11Buffer* so[D3D11_SO_BUFFER_SLOT_COUNT] = {};
        ctx->SOGetTargets(D3D11_SO_BUFFER_SLOT_COUNT, so);
        bool any = false;
        for (auto* b : so) if (b) { any = true; b->Release(); }
        if (any) { g.frame = kRStreamOut; g.spoiled = true; return; }
    }
    if (!ensure_shader()) { g.frame = kRShaders; return; }
    if (const Reason r = ensure_targets(tw, th); r != kRNone) { g.frame = r; return; }
    UINT nrtv = 0, first_uav = uav_slots, nuav = 0;
    for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) if (rtv[i]) nrtv = i + 1;
    for (UINT i = 0; i < uav_slots; ++i)
        if (uav[i]) {
            if (first_uav == uav_slots) first_uav = i;
            nuav = i + 1 - first_uav;
        }
    ComPtr<ID3D11PixelShader> ps;
    ID3D11ClassInstance* inst[256] = {};
    UINT ninst = 256;
    ctx->PSGetShader(&ps, inst, &ninst);
    ComPtr<ID3D11BlendState> bs;
    float factor[4] = {};
    UINT mask = 0;
    ctx->OMGetBlendState(&bs, factor, &mask);
    ComPtr<ID3D11DepthStencilState> dss;
    UINT ref = 0;
    ctx->OMGetDepthStencilState(&dss, &ref);

    if (!g.draws) gpu_begin(ctx);
    const bool timed = gpu_open(ctx);
    if (!g.drawn) {
        const float zero[4] = {};
        ctx->ClearRenderTargetView(g.rtv.Get(), zero);
        g.drawn = true;
    }
    ID3D11RenderTargetView* ours = g.rtv.Get();
    ctx->OMSetRenderTargets(1, &ours, nullptr);
    ctx->PSSetShader(g.ps.Get(), nullptr, 0);
    ctx->OMSetBlendState(g.blend.Get(), nullptr, 0xffffffffu);
    ctx->OMSetDepthStencilState(g.ds.Get(), 0);
    if (a.indexed) ctx->DrawIndexedInstanced(a.count, a.instances, a.first, a.vertex_offset, a.first_instance);
    else ctx->DrawInstanced(a.count, a.instances, a.first, a.first_instance);
    gpu_close(ctx, timed);

    if (nuav) ctx->OMSetRenderTargetsAndUnorderedAccessViews(nrtv, rtv, dsv, first_uav, nuav, uav + first_uav, nullptr);
    else ctx->OMSetRenderTargets(nrtv, rtv, dsv);
    ctx->PSSetShader(ps.Get(), inst, ninst);
    ctx->OMSetBlendState(bs.Get(), factor, mask);
    ctx->OMSetDepthStencilState(dss.Get(), ref);
    for (UINT i = 0; i < ninst; ++i) if (inst[i]) inst[i]->Release();
    ++g.draws;
}

}  // namespace

void before_draw(std::uint64_t ctx, const Draw& draw) {
    if (!ctx) return;
    std::lock_guard lock(g_mutex);
    if (!g.want_w) return;
    auto* context = reinterpret_cast<ID3D11DeviceContext*>(ctx);
    if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE && ensure_device(context)) draw_again(context, draw);
}

std::uint64_t present(std::uint64_t ctx, std::uint32_t width, std::uint32_t height, const char* why_not) {
    std::lock_guard lock(g_mutex);
    auto* context = reinterpret_cast<ID3D11DeviceContext*>(ctx);
    ComPtr<ID3D11Device> device;
    if (context && g.device) context->GetDevice(&device);
    const bool same = device && device.Get() == g.device.Get() && context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE;
    const bool give = !why_not && g.drawn && !g.spoiled && g.cover && same && width == g.w && height == g.h;
    if (give) {
        const bool timed = gpu_open(context);
        context->ResolveSubresource(g.cover.Get(), 0, g.msaa.Get(), 0, DXGI_FORMAT_R8_UNORM);
        gpu_close(context, timed);
    }
    g.last_pairs = 0;
    if (g.gpu_at >= 0) {
        GpuSet& timing = g.gpu[g.gpu_at];
        timing.complete &= give && timing.stamps == 2 * int(g.draws + 1);
        if (timing.complete) g.last_pairs = g.draws + 1;
    }
    if (same) {
        gpu_end(context);
        gpu_read(context);
    } else if (g.gpu_at >= 0) {
        ComPtr<ID3D11DeviceContext> original;
        g.device->GetImmediateContext(&original);
        gpu_end(original.Get());
    }
    g.why_not = why_not ? why_not : "";
    g.last = give ? kRNone : why_not ? kRNotWanted : !g.want_w ? kRNoSize : g.spoiled ? g.frame : g.drawn ? kRTextures : g.frame;
    g.last_draws = g.draws;
    g.last_skipped = g.skipped;
    if (give) ++g.handed;
    g.want_w = width;
    g.want_h = height;
    g.drawn = g.spoiled = false;
    g.draws = g.skipped = 0;
    g.frame = kRNoDraw;
    if (g.failed != kRNone) ++g.failed_frames;
    return give ? reinterpret_cast<std::uint64_t>(g.cover.Get()) : 0;
}

void reset() {
    std::lock_guard lock(g_mutex);
    release_all();
    g.want_w = g.want_h = 0;
}

Stats stats() {
    std::lock_guard lock(g_mutex);
    Stats s;
    s.in_use = g.last == kRNone;
    s.reason = reason_text(g.last);
    s.draws = g.last_draws;
    s.timing_pairs = g.last_pairs;
    s.skipped = g.last_skipped;
    s.width = g.w; s.height = g.h; s.samples = g.samples;
    s.handed = g.handed;
    if (!g.gpu_ms.empty()) {
        std::vector<float> v = g.gpu_ms;
        std::sort(v.begin(), v.end());
        s.gpu_ms_med = v[v.size() / 2];
        s.gpu_ms_p95 = v[std::min(v.size() - 1, v.size() * 95 / 100)];
    }
    return s;
}

}  // namespace fw::viewmodel_cover
