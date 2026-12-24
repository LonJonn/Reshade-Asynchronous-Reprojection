// The first-person probe (addon/fp_probe.cpp) under a real ReShade, without a game: a small Direct3D 12 app with a G-buffer pass (five
// targets, depth with stencil, an ExecuteIndirect draw marking the "hands"), the game's own copy of its depth, and the producer's tags and
// presents. Not a CTest: it needs ReShade's dxgi.dll (with add-on support) beside the exe. Run it from a scratch folder:
//   fp_probe_harness.exe [plain]  ->  FrameWarp\captures\fp_probe_1.fwp (hands, turning), 2 (hands, turning), 3 (none), 4 (third person)
// plain: a game without Streamline (its frames numbered as they are tagged, no camera), four targets, a depth buffer without a stencil.
// Then: tools/hands_mark_search.py FrameWarp\captures\fp_probe_1.fwp ... 4.fwp  ->  stencil 0x20; plain: target2.a & 0x40, in two frames (its hands never move)
#include "addon/diag.hpp"
#include "addon/fp_probe.hpp"
#include "addon/producer.hpp"
#include "addon/viewmodel_cover12.hpp"
#include <reshade.hpp>
#include <d3dcompiler.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <cstdio>
#include <string>

using namespace fw;
using Microsoft::WRL::ComPtr;
static std::atomic<std::uint64_t> g_current{0};
namespace fw { std::uint64_t streamline_current_frame() { return g_current.load(); } }  // (streamline_hooks.cpp's)

namespace {
constexpr UINT W = 1280, H = 720, N = 5;
const DXGI_FORMAT kFormats[N] = {DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM};
Producer* g_producer = nullptr;
int failures = 0;
#define CHECK(x) do { if (!(x)) { ++failures; std::printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

// The hands' coverage (viewmodel_cover12.hpp) as the add-on makes it: from ReShade's own native list, on resources of its native device.
// (E048: its heap came from ReShade's proxy device, which a resource's GetDevice gives, and the first frame in the game crashed)
struct MaskTap final : FrameTap {
    bool stencil = false;
    unsigned covered = 0, marked[2]{}, wrong = 0;
    void tagged(std::uint64_t frame, Tex kind, ID3D12Resource* source, D3D12_RESOURCE_STATES state, const TexInfo& a, ID3D12GraphicsCommandList* list) override {
        if (kind == kDepth && stencil) viewmodel_cover12::take(frame, source, state, list, true, {a.ext_x, a.ext_y, a.ext_w, a.ext_h});
    }
    bool presenting(const Present& p, Cover& out) override {
        for (viewmodel_cover12::Measured m; viewmodel_cover12::poll(m);) {
            const std::uint32_t n = m.by_depth ? m.near_all : m.marked_near;
            if (n) ++marked[m.by_depth ? 0 : 1];
        }
        if (!p.depth || !p.motion) return false;
        const Camera& c = p.meta->camera;
        viewmodel_cover12::Frame f;
        f.frame = p.meta->frame_id; f.depth = p.depth; f.motion = p.motion; f.picture = p.backbuffer;
        f.depth_ext = {0, 0, W, H}; f.out_w = W; f.out_h = H; f.picture_rect = {0, 0, W, H};
        std::copy(c.clip_to_prev_clip, c.clip_to_prev_clip + 16, f.clip_to_prev);
        for (int i = 0; i < 2; ++i) f.mv_scale[i] = c.mvec_scale[i];
        f.near_depth = 0.01f / 0.5f;
        f.mark = {0, 0x20, 0x20};
        if (!stencil) { f.by_depth = true; f.guard_depth = 0.01f / 0.7f; f.guard_limit = 100; f.most = W * H; f.distance[0] = 0.01f; }
        if (!viewmodel_cover12::measure(f, p.list)) { ++wrong; return false; }
        out.texture = viewmodel_cover12::cover(f, p.list);
        out.lo = 0; out.hi = 1;
        if (out.texture) ++covered;
        return out.texture != nullptr;
    }
};
MaskTap g_mask;
void on_present(reshade::api::command_queue* queue, reshade::api::swapchain* chain, const reshade::api::rect*, const reshade::api::rect*, uint32_t, const reshade::api::rect*) {
    if (!g_producer->ready()) {  // (as addon.cpp: ReShade's native device, not the proxy the app has)
        CHECK(g_producer->attach(reinterpret_cast<ID3D12Device*>(queue->get_device()->get_native())));
        g_producer->set_swapchain(static_cast<HWND>(chain->get_hwnd()), W, H, DXGI_FORMAT_R8G8B8A8_UNORM, 0);
        viewmodel_cover12::set_device(reinterpret_cast<ID3D12Device*>(queue->get_device()->get_native()));
        g_producer->set_frame_tap(0, &g_mask);
    }
    auto* list = queue->get_immediate_command_list();
    const auto token = g_producer->begin_present(reinterpret_cast<ID3D12Resource*>(chain->get_current_back_buffer().handle), reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native()));
    queue->flush_immediate_command_list();
    g_producer->finish_present(reinterpret_cast<ID3D12CommandQueue*>(queue->get_native()), token);
    fp_probe::on_present(queue, false);
}
const char kShader[] = R"(
cbuffer C : register(b0) { float2 a, b, c; float d; float turn; float4 colour; };
cbuffer Big : register(b1) { float4 tint; };
float4 vs(uint i : SV_VertexID) : SV_Position { return float4(i == 0 ? a : i == 1 ? b : c, d, 1); }
struct O { float4 t[3] : SV_Target0; float2 motion : SV_Target3; float4 last : SV_Target4; };
O ps(float4 p : SV_Position) { O o; o.t[0] = colour * tint; o.t[1] = frac(p.xyxy * 0.37); o.t[2] = float4(0.5, 0.5, 0.5, colour.x < 0.2 ? 0x61 / 255.0 : 0x21 / 255.0); o.motion = float2(turn, 0); o.last = float4(0, 0, 0, 1); return o; }
float4 ps_picture(float4 p : SV_Position) : SV_Target { return colour; }
)";
struct Constants { float p[6], d, turn, colour[4]; };
}  // namespace

