// E035B dedicated renderer deferral test (GPU):
// Verifies game-agnostic and adapter-optional XPAR texture/dispatch deferral invariants:
//   1. Renderer::init() loads built-in shaders cleanly and leaves kPViewmodel and kPUiTiles unallocated.
//   2. Missing-adapter / no-coverage frame (game-agnostic): no kViewmodel, kPVmCover not returned, kPViewmodel stays
//      unallocated, own_warp succeeds cleanly with viewmodel_warps() == 0.
//   3. Single-queue NVIDIA-hybrid intake with kHudless + kViewmodel: kPVmCover available via viewmodel_cover_mask(),
//      while kPViewmodel and kPUiTiles stay deferred until own_warp() demand.
//   4. Live switch/fallback to own_warp() on same device & frame: materializes kPViewmodel and kPUiTiles on demand
//      without hitching (PSOs kept eager at init); second refresh reuses cleanly.
//   5. Viewmodel loss and recovery: frame without kViewmodel never binds stale kPViewmodel (viewmodel_warps unchanged);
//      subsequent frame with kViewmodel recovers cleanly and rebuilds kPViewmodel.
//   6. Switching to split queues (set_split(true)) BEFORE any own_warp() on a fresh Renderer, split-queue eager intake,
//      and set_split(false) preserving already-built valid shown resources into single-queue own_warp().
#include "addon/producer.hpp"
#include "presenter/pose.hpp"
#include "presenter/renderer.hpp"
#include <chrono>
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
    list->Close();

    ComPtr<ID3D12Fence> gfence;
    game->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gfence));
    HANDLE gevent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::uint64_t gval = 0;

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

    const Shared& sh = *producer.shared();
    std::uint64_t next_frame = 1;
    auto publish = [&](bool with_hudless, bool with_vm) -> int {
        // Free all slots so Producer always has room.
        for (int i = 0; i < kSlots; ++i)
            const_cast<Shared&>(sh).slots[i].state = kFree;
        const std::uint64_t fid = next_frame++;
        alloc->Reset();
        list->Reset(alloc.Get(), nullptr);
        producer.on_constants(fid, cam);
        producer.on_tag(fid, kDepth, depth.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, DW, DH, list.Get());
        if (with_hudless) producer.on_tag(fid, kHudless, hudless.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, 0, 0, W, H, list.Get());
        if (with_vm) producer.on_tag(fid, kViewmodel, vm_cover.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, W, H, list.Get());
        const auto token = producer.begin_present(backbuffer.Get(), list.Get());
        EXPECT(token != 0, "begin_present succeeded (frame %llu)", static_cast<unsigned long long>(fid));
        list->Close();
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        producer.finish_present(queue.Get(), token);
        queue->Signal(gfence.Get(), ++gval);
        if (gfence->GetCompletedValue() < gval) {
            gfence->SetEventOnCompletion(gval, gevent);
            WaitForSingleObject(gevent, 5000);
        }
        int slot = -1;
        for (int i = 0; i < kSlots; ++i)
            if (sh.slots[i].state == kReady && sh.slots[i].frame_id == fid) slot = i;
        EXPECT(slot >= 0, "published slot found (frame %llu)", static_cast<unsigned long long>(fid));
        if (slot >= 0 && with_vm) {
            const_cast<SlotMeta&>(sh.slots[slot]).fp_depth[0] = 0.2f;
            const_cast<SlotMeta&>(sh.slots[slot]).fp_depth[1] = 1.0f;
        }
        return slot;
    };

    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

    // === Case A: Missing-adapter / no-coverage frame, then coverage, live switch, loss & recovery ===
    {
        Renderer renderer;
        std::string error;
        EXPECT(renderer.init(sh.adapter, window, W, H, kColour, 0, error), "renderer init A: %s", error.c_str());
        std::printf("shader_report: %s\n", renderer.shader_report().c_str());
        EXPECT(renderer.shader_report().find(" 0 from the cache, 0 compiled") != std::string::npos, "all shaders built in");
        EXPECT(!renderer.viewmodel_side_allocated(), "kPViewmodel unallocated at init");
        EXPECT(!renderer.ui_tiles_allocated(), "kPUiTiles unallocated at init");
        EXPECT(renderer.open_session(sh.producer_pid, sh.session, error), "open_session A: %s", error.c_str());

        renderer.set_viewmodel(true, 0);
        renderer.set_ui_from_hudless(true);

        // 1. Game-agnostic / missing-adapter frame (no kViewmodel, no kHudless).
        const int slot_plain = publish(false, false);
        if (slot_plain >= 0) {
            renderer.begin_frame();
            const IngestedSource src0 = renderer.ingest(sh, slot_plain);
            EXPECT(src0.valid && src0.has_depth && !src0.has_viewmodel && !src0.has_ui,
                   "plain frame ingest (valid=%d depth=%d vm=%d ui=%d)", src0.valid, src0.has_depth, src0.has_viewmodel, src0.has_ui);
            EXPECT(renderer.viewmodel_cover_mask(src0) == nullptr, "no coverage mask when adapter absent");
            EXPECT(!renderer.viewmodel_side_allocated(), "kPViewmodel unallocated without coverage");
            EXPECT(!renderer.ui_tiles_allocated(), "kPUiTiles unallocated without UI");
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
        }

        // 2. Single-queue NVIDIA-hybrid intake with kHudless + kViewmodel.
        const int slot_vm1 = publish(true, true);
        IngestedSource src1{};
        if (slot_vm1 >= 0) {
            renderer.begin_frame();
            src1 = renderer.ingest(sh, slot_vm1);
            EXPECT(src1.valid && src1.has_depth && src1.has_hudless && src1.has_ui && src1.has_viewmodel,
                   "hybrid ingest (valid=%d depth=%d hudless=%d ui=%d vm=%d)",
                   src1.valid, src1.has_depth, src1.has_hudless, src1.has_ui, src1.has_viewmodel);
            EXPECT(renderer.viewmodel_cover_mask(src1) != nullptr, "exact R8 kPVmCover available for NVIDIA hybrid");
            EXPECT(!renderer.viewmodel_side_allocated(), "kPViewmodel still deferred after single-queue ingest");
            EXPECT(!renderer.ui_tiles_allocated(), "kPUiTiles still deferred after single-queue ingest");
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
        }

        // 3. Live switch / fallback to own_warp() on same device & same frame (measure PSO materialization CPU time).
        renderer.begin_frame();
        const auto t0 = std::chrono::steady_clock::now();
        const bool warped1 = renderer.own_warp(src1, true, false, identity, true);
        const double ms_first = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        EXPECT(warped1, "first live own_warp succeeded on same device");
        EXPECT(renderer.viewmodel_side_allocated(), "kPViewmodel materialized on first own_warp demand");
        EXPECT(renderer.ui_tiles_allocated(), "kPUiTiles materialized on first own_warp demand");
        EXPECT(renderer.viewmodel_warps() == 1, "viewmodel_warps == 1 after first own_warp (%u)", renderer.viewmodel_warps());
        renderer.finish_frame(warped1, 0);
        renderer.wait_idle();

        // 4. Second refresh on same ingested frame: reuses without churn.
        renderer.begin_frame();
        const auto t1 = std::chrono::steady_clock::now();
        const bool warped2 = renderer.own_warp(src1, true, false, identity, true);
        const double ms_second = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
        std::printf("own_warp CPU record time: first (with lazy vm/ui-tiles) %.2f ms, second (warm reuse) %.2f ms\n",
                    ms_first, ms_second);
        EXPECT(warped2, "second own_warp on same frame succeeded");
        EXPECT(renderer.viewmodel_warps() == 2, "viewmodel_warps == 2 after second own_warp (%u)", renderer.viewmodel_warps());
        renderer.finish_frame(warped2, 0);
        renderer.wait_idle();

        // 5. Viewmodel loss (e.g. holstered weapon / menu): must NOT bind stale kPViewmodel.
        const int slot_loss = publish(true, false);
        if (slot_loss >= 0) {
            renderer.begin_frame();
            const IngestedSource src_loss = renderer.ingest(sh, slot_loss);
            EXPECT(src_loss.valid && !src_loss.has_viewmodel, "loss frame has_viewmodel == false");
            EXPECT(renderer.viewmodel_cover_mask(src_loss) == nullptr, "viewmodel_cover_mask null on loss");
            const bool w_loss = renderer.own_warp(src_loss, true, false, identity, true);
            EXPECT(w_loss, "own_warp succeeded on viewmodel loss");
            EXPECT(renderer.viewmodel_warps() == 2, "viewmodel_warps unchanged on loss (%u)", renderer.viewmodel_warps());
            renderer.finish_frame(w_loss, 0);
            renderer.wait_idle();
        }

        // 6. Viewmodel recovery: rebuilds kPViewmodel for new frame and increments viewmodel_warps.
        const int slot_rec = publish(true, true);
        if (slot_rec >= 0) {
            renderer.begin_frame();
            const IngestedSource src_rec = renderer.ingest(sh, slot_rec);
            EXPECT(src_rec.valid && src_rec.has_viewmodel, "recovery frame has_viewmodel == true");
            EXPECT(renderer.viewmodel_cover_mask(src_rec) != nullptr, "viewmodel_cover_mask restored on recovery");
            const bool w_rec = renderer.own_warp(src_rec, true, false, identity, true);
            EXPECT(w_rec, "own_warp succeeded on viewmodel recovery");
            EXPECT(renderer.viewmodel_warps() == 3, "viewmodel_warps incremented on recovery (%u)", renderer.viewmodel_warps());
            renderer.finish_frame(w_rec, 0);
            renderer.wait_idle();
        }
    }

    // === Case B: Fresh Renderer switches to split BEFORE any own_warp(), then split -> single preserves shown ===
    {
        Renderer renderer;
        std::string error;
        EXPECT(renderer.init(sh.adapter, window, W, H, kColour, 0, error), "renderer init B: %s", error.c_str());
        EXPECT(renderer.open_session(sh.producer_pid, sh.session, error), "open_session B: %s", error.c_str());
        renderer.set_viewmodel(true, 0);
        renderer.set_ui_from_hudless(true);

        // Single-queue ingest (deferred), then switch to split BEFORE any own_warp().
        const int slot_b1 = publish(true, true);
        IngestedSource src_b1{};
        if (slot_b1 >= 0) {
            renderer.begin_frame();
            src_b1 = renderer.ingest(sh, slot_b1);
            EXPECT(src_b1.valid && src_b1.has_viewmodel && src_b1.has_ui, "B: initial single-queue ingest valid");
            EXPECT(!renderer.viewmodel_side_allocated() && !renderer.ui_tiles_allocated(),
                   "B: deferred before set_split(true)");
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
        }

        EXPECT(renderer.set_split(true), "B: set_split(true) before any own_warp");
        // Transition frame in split mode: own_warp runs cleanly (no stale textures).
        renderer.begin_frame();
        const bool w_b1 = renderer.own_warp(src_b1, true, false, identity, true);
        EXPECT(w_b1, "B: own_warp after single->split transition succeeded");
        EXPECT(renderer.viewmodel_warps() == 0, "B: unbuilt deferred kPViewmodel not spuriously bound (%u)", renderer.viewmodel_warps());
        renderer.finish_frame(w_b1, 0);
        renderer.wait_idle();

        // Split-queue intake builds kPViewmodel and kPUiTiles eagerly, then show_intake() swaps them into front_.
        const int slot_b2 = publish(true, true);
        IngestedSource src_b2{};
        if (slot_b2 >= 0) {
            renderer.begin_intake();
            src_b2 = renderer.ingest(sh, slot_b2);
            EXPECT(src_b2.valid && src_b2.has_viewmodel && src_b2.has_ui, "B: split-queue ingest valid");
            EXPECT(renderer.viewmodel_side_allocated() && renderer.ui_tiles_allocated(),
                   "B: split-queue ingest built kPViewmodel and kPUiTiles eagerly");
            renderer.submit_work();
            renderer.mark_intake_complete();
            renderer.wait_idle();
            EXPECT(renderer.show_intake(), "B: show_intake promoted split-queue set");
        }

        // Switch split -> single: must preserve already-built valid shown kPViewmodel and kPUiTiles!
        EXPECT(renderer.set_split(false), "B: set_split(false) succeeded");
        renderer.begin_frame();
        const bool w_b2 = renderer.own_warp(src_b2, true, false, identity, true);
        EXPECT(w_b2, "B: single-queue own_warp after split->single succeeded");
        EXPECT(renderer.viewmodel_warps() == 1, "B: preserved valid shown kPViewmodel across split->single (%u)",
               renderer.viewmodel_warps());
        renderer.finish_frame(w_b2, 0);
        renderer.wait_idle();
    }

    if (gevent) CloseHandle(gevent);
    DestroyWindow(window);
    std::printf("renderer_defer_tests: %d failures\n", g_failures);
    return g_failures ? 1 : 0;
}
