// E049 warp bench (development, GPU): real captured game frames through the product's own path - mask (viewmodel_cover12, judged by the
// S.T.A.L.K.E.R. 2 adapter), Producer, Renderer, Latewarp12 - into NVIDIA Latewarp, turned to any camera. The warped picture is written
// as the captures are (*.f16), to be compared outside. tools/warp_bench.py writes the job and scores the pictures.
//
//   warp_bench --latewarp-dir <310.7 folder> --out <folder> --job <file>
//
// The job, one command a line (paths without spaces):
//   size <w> <h> <render w> <render h> [<buffer w> <buffer h>]  once, first (buffer: the captured depth's, where padded; the motion is cut)
//   mask <jitter sign> <margin> | mask none                  for the frames after it (as shipped: 1 1; before 227070a: 0 0)
//   set <option> <value>                                     see apply_option
//   (a prefix without a frame.f16: a frame without HUD)
//   frame <path prefix> <camera file> <which> <basis: 12>    a new game frame; which: prev2 | prev | current (the camera file's names);
//                                                            basis: position, right, up, forward
//   crop <x> <y> <w> <h>                                     only this part of the warped pictures is written (w 0: all)
//   dump <name> <n>                                          Renderer::read_back's texture n written
//   set objects <0|1>, set carry <t>                         E077: what moves by itself moved on by t game frames
//   patch <x> <y> <w> <h> <vx> <vy> <mv scale: 2>            that part of the frames after it given a motion of its own (picture pixels)
//   objects_time <n>                                         GPU time of finding and moving on what moves by itself
//   fill_time <n>                                            GPU time of the scenery fill (set fill 1), n in a row
//   intake_time <n>                                          GPU time of taking the last frame in, by part, and of the hands mask, n in a row
//   cost <label>                                             GPU time per warp and per frame taken in since the last one
//   warp <name> <yaw> <pitch> [<right> <ahead>] [discard]    one refresh of it: radians and units; discard: timed, not written
#include "addon/adapters/plane_source.hpp"
#include "addon/adapters/toolkit/first_person.hpp"
#include "addon/producer.hpp"
#include "presenter/latewarp12.hpp"
#include "presenter/nvidia_presenter.hpp"
#include "presenter/pose.hpp"
#include "presenter/renderer.hpp"
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace fw;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
namespace vc = fw::viewmodel_cover12;

namespace {
[[noreturn]] void die(const std::string& what) { std::printf("FAIL: %s\n", what.c_str()); std::fflush(stdout); std::_Exit(1); }
void need(bool ok, const char* what) { if (!ok) die(what); }

struct Half4 { std::uint32_t w = 0, h = 0; std::vector<std::uint16_t> v; };
Half4 load(const fs::path& path) {
    Half4 t;
    std::ifstream f(path, std::ios::binary);
    f.read(reinterpret_cast<char*>(&t.w), 4).read(reinterpret_cast<char*>(&t.h), 4);
    if (!f || t.w > 16384 || t.h > 16384) die("cannot read " + path.u8string());
    t.v.resize(std::size_t(t.w) * t.h * 4);
    f.read(reinterpret_cast<char*>(t.v.data()), std::streamsize(t.v.size() * 2));
    if (!f) die("short file " + path.u8string());
    return t;
}
void save(const fs::path& path, const std::vector<std::uint16_t>& px, std::uint32_t w, std::uint32_t h) {
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(&w), 4).write(reinterpret_cast<const char*>(&h), 4);
    f.write(reinterpret_cast<const char*>(px.data()), std::streamsize(px.size() * 2));
    need(bool(f), "writing a picture");
}
float half_slow(std::uint16_t h) {
    const int e = h >> 10 & 31, m = h & 1023;
    const float v = e == 0 ? std::ldexp(float(m), -24) : std::ldexp(float(m + 1024), e - 25);
    return h & 0x8000 ? -v : v;
}
float half(std::uint16_t h) {
    static const std::vector<float> all = [] { std::vector<float> t(65536); for (unsigned i = 0; i < 65536; ++i) t[i] = half_slow(std::uint16_t(i)); return t; }();
    return all[h];
}
struct Lap {  // where the time goes
    std::map<std::string, double> ms;
    std::int64_t at = 0;
    void start() { LARGE_INTEGER t; QueryPerformanceCounter(&t); at = t.QuadPart; }
    void end(const char* what) { const auto was = at; start(); LARGE_INTEGER f; QueryPerformanceFrequency(&f); ms[what] += double(at - was) * 1000 / double(f.QuadPart); }
    void print() const { for (const auto& [k, v] : ms) std::printf("time %s %.1f s\n", k.c_str(), v / 1000); }
} g_lap;