int wmain(int argc, wchar_t** argv) {
    const bool plain = argc > 1 && std::wstring(argv[1]) == L"plain";
    const UINT bound = plain ? 4 : N;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    CreateDirectoryW(L"FrameWarp", nullptr);
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"FwHarness";
    RegisterClassW(&wc);
    HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"FrameWarp probe harness", WS_POPUP, 0, 0, W, H, nullptr, nullptr, wc.hInstance, nullptr);
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    ComPtr<IDXGIFactory4> factory;
    CHECK(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))));
    ComPtr<ID3D12Device> device;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d; adapter->GetDesc1(&d);
        if (d.VendorId == 0x10DE) break;
        adapter.Reset();
    }
    if (!adapter || FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) { std::printf("SKIP: no NVIDIA adapter\n"); return 0; }
    if (!reshade::register_addon(GetModuleHandleW(nullptr))) { std::printf("SKIP: ReShade is not loaded in this process (its dxgi.dll beside the exe)\n"); return 0; }
    g_diag = true;
    Producer producer;
    g_producer = &producer;
    fp_probe::init(true, &producer);
    reshade::register_event<reshade::addon_event::present>(on_present);

    const D3D12_COMMAND_QUEUE_DESC qd{};
    ComPtr<ID3D12CommandQueue> queue;
    device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
    DXGI_SWAP_CHAIN_DESC1 sd{}; sd.Width = W; sd.Height = H; sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> chain1;
    CHECK(SUCCEEDED(factory->CreateSwapChainForHwnd(queue.Get(), window, &sd, nullptr, nullptr, &chain1)));
    ComPtr<IDXGISwapChain3> chain;
    chain1.As(&chain);

    ComPtr<ID3D12DescriptorHeap> rtvs, dsvs;
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, N + 2, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvs));
    hd = {D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&dsvs));
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    auto rtv = [&](UINT i) { auto h = rtvs->GetCPUDescriptorHandleForHeapStart(); h.ptr += SIZE_T(i) * step; return h; };
    const auto dsv = dsvs->GetCPUDescriptorHandleForHeapStart();
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC td{}; td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; td.Width = W; td.Height = H; td.DepthOrArraySize = 1; td.MipLevels = 1; td.SampleDesc.Count = 1;
    ComPtr<ID3D12Resource> targets[N], depth, depth_copy, back[2], args, constants;
    for (UINT i = 0; i < N; ++i) {
        td.Format = kFormats[i]; td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        CHECK(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&targets[i]))));
        device->CreateRenderTargetView(targets[i].Get(), nullptr, rtv(i));
    }
    for (UINT i = 0; i < 2; ++i) { chain->GetBuffer(i, IID_PPV_ARGS(&back[i])); device->CreateRenderTargetView(back[i].Get(), nullptr, rtv(N + i)); }
    td.Format = plain ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_R32G8X24_TYPELESS; td.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr, IID_PPV_ARGS(&depth));
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&depth_copy));
    D3D12_DEPTH_STENCIL_VIEW_DESC dv{}; dv.Format = plain ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_D32_FLOAT_S8X24_UINT; dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    device->CreateDepthStencilView(depth.Get(), &dv, dsv);
    D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = 65536; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&constants));
    ComPtr<ID3D12Resource> args_up;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&args_up));
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&args));
    float* tint = nullptr;
    constants->Map(0, nullptr, reinterpret_cast<void**>(&tint));
    for (int i = 0; i < 4; ++i) tint[i] = 1;
    D3D12_DRAW_ARGUMENTS* draw = nullptr;
    args_up->Map(0, nullptr, reinterpret_cast<void**>(&draw));
    *draw = {3, 1, 0, 0};

    ComPtr<ID3DBlob> vs, ps, pp, blob, errors;
    CHECK(SUCCEEDED(D3DCompile(kShader, sizeof(kShader) - 1, nullptr, nullptr, nullptr, "vs", "vs_5_1", 0, 0, &vs, &errors)));
    CHECK(SUCCEEDED(D3DCompile(kShader, sizeof(kShader) - 1, nullptr, nullptr, nullptr, "ps", "ps_5_1", 0, 0, &ps, &errors)));
    if (errors) std::printf("%s\n", static_cast<const char*>(errors->GetBufferPointer()));
    CHECK(SUCCEEDED(D3DCompile(kShader, sizeof(kShader) - 1, nullptr, nullptr, nullptr, "ps_picture", "ps_5_1", 0, 0, &pp, nullptr)));
    if (failures) return 1;
    D3D12_ROOT_PARAMETER rp[2]{};
    rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; rp[0].Constants = {0, 0, sizeof(Constants) / 4};
    rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; rp[1].Descriptor = {1, 0};
    const D3D12_ROOT_SIGNATURE_DESC rd{2, rp, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr);
    ComPtr<ID3D12RootSignature> root;
    device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root));
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = root.Get(); pd.VS = {vs->GetBufferPointer(), vs->GetBufferSize()}; pd.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    for (auto& t : pd.BlendState.RenderTarget) t.RenderTargetWriteMask = 15;
    pd.SampleMask = ~0u; pd.RasterizerState = {D3D12_FILL_MODE_SOLID, D3D12_CULL_MODE_NONE}; pd.RasterizerState.DepthClipEnable = TRUE;
    pd.DepthStencilState.DepthEnable = TRUE; pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL; pd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER;
    pd.DepthStencilState.StencilEnable = !plain; pd.DepthStencilState.StencilReadMask = pd.DepthStencilState.StencilWriteMask = 0xFF;
    pd.DepthStencilState.FrontFace = pd.DepthStencilState.BackFace = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_REPLACE, D3D12_COMPARISON_FUNC_ALWAYS};
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE; pd.NumRenderTargets = bound; pd.DSVFormat = dv.Format; pd.SampleDesc.Count = 1;
    for (UINT i = 0; i < bound; ++i) pd.RTVFormats[i] = kFormats[i];
    ComPtr<ID3D12PipelineState> gbuffer, picture;
    CHECK(SUCCEEDED(device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&gbuffer))));
    pd.PS = {pp->GetBufferPointer(), pp->GetBufferSize()}; pd.DepthStencilState = {}; pd.DSVFormat = DXGI_FORMAT_UNKNOWN; pd.NumRenderTargets = 1;
    for (UINT i = 1; i < N; ++i) pd.RTVFormats[i] = DXGI_FORMAT_UNKNOWN;
    pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    CHECK(SUCCEEDED(device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&picture))));
    const D3D12_INDIRECT_ARGUMENT_DESC ia{D3D12_INDIRECT_ARGUMENT_TYPE_DRAW, {}};
    const D3D12_COMMAND_SIGNATURE_DESC cs{sizeof(D3D12_DRAW_ARGUMENTS), 1, &ia, 0};
    ComPtr<ID3D12CommandSignature> indirect;
    CHECK(SUCCEEDED(device->CreateCommandSignature(&cs, nullptr, IID_PPV_ARGS(&indirect))));
    if (failures) return 1;

    ComPtr<ID3D12CommandAllocator> alloc[2];
    for (auto& a : alloc) device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a));
    ComPtr<ID3D12GraphicsCommandList> list;
    device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc[0].Get(), nullptr, IID_PPV_ARGS(&list));
    list->Close();
    ComPtr<ID3D12Fence> fence;
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    const HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    auto barrier = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
        D3D12_RESOURCE_BARRIER x{}; x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
        list->ResourceBarrier(1, &x);
    };
    const D3D12_VIEWPORT vp{0, 0, float(W), float(H), 0, 1};
    const D3D12_RECT all{0, 0, LONG(W), LONG(H)};
    const float turn = 14.0f / W;  // (a frame's turn, in the picture's width)
    std::uint64_t id = 1000;
    for (int shot = 0; shot < 4; ++shot) {
        g_mask.stencil = !plain && (shot & 1) != 0;
        for (int f = 0; f < 24; ++f) {
            const std::uint64_t number = ++id;
            const float jx = (number % 2 ? 0.35f : -0.3f), jy = (number % 3 ? -0.25f : 0.4f);
            auto& a = alloc[number % 2];
            a->Reset();
            list->Reset(a.Get(), nullptr);
            auto triangle = [&](float x0, float y0, float x1, float y1, float x2, float y2, float z, bool jitter, float moved, float grey) {
                const float ox = jitter ? jx * 2 / W : 0, oy = jitter ? -jy * 2 / H : 0;
                const Constants c{{x0 + ox, y0 + oy, x1 + ox, y1 + oy, x2 + ox, y2 + oy}, 0.01f / z, moved, {grey, grey, grey, 1}};
                list->SetGraphicsRoot32BitConstants(0, sizeof(c) / 4, &c, 0);
            };
            barrier(args.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            list->CopyBufferRegion(args.Get(), 0, args_up.Get(), 0, 256);
            barrier(args.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
            const auto first = rtv(0);
            list->OMSetRenderTargets(bound, &first, TRUE, &dsv);
            const float black[4] = {};
            for (UINT i = 0; i < N; ++i) list->ClearRenderTargetView(rtv(i), black, 0, nullptr);
            list->ClearDepthStencilView(dsv, plain ? D3D12_CLEAR_FLAG_DEPTH : D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 0, 0, 0, nullptr);
            list->RSSetViewports(1, &vp); list->RSSetScissorRects(1, &all);
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            list->SetGraphicsRootSignature(root.Get());
            list->SetGraphicsRootConstantBufferView(1, constants->GetGPUVirtualAddress());
            list->SetPipelineState(gbuffer.Get());
            list->OMSetStencilRef(1);
            triangle(-1, -1, -1, 3, 3, -1, 6, true, turn, 0.6f);
            list->DrawInstanced(3, 1, 0, 0);
            triangle(-0.9f, -0.2f, -0.6f, 0.4f, -0.5f, -0.3f, 0.8f, true, turn, 0.7f);  // (near scenery)
            list->DrawInstanced(3, 1, 0, 0);
            if (shot != 2) {
                list->OMSetStencilRef(0x21);
                triangle(0.1f, -1, 0.35f, 0.1f, 0.95f, -1, shot == 3 ? 2.2f : 0.3f, true, 0, 0.1f);
                list->ExecuteIndirect(indirect.Get(), 1, args.Get(), 0, nullptr, 0);
            }
            for (auto& t : targets) barrier(t.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            barrier(depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_SOURCE);
            list->CopyResource(depth_copy.Get(), depth.Get());
            barrier(depth.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
            // The camera, and with it the frame's number, only now: the pass above was recorded under the number before.
            if (!plain) g_current = number;
            Camera cam{};
            cam.view_to_clip[0] = 1; cam.view_to_clip[5] = 16.0f / 9; cam.view_to_clip[11] = -1; cam.view_to_clip[14] = 0.01f;
            for (int i = 0; i < 4; ++i) cam.clip_to_prev_clip[i * 5] = 1;
            if (!plain) cam.clip_to_prev_clip[12] = 2 * turn;
            cam.estimated = plain;
            cam.mvec_scale[0] = cam.mvec_scale[1] = 1; cam.jitter[0] = -jx; cam.jitter[1] = -jy; cam.valid = 1; cam.depth_inverted = 1;
            producer.on_constants(number, cam);
            producer.on_tag(number, kDepth, depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, 0, 0, W, H, list.Get());
            producer.on_tag(number, kMotion, targets[3].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, 0, 0, W, H, list.Get());
            const UINT b = chain->GetCurrentBackBufferIndex();
            barrier(back[b].Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
            const auto out = rtv(N + b);
            const float grey[4] = {0.6f, 0.6f, 0.6f, 1};
            list->OMSetRenderTargets(1, &out, FALSE, nullptr);
            list->ClearRenderTargetView(out, grey, 0, nullptr);
            list->SetPipelineState(picture.Get());
            if (shot != 2) { triangle(0.1f, -1, 0.35f, 0.1f, 0.95f, -1, 1, false, 0, 0.1f); list->DrawInstanced(3, 1, 0, 0); }
            barrier(back[b].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
            for (auto& t : targets) barrier(t.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
            barrier(args.Get(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_COMMON);
            CHECK(SUCCEEDED(list->Close()));
            ID3D12CommandList* lists[] = {list.Get()};
            queue->ExecuteCommandLists(1, lists);
            if (f == 4) fp_probe::press();
            CHECK(SUCCEEDED(chain->Present(0, 0)));
            queue->Signal(fence.Get(), number);
            fence->SetEventOnCompletion(number, done);
            CHECK(WaitForSingleObject(done, 10000) == WAIT_OBJECT_0);
        }
        // (the file is written on a thread of its own)
        const std::wstring file = L"FrameWarp\\captures\\fp_probe_" + std::to_wstring(shot + 1) + L".fwp";
        for (int i = 0; i < 100 && GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES; ++i) Sleep(50);
        CHECK(GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES);
        Sleep(300);
    }
    ComPtr<ID3D12InfoQueue> info;
    device.As(&info);
    for (UINT64 i = 0; info && i < info->GetNumStoredMessages(); ++i) {
        SIZE_T n = 0;
        info->GetMessage(i, nullptr, &n);
        std::string mem(n, 0);
        auto* m = reinterpret_cast<D3D12_MESSAGE*>(mem.data());
        info->GetMessage(i, m, &n);
        if (m->Severity <= D3D12_MESSAGE_SEVERITY_ERROR && ++failures <= 8) std::printf("Direct3D: %s\n", m->pDescription);
    }
    std::printf("mask: %u coverages, hands seen in %u measurements by depth and %u by stencil, %u refused (%s)\n", g_mask.covered, g_mask.marked[0], g_mask.marked[1], g_mask.wrong,
                viewmodel_cover12::stats().reason);
    CHECK(g_mask.covered > 80 && g_mask.marked[0] && (plain || g_mask.marked[1]) && g_mask.wrong < 4);
    std::printf("debug layer %s\n", info ? "on" : "off");
    fp_probe::shutdown();
    reshade::unregister_event<reshade::addon_event::present>(on_present);
    std::printf(failures ? "%d failure(s)\n" : "probe harness: all passed\n", failures);
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), failures ? 1 : 0);  // (nothing of this scratch process is worth unwinding under ReShade)
}
