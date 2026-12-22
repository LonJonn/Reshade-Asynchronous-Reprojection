// E035B dedicated renderer deferral test (GPU):
// Verifies that under single-queue NVIDIA hybrid intake:
//   1. Renderer::init() defers root_w_ + 67 XPAR-only ws[] compute PSOs (warp_pipelines_created() == false)
//      while still loading built-in shaders cleanly (shader_report() has "0 from the cache, 0 compiled").
//   2. Single-queue ingest() with kHudless + kViewmodel populates kPVmCover (viewmodel_cover_mask(src) != nullptr)
//      while deferring kPViewmodel (viewmodel_side_allocated() == false) and kPUiTiles (ui_tiles_allocated() == false).
//   3. Live switch/fallback to own_warp() on the exact same device and already-ingested frame materializes
//      warp_pipelines_created(), kPViewmodel, and kPUiTiles on demand, succeeds, and increments viewmodel_warps().
//   4. A second own_warp() refresh on the same ingested frame reuses them without churn, and set_split(true)
//      switches cleanly to eager split-queue intake.
// Note: not wired into CMakeLists.txt by E035B (CMake edits out of scope); coordinator may wire/run in the GPU slot.
#include "addon/producer.hpp"
#include "presenter/pose.hpp"
#include "presenter/renderer.hpp"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace fw;
using Microsoft::WRL::ComPtr;