struct Gpu {  // the game's device
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    std::uint64_t value = 0;

    void make() {
        ComPtr<IDXGIFactory6> factory;
        ComPtr<IDXGIAdapter1> adapter;
        need(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))), "DXGI");
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
            DXGI_ADAPTER_DESC1 d{};
            adapter->GetDesc1(&d);
            if (d.VendorId == 0x10DE) break;
            adapter.Reset();
        }
        need(adapter && SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))), "an NVIDIA device");
        D3D12_COMMAND_QUEUE_DESC q{}; q.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        need(SUCCEEDED(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue))) && SUCCEEDED(device->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&alloc))) &&
             SUCCEEDED(device->CreateCommandList(0, q.Type, alloc.Get(), nullptr, IID_PPV_ARGS(&list))) &&
             SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))), "the game's queue");
    }
    void run() {  // (and wait; the list is open again after it)
        need(SUCCEEDED(list->Close()), "the game's list");
        ID3D12CommandList* l[] = {list.Get()};
        queue->ExecuteCommandLists(1, l);
        wait();
        alloc->Reset();
        list->Reset(alloc.Get(), nullptr);
    }
    void wait() {
        queue->Signal(fence.Get(), ++value);
        while (fence->GetCompletedValue() < value) Sleep(0);
    }
    void barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
        D3D12_RESOURCE_BARRIER x{}; x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
        list->ResourceBarrier(1, &x);
    }
    ComPtr<ID3D12Resource> resource(D3D12_HEAP_TYPE type, const D3D12_RESOURCE_DESC& d, D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = type;
        ComPtr<ID3D12Resource> r;
        need(SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r))), "a resource");
        return r;
    }
    ComPtr<ID3D12Resource> upload(const void* data, UINT w, UINT h, UINT bpp, DXGI_FORMAT format) {
        D3D12_RESOURCE_DESC d{}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h;
        d.DepthOrArraySize = 1; d.MipLevels = 1; d.Format = format; d.SampleDesc.Count = 1;
        auto t = resource(D3D12_HEAP_TYPE_DEFAULT, d, D3D12_RESOURCE_STATE_COPY_DEST);
        const UINT pitch = (w * bpp + 255) & ~255u;
        D3D12_RESOURCE_DESC b{}; b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; b.Width = UINT64(pitch) * h; b.Height = 1;
        b.DepthOrArraySize = 1; b.MipLevels = 1; b.SampleDesc.Count = 1; b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        auto up = resource(D3D12_HEAP_TYPE_UPLOAD, b, D3D12_RESOURCE_STATE_GENERIC_READ);
        std::uint8_t* p = nullptr;
        up->Map(0, nullptr, reinterpret_cast<void**>(&p));
        for (UINT y = 0; y < h; ++y) std::memcpy(p + std::size_t(y) * pitch, static_cast<const std::uint8_t*>(data) + std::size_t(y) * w * bpp, std::size_t(w) * bpp);
        up->Unmap(0, nullptr);
        D3D12_TEXTURE_COPY_LOCATION dst{t.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}}, src{up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        dst.SubresourceIndex = 0;
        src.PlacedFootprint.Footprint = {format, w, h, 1, pitch};
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        barrier(t.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        run();
        return t;
    }
};
ComPtr<ID3D12Resource> upload_picture(Gpu& g, const Half4& p) {  // R10G10B10A2, as S.T.A.L.K.E.R. 2's
    std::vector<std::uint32_t> v(std::size_t(p.w) * p.h);
    static const std::vector<std::uint16_t> table = [] {
        std::vector<std::uint16_t> t(65536);
        for (unsigned i = 0; i < 65536; ++i) { const float x = half(std::uint16_t(i)); t[i] = std::uint16_t((x > 0 ? std::min(x, 1.0f) : 0.0f) * 1023.0f + 0.5f); }
        return t;
    }();
    auto unorm = [](std::uint16_t x) { return std::uint32_t(table[x]); };
    for (std::size_t i = 0; i < v.size(); ++i) v[i] = unorm(p.v[i * 4]) | unorm(p.v[i * 4 + 1]) << 10 | unorm(p.v[i * 4 + 2]) << 20 | std::uint32_t(half(p.v[i * 4 + 3]) * 3.0f + 0.5f) << 30;  // (its alpha: the game marks its HUD there)
    return g.upload(v.data(), p.w, p.h, 4, DXGI_FORMAT_R10G10B10A2_UNORM);
}
template <class T, int N, class F>
ComPtr<ID3D12Resource> upload_floats(Gpu& g, const Half4& p, DXGI_FORMAT f, F&& at) {
    std::vector<T> v(std::size_t(p.w) * p.h * N);
    for (std::size_t i = 0; i < std::size_t(p.w) * p.h; ++i) for (int k = 0; k < N; ++k) v[i * N + k] = at(p.v[i * 4 + k]);
    return g.upload(v.data(), p.w, p.h, UINT(sizeof(T) * N), f);
}

