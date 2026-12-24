// Renderer capability loss/recovery and history rotation (GPU):
//   A. No adapter (no coverage, no HUD-less picture), then a frame with both, the coverage lost and back: viewmodel_cover_mask
//      is there exactly for the frames that have it.
//   B. Exact coverage remains available on consecutive frames.
//   F. E064: the scenery behind the hands with the game's own HUD layer.
//   C. E036A: the previous colour rotated instead of copied, checked by its pixels.
#include "addon/producer.hpp"
#include "presenter/pose.hpp"
#include "presenter/renderer.hpp"
#include <functional>
#include <chrono>
#include <cmath>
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

float half_to_float(std::uint16_t h) {
    const std::uint32_t sign = (std::uint32_t(h & 0x8000u)) << 16;
    const std::uint32_t exp = (h >> 10) & 0x1Fu;
    const std::uint32_t mant = h & 0x03FFu;
    std::uint32_t bits = 0;
    if (exp == 0) {
        if (mant == 0) bits = sign;
        else {
            float f = std::ldexp(float(mant), -24);
            return sign ? -f : f;
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

bool pixel_matches_at(const std::vector<std::uint16_t>& pixels, std::uint32_t w, std::uint32_t h,
                      std::uint32_t x, std::uint32_t y, float r, float g, float b, float tol = 0.02f) {
    if (pixels.size() < std::size_t(w) * h * 4 || x >= w || y >= h) return false;
    const std::size_t idx = (std::size_t(y) * w + x) * 4;
    const float pr = half_to_float(pixels[idx + 0]);
    const float pg = half_to_float(pixels[idx + 1]);
    const float pb = half_to_float(pixels[idx + 2]);
    return std::fabs(pr - r) <= tol && std::fabs(pg - g) <= tol && std::fabs(pb - b) <= tol;
}

bool pixel_matches(const std::vector<std::uint16_t>& pixels, std::uint32_t w, std::uint32_t h,
                   float r, float g, float b, float tol = 0.02f) {
    return pixel_matches_at(pixels, w, h, w / 2, h / 2, r, g, b, tol);
}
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
    auto publish = [&](bool with_hudless, bool with_vm, ID3D12Resource* game_ui = nullptr) -> int {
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
        if (game_ui) producer.on_tag(fid, kUi, game_ui, D3D12_RESOURCE_STATE_COMMON, 0, 0, W, H, list.Get());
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
        EXPECT(renderer.open_session(sh.producer_pid, sh.session, error), "open_session A: %s", error.c_str());

        renderer.set_viewmodel(true);
        renderer.set_ui_from_hudless(true);

        // 1. Game-agnostic / missing-adapter frame (no kViewmodel, no kHudless).
        const int slot_plain = publish(false, false);
        if (slot_plain >= 0) {
            renderer.begin_frame();
            const IngestedSource src0 = renderer.ingest(sh, slot_plain);
            EXPECT(src0.valid && src0.has_depth && !src0.has_viewmodel && !src0.has_ui,
                   "plain frame ingest (valid=%d depth=%d vm=%d ui=%d)", src0.valid, src0.has_depth, src0.has_viewmodel, src0.has_ui);
            EXPECT(renderer.viewmodel_cover_mask(src0) == nullptr, "no coverage mask when adapter absent");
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
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
        }

        // 3. Viewmodel loss (e.g. holstered weapon / menu): no stale coverage.
        const int slot_loss = publish(true, false);
        if (slot_loss >= 0) {
            renderer.begin_frame();
            const IngestedSource src_loss = renderer.ingest(sh, slot_loss);
            EXPECT(src_loss.valid && !src_loss.has_viewmodel, "loss frame has_viewmodel == false");
            EXPECT(renderer.viewmodel_cover_mask(src_loss) == nullptr, "viewmodel_cover_mask null on loss");
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
        }

        // 4. Viewmodel recovery: the coverage is back with the next frame that has it.
        const int slot_rec = publish(true, true);
        if (slot_rec >= 0) {
            renderer.begin_frame();
            const IngestedSource src_rec = renderer.ingest(sh, slot_rec);
            EXPECT(src_rec.valid && src_rec.has_viewmodel, "recovery frame has_viewmodel == true");
            EXPECT(renderer.viewmodel_cover_mask(src_rec) != nullptr, "viewmodel_cover_mask restored on recovery");
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
        }
    }

    // Case B: exact coverage remains available on consecutive frames.
    {
        Renderer renderer;
        std::string error;
        EXPECT(renderer.init(sh.adapter, window, W, H, kColour, 0, error), "renderer init B: %s", error.c_str());
        EXPECT(renderer.open_session(sh.producer_pid, sh.session, error), "open_session B: %s", error.c_str());
        renderer.set_viewmodel(true);
        renderer.set_ui_from_hudless(true);

        const int slot_b1 = publish(true, true);
        IngestedSource src_b1{};
        if (slot_b1 >= 0) {
            renderer.begin_frame();
            src_b1 = renderer.ingest(sh, slot_b1);
            EXPECT(src_b1.valid && src_b1.has_viewmodel && src_b1.has_ui, "B: initial single-queue ingest valid");
            EXPECT(renderer.viewmodel_cover_mask(src_b1) != nullptr, "B: coverage on one queue");
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
        }

        const int slot_b3 = publish(true, true);
        if (slot_b3 >= 0) {
            renderer.begin_frame();
            const IngestedSource src_b3 = renderer.ingest(sh, slot_b3);
            EXPECT(src_b3.valid && src_b3.has_viewmodel && src_b3.has_ui, "B: single-queue ingest on next frame valid");
            EXPECT(renderer.viewmodel_cover_mask(src_b3) != nullptr, "B: coverage on next frame");
            renderer.finish_frame(false, 0);
        }
        EXPECT(renderer.device_removed_reason() == S_OK, "B: device survived both frames");
        renderer.wait_idle();
    }

    // === Case C: E036A single-queue previous-colour history rotation & pixel verification ===
    {
        D3D12_DESCRIPTOR_HEAP_DESC rhd{};
        rhd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rhd.NumDescriptors = 4;
        ComPtr<ID3D12DescriptorHeap> rtv_heap;
        EXPECT(SUCCEEDED(game->CreateDescriptorHeap(&rhd, IID_PPV_ARGS(&rtv_heap))), "C: rtv heap");
        const UINT rtv_inc = game->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        auto rtv_at = [&](UINT i) {
            D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap->GetCPUDescriptorHandleForHeapStart();
            h.ptr += SIZE_T(i) * rtv_inc;
            return h;
        };

        constexpr std::uint32_t W2 = 800, H2 = 450, DW2 = 400, DH2 = 225;
        D3D12_RESOURCE_DESC cd2 = cd;
        cd2.Width = W2; cd2.Height = H2;
        ComPtr<ID3D12Resource> backbuffer2, hudless2, depth2;
        game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &cd2, D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&backbuffer2));
        game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &cd2, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&hudless2));
        D3D12_RESOURCE_DESC dd2 = dd;
        dd2.Width = DW2; dd2.Height = DH2;
        game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &dd2, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&depth2));

        game->CreateRenderTargetView(backbuffer.Get(), nullptr, rtv_at(0));
        game->CreateRenderTargetView(hudless.Get(), nullptr, rtv_at(1));
        game->CreateRenderTargetView(backbuffer2.Get(), nullptr, rtv_at(2));
        game->CreateRenderTargetView(hudless2.Get(), nullptr, rtv_at(3));

        auto publish_colored = [&](bool resized, bool with_hudless, bool estimated_cam,
                                   const float bb_rgba[4], const float hl_rgba[4]) -> int {
            for (int i = 0; i < kSlots; ++i)
                const_cast<Shared&>(sh).slots[i].state = kFree;
            const std::uint32_t cw = resized ? W2 : W, ch = resized ? H2 : H;
            const std::uint32_t cdw = resized ? DW2 : DW, cdh = resized ? DH2 : DH;
            ID3D12Resource* bb_res = resized ? backbuffer2.Get() : backbuffer.Get();
            ID3D12Resource* hl_res = resized ? hudless2.Get() : hudless.Get();
            ID3D12Resource* dp_res = resized ? depth2.Get() : depth.Get();
            const UINT bb_rtv = resized ? 2u : 0u;
            const UINT hl_rtv = resized ? 3u : 1u;
            const std::uint64_t fid = next_frame++;
            alloc->Reset();
            list->Reset(alloc.Get(), nullptr);

            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = bb_res;
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            list->ResourceBarrier(1, &b);
            if (with_hudless) {
                // Realistic HUDless frame: scene matches hudless across the frame, with a small HUD rect on backbuffer.
                const D3D12_RECT hud_rect{0, 0, 64, 32};
                list->ClearRenderTargetView(rtv_at(bb_rtv), hl_rgba, 0, nullptr);
                list->ClearRenderTargetView(rtv_at(bb_rtv), bb_rgba, 1, &hud_rect);
                list->ClearRenderTargetView(rtv_at(hl_rtv), hl_rgba, 0, nullptr);
            } else {
                list->ClearRenderTargetView(rtv_at(bb_rtv), bb_rgba, 0, nullptr);
            }
            std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
            list->ResourceBarrier(1, &b);

            Camera c = cam;
            c.estimated = estimated_cam ? 1u : 0u;
            producer.on_constants(fid, c);
            producer.on_tag(fid, kDepth, dp_res, D3D12_RESOURCE_STATE_COMMON, 0, 0, cdw, cdh, list.Get());
            if (with_hudless)
                producer.on_tag(fid, kHudless, hl_res, D3D12_RESOURCE_STATE_RENDER_TARGET, 0, 0, cw, ch, list.Get());
            const auto token = producer.begin_present(bb_res, list.Get());
            EXPECT(token != 0, "C: begin_present succeeded (frame %llu)", static_cast<unsigned long long>(fid));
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
            EXPECT(slot >= 0, "C: published slot found (frame %llu)", static_cast<unsigned long long>(fid));
            return slot;
        };

        Renderer renderer;
        std::string error;
        EXPECT(renderer.init(sh.adapter, window, W, H, kColour, 0, error), "renderer init C: %s", error.c_str());
        EXPECT(renderer.open_session(sh.producer_pid, sh.session, error), "open_session C: %s", error.c_str());
        renderer.set_keep_previous_colour(true);
        renderer.set_ui_from_hudless(true);

        const float kRed[4] = {1.0f, 0.0f, 0.0f, 1.0f};
        const float kGreen[4] = {0.0f, 1.0f, 0.0f, 1.0f};
        const float kBlue[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        const float kYellow[4] = {1.0f, 1.0f, 0.0f, 1.0f};
        const float kCyan[4] = {0.0f, 1.0f, 1.0f, 1.0f};
        const float kMagenta[4] = {1.0f, 0.0f, 1.0f, 1.0f};
        const float kOrange[4] = {1.0f, 0.5f, 0.0f, 1.0f};
        const float kPurple[4] = {0.5f, 0.0f, 1.0f, 1.0f};
        const float kLime[4] = {0.5f, 1.0f, 0.0f, 1.0f};
        const float kTeal[4] = {0.0f, 0.5f, 0.5f, 1.0f};
        const float kWhite[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        const float kGrey[4] = {0.5f, 0.5f, 0.5f, 1.0f};
        const float kDark[4] = {0.2f, 0.2f, 0.2f, 1.0f};

        std::vector<std::uint16_t> px_prev, px_cur;
        std::uint32_t pw = 0, ph = 0, cw = 0, ch = 0;

        // C1: Missing-adapter steady backbuffer frames (Red -> Green -> Blue)
        {
            const int s0 = publish_colored(false, false, false, kRed, kDark);
            renderer.begin_frame();
            const IngestedSource src0 = renderer.ingest(sh, s0);
            EXPECT(src0.valid && !renderer.previous_colour_allocated() && !renderer.previous_colour_valid(),
                   "C1 frame 0: kPPrevious unallocated on first frame");
            renderer.finish_frame(false, 0);
            renderer.wait_idle();

            const int s1 = publish_colored(false, false, false, kGreen, kDark);
            renderer.begin_frame();
            const IngestedSource src1 = renderer.ingest(sh, s1);
            EXPECT(src1.valid && renderer.previous_colour_valid() && !renderer.previous_colour_from_hudless(),
                   "C1 frame 1: previous valid from backbuffer");
            EXPECT(renderer.previous_colour_rotations() == 1 && renderer.previous_colour_copies() == 0,
                   "C1 frame 1: rotated with 0 copies (rot=%u copy=%u)",
                   renderer.previous_colour_rotations(), renderer.previous_colour_copies());
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
            EXPECT(renderer.read_back_previous(px_prev, pw, ph) && pw == W && ph == H && pixel_matches(px_prev, pw, ph, 1, 0, 0),
                   "C1 frame 1: kPPrevious pixels match Frame 0 (Red)");
            EXPECT(renderer.read_back(0, px_cur, cw, ch) && cw == W && ch == H && pixel_matches(px_cur, cw, ch, 0, 1, 0),
                   "C1 frame 1: kPBackbuffer pixels match Frame 1 (Green)");

            const int s2 = publish_colored(false, false, false, kBlue, kDark);
            renderer.begin_frame();
            const IngestedSource src2 = renderer.ingest(sh, s2);
            renderer.analyze_motion(src2, identity, 1.0f, 1.0f, true, true);
            renderer.build_no_warp_mask(src2, identity, true, false, false, true);
            EXPECT(renderer.no_warp_mask() == nullptr, "C1 frame 2: no generic mask without motion vectors");
            EXPECT(renderer.previous_colour_rotations() == 2 && renderer.previous_colour_copies() == 0,
                   "C1 frame 2: rotated with 0 copies (rot=%u copy=%u)",
                   renderer.previous_colour_rotations(), renderer.previous_colour_copies());
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
            EXPECT(renderer.read_back_previous(px_prev, pw, ph) && pixel_matches(px_prev, pw, ph, 0, 1, 0),
                   "C1 frame 2: kPPrevious pixels match Frame 1 (Green)");
            EXPECT(renderer.read_back(0, px_cur, cw, ch) && pixel_matches(px_cur, cw, ch, 0, 0, 1),
                   "C1 frame 2: kPBackbuffer pixels match Frame 2 (Blue)");
        }

        // C2: Steady HUDless frames (Yellow -> Cyan)
        {
            const int s3 = publish_colored(false, true, false, kDark, kYellow);
            renderer.begin_frame();
            const IngestedSource src3 = renderer.ingest(sh, s3);
            EXPECT(src3.valid && src3.has_hudless && !renderer.previous_colour_from_hudless(),
                   "C2 frame 3: hudless ingested, previous still from Frame 2 backbuffer");
            EXPECT(renderer.previous_colour_rotations() == 3 && renderer.previous_colour_copies() == 0,
                   "C2 frame 3: rotated backbuffer (rot=%u copy=%u)",
                   renderer.previous_colour_rotations(), renderer.previous_colour_copies());
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
            EXPECT(renderer.read_back_previous(px_prev, pw, ph) && pixel_matches(px_prev, pw, ph, 0, 0, 1),
                   "C2 frame 3: kPPrevious matches Frame 2 (Blue)");

            const int s4 = publish_colored(false, true, false, kDark, kCyan);
            renderer.begin_frame();
            const IngestedSource src4 = renderer.ingest(sh, s4);
            EXPECT(src4.valid && src4.has_hudless && renderer.previous_colour_from_hudless(),
                   "C2 frame 4: previous from Frame 3 HUDless");
            EXPECT(renderer.previous_colour_rotations() == 4 && renderer.previous_colour_copies() == 0,
                   "C2 frame 4: rotated HUDless with 0 copies (rot=%u copy=%u)",
                   renderer.previous_colour_rotations(), renderer.previous_colour_copies());
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
            EXPECT(renderer.read_back_previous(px_prev, pw, ph) &&
                       pixel_matches_at(px_prev, pw, ph, 16, 16, 1, 1, 0),
                   "C2 frame 4: kPPrevious HUD-corner pixel matches Frame 3 HUDless (Yellow), not backbuffer HUD");
            EXPECT(renderer.read_back(19, px_cur, cw, ch) &&
                       pixel_matches_at(px_cur, cw, ch, 16, 16, 0, 1, 1),
                   "C2 frame 4: kPHudless HUD-corner pixel matches Frame 4 HUDless (Cyan)");
        }

        // C3: First loss of HUDless -> falls back to CopyResource to retain actual HUDless history; next frame rotates backbuffer
        {
            const int s5 = publish_colored(false, false, false, kMagenta, kDark);
            renderer.begin_frame();
            const IngestedSource src5 = renderer.ingest(sh, s5);
            EXPECT(src5.valid && !src5.has_hudless && renderer.previous_colour_valid() && renderer.previous_colour_from_hudless(),
                   "C3 frame 5: HUDless loss preserves previous_from_hudless");
            EXPECT(renderer.previous_colour_rotations() == 4 && renderer.previous_colour_copies() == 1,
                   "C3 frame 5: absent HUDless used safe CopyResource fallback (rot=%u copy=%u)",
                   renderer.previous_colour_rotations(), renderer.previous_colour_copies());
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
            EXPECT(renderer.read_back_previous(px_prev, pw, ph) &&
                       pixel_matches_at(px_prev, pw, ph, 16, 16, 0, 1, 1),
                   "C3 frame 5: kPPrevious retained Frame 4 HUDless (Cyan) on first loss");
            EXPECT(renderer.read_back(0, px_cur, cw, ch) && pixel_matches(px_cur, cw, ch, 1, 0, 1),
                   "C3 frame 5: kPBackbuffer matches Frame 5 (Magenta)");

            const int s6 = publish_colored(false, false, false, kOrange, kDark);
            renderer.begin_frame();
            const IngestedSource src6 = renderer.ingest(sh, s6);
            EXPECT(src6.valid && !renderer.previous_colour_from_hudless(), "C3 frame 6: previous from Frame 5 backbuffer");
            EXPECT(renderer.previous_colour_rotations() == 5 && renderer.previous_colour_copies() == 1,
                   "C3 frame 6: resumed backbuffer rotation (rot=%u copy=%u)",
                   renderer.previous_colour_rotations(), renderer.previous_colour_copies());
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
            EXPECT(renderer.read_back_previous(px_prev, pw, ph) && pixel_matches(px_prev, pw, ph, 1, 0, 1),
                   "C3 frame 6: kPPrevious matches Frame 5 (Magenta)");
        }

        // C4: HUDless recovery (Purple -> Lime) + C5: Optical flow (estimated camera -> Teal)
        {
            const int s7 = publish_colored(false, true, false, kDark, kPurple);
            renderer.begin_frame();
            const IngestedSource src7 = renderer.ingest(sh, s7);
            EXPECT(src7.valid && src7.has_hudless && renderer.previous_colour_rotations() == 6 && renderer.previous_colour_copies() == 1,
                   "C4 frame 7: recovery rotated backbuffer (rot=%u copy=%u)",
                   renderer.previous_colour_rotations(), renderer.previous_colour_copies());
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
            EXPECT(renderer.read_back_previous(px_prev, pw, ph) && pixel_matches(px_prev, pw, ph, 1, 0.5f, 0),
                   "C4 frame 7: kPPrevious matches Frame 6 (Orange)");

            const int s8 = publish_colored(false, true, false, kDark, kLime);
            renderer.begin_frame();
            const IngestedSource src8 = renderer.ingest(sh, s8);
            EXPECT(src8.valid && src8.has_hudless && renderer.previous_colour_from_hudless() &&
                   renderer.previous_colour_rotations() == 7 && renderer.previous_colour_copies() == 1,
                   "C4 frame 8: steady recovered HUDless rotated (rot=%u copy=%u)",
                   renderer.previous_colour_rotations(), renderer.previous_colour_copies());
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
            EXPECT(renderer.read_back_previous(px_prev, pw, ph) && pixel_matches(px_prev, pw, ph, 0.5f, 0, 1),
                   "C4 frame 8: kPPrevious matches Frame 7 HUDless (Purple)");

            const int s9 = publish_colored(false, true, true, kDark, kTeal);
            renderer.begin_frame();
            const IngestedSource src9 = renderer.ingest(sh, s9);
            EXPECT(src9.valid && src9.has_hudless && src9.has_motion && src9.motion_estimated &&
                   renderer.previous_colour_rotations() == 8 && renderer.previous_colour_copies() == 1,
                   "C5 frame 9: optical flow + HUDless rotation (rot=%u copy=%u)",
                   renderer.previous_colour_rotations(), renderer.previous_colour_copies());
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
            EXPECT(renderer.read_back_previous(px_prev, pw, ph) && pixel_matches(px_prev, pw, ph, 0.5f, 1, 0),
                   "C5 frame 9: kPPrevious matches Frame 8 HUDless (Lime)");
            EXPECT(renderer.read_back(19, px_cur, cw, ch) && pixel_matches(px_cur, cw, ch, 0, 0.5f, 0.5f),
                   "C5 frame 9: kPHudless matches Frame 9 HUDless (Teal)");
        }

        // C6: Resize (640x360 -> 800x450)
        {
            producer.set_swapchain(window, W2, H2, kColour, 0);
            const int s10 = publish_colored(true, false, false, kWhite, kDark);
            renderer.begin_frame();
            const IngestedSource src10 = renderer.ingest(sh, s10);
            EXPECT(src10.valid && src10.color_w == W2 && src10.color_h == H2, "C6 frame 10: resized ingest succeeded");
            EXPECT(renderer.previous_colour_rotations() == 8 && renderer.previous_colour_copies() == 2,
                   "C6 frame 10: resize from old HUDless fell back safely (rot=%u copy=%u)",
                   renderer.previous_colour_rotations(), renderer.previous_colour_copies());
            renderer.finish_frame(false, 0);
            renderer.wait_idle();

            const int s11 = publish_colored(true, false, false, kGrey, kDark);
            renderer.begin_frame();
            const IngestedSource src11 = renderer.ingest(sh, s11);
            EXPECT(src11.valid && renderer.previous_colour_rotations() == 9 && renderer.previous_colour_copies() == 2,
                   "C6 frame 11: post-resize steady frame rotated (rot=%u copy=%u)",
                   renderer.previous_colour_rotations(), renderer.previous_colour_copies());
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
            EXPECT(renderer.read_back_previous(px_prev, pw, ph) && pw == W2 && ph == H2 && pixel_matches(px_prev, pw, ph, 1, 1, 1),
                   "C6 frame 11: resized kPPrevious matches Frame 10 (White)");
            EXPECT(renderer.read_back(0, px_cur, cw, ch) && cw == W2 && ch == H2 && pixel_matches(px_cur, cw, ch, 0.5f, 0.5f, 0.5f),
                   "C6 frame 11: resized kPBackbuffer matches Frame 11 (Grey)");
        }

        std::printf("previous_colour_history: rotations=%u copies=%u\n",
                    renderer.previous_colour_rotations(), renderer.previous_colour_copies());
    }

    // === Case D: E059, a game that sharpens after its HUD-less picture. The sharpened scenery is scenery, the HUD the HUD; and a HUD over
    // a picture that is not sharpened is taken as before ===
    {
        Renderer renderer;
        std::string error;
        EXPECT(renderer.init(sh.adapter, window, W, H, kColour, 0, error), "renderer init D: %s", error.c_str());
        EXPECT(renderer.open_session(sh.producer_pid, sh.session, error), "open_session D: %s", error.c_str());
        renderer.set_ui_from_hudless(true);
        const auto letter = [](UINT x, UINT y) { return y >= 40 && y < 60 && x >= 100 && x < 180; };   // white, solid
        bool wide = false;  // (a HUD that outnumbers the sharpened pixels: a quest on screen did)
        const auto panel = [&](UINT x, UINT y) { return (y >= 80 && y < 120 && x >= 100 && x < 220) || (wide && y >= 200); };   // black, half through
        const auto scenery = [](UINT x, UINT y, int c) { return 60 + int((x * 7 + y * 13) % 5) * 25 + c * 8; };  // (as grass: another value at each pixel)
        const auto sharpened = [&](UINT x, UINT y) { return (scenery(x, y, 0) - 110) / 5; };  // (at most 10 of 255; the same in every channel)
        std::function<int(UINT, UINT)> marked = [](UINT, UINT) { return 0; };  // (the picture's alpha, of 255: case E)
        const auto write = [&](ID3D12Resource* to, D3D12_RESOURCE_STATES state, auto value) {
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{}; UINT64 n = 0;
            const auto desc = to->GetDesc();
            game->GetCopyableFootprints(&desc, 0, 1, 0, &fp, nullptr, nullptr, &n);
            D3D12_HEAP_PROPERTIES up{}; up.Type = D3D12_HEAP_TYPE_UPLOAD;
            D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = n; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
            bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            ComPtr<ID3D12Resource> buffer;
            game->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&buffer));
            char* p = nullptr; buffer->Map(0, nullptr, reinterpret_cast<void**>(&p));
            for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) {
                std::uint32_t v = 0;
                for (int c = 0; c < 3; ++c) v |= std::uint32_t(value(x, y, c)) << (kColour == DXGI_FORMAT_R10G10B10A2_UNORM ? 10 * c : 8 * c);
                v |= kColour == DXGI_FORMAT_R10G10B10A2_UNORM ? std::uint32_t((marked(x, y) * 3 + 127) / 255) << 30 : std::uint32_t(marked(x, y)) << 24;
                reinterpret_cast<std::uint32_t*>(p + y * fp.Footprint.RowPitch)[x] = v;
            }
            buffer->Unmap(0, nullptr);
            alloc->Reset(); list->Reset(alloc.Get(), nullptr);
            D3D12_RESOURCE_BARRIER b{}; b.Transition = {to, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, state, D3D12_RESOURCE_STATE_COPY_DEST};
            list->ResourceBarrier(1, &b);
            D3D12_TEXTURE_COPY_LOCATION dst{to, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}}, src{buffer.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
            src.PlacedFootprint = fp;
            list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
            list->ResourceBarrier(1, &b);
            list->Close();
            ID3D12CommandList* lists[] = {list.Get()};
            queue->ExecuteCommandLists(1, lists);
            queue->Signal(gfence.Get(), ++gval);
            gfence->SetEventOnCompletion(gval, gevent); WaitForSingleObject(gevent, 5000);
        };
        const int k = kColour == DXGI_FORMAT_R10G10B10A2_UNORM ? 4 : 1;
        for (const int kind : {0, 1, 2}) {
            const bool sharp = kind != 1;
            wide = kind == 2;
            const char* name = wide ? "sharpened under a wide HUD" : sharp ? "sharpened" : "not sharpened";
            const auto value = [&](UINT x, UINT y, int c) {
                const int s = scenery(x, y, c) + (sharp && (!wide || y < 120) ? sharpened(x, y) : 0);
                return k * (letter(x, y) ? 250 : panel(x, y) ? s / 2 : s);
            };
            write(hudless.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, [&](UINT x, UINT y, int c) { return k * scenery(x, y, c); });
            write(backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, value);
            const int slot = publish(true, false);
            renderer.begin_frame();
            const IngestedSource src = renderer.ingest(sh, slot);
            EXPECT(src.valid && src.has_ui && src.ui_from_hudless, "D: the layer is made");
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
            std::vector<std::uint16_t> scene, layer;
            std::uint32_t w = 0, h = 0;
            EXPECT(renderer.read_back(19, scene, w, h) && renderer.read_back(26, layer, w, h) && w == W && h == H, "D: read back");
            int specks = 0, letters = 0, faint = 0, soft = 0, panels = 0;
            for (UINT y = 2; y < H - 2; ++y) for (UINT x = 2; x < W - 2; ++x) {
                const std::size_t i = (std::size_t(y) * W + x) * 4;
                const float a = half_to_float(layer[i + 3]);
                if (letter(x, y)) letters += a < 0.5f;
                else if (panel(x, y)) ++panels, faint += a < 0.3f;
                else {
                    specks += a > 0;
                    soft += std::fabs(half_to_float(scene[i]) - float(value(x, y, 0)) / (k * 255.0f)) > 0.006f;
                }
            }
            std::printf("D %s: %d scenery pixels in the HUD, %d of the letters and %d of the panel not in it, %d scenery pixels not as in the frame\n",
                        name, specks, letters, faint, soft);
            EXPECT(!specks && !letters && faint * 50 < panels && !soft, "D: the HUD and the scenery told apart (%s)", name);
        }

        // === Case E: E061, the game's own marking of its HUD in the picture's alpha - used once proven, never where it means something else ===
        wide = false;
        const auto dim = [](UINT x, UINT y) { return y >= 140 && y < 150 && x >= 100 && x < 180; };  // (a HUD's faint grey bar that looks as sharpening does)
        const auto play = [&](UINT x, UINT y, int c) {
            const int s = scenery(x, y, c) + sharpened(x, y);
            return k * (letter(x, y) ? 250 : panel(x, y) ? s / 2 : dim(x, y) ? scenery(x, y, c) + 5 : s);
        };
        const auto menu = [&](UINT x, UINT y, int c) { return k * (20 + int((x / 9 + y / 7 + c) % 3) * 90); };
        const auto hud = [&](UINT x, UINT y) { return letter(x, y) ? 255 : panel(x, y) || dim(x, y) ? 85 : 0; };
        for (const int kind : {0, 1, 2, 3}) {  // (proven; alpha 1 everywhere always; alpha of something else; a menu before anything is proven)
            HWND own = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, wc.lpszClassName, L"FrameWarp defer test E", WS_POPUP, 0, 0, W, H, nullptr, nullptr, wc.hInstance, nullptr);
            Renderer r;
            EXPECT(r.init(sh.adapter, own, W, H, kColour, 0, error), "renderer init E: %s", error.c_str());
            EXPECT(r.open_session(sh.producer_pid, sh.session, error), "open_session E: %s", error.c_str());
            r.set_ui_from_hudless(true);
            std::vector<std::uint16_t> layer;
            std::uint32_t w = 0, h = 0;
            const auto take = [&] {
                const int slot = publish(true, false);
                r.begin_frame();
                const IngestedSource src = r.ingest(sh, slot);
                EXPECT(src.valid && src.has_ui && src.ui_from_hudless, "E: the layer is made");
                r.finish_frame(false, 0);
                r.wait_idle();
            };
            const auto count = [&](auto wrong) {
                EXPECT(r.read_back(26, layer, w, h) && w == W && h == H, "E: read back");
                int n = 0;
                for (UINT y = 2; y < H - 2; ++y) for (UINT x = 2; x < W - 2; ++x) n += wrong(x, y, &layer[(std::size_t(y) * W + x) * 4]);
                return n;
            };
            marked = [&](UINT x, UINT y) { return kind == 0 ? hud(x, y) : kind == 1 ? 255 : y < 30 ? 255 : 0; };
            write(backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, play);
            if (kind != 3) for (int i = 0; i < 40; ++i) take();
            if (kind == 0) {
                const int lost = count([&](UINT x, UINT y, const std::uint16_t* p) { return dim(x, y) && scenery(x, y, 0) + 5 != scenery(x, y, 0) && half_to_float(p[3]) == 0; });
                const int specks = count([&](UINT x, UINT y, const std::uint16_t* p) { return !hud(x, y) && half_to_float(p[3]) > 0; });
                std::printf("E proven: %d pixels of the faint bar not in the HUD, %d scenery pixels in it\n", lost, specks);
                EXPECT(!lost && !specks, "E: a marked pixel is the HUD's");
            }
            marked = [&](UINT, UINT) { return 255; };
            write(backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, menu);
            for (int i = 0; i < 6; ++i) take();
            const int held = count([&](UINT x, UINT y, const std::uint16_t* p) { return half_to_float(p[3]) == 1.0f && std::fabs(half_to_float(p[1]) - menu(x, y, 1) / (k * 255.0f)) < 0.005f; });
            const int whole = int((W - 4) * (H - 4));
            std::printf("E kind %d: %d of %d menu pixels kept still, marking %d, menu %d\n", kind, held, whole, int(r.hud_marking()), int(r.menu_held()));
            EXPECT(held == (kind == 0 ? whole : 0) && r.hud_marking() == (kind == 0) && r.menu_held() == (kind == 0), "E: a menu kept still only with a marking that is proven (kind %d)", kind);
            if (kind == 0) {
                marked = hud;
                write(backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, play);
                take();
                const int stuck = count([&](UINT x, UINT y, const std::uint16_t* p) { return letter(x, y) ? half_to_float(p[3]) < 0.5f : half_to_float(p[3]) > (hud(x, y) ? 0.9f : 0.0f); });
                std::printf("E closed: %d pixels still as in the menu\n", stuck);
                EXPECT(!stuck, "E: nothing of the menu left when it closes");
            }
        }
    }

    // === Case F: E064, the scenery behind the hands with the game's own HUD layer (tagged) beside its HUD-less picture ===
    {
        Renderer renderer;
        std::string error;
        HWND own = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, wc.lpszClassName, L"FrameWarp defer test F", WS_POPUP, 0, 0, W, H, nullptr, nullptr, wc.hInstance, nullptr);
        EXPECT(renderer.init(sh.adapter, own, W, H, kColour, 0, error), "renderer init F: %s", error.c_str());
        EXPECT(renderer.open_session(sh.producer_pid, sh.session, error), "open_session F: %s", error.c_str());
        renderer.set_viewmodel(true);
        renderer.set_ui_from_hudless(true);
        for (const DXGI_FORMAT format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT}) {
            D3D12_RESOURCE_DESC ud = cd;
            ud.Format = format;
            ComPtr<ID3D12Resource> game_ui;
            game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &ud, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&game_ui));
            const int slot = publish(true, true, game_ui.Get());
            if (slot < 0) continue;
            renderer.begin_frame();
            const IngestedSource src = renderer.ingest(sh, slot);
            EXPECT(src.valid && src.has_ui && src.has_hudless && !src.ui_from_hudless, "F: the game's own layer is taken (format %d)", int(format));
            const bool filled = renderer.fill_behind_hands(src, identity, true, false, format == DXGI_FORMAT_R8_UNORM);
            EXPECT(filled, "F: filled (format %d): %s", int(format), renderer.fill_note().c_str());
            EXPECT(renderer.fill_allocated() && renderer.fill_megabytes(src) > 0, "F: its memory is told");
            LatewarpInputs in = renderer.latewarp_inputs(src, true, true);
            in.no_warp_mask = renderer.viewmodel_cover_mask(src);
            const ID3D12Resource* const ui_before = in.ui;
            EXPECT(renderer.use_filled(src, in) && in.ui != ui_before && in.ui_premultiplied, "F: given to the warp as a premultiplied layer (format %d)", int(format));
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
            EXPECT(renderer.device_removed_reason() == S_OK, "F: device survived");
        }
        const int plain = publish(false, true);
        if (plain >= 0) {
            renderer.begin_frame();
            const IngestedSource src = renderer.ingest(sh, plain);
            EXPECT(!renderer.fill_behind_hands(src, identity, true, false), "F: nothing without the HUD-less picture");
            renderer.release_filled();
            EXPECT(!renderer.fill_allocated(), "F: its memory given back");
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
        }
    }

    if (gevent) CloseHandle(gevent);
    DestroyWindow(window);
    std::printf("renderer_defer_tests: %d failures\n", g_failures);
    return g_failures ? 1 : 0;
}