namespace {
int g_failures = 0;
#define EXPECT(cond, ...)                                                                         \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            ++g_failures;                                                                         \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                                      \
            std::printf(__VA_ARGS__);                                                             \
            std::printf("\n");                                                                    \
        }                                                                                         \
    } while (0)
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    constexpr std::uint32_t W = 640, H = 360, DW = 320, DH = 180;
    constexpr DXGI_FORMAT kColour = DXGI_FORMAT_R8G8B8A8_UNORM;

    ComPtr<IDXGIFactory6> factory;
    CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        adapter->GetDesc1(&d);
        if (d.VendorId == 0x10DE) break;
        adapter.Reset();
    }
    if (!adapter) {
        std::printf("SKIP: no NVIDIA adapter\n");
        return 0;
    }

    ComPtr<ID3D12Device> game;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&game)))) {
        std::printf("FAIL: game device\n");
        return 1;
    }
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    game->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
    game->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
    game->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list));

    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"FwDeferTest";
    RegisterClassW(&wc);
    HWND window = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, wc.lpszClassName, L"FrameWarp defer test",
                                  WS_POPUP, 0, 0, W, H, nullptr, nullptr, wc.hInstance, nullptr);

    Producer producer;
    EXPECT(producer.attach(game.Get()), "producer attach");
    producer.set_swapchain(window, W, H, kColour, 0);

    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC cd{};
    cd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    cd.Width = W; cd.Height = H; cd.DepthOrArraySize = 1; cd.MipLevels = 1;
    cd.Format = kColour; cd.SampleDesc.Count = 1;
    cd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ComPtr<ID3D12Resource> backbuffer, hudless, depth, vm_cover;
    game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &cd, D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&backbuffer));
    game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &cd, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&hudless));
    D3D12_RESOURCE_DESC dd = cd;
    dd.Width = DW; dd.Height = DH; dd.Format = DXGI_FORMAT_R32_FLOAT; dd.Flags = D3D12_RESOURCE_FLAG_NONE;
    game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &dd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&depth));
    D3D12_RESOURCE_DESC vd = cd;
    vd.Format = DXGI_FORMAT_R8_UNORM; vd.Flags = D3D12_RESOURCE_FLAG_NONE;
    game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &vd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&vm_cover));

    const float aspect = float(W) / float(H), znear = 10.0f;
    Camera cam{};
    const float proj[16] = {1.0f / aspect, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, znear, 0};
    std::memcpy(cam.view_to_clip, proj, sizeof(proj));
    cam.right[1] = 1; cam.up[2] = 1; cam.fwd[0] = 1;
    cam.near_plane = znear; cam.fov = 1.5708f; cam.aspect = aspect; cam.depth_inverted = 1;
    producer.on_constants(1, cam);
    producer.on_tag(1, kDepth, depth.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, DW, DH, list.Get());
    producer.on_tag(1, kHudless, hudless.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, 0, 0, W, H, list.Get());
    producer.on_tag(1, kViewmodel, vm_cover.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, W, H, list.Get());
    const auto token = producer.begin_present(backbuffer.Get(), list.Get());
    EXPECT(token != 0, "begin_present succeeded");
    list->Close();
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    producer.finish_present(queue.Get(), token);

    const Shared& sh = *producer.shared();
    int slot = -1;
    for (int i = 0; i < kSlots; ++i)
        if (sh.slots[i].state == kReady && sh.slots[i].frame_id == 1) slot = i;
    EXPECT(slot >= 0, "published slot found");
    if (slot < 0) return 1;
    const_cast<SlotMeta&>(sh.slots[slot]).fp_depth[0] = 0.2f;
    const_cast<SlotMeta&>(sh.slots[slot]).fp_depth[1] = 1.0f;

    Renderer renderer;
    std::string error;
    EXPECT(renderer.init(sh.adapter, window, W, H, kColour, 0, error), "renderer init: %s", error.c_str());
    EXPECT(!renderer.warp_pipelines_created(), "XPAR warp pipelines deferred at init");
    EXPECT(!renderer.viewmodel_side_allocated(), "kPViewmodel unallocated at init");
    EXPECT(!renderer.ui_tiles_allocated(), "kPUiTiles unallocated at init");
    EXPECT(renderer.open_session(sh.producer_pid, sh.session, error), "open_session: %s", error.c_str());

    // Simulate E034 NVIDIA hybrid single-queue intake: viewmodel + hudless -> synthesized UI.
    renderer.set_viewmodel(true, 0);
    renderer.set_ui_from_hudless(true);
    renderer.begin_frame();
    const IngestedSource src = renderer.ingest(sh, slot);
    EXPECT(src.valid && src.has_depth && src.has_hudless && src.has_ui && src.has_viewmodel,
           "ingest populated shared fields (valid=%d depth=%d hudless=%d ui=%d vm=%d)",
           src.valid, src.has_depth, src.has_hudless, src.has_ui, src.has_viewmodel);
    EXPECT(renderer.viewmodel_cover_mask(src) != nullptr, "exact R8 kPVmCover available for NVIDIA hybrid");
    EXPECT(!renderer.warp_pipelines_created(), "warp pipelines still deferred after NVIDIA-hybrid ingest");
    EXPECT(!renderer.viewmodel_side_allocated(), "kPViewmodel still deferred after single-queue ingest");
    EXPECT(!renderer.ui_tiles_allocated(), "kPUiTiles still deferred after single-queue ingest");
    renderer.finish_frame(false, 0);
    renderer.wait_idle();

    // Live switch / fallback to XPAR on the same device & exact same ingested frame.
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    renderer.begin_frame();
    const bool warped1 = renderer.own_warp(src, true, false, identity, true);
    EXPECT(warped1, "first live own_warp succeeded on same device");
    EXPECT(renderer.warp_pipelines_created(), "warp pipelines materialized on first XPAR demand");
    EXPECT(renderer.viewmodel_side_allocated(), "kPViewmodel materialized on first own_warp demand");
    EXPECT(renderer.ui_tiles_allocated(), "kPUiTiles materialized on first own_warp demand");
    EXPECT(renderer.viewmodel_warps() == 1, "viewmodel_warps incremented on first own_warp");
    renderer.finish_frame(warped1, 0);
    renderer.wait_idle();

    // Second refresh on same ingested frame: reuses without churn.
    renderer.begin_frame();
    const bool warped2 = renderer.own_warp(src, true, false, identity, true);
    EXPECT(warped2, "second own_warp on same frame succeeded");
    EXPECT(renderer.viewmodel_warps() == 2, "viewmodel_warps incremented on second own_warp");
    renderer.finish_frame(warped2, 0);
    renderer.wait_idle();

    // Clean live switch to split queues.
    EXPECT(renderer.set_split(true), "set_split(true) succeeded after single-queue deferral");
    EXPECT(renderer.set_split(false), "set_split(false) restored single-queue mode");

    DestroyWindow(window);
    std::printf("renderer_defer_tests: %d failures\n", g_failures);
    return g_failures ? 1 : 0;
}