// The add-on's part: the mask made of a frame as adapters/plane_source.hpp makes it, by the S.T.A.L.K.E.R. 2 adapter's own judgement.
struct Mask {
    bool on = true;
    int sign = 1;
    float margin = 1;
    adapters::toolkit::FirstPersonPlane first{adapters::PlaneSignal{adapters::PlaneSignal::kDepth}};
    std::uint64_t id = 1;

    ID3D12Resource* make(Gpu& g, vc::Frame& f, float& limit) {
        ID3D12Resource* cover = nullptr;
        for (int k = 0; k < 9; ++k) {  // (the numbers come back a few frames late, and a few clean ones are wanted)
            f.frame = id++;
            f.near_depth = 0;
            adapters::PlaneSignal s;
            float lo = 0, hi = 0;
            first.plane(s);
            const bool given = first.depth(lo, hi);
            if (given) { f.near_depth = 1 / s.near_distance; f.guard_depth = 1 / s.gap; f.most = s.most; }
            f.jitter_sign = sign; f.margin = margin;
            need(vc::measure(f, g.list.Get()), "the mask's measurement");
            if (k == 8 && given) cover = vc::cover(f, g.list.Get());
            g.run();
            for (vc::Measured m; vc::poll(m);) {
                adapters::PlaneMeasure pm{};
                pm.pixels = m.pixels;
                for (unsigned i = 0; i < vc::kBins; ++i) pm.bins[i] = {m.bins[i].pixels, m.bins[i].carried, m.bins[i].world};
                first.measured(pm);
            }
        }
        limit = f.near_depth;
        std::printf("mask: %s%s\n", cover ? "" : "NONE - ", first.note());
        return cover;
    }
};

struct GameCamera { float proj[16] = {}, back[16] = {}, mv[2] = {}; };
GameCamera read_camera(const fs::path& file, const std::string& which) {
    GameCamera c;
    std::ifstream f(file);
    int got = 0;
    for (std::string line; std::getline(f, line);) {
        std::istringstream s(line);
        std::string a, b;
        s >> a >> b;
        if (a != which) continue;
        if (b == "frame") { for (std::string t; s >> t;) if (t == "mv_scale") { s >> c.mv[0] >> c.mv[1]; ++got; break; } }
        else if (b == "view_to_clip") { for (float& v : c.proj) s >> v; ++got; }
        else if (b == "clip_to_prev_clip") { for (float& v : c.back) s >> v; ++got; }
    }
    if (got != 3) die("no camera " + which + " in " + file.u8string());
    return c;
}

class Bench {
public:
    Bench(fs::path latewarp, fs::path out) : latewarp_dir_(std::move(latewarp)), out_(std::move(out)) {}

