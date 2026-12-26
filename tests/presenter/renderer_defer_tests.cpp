// Renderer capability loss/recovery, history rotation, sharpening/alpha HUD separation, and fill-behind (GPU).
#include "addon/transport/producer.hpp"
#include "support/gpu_test_helpers.hpp"
#include "presenter/camera/pose.hpp"
#include "presenter/render/renderer.hpp"
#include <functional>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace fw;
using Microsoft::WRL::ComPtr;
using fw_test::half_to_float;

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

    ComPtr<IDXGIAdapter1> adapter = fw_test::find_nvidia_adapter();
    if (!adapter) {
        std::printf("SKIP: no NVIDIA adapter\n");
        return 0;
    }

    ComPtr<ID3D12Device> game;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&game)))) {
        std::printf("FAIL: game device\n");
        return 1;
    }
    fw_test::GpuContext gpu;
    gpu.init(game.Get(), false, false, false);
    auto& queue = gpu.queue;
    auto& alloc = gpu.alloc;
    auto& list = gpu.list;
    fw_test::TestWindow window(L"FwDeferTest", int(W), int(H));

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
        gpu.submit();
        producer.finish_present(queue.Get(), token);
        gpu.wait();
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
            gpu.submit();
            producer.finish_present(queue.Get(), token);
            gpu.wait();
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

        const float kRed[4] = {1, 0, 0, 1}, kGreen[4] = {0, 1, 0, 1}, kBlue[4] = {0, 0, 1, 1}, kYellow[4] = {1, 1, 0, 1},
                    kCyan[4] = {0, 1, 1, 1}, kMagenta[4] = {1, 0, 1, 1}, kOrange[4] = {1, 0.5f, 0, 1}, kPurple[4] = {0.5f, 0, 1, 1},
                    kLime[4] = {0.5f, 1, 0, 1}, kTeal[4] = {0, 0.5f, 0.5f, 1}, kWhite[4] = {1, 1, 1, 1}, kGrey[4] = {0.5f, 0.5f, 0.5f, 1},
                    kDark[4] = {0.2f, 0.2f, 0.2f, 1};

        std::vector<std::uint16_t> px_prev, px_cur;
        std::uint32_t pw = 0, ph = 0, cw = 0, ch = 0;

        auto step_c = [&](const char* label, bool resized, bool with_hl, bool est_cam, const float bb[4], const float hl[4],
                          std::uint32_t want_rot, std::uint32_t want_copy, const float* want_prev, const float* want_cur,
                          bool check_corner = false, bool run_mask = false) -> IngestedSource {
            const int s = publish_colored(resized, with_hl, est_cam, bb, hl);
            renderer.begin_frame();
            const IngestedSource src = renderer.ingest(sh, s);
            if (run_mask) {
                renderer.analyze_motion(src, identity, 1.0f, 1.0f, true, true);
                renderer.build_no_warp_mask(src, identity, true, false, false, true);
                EXPECT(renderer.no_warp_mask() == nullptr, "%s: no generic mask without motion vectors", label);
            }
            EXPECT(src.valid && renderer.previous_colour_rotations() == want_rot && renderer.previous_colour_copies() == want_copy,
                   "%s: rot=%u (want %u) copy=%u (want %u)", label, renderer.previous_colour_rotations(), want_rot,
                   renderer.previous_colour_copies(), want_copy);
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
            const std::uint32_t ew = resized ? W2 : W, eh = resized ? H2 : H;
            if (want_prev) {
                EXPECT(renderer.read_back_previous(px_prev, pw, ph) && pw == ew && ph == eh &&
                       (check_corner ? pixel_matches_at(px_prev, pw, ph, 16, 16, want_prev[0], want_prev[1], want_prev[2])
                                     : pixel_matches(px_prev, pw, ph, want_prev[0], want_prev[1], want_prev[2])),
                       "%s: kPPrevious pixel mismatch", label);
            }
            if (want_cur) {
                const int tex = with_hl ? 19 : 0;
                EXPECT(renderer.read_back(tex, px_cur, cw, ch) && cw == ew && ch == eh &&
                       (check_corner ? pixel_matches_at(px_cur, cw, ch, 16, 16, want_cur[0], want_cur[1], want_cur[2])
                                     : pixel_matches(px_cur, cw, ch, want_cur[0], want_cur[1], want_cur[2])),
                       "%s: current pixel mismatch", label);
            }
            return src;
        };

        // C1: Missing-adapter steady backbuffer frames (Red -> Green -> Blue)
        step_c("C1 f0", false, false, false, kRed, kDark, 0, 0, nullptr, nullptr);
        EXPECT(!renderer.previous_colour_allocated() && !renderer.previous_colour_valid(), "C1 f0: kPPrevious unallocated on first frame");
        step_c("C1 f1", false, false, false, kGreen, kDark, 1, 0, kRed, kGreen);
        EXPECT(renderer.previous_colour_valid() && !renderer.previous_colour_from_hudless(), "C1 f1: previous from backbuffer");
        step_c("C1 f2", false, false, false, kBlue, kDark, 2, 0, kGreen, kBlue, false, true);

        // C2: Steady HUDless frames (Yellow -> Cyan)
        step_c("C2 f3", false, true, false, kDark, kYellow, 3, 0, kBlue, nullptr);
        EXPECT(!renderer.previous_colour_from_hudless(), "C2 f3: previous still from backbuffer");
        step_c("C2 f4", false, true, false, kDark, kCyan, 4, 0, kYellow, kCyan, true);
        EXPECT(renderer.previous_colour_from_hudless(), "C2 f4: previous from Frame 3 HUDless");

        // C3: First loss of HUDless -> CopyResource fallback preserves HUDless history; next frame resumes rotation
        step_c("C3 f5", false, false, false, kMagenta, kDark, 4, 1, kCyan, kMagenta, true);
        EXPECT(renderer.previous_colour_from_hudless(), "C3 f5: HUDless loss preserves previous_from_hudless");
        step_c("C3 f6", false, false, false, kOrange, kDark, 5, 1, kMagenta, nullptr);
        EXPECT(!renderer.previous_colour_from_hudless(), "C3 f6: previous from backbuffer");

        // C4: HUDless recovery (Purple -> Lime) + C5: Optical flow (estimated camera -> Teal)
        step_c("C4 f7", false, true, false, kDark, kPurple, 6, 1, kOrange, nullptr);
        step_c("C4 f8", false, true, false, kDark, kLime, 7, 1, kPurple, nullptr);
        EXPECT(renderer.previous_colour_from_hudless(), "C4 f8: steady recovered HUDless rotated");
        const auto src9 = step_c("C5 f9", false, true, true, kDark, kTeal, 8, 1, kLime, kTeal);
        EXPECT(src9.has_motion && src9.motion_estimated, "C5 f9: optical flow active");

        // C6: Resize (640x360 -> 800x450)
        producer.set_swapchain(window, W2, H2, kColour, 0);
        const auto src10 = step_c("C6 f10", true, false, false, kWhite, kDark, 8, 2, nullptr, nullptr);
        EXPECT(src10.color_w == W2 && src10.color_h == H2, "C6 f10: resized ingest succeeded");
        step_c("C6 f11", true, false, false, kGrey, kDark, 9, 2, kWhite, kGrey);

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
            gpu.open();
            gpu.barrier(to, state, D3D12_RESOURCE_STATE_COPY_DEST);
            D3D12_TEXTURE_COPY_LOCATION dst{to, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}}, src{buffer.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
            src.PlacedFootprint = fp;
            list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            gpu.barrier(to, D3D12_RESOURCE_STATE_COPY_DEST, state);
            gpu.submit();
            gpu.wait();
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

        // === E100: a scope's black surround over most of a wide screen. Copied by a game adapter right before the HUD it stands still, with the
        // HUD and apart from the scenery in the lens; from any other source two pictures that differ this much are not trusted, as before ===
        const auto lens = [](UINT x, UINT y) { const int dx = int(x) - int(W / 2), dy = int(y) - int(H / 2); return dx * dx + dy * dy < 150 * 150; };
        for (const bool exact : {false, true}) {
            write(hudless.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, [&](UINT x, UINT y, int c) { return k * scenery(x, y, c); });
            write(backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, [&](UINT x, UINT y, int c) { return k * (letter(x, y) ? 250 : lens(x, y) ? scenery(x, y, c) : 0); });
            const int slot = publish(true, false);
            EXPECT(!sh.slots[slot].hudless_exact, "scope: a tagged HUD-less picture is not an adapter's copy");
            const_cast<SlotMeta&>(sh.slots[slot]).hudless_exact = exact;
            renderer.begin_frame();
            const IngestedSource src = renderer.ingest(sh, slot);
            EXPECT(src.valid && src.has_ui, "scope: the layer is made");
            renderer.finish_frame(false, 0);
            renderer.wait_idle();
            std::vector<std::uint16_t> scene, layer;
            std::uint32_t w = 0, h = 0;
            EXPECT(renderer.read_back(19, scene, w, h) && renderer.read_back(26, layer, w, h) && w == W && h == H, "scope: read back");
            int around = 0, held = 0, letters = 0, letters_held = 0, lens_held = 0, not_scenery = 0;
            for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) {
                const std::size_t i = (std::size_t(y) * W + x) * 4;
                const float a = half_to_float(layer[i + 3]);
                if (letter(x, y)) ++letters, letters_held += a > 0.9f;
                else if (lens(x, y)) lens_held += a > 0;
                else ++around, held += a > 0.99f;
                not_scenery += std::fabs(half_to_float(scene[i]) - float(scenery(x, y, 0)) / 255.0f) > 0.006f;
            }
            std::printf("scope, %s: %d of %d pixels around the lens stand still, %d of %d of the HUD, %d in the lens; %d pixels beneath not the scenery\n",
                        exact ? "an adapter's copy" : "any other", held, around, letters_held, letters, lens_held, not_scenery);
            if (exact) EXPECT(held == around && letters_held == letters && !lens_held && !not_scenery, "scope: the surround and the HUD stand still");
            else EXPECT(!held && !letters_held && not_scenery, "scope: not trusted from another source");
        }

        // === E107: a HUD over most of the screen - a scope's grey body, a half see-through dark panel - whose opacity the game left in the
        // picture's alpha (1 - a + a^2): by it the body is solid, by the colours alone the scenery shows through ===
        for (const int before : {-1, 255, 0}) {  // (the alpha before the HUD; -1: not told)
            const bool told = before >= 0;
            const double B = before == 0 ? 0 : 1;
            const auto opacity = [&](UINT x, UINT y) { return lens(x, y) ? (x < W / 2 ? 0.0 : 0.3) : 1.0; };
            marked = [&](UINT x, UINT y) { const double a = opacity(x, y); return int((B * (1 - a) + a * a) * 255 + 0.5); };
            write(backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, [&](UINT x, UINT y, int c) { const double a = opacity(x, y); return int(k * ((lens(x, y) ? 0 : 110) * a + scenery(x, y, c) * (1 - a)) + 0.5); });
            marked = [&](UINT, UINT) { return before == 0 ? 0 : 255; };
            write(hudless.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, [&](UINT x, UINT y, int c) { return k * scenery(x, y, c); });
            marked = [](UINT, UINT) { return 255; };
            const int slot = publish(true, false);
            const_cast<SlotMeta&>(sh.slots[slot]).hudless_exact = told ? 2 : 1;
            Renderer r;  // (nothing kept from a frame before)
            fw_test::TestWindow own(L"FwDeferTest", int(W), int(H));
            EXPECT(r.init(sh.adapter, own, W, H, kColour, 0, error) && r.open_session(sh.producer_pid, sh.session, error), "opacity: renderer: %s", error.c_str());
            r.set_ui_from_hudless(true);
            r.begin_frame();
            const IngestedSource src = r.ingest(sh, slot);
            EXPECT(src.valid && src.has_ui, "opacity: the layer is made");
            r.finish_frame(false, 0);
            r.wait_idle();
            std::vector<std::uint16_t> layer;
            std::uint32_t w = 0, h = 0;
            EXPECT(r.read_back(26, layer, w, h) && w == W && h == H, "opacity: read back");
            double body = 0; int bodies = 0, wrong = 0;
            for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) {
                const float a = half_to_float(layer[(std::size_t(y) * W + x) * 4 + 3]);
                if (lens(x, y)) wrong += x < W / 2 ? a > 0 : std::fabs(a - 0.3f) > 0.06f;
                else ++bodies, body += 1 - a;
            }
            std::printf("opacity %s: the body %.1f%% see-through, %d pixels in the lens wrong\n", told ? before ? "told" : "told, over none" : "guessed", 100 * body / bodies, wrong);
            if (told && kColour != DXGI_FORMAT_R10G10B10A2_UNORM) EXPECT(body / bodies < 0.01 && !wrong, "opacity: the body solid, the panel as faint as it is");
            else if (!told) EXPECT(body / bodies > 0.1, "opacity: by the colours alone it is not");
        }

        // === E109: a nearly solid grey HUD over scenery that comes to look like it: two opacities fit then, the frame before tells which. Right
        // of it a half see-through black over the dark, where a step of rounding is all of the blue. In the last frame both are gone ===
        if (kColour != DXGI_FORMAT_R10G10B10A2_UNORM) {
            Renderer r;
            fw_test::TestWindow own(L"FwDeferTest", int(W), int(H));
            EXPECT(r.init(sh.adapter, own, W, H, kColour, 0, error) && r.open_session(sh.producer_pid, sh.session, error), "two opacities: renderer: %s", error.c_str());
            r.set_ui_from_hudless(true);
            const int dark[3] = {13, 7, 1}, halved[3] = {6, 4, 0}, dim[3] = {55, 69, 44}, dimmed[3] = {31, 40, 25};  // (dim, along the top: a pixel of Anomaly's)
            for (int i = 0; i < 3; ++i) {
                const int under = i ? 14 : 200;
                const double a = i < 2 ? 0.97 : 0;
                marked = [&](UINT x, UINT y) { return i == 2 ? 255 : y < 16 ? 193 : x < W / 2 ? int((1 - a + a * a) * 255 + 0.5) : 191; };
                write(backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, [&](UINT x, UINT y, int c) { return y < 16 ? (i == 2 ? dim[c] : dimmed[c]) : x < W / 2 ? int(16 * a + under * (1 - a) + 0.5) : i == 2 ? dark[c] : halved[c]; });
                marked = [](UINT, UINT) { return 255; };
                write(hudless.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, [&](UINT x, UINT y, int c) { return y < 16 ? dim[c] : x < W / 2 ? under : dark[c]; });
                const int slot = publish(true, false);
                const_cast<SlotMeta&>(sh.slots[slot]).hudless_exact = 2;
                r.begin_frame();
                const IngestedSource src = r.ingest(sh, slot);
                EXPECT(src.valid && src.has_ui, "two opacities: the layer is made");
                r.finish_frame(false, 0);
                r.wait_idle();
                std::vector<std::uint16_t> layer;
                std::uint32_t w = 0, h = 0;
                EXPECT(r.read_back(26, layer, w, h) && w == W && h == H, "two opacities: read back");
                const float left = half_to_float(layer[(std::size_t(H / 2) * W + W / 4) * 4 + 3]), right = half_to_float(layer[(std::size_t(H / 2) * W + W * 3 / 4) * 4 + 3]);
                const float top = half_to_float(layer[(std::size_t(8) * W + W / 2) * 4 + 3]);
                std::printf("two opacities, frame %d: %.3f, %.3f and %.3f\n", i, left, right, top);
                if (i < 2) EXPECT(std::fabs(left - 0.97f) < 0.03f && std::fabs(right - 0.5f) < 0.06f && std::fabs(top - 0.42f) < 0.03f, "two opacities: the right one");
                else EXPECT(left == 0 && right == 0 && top == 0, "two opacities: nothing kept of a HUD that is gone");
            }
            write(hudless.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, [&](UINT x, UINT y, int c) { return k * scenery(x, y, c); });  // (as the next case takes it)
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
            fw_test::TestWindow own(L"FwDeferTest", int(W), int(H));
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
        fw_test::TestWindow own(L"FwDeferTest", int(W), int(H));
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
            LatewarpInputs in = renderer.latewarp_inputs(src, true);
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

    std::printf("renderer_defer_tests: %d failures\n", g_failures);
    return g_failures ? 1 : 0;
}