    void size(std::uint32_t w, std::uint32_t h, std::uint32_t dw, std::uint32_t dh, std::uint32_t tw, std::uint32_t th) {
        w_ = w; h_ = h; dw_ = dw; dh_ = dh; tw_ = tw ? tw : dw; th_ = th ? th : dh;
        g_.make();
        vc::set_device(g_.device.Get());
        WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"FwWarpBench";
        RegisterClassW(&wc);
        window_ = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, wc.lpszClassName, L"FrameWarp bench", WS_POPUP, 0, 0, int(w), int(h), nullptr, nullptr, wc.hInstance, nullptr);
        need(window_ && producer_.attach(g_.device.Get()), "the producer");
        producer_.set_swapchain(window_, w, h, DXGI_FORMAT_R10G10B10A2_UNORM, 0);
        Shared& sh = *producer_.shared();
        std::string error;
        if (!renderer_.init(sh.adapter, window_, w, h, DXGI_FORMAT_R10G10B10A2_UNORM, 0, error)) die("renderer: " + error);
        std::string sha;
        need(sha256_file(latewarp_dir_ / L"nvngx_latewarp.dll", sha) && sha == kLatewarp310_7Sha256, "the 310.7 runtime");
        if (!latewarp_.initialize(renderer_.device(), latewarp_dir_, out_ / L"ngx")) die("latewarp: " + latewarp_.status());
        renderer_.set_viewmodel(true);
    }
    void mask(bool on, int sign, float margin) { mask_.on = on; mask_.sign = sign; mask_.margin = margin; }
    bool apply_option(const std::string& name, double v) {
        if (name == "fill") { fill_ = v != 0; if (!fill_) renderer_.release_filled(); }  // (Settings::fill_behind)
        else if (name == "objects") { objects_ = v != 0; if (!objects_) renderer_.release_objects(); }  // (Settings::carry_objects)
        else if (name == "carry") carry_ = v;                                                          // (game frames on)
        else return false;
        return true;
    }

    void frame(const std::string& prefix, const std::string& cameras, const std::string& which, const double (&b)[12]) {
        g_lap.start();
        const Half4 hudless = load(prefix + "hudless.f16"), picture = fs::exists(prefix + "frame.f16") ? load(prefix + "frame.f16") : hudless, depth = load(prefix + "depth.f16");
        Half4 motion = load(prefix + "motion.f16");
        need(picture.w == w_ && picture.h == h_ && hudless.w == w_ && hudless.h == h_ && depth.w == tw_ && depth.h == th_ && motion.w == tw_ && motion.h == th_, "the frame's sizes");
        if (tw_ != dw_ || th_ != dh_) {
            for (std::uint32_t y = 0; y < dh_; ++y) std::copy_n(motion.v.begin() + std::size_t(y) * tw_ * 4, std::size_t(dw_) * 4, motion.v.begin() + std::size_t(y) * dw_ * 4);
            motion.w = dw_; motion.h = dh_; motion.v.resize(std::size_t(dw_) * dh_ * 4);
        }
        // (a part of the picture given a motion of its own)
        const auto to_half = [](float f) { std::uint32_t u; std::memcpy(&u, &f, 4); const int e = int(u >> 23 & 255) - 112;
                                           return std::uint16_t(e <= 0 ? u >> 16 & 0x8000 : (u >> 16 & 0x8000) | e << 10 | (u >> 13 & 1023)); };
        for (std::uint32_t y = patch_.y * dh_ / h_; y < (patch_.y + patch_.h) * dh_ / h_; ++y)
            for (std::uint32_t x = patch_.x * dw_ / w_; x < (patch_.x + patch_.w) * dw_ / w_; ++x)
                for (int k = 0; k < 2; ++k) { auto& v = motion.v[(std::size_t(y) * motion.w + x) * 4 + k]; v = to_half(half(v) - float(patch_v_[k] / (k ? h_ : w_)) / patch_scale_[k]); }
        g_lap.end("reading");
        auto ht = upload_picture(g_, hudless), pt = fs::exists(prefix + "frame.f16") ? upload_picture(g_, picture) : ht;
        auto dt = upload_floats<float, 1>(g_, depth, DXGI_FORMAT_R32_FLOAT, half);
        auto mt = upload_floats<std::uint16_t, 2>(g_, motion, DXGI_FORMAT_R16G16_FLOAT, [](std::uint16_t v) { return v; });
        const GameCamera c = read_camera(cameras, which);

        Camera cam{};
        cam.valid = 1; cam.depth_inverted = 1; cam.near_plane = 1;
        std::memcpy(cam.view_to_clip, c.proj, 64);
        std::memcpy(cam.clip_to_prev_clip, c.back, 64);
        cam.mvec_scale[0] = c.mv[0]; cam.mvec_scale[1] = c.mv[1];
        cam.jitter[0] = c.proj[8] / 2 * float(dw_); cam.jitter[1] = -c.proj[9] / 2 * float(dh_);
        basis_ = {{b[0], b[1], b[2]}, normalize(Vec3{b[3], b[4], b[5]}), normalize(Vec3{b[6], b[7], b[8]}), normalize(Vec3{b[9], b[10], b[11]})};
        for (int i = 0; i < 3; ++i) { cam.pos[i] = float(b[i]); cam.right[i] = float(b[3 + i]); cam.up[i] = float(b[6 + i]); cam.fwd[i] = float(b[9 + i]); }
        cam.fov = 2 * std::atan(1 / c.proj[0]); cam.aspect = float(w_) / float(h_);

        g_lap.end("uploading");
        float limit = 0;
        ID3D12Resource* cover = nullptr;
        if (mask_.on) {
            vc::Frame f;
            f.depth = dt.Get(); f.motion = mt.Get(); f.picture = pt.Get();
            f.depth_ext = f.motion_ext = {0, 0, dw_, dh_}; f.out_w = w_; f.out_h = h_; f.picture_rect = {0, 0, w_, h_};
            std::memcpy(f.clip_to_prev, cam.clip_to_prev_clip, 64);
            for (int i = 0; i < 2; ++i) { f.mv_scale[i] = cam.mvec_scale[i]; f.jitter[i] = cam.jitter[i]; }
            f.by_depth = true; f.distance[0] = 1; f.guard_limit = dw_ * dh_ / adapters::kGapStray;
            cover = mask_.make(g_, f, limit);
            mask_frame_ = f; mask_depth_ = dt; mask_motion_ = mt; mask_picture_ = pt;  // (time_intake)
        }

        g_lap.end("mask");
        const std::uint64_t id = ++frame_id_;
        ID3D12GraphicsCommandList* l = g_.list.Get();
        const auto common = D3D12_RESOURCE_STATE_COMMON;
        producer_.on_constants(id, cam);
        producer_.on_tag(id, kDepth, dt.Get(), common, 0, 0, dw_, dh_, l);
        producer_.on_tag(id, kMotion, mt.Get(), common, 0, 0, dw_, dh_, l);
        producer_.on_tag(id, kHudless, ht.Get(), common, 0, 0, w_, h_, l);
        if (cover) producer_.on_tag(id, kViewmodel, cover, common, 0, 0, w_, h_, l);
        const auto token = producer_.begin_present(pt.Get(), l);
        need(SUCCEEDED(l->Close()), "the game's list");
        ID3D12CommandList* lists[] = {l};
        g_.queue->ExecuteCommandLists(1, lists);
        need(token != 0, "the frame published");
        producer_.finish_present(g_.queue.Get(), token);
        g_.wait();
        g_.alloc->Reset();
        l->Reset(g_.alloc.Get(), nullptr);

        Shared& sh = *producer_.shared();
        int slot = -1;
        for (int i = 0; i < kSlots; ++i) if (sh.slots[i].state == kReady && sh.slots[i].frame_id == id) slot = i;
        need(slot >= 0, "the frame's slot");
        if (cover) { sh.slots[slot].fp_depth[0] = limit; sh.slots[slot].fp_depth[1] = 1; }
        std::string error;
        if (!renderer_.session_open(sh.session) && !renderer_.open_session(sh.producer_pid, sh.session, error)) die("session: " + error);
        InterlockedExchange(&sh.slots[slot].state, kReading);
        slot_ = slot;
        renderer_.begin_intake();
        source_ = renderer_.ingest(sh, slot);
        need(source_.valid && source_.has_hudless && source_.has_ui && source_.has_depth, "the frame taken in");
        camera_ = cam;
        renderer_.analyze_motion(source_, cam.clip_to_prev_clip, cam.mvec_scale[0], cam.mvec_scale[1], true, true, true, false, id, 0.0f, true);
        if (fill_ && !renderer_.fill_behind_hands(source_, cam.clip_to_prev_clip, true, false)) std::printf("not filled: %s\n", renderer_.fill_note().c_str());
        if (objects_) {
            find_objects();
            std::printf("objects: %u depth pixels moving (as of the frame before) %s\n", renderer_.objects().moving(), renderer_.objects().note().c_str());
        }
        renderer_.submit_work();
        renderer_.wait_idle();
        for (auto& s : sh.slots) InterlockedCompareExchange(&s.state, kFree, kReading);
        std::memcpy(projection_.data(), c.proj, 64);
        first_ = true;
        g_lap.end("taking in");
        std::printf("frame %s: mask %d, intake %.3f ms GPU\n", prefix.c_str(), int(source_.has_viewmodel), renderer_.last_intake_gpu_ms());
    }

    void warp(const std::string& name, double yaw, double pitch, double side, double ahead, bool keep) {
        g_lap.start();
        auto* list = renderer_.begin_frame();
        LatewarpInputs in = renderer_.latewarp_inputs(source_, true);
        in.depth_inverted = true;
        CameraBasis to = apply_rotation(basis_, {0, 0, 1}, yaw, pitch, basis_.pos);
        to.pos = to.pos + to.right * side + to.fwd * ahead;
        NvidiaFramePrepInput np{};
        np.trusted_hud_layers = true; np.viewmodel_enabled = true; np.source_ui_from_hudless = source_.ui_from_hudless;
        np.exact_viewmodel_mask = renderer_.viewmodel_cover_mask(source_); np.color_rect = source_.color_rect;
        prepare_nvidia_frame(in, np, log_);
        if (fill_) need(renderer_.use_filled(source_, in), "the filled picture");
        if (objects_) renderer_.carry_objects(in, carry_);
        NvidiaSubmitInput si{};
        si.list = list; si.inputs = &in; si.first_eval = first_; si.module_logged = true;
        si.target_view = view_matrix(to, basis_.pos); si.source_view = view_matrix(basis_, basis_.pos); si.projection = projection_;
        const auto done = submit_nvidia_frame(latewarp_, si);
        if (!done.warped) die("not warped: " + latewarp_.status());
        first_ = false;
        renderer_.finish_frame(true, 0, true);
        need(renderer_.wait_idle(), "the GPU");
        g_lap.end("warping");
        if (!keep) return;
        std::vector<std::uint16_t> px;
        std::uint32_t w = 0, h = 0;
        need(renderer_.read_back(1, px, w, h), "the output");
        if (crop_.w) {
            std::vector<std::uint16_t> part(std::size_t(crop_.w) * crop_.h * 4);
            for (std::uint32_t y = 0; y < crop_.h; ++y) std::memcpy(&part[std::size_t(y) * crop_.w * 4], &px[(std::size_t(crop_.y + y) * w + crop_.x) * 4], std::size_t(crop_.w) * 8);
            px.swap(part); w = crop_.w; h = crop_.h;
        }
        g_lap.end("reading back");
        save(out_ / (name + ".f16"), px, w, h);
        g_lap.end("writing");
    }
    void patch(const Rect2& r, double vx, double vy, double sx, double sy) { patch_ = r; patch_v_[0] = vx; patch_v_[1] = vy; patch_scale_[0] = float(sx); patch_scale_[1] = float(sy); }
    void find_objects() {
        need(renderer_.find_objects(source_, camera_.clip_to_prev_clip, camera_.mvec_scale[0], camera_.mvec_scale[1], 1.0, true, false), "the moving things");
    }
    // The moving things' own GPU time, n in a row: found once a game frame, moved on once a refresh.
    void time_objects(int n) {
        auto lap = [&](bool find) {
            LARGE_INTEGER a, b, f; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a);
            for (int i = 0; i < n; i += 20) {
                renderer_.begin_frame();
                for (int k = 0; k < 20; ++k) {
                    if (find) { find_objects(); continue; }
                    LatewarpInputs in = renderer_.latewarp_inputs(source_, true);
                    if (fill_) { in.no_warp_mask = renderer_.viewmodel_cover_mask(source_); renderer_.use_filled(source_, in); }
                    renderer_.carry_objects(in, 0.5);
                }
                renderer_.submit_work();
            }
            need(renderer_.wait_idle(), "the GPU"); QueryPerformanceCounter(&b);
            return double(b.QuadPart - a.QuadPart) * 1000 / double(f.QuadPart) / n;
        };
        lap(true);  // (the clocks up)
        const double found = lap(true);
        lap(false);
        std::printf("GPU objects: found %.4f ms each, moved on %.4f ms each (%u depth pixels moving)\n", found, lap(false), renderer_.objects().moving());
    }
    void crop(const Rect2& r) { need(r.x + r.w <= w_ && r.y + r.h <= h_, "the crop"); crop_ = r; }
    // A texture of the renderer's written out (read_back's numbers: 19 the HUD-less picture, 26 the UI layer).
    void dump(const std::string& name, int which) {
        std::vector<std::uint16_t> px;
        std::uint32_t w = 0, h = 0;
        need(renderer_.read_back(which, px, w, h), "that texture");
        save(out_ / (name + ".f16"), px, w, h);
    }
    // The fill's own GPU time: n of them for the last frame, one after another with nothing between (so at the GPU's full clocks).
    void time_fill(int n) {
        const auto& cam = camera_;
        auto lap = [&](int count) {
            LARGE_INTEGER a, b, f; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a);
            for (int i = 0; i < count; i += 20) {
                renderer_.begin_frame();
                for (int k = 0; k < 20; ++k) need(renderer_.fill_behind_hands(source_, cam.clip_to_prev_clip, true, false), "the fill");
                renderer_.submit_work();
            }
            need(renderer_.wait_idle(), "the GPU"); QueryPerformanceCounter(&b);
            return double(b.QuadPart - a.QuadPart) * 1000 / double(f.QuadPart) / count;
        };
        lap(n);  // (the clocks up)
        std::printf("GPU fill: %.4f ms each\n", lap(n));
    }
    // Taking the last frame in again and again, as time_fill does it: the whole, then without its last parts, so each part is a difference.
    void time_intake(int n) {
        Shared& sh = *producer_.shared();
        auto lap = [&](int parts, int count) {
            LARGE_INTEGER a, b, f; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a);
            for (int i = 0; i < count; i += 10) {
                renderer_.begin_intake();
                for (int k = 0; k < 10; ++k) {
                    const IngestedSource s = renderer_.ingest(sh, slot_);
                    need(s.valid && s.has_ui, "the frame taken in again");
                    if (parts > 1) renderer_.analyze_motion(s, camera_.clip_to_prev_clip, camera_.mvec_scale[0], camera_.mvec_scale[1], true, true, true, false, frame_id_, 0.0f, true);
                    if (parts > 2) need(renderer_.fill_behind_hands(s, camera_.clip_to_prev_clip, true, false), "the fill");
                }
                renderer_.submit_work();
            }
            need(renderer_.wait_idle(), "the GPU"); QueryPerformanceCounter(&b);
            return double(b.QuadPart - a.QuadPart) * 1000 / double(f.QuadPart) / count;
        };
        lap(3, n);  // (the clocks up)
        for (int round = 0; round < 3; ++round) {
            const double one = lap(1, n), two = lap(2, n), all = lap(3, n);
            std::printf("GPU intake: %.4f ms - pictures, depth and motion %.4f, analysis %.4f, fill %.4f\n", all, one, two - one, all - two);
        }
        if (!mask_.on) return;
        vc::Frame f = mask_frame_;
        for (int round = 0; round < 3; ++round) {
            double ms[2] = {};
            for (int with = 0; with < 2; ++with) {
                LARGE_INTEGER a, b, q; QueryPerformanceFrequency(&q); QueryPerformanceCounter(&a);
                for (int i = 0; i < n; i += 10) {
                    for (int k = 0; k < 10; ++k) {
                        f.frame = mask_.id++;
                        need(vc::measure(f, g_.list.Get()), "the mask's measurement");
                        if (with) need(vc::cover(f, g_.list.Get()) != nullptr, "the mask");
                    }
                    g_.run();
                }
                QueryPerformanceCounter(&b);
                ms[with] = double(b.QuadPart - a.QuadPart) * 1000 / double(q.QuadPart) / n;
            }
            std::printf("GPU hands mask: %.4f ms - measuring %.4f, coverage %.4f\n", ms[1], ms[0], ms[1] - ms[0]);
        }
    }
    void cost(const char* what) {
        renderer_.begin_frame(); renderer_.submit_work(); renderer_.wait_idle();  // (the last one's stamps are read by the next)
        const auto u = renderer_.take_gpu_usage();
        std::printf("GPU %s: %u warps %.4f ms each, %u intakes %.4f ms each\n", what, u.warps, u.warps ? u.warp_ms / u.warps : 0.0, u.intakes, u.intakes ? u.intake_ms / u.intakes : 0.0);
    }
    void end() { renderer_.wait_idle(); latewarp_.release_feature(); latewarp_.shutdown(); vc::reset(); }

private:
    fs::path latewarp_dir_, out_;
    std::uint32_t w_ = 0, h_ = 0, dw_ = 0, dh_ = 0, tw_ = 0, th_ = 0;
    Gpu g_;
    HWND window_ = nullptr;
    Producer producer_;
    Renderer renderer_;
    Latewarp12 latewarp_;
    Mask mask_;
    vc::Frame mask_frame_;
    ComPtr<ID3D12Resource> mask_depth_, mask_motion_, mask_picture_;
    int slot_ = -1;
    NvidiaHybridLogState log_{};
    IngestedSource source_{};
    Rect2 crop_{};
    CameraBasis basis_{};
    Mat4 projection_{};
    std::uint64_t frame_id_ = 100;
    bool first_ = true, fill_ = false, objects_ = false;
    double carry_ = 0.5, patch_v_[2] = {};
    float patch_scale_[2] = {1, 1};
    Rect2 patch_{};
    Camera camera_{};
};
}  // namespace

int wmain(int argc, wchar_t** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    fs::path latewarp, out, job;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::wstring a = argv[i];
        (a == L"--latewarp-dir" ? latewarp : a == L"--out" ? out : job) = argv[i + 1];
    }
    if (latewarp.empty() || out.empty() || job.empty()) { std::printf("usage: warp_bench --latewarp-dir <310.7 folder> --out <folder> --job <file>\n"); return 2; }
    fs::create_directories(out);
    std::ifstream f(job);
    need(bool(f), "the job file");
    auto bench = std::make_unique<Bench>(latewarp, out);
    for (std::string line; std::getline(f, line);) {
        std::istringstream s(line);
        std::string what, a, b, c;
        if (!(s >> what) || what[0] == '#') continue;
        bool ok = true;
        if (what == "size") { std::uint32_t v[6] = {}; ok = bool(s >> v[0] >> v[1] >> v[2] >> v[3]); if (ok) { s >> v[4] >> v[5]; bench->size(v[0], v[1], v[2], v[3], v[4], v[5]); } }
        else if (what == "mask") {
            s >> a;
            float margin = 0;
            if (a == "none") bench->mask(false, 0, 0);
            else { ok = bool(s >> margin); bench->mask(true, std::atoi(a.c_str()), margin); }
        } else if (what == "set") { double v = 0; ok = bool(s >> a >> v) && bench->apply_option(a, v); }
        else if (what == "frame") {
            double v[12];
            ok = bool(s >> a >> b >> c);
            for (double& x : v) ok = ok && bool(s >> x);
            if (ok) bench->frame(a, b, c, v);
        } else if (what == "warp") {
            double yaw = 0, pitch = 0, side = 0, ahead = 0;
            ok = bool(s >> a >> yaw >> pitch);
            if (s >> side >> ahead) {} else s.clear();
            s >> b;
            if (ok) bench->warp(a, yaw, pitch, side, ahead, b != "discard");
        } else if (what == "dump") { int which = 0; ok = bool(s >> a >> which); if (ok) bench->dump(a, which); }
        else if (what == "objects_time") { int n = 0; ok = bool(s >> n); if (ok) bench->time_objects(n); }
        else if (what == "patch") { Rect2 r; double v[4]; ok = bool(s >> r.x >> r.y >> r.w >> r.h >> v[0] >> v[1] >> v[2] >> v[3]); if (ok) bench->patch(r, v[0], v[1], v[2], v[3]); }
        else if (what == "fill_time") { int n = 0; ok = bool(s >> n); if (ok) bench->time_fill(n); }
        else if (what == "intake_time") { int n = 0; ok = bool(s >> n); if (ok) bench->time_intake(n); }
        else if (what == "crop") { Rect2 r; ok = bool(s >> r.x >> r.y >> r.w >> r.h); if (ok) bench->crop(r); }
        else if (what == "cost") { s >> a; bench->cost(a.c_str()); }
        else ok = false;
        if (!ok) die("job line: " + line);
    }
    bench->end();
    g_lap.print();
    std::printf("DONE\n");
    std::fflush(stdout);
    std::_Exit(0);  // (the window, NGX and the shared memory go with the process)
}
