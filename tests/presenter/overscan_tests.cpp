// E137: overscan, end to end on the GPU - a game that draws a wider view, through fw::Producer, the presenter's Renderer and Latewarp, judged on
// the picture as presented against the same world drawn straight at the narrow view. Without a Latewarp 310.7 nothing is warped here.
//   overscan_tests [--latewarp-dir <folder>]
//   overscan_tests --dump <file>      nothing judged: a hash of every presented picture at 0%, to compare two builds (compiles before E137 too)
//   overscan_tests --cost             the final pass at 3440x1440, timestamps (nothing else may use the GPU)
//   overscan_tests --pictures <dir>   what is judged, as .ppm
#include "addon/transport/producer.hpp"
#include "support/gpu_test_helpers.hpp"
#include "presenter/camera/pose.hpp"
#include "presenter/render/renderer.hpp"
#if __has_include("shared/overscan.hpp")
#include "shared/overscan.hpp"
#define OVERSCAN 1
#else
#define OVERSCAN 0
#endif
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace fw;
using Microsoft::WRL::ComPtr;

namespace {
int g_failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++g_failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)
constexpr double kDeg = 3.14159265358979323846 / 180.0;
const double kTan = std::tan(75.0 * 0.5 * kDeg);  // the view the player is to see, up and down

struct Rgb { float r = 0, g = 0, b = 0; };
struct Image {
    UINT w = 0, h = 0;
    std::vector<Rgb> px;
    std::vector<std::uint64_t> raw;
    const Rgb& at(int x, int y) const { return px[std::size_t(y) * w + x]; }
    Rgb& at(int x, int y) { return px[std::size_t(y) * w + x]; }
};
struct Box { int x0, y0, x1, y1; Rgb c; float a; bool has(int x, int y) const { return x >= x0 && x < x1 && y >= y0 && y < y1; } };

// The world, by direction: soft waves (a period of about 10 pixels at the finest) and bright dots every 4 degrees. All of it far away: turning only.
constexpr double kDotEvery = 4.0;
Rgb world(double x, double y, double z, double peak) {
    const double yaw = std::atan2(x, z) / kDeg, pitch = std::atan2(y, std::hypot(x, z)) / kDeg;
    const double a = std::sin(yaw * 7.3) * std::sin(pitch * 6.1), b = std::sin(yaw * 1.1 + 1) * std::cos(pitch * 1.7), c = std::sin((yaw + pitch) * 3.1);
    Rgb o{float(0.32 + 0.14 * a + 0.1 * b), float(0.34 + 0.12 * c + 0.1 * b), float(0.36 + 0.1 * a - 0.1 * c)};
    const double dy = yaw - kDotEvery * std::round(yaw / kDotEvery), dp = pitch - kDotEvery * std::round(pitch / kDotEvery);
    const double cosp = std::cos(pitch * kDeg), k = std::exp(-(dy * dy * cosp * cosp + dp * dp) / (2 * 0.17 * 0.17));
    o.r += float((peak - o.r) * k); o.g += float((peak - o.g) * k); o.b += float((peak - o.b) * k);
    return o;
}
Image draw(UINT w, UINT h, double tan_y, double yaw_deg, double peak = 0.95) {
    Image im; im.w = w; im.h = h; im.px.resize(std::size_t(w) * h);
    const double tan_x = tan_y * w / h, c = std::cos(yaw_deg * kDeg), s = std::sin(yaw_deg * kDeg);
    std::vector<std::thread> pool;
    const unsigned n = std::max(2u, std::thread::hardware_concurrency() / 2);
    for (unsigned t = 0; t < n; ++t) pool.emplace_back([&, t] {
        for (UINT y = t; y < h; y += n) for (UINT x = 0; x < w; ++x) {
            Rgb sum;
            for (int k = 0; k < 4; ++k) {
                const double u = ((x + 0.25 + 0.5 * (k & 1)) / w * 2 - 1) * tan_x, v = (1 - (y + 0.25 + 0.5 * (k >> 1)) / h * 2) * tan_y;
                const Rgb p = world(u * c + s, v, c - u * s, peak);
                sum.r += p.r / 4; sum.g += p.g / 4; sum.b += p.b / 4;
            }
            im.at(x, y) = sum;
        }
    });
    for (auto& t : pool) t.join();
    return im;
}

struct Setup { UINT w = 1280, h = 720, px = 0, py = 0, pw = 1280, ph = 720; DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM; UINT space = 0; };
enum Hud { kNoHud, kPair, kHudlessOnly, kUnknown };  // the HUD-less picture and the game's layer, the HUD-less picture alone, neither

std::uint16_t half(float v) {
    std::uint32_t f; std::memcpy(&f, &v, 4);
    const std::uint32_t s = (f >> 16) & 0x8000; const int e = int((f >> 23) & 255) - 112; const std::uint32_t m = f & 0x7fffff;
    return e <= 0 ? std::uint16_t(s) : std::uint16_t(s | (std::uint32_t(e) << 10) | (m >> 13));
}
struct Hands : FrameTap {
    ID3D12Resource* cover = nullptr;
    void tagged(std::uint64_t, Tex, ID3D12Resource*, D3D12_RESOURCE_STATES, const TexInfo&, ID3D12GraphicsCommandList*) override {}
    bool presenting(const Present&, Cover& c) override { c = {cover, 0.0f, 0.02f}; return cover != nullptr; }
};

struct Test {
    Hands hands;
    fw_test::GpuContext game, own;
    Producer producer;
    Renderer renderer;
    Latewarp12 latewarp;
    HWND window = nullptr;
    Setup s{};
    double zoom = 1;       // what the game draws wider by
    double percent = 0;    // ...and the setting
    double peak = 0.95;
    bool warps = false, menu = false;
    std::vector<Box> hud;
    Box hand{560, 520, 760, 720, {0.15f, 0.2f, 0.75f}, 1};  // (in the wide picture)
    bool with_hands = false;
    ComPtr<ID3D12Resource> depth, motion, cover, bench;
    ComPtr<ID3D12Fence> bench_fence;
    UINT64 bench_value = 0;
    std::uint64_t frame = 1;
    IngestedSource src;
    Mat4 projection{};
    CameraBasis base{{0, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 0}}, now = base;
    ID3D12GraphicsCommandList* list = nullptr;
    Image shown_frame, shown_hudless;  // (as the game stored them)
#if OVERSCAN
    OverscanRule::View view = OverscanRule::kWhole;
#endif

    void use(const Setup& n) {
        renderer.wait_idle(); game.wait();
        s = n;
        producer.set_swapchain(window, s.w, s.h, s.format, s.space);
        renderer.resize(s.w, s.h);
        renderer.set_output(s.format, s.space);
        depth = game.upload_texture<float>(DXGI_FORMAT_R32_FLOAT, s.pw / 2, s.ph / 2, [&](UINT x, UINT y) {
            return with_hands && hand.has(int(x) * 2, int(y) * 2) ? 0.5f : 0.001f; }, D3D12_RESOURCE_STATE_COMMON);
        motion = game.upload_texture<std::uint32_t>(DXGI_FORMAT_R16G16_FLOAT, s.pw / 2, s.ph / 2, [](UINT, UINT) { return 0u; }, D3D12_RESOURCE_STATE_COMMON);
        cover = game.upload_texture<std::uint8_t>(DXGI_FORMAT_R8_UNORM, s.pw, s.ph, [&](UINT x, UINT y) { return std::uint8_t(hand.has(x, y) ? 255 : 0); }, D3D12_RESOURCE_STATE_COMMON);
        D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC t{}; t.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; t.Width = s.w; t.Height = s.h; t.DepthOrArraySize = 1;
        t.MipLevels = 1; t.Format = renderer.swap_format(); t.SampleDesc.Count = 1;
        bench.Reset();
        renderer.device()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &t, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&bench));
    }
    ComPtr<ID3D12Resource> texture(Image& im, D3D12_RESOURCE_STATES state) {  // (what is stored left in im)
        const auto unit = [](float v, float n) { return std::round(std::clamp(v, 0.0f, 1.0f) * n); };
        im.raw.resize(im.px.size());
        for (std::size_t i = 0; i < im.px.size(); ++i) {
            Rgb& p = im.px[i];
            if (s.format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                const std::uint64_t r = half(p.r), g = half(p.g), b = half(p.b), one = half(1);
                im.raw[i] = r | g << 16 | b << 32 | one << 48;
                p = {fw_test::half_to_float(std::uint16_t(r)), fw_test::half_to_float(std::uint16_t(g)), fw_test::half_to_float(std::uint16_t(b))};
            } else {
                const bool ten = s.format == DXGI_FORMAT_R10G10B10A2_UNORM;
                const float n = ten ? 1023.0f : 255.0f;
                const Rgb q{unit(p.r, n), unit(p.g, n), unit(p.b, n)};
                im.raw[i] = ten ? std::uint32_t(q.r) | std::uint32_t(q.g) << 10 | std::uint32_t(q.b) << 20 | 3u << 30
                                : std::uint32_t(q.r) | std::uint32_t(q.g) << 8 | std::uint32_t(q.b) << 16 | 255u << 24;
                p = {q.r / n, q.g / n, q.b / n};
            }
        }
        if (s.format == DXGI_FORMAT_R16G16B16A16_FLOAT)
            return game.upload_texture<std::uint64_t>(s.format, im.w, im.h, [&](UINT x, UINT y) { return im.raw[std::size_t(y) * im.w + x]; }, state);
        return game.upload_texture<std::uint32_t>(s.format, im.w, im.h, [&](UINT x, UINT y) { return std::uint32_t(im.raw[std::size_t(y) * im.w + x]); }, state);
    }
    Image read(ID3D12Resource* r) {
        Image im; const auto d = r->GetDesc(); im.w = UINT(d.Width); im.h = d.Height; im.px.resize(std::size_t(im.w) * im.h);
        if (d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
            im.raw = own.read_texture<std::uint64_t>(r, D3D12_RESOURCE_STATE_COMMON);
            for (std::size_t i = 0; i < im.px.size(); ++i) im.px[i] = {fw_test::half_to_float(std::uint16_t(im.raw[i])), fw_test::half_to_float(std::uint16_t(im.raw[i] >> 16)), fw_test::half_to_float(std::uint16_t(im.raw[i] >> 32))};
        } else {
            const auto raw = own.read_texture<std::uint32_t>(r, D3D12_RESOURCE_STATE_COMMON);
            im.raw.assign(raw.begin(), raw.end());
            const bool ten = d.Format == DXGI_FORMAT_R10G10B10A2_UNORM, bgr = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM;
            for (std::size_t i = 0; i < raw.size(); ++i) {
                const std::uint32_t v = raw[i];
                im.px[i] = ten ? Rgb{(v & 1023) / 1023.0f, (v >> 10 & 1023) / 1023.0f, (v >> 20 & 1023) / 1023.0f} : Rgb{(v & 255) / 255.0f, (v >> 8 & 255) / 255.0f, (v >> 16 & 255) / 255.0f};
                if (bgr) std::swap(im.px[i].r, im.px[i].b);
            }
        }
        return im;
    }
    // One game frame drawn with the camera turned by `yaw`, published and taken in; not presented yet.
    void step(Hud kind, double yaw = 0) {
        const Shared& sh = *producer.shared();
        for (int i = 0; i < kSlots; ++i) const_cast<Shared&>(sh).slots[i].state = kFree;
        const std::uint64_t id = frame++;
        Image clean = draw(s.pw, s.ph, kTan * zoom, yaw, peak);
        if (with_hands) for (int y = hand.y0; y < hand.y1; ++y) for (int x = hand.x0; x < hand.x1; ++x) clean.at(x, y) = hand.c;
        auto hudless = texture(clean, D3D12_RESOURCE_STATE_COMMON);
        Image whole; whole.w = s.w; whole.h = s.h; whole.px.resize(std::size_t(s.w) * s.h);
        for (UINT y = 0; y < s.ph; ++y) for (UINT x = 0; x < s.pw; ++x) whole.at(x + s.px, y + s.py) = clean.at(x, y);
        std::vector<std::uint32_t> ui(std::size_t(s.pw) * s.ph);
        if (kind != kNoHud) for (const Box& b : hud) for (int y = b.y0; y < b.y1; ++y) for (int x = b.x0; x < b.x1; ++x) {
            Rgb& p = whole.at(x + s.px, y + s.py);
            p = {p.r * (1 - b.a) + b.c.r * b.a, p.g * (1 - b.a) + b.c.g * b.a, p.b * (1 - b.a) + b.c.b * b.a};
            const auto q = [&](float v) { return std::uint32_t(std::lround(v * b.a * 255)); };
            ui[std::size_t(y) * s.pw + x] = q(b.c.r) | q(b.c.g) << 8 | q(b.c.b) << 16 | q(1) << 24;
        }
        auto back = texture(whole, D3D12_RESOURCE_STATE_PRESENT);
        auto layer = game.upload_texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, s.pw, s.ph, [&](UINT x, UINT y) { return ui[std::size_t(y) * s.pw + x]; }, D3D12_RESOURCE_STATE_COMMON);
        shown_frame = std::move(whole); shown_hudless = std::move(clean);

        const double aspect = double(s.pw) / s.ph, m = 1 / (kTan * zoom);
        const float p[16] = {float(m / aspect), 0, 0, 0, 0, float(m), 0, 0, 0, 0, 0, 1, 0, 0, 10.0f, 0};
        std::memcpy(projection.data(), p, sizeof(p));
        const CameraBasis before = now;
        now = apply_rotation(base, {0, 0, 1}, yaw * kDeg, 0, base.pos);
        Camera cam{};
        std::memcpy(cam.view_to_clip, projection.data(), sizeof(cam.view_to_clip));
        const auto put = [](float* d, const Vec3& v) { d[0] = float(v.x); d[1] = float(v.y); d[2] = float(v.z); };
        put(cam.right, now.right); put(cam.up, now.up); put(cam.fwd, now.fwd);
        cam.near_plane = 10.0f; cam.fov = float(2 * std::atan(1 / m)); cam.aspect = float(aspect); cam.depth_inverted = 1;
        {   // clip -> clip of the frame before: a turn alone
            const double tx = kTan * zoom * aspect, ty = kTan * zoom;
            const auto dot3 = [](const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
            const Vec3 a[3] = {now.right, now.up, now.fwd}, b[3] = {before.right, before.up, before.fwd};
            double r[3][3]; for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) r[i][j] = dot3(a[i], b[j]);
            // row (x, y, z, w) -> view = (x tx, y ty, w), z = near / w kept through the fourth column
            const double in[3] = {tx, ty, 1};
            for (int i = 0; i < 3; ++i) { const int row = i == 2 ? 3 : i; cam.clip_to_prev_clip[row * 4 + 0] = float(in[i] * r[i][0] / tx); cam.clip_to_prev_clip[row * 4 + 1] = float(in[i] * r[i][1] / ty); cam.clip_to_prev_clip[row * 4 + 3] = float(in[i] * r[i][2]); }
            cam.clip_to_prev_clip[10] = 1;
        }
        producer.on_constants(id, cam);
        auto* l = game.list.Get();
        producer.on_tag(id, kDepth, depth.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, s.pw / 2, s.ph / 2, l);
        producer.on_tag(id, kMotion, motion.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, s.pw / 2, s.ph / 2, l);
        if (kind == kPair || kind == kHudlessOnly || kind == kNoHud) producer.on_tag(id, kHudless, hudless.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, s.pw, s.ph, l);
        if (kind == kPair) producer.on_tag(id, kUi, layer.Get(), D3D12_RESOURCE_STATE_COMMON, 0, 0, s.pw, s.ph, l);
        const auto token = producer.begin_present(back.Get(), l);
        game.submit();
        producer.finish_present(game.queue.Get(), token);
        game.wait(); game.open();
        int slot = -1;
        for (int i = 0; i < kSlots; ++i) if (sh.slots[i].state == kReady && sh.slots[i].frame_id == id) slot = i;
        EXPECT(token && slot >= 0, "frame %llu published", static_cast<unsigned long long>(id));
        list = renderer.begin_frame();
#if OVERSCAN
        renderer.set_overscan_intake(percent > 0, !menu, false);
#endif
        src = slot >= 0 ? renderer.ingest(sh, slot) : IngestedSource{};
        EXPECT(src.valid && src.has_depth, "frame %llu taken in", static_cast<unsigned long long>(id));
#if OVERSCAN
        if (percent > 0) EXPECT(renderer.prepare_overscan(), "the pass is made");
        view = !(percent > 0) ? OverscanRule::kWhole : src.has_hudless && src.has_ui ? OverscanRule::kSplit : OverscanRule::kWhole;
        renderer.set_overscan(view, menu);
        renderer.set_overscan_percent(float(percent));
#endif
        if (with_hands) renderer.fill_behind_hands(src, cam.clip_to_prev_clip, true, false);
        else renderer.skip_filled();
    }
    // The last frame from a camera turned by `yaw` more, as presented.
    Image show(double yaw, bool warp = true) {
        const CameraBasis target = apply_rotation(base, {0, 0, 1}, yaw * kDeg, 0, base.pos);
        bool ok = false;
        if (warp && warps) {
            auto in = renderer.latewarp_inputs(src, true);
            in.depth_inverted = true;
            in.ui_premultiplied = src.ui_from_hudless;
            if (with_hands) { in.no_warp_mask = renderer.viewmodel_cover_mask(src); in.mask_rect = src.color_rect; EXPECT(renderer.use_filled(src, in), "the scenery behind the hands is used (%s)", renderer.fill_note().c_str()); }
            ok = latewarp.evaluate(list, in, true, view_matrix(target, {}), view_matrix(now, {}), projection);
            EXPECT(ok, "evaluate: %s", latewarp.status().c_str());
        }
        renderer.set_bench_copy(bench.Get(), bench_fence.Get(), ++bench_value);
        renderer.finish_frame(ok, 0);
        renderer.wait_idle();
        list = renderer.begin_frame();  // (the same frame can be shown again)
        return read(bench.Get());
    }
    void done() { renderer.skip_frame(); renderer.wait_idle(); }  // (the list show left open)
};

double level(const Rgb& p) { return (p.r + p.g + p.b) / 3; }
// Error against a picture, PSNR (of values up to 1) over a box, the HUD's and the hands' pixels left out.
double psnr(const Image& a, const Image& b, const std::vector<Box>& not_there, int x0, int y0, int x1, int y1) {
    double sum = 0, n = 0;
    for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x) {
        bool out = false;
        for (const Box& o : not_there) out |= o.has(x, y);
        if (out) continue;
        const Rgb &p = a.at(x, y), &q = b.at(x, y);
        sum += (p.r - q.r) * (p.r - q.r) + (p.g - q.g) * (p.g - q.g) + (p.b - q.b) * (p.b - q.b); n += 3;
    }
    return n ? 10 * std::log10(1 / std::max(sum / n, 1e-10)) : 0;
}
// The dots of the world, where they are in `im` against where they are in the picture they should be in: the mean and largest distance in pixels.
// (each measured in both pictures the same way: centre of what is brighter than half)
struct Places { double most = 0, mean = 0; int n = 0, lost = 0; double x = 0, y = 0; };
Places places(const Image& im, const Image& truth, double yaw, const std::vector<Box>& not_there) {
    Places r;
    const double ty = kTan, tx = kTan * im.w / im.h;
    const auto centre = [](const Image& a, double x, double y, double& cx, double& cy) {
        double sx = 0, sy = 0, n = 0;
        for (int j = int(y) - 6; j <= int(y) + 6; ++j) for (int i = int(x) - 6; i <= int(x) + 6; ++i) {
            const double v = std::max(0.0, level(a.at(i, j)) - 0.62); sx += v * (i + 0.5); sy += v * (j + 0.5); n += v; }
        cx = sx / n; cy = sy / n; return n > 0.5;
    };
    for (double p = -40; p <= 40; p += kDotEvery) for (double a = -72; a <= 72; a += kDotEvery) {
        const double d = (a - yaw) * kDeg, z = std::cos(p * kDeg) * std::cos(d);
        if (z <= 0.1) continue;
        const double x = (std::cos(p * kDeg) * std::sin(d) / z / tx * 0.5 + 0.5) * im.w, y = (0.5 - std::sin(p * kDeg) / z / ty * 0.5) * im.h;
        if (x < 9 || y < 9 || x > im.w - 9 || y > im.h - 9) continue;
        bool hidden = false;
        for (const Box& o : not_there) hidden |= x > o.x0 - 9 && x < o.x1 + 9 && y > o.y0 - 9 && y < o.y1 + 9;
        if (hidden) continue;
        double ax, ay, bx, by;
        if (!centre(truth, x, y, bx, by)) continue;
        if (!centre(im, x, y, ax, ay)) { ++r.lost; r.x = x; r.y = y; continue; }
        const double e = std::hypot(ax - bx, ay - by);
        r.most = std::max(r.most, e); r.mean += e; ++r.n;
    }
    if (r.n) r.mean /= r.n;
    return r;
}
void save(const Image& im, const std::filesystem::path& to) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, to.c_str(), L"wb") || !f) return;
    std::fprintf(f, "P6 %u %u 255\n", im.w, im.h);
    for (const Rgb& p : im.px) for (float v : {p.r, p.g, p.b}) std::fputc(int(std::lround(std::clamp(v, 0.0f, 1.0f) * 255)), f);
    std::fclose(f);
}
const std::vector<Box> kHudBoxes = {{0, 0, 90, 26, {0, 0.9f, 0.1f}, 1}, {1190, 694, 1280, 720, {0.9f, 0.1f, 0}, 1}, {0, 340, 40, 460, {1, 1, 1}, 0.5f},
                                    {1170, 60, 1280, 130, {0, 0, 0}, 0.5f}, {630, 359, 650, 361, {1, 1, 1}, 1}, {639, 350, 641, 370, {1, 1, 1}, 1}};

#if OVERSCAN
void rule() {
    using R = OverscanRule;
    EXPECT(std::fabs(overscan_fov(75, 5) - 80.34) < 0.01 && std::fabs(overscan_fov(75, 10) - 85.27) < 0.01 && std::fabs(overscan_fov(75, 0) - 75) < 1e-9, "the field of view for 5%%: %.2f, 10%%: %.2f", overscan_fov(75, 5), overscan_fov(75, 10));
    EXPECT(overscan_zoom(-3) == 1 && overscan_zoom(1e9) == 1.2 && overscan_zoom(NAN) == 1, "the setting is held to 0 to 10");
    R r; R::Frame f; f.time = 0;
    const auto run = [&](int n) { R::View v = r.view(); while (n--) { f.time += 0.02; v = r.step(f); } return v; };
    f.layers = true;
    EXPECT(run(100) == R::kWhole && r.state() == kOverscanOff && !r.on(), "0%%: nothing");
    f.percent = 5;
    EXPECT(run(R::kFirst - 1) == R::kWhole && r.state() == kOverscanLooking && run(1) == R::kSplit && r.state() == kOverscanOn, "begins once the HUD has come apart for some frames");
    f.layers = false;
    EXPECT(run(20) == R::kCropped, "a frame in play without the layer: the same zoom");
    f.layers = true; EXPECT(run(1) == R::kSplit, "and on");
    f.layers = false; f.in_play = false;
    EXPECT(run(500) == R::kWhole && r.on() && r.state() == kOverscanMenu, "a menu without a layer is never cut");
    f.layers = true; EXPECT(run(1) == R::kSplit, "a menu with one: the zoom stays");
    f.in_play = true; EXPECT(run(1) == R::kSplit, "back in play at once");
    f.effects = true; EXPECT(run(3) == R::kWhole && r.state() == kOverscanEffects && r.on(), "effects over the HUD: whole");
    f.effects = false; EXPECT(run(1) == R::kSplit, "...and back");
    f.layers = false; EXPECT(run(60) == R::kWhole && !r.on() && r.state() == kOverscanNoHud, "gone for longer: let go");
    f.layers = true;
    EXPECT(run(R::kFirst * 4 - 1) == R::kWhole && run(1) == R::kSplit, "the next time it takes four times as long to begin");
    int switches = 0; R::View last = r.view();
    for (int i = 0; i < 6000; ++i) { f.layers = i / 50 % 2; const auto v = run(1); switches += (v == R::kWhole) != (last == R::kWhole); last = v; }
    EXPECT(switches <= 10, "a HUD that comes and goes does not make the zoom jump all the time (%d jumps in 2 minutes)", switches);
    f.use_layers = false; EXPECT(run(1) == R::kWhole && r.state() == kOverscanHudOption, "Keep the HUD still off: not in use");
    f.use_layers = true; f.ready = false; EXPECT(run(1) == R::kWhole && r.state() == kOverscanFailed, "no pass: not in use");
    f.ready = true; EXPECT(run(3000) == R::kSplit, "in use again");
    f.scrgb = true; EXPECT(run(1000) == R::kWhole && !r.on() && r.state() == kOverscanScRgb, "a picture in scRGB: refused");
}

void judge(Test& t, const std::filesystem::path& pictures, int part) {
    const auto strip = [](int w, double percent) { return int(std::ceil(w * percent / 100)); };
    struct Kind { const char* name; Setup s; double peak; float step; };
    const Kind kinds[] = {{"8 bits", {}, 0.95, 1 / 255.0f},
                          {"10 bits, HDR10", {1280, 720, 0, 0, 1280, 720, DXGI_FORMAT_R10G10B10A2_UNORM, 12}, 0.95, 1 / 1023.0f},
                          {"scRGB", {1280, 720, 0, 0, 1280, 720, DXGI_FORMAT_R16G16B16A16_FLOAT, 1}, 3.0, 1 / 255.0f}};
    std::vector<Box> crosses = kHudBoxes;
    for (const Kind& k : kinds) for (const Hud hud : {kPair, kHudlessOnly}) {
        if (part >= 0 && part != &k - kinds) continue;
        // KNOWN GAP: where the scenery is brighter than a solid white HUD (over 1.0), the opacity taken from the game's two pictures comes out too low
        // and the scenery shows through: 12 pixels of the crosshair here, off by up to 0.2. OverscanRule refuses scRGB for it. --part 2 shows it, and fails.
        if (part < 0 && k.peak > 1) { if (hud == kPair) std::printf("scRGB: not judged here, refused by OverscanRule (known gap, --part 2)\n"); continue; }
        t.use(k.s); t.peak = k.peak; t.hud = kHudBoxes;
        const std::string name = std::string(k.name) + (hud == kPair ? ", the game's own layer" : ", the layer from two pictures");
        const Image still_truth = draw(1280, 720, kTan, 0, k.peak);
        for (const double pct : {2.0, 5.0, 10.0}) {
            if (pct == 2 && &k != kinds) continue;
            t.percent = pct; t.zoom = overscan_zoom(pct);
            t.step(hud);
            EXPECT(t.src.has_hudless && t.src.has_ui, "%s: the HUD comes apart", name.c_str());
            const Image flat = t.show(0, false), still = t.warps ? t.show(0) : flat;
            const Places a = places(flat, still_truth, 0, crosses), b = places(still, still_truth, 0, crosses);
            std::printf("%s, %.0f%%: places off by %.3f px at most (mean %.3f, %d dots), warped %.3f; standing %.1f dB\n", name.c_str(), pct, a.most, a.mean, a.n, b.most,
                        psnr(still, still_truth, crosses, 0, 0, 1280, 720));
            EXPECT(a.n > 100 && a.most < 0.1 && b.most < 0.1, "%s, %.0f%%: every place within 0.1 px (%.3f, warped %.3f)", name.c_str(), pct, a.most, b.most);
            // the HUD: solid parts the game's very bytes; see-through ones the game's blend over what is there now
            for (const Image* im : {&flat, &still}) {
                int other = 0; double worst = 0;
                for (const Box& o : kHudBoxes) for (int y = o.y0; y < o.y1; ++y) for (int x = o.x0; x < o.x1; ++x) {
                    bool top = &o == &kHudBoxes.back() || !kHudBoxes.back().has(x, y);
                    if (!top) continue;
                    if (o.a == 1) {
                        const std::uint64_t has = im->raw[std::size_t(y) * 1280 + x], game = t.shown_frame.raw[std::size_t(y) * 1280 + x];
                        // (scRGB in half floats: the layer's opacity comes out up to a step of 0.0005 under 1, before E137 too: that much of the scenery shows through)
                        const Rgb &u = im->at(x, y), &v = t.shown_frame.at(x, y);
                        const bool same = k.peak > 1 ? std::max({std::fabs(u.r - v.r), std::fabs(u.g - v.g), std::fabs(u.b - v.b)}) < 0.001 : has == game;
                        if (!same && !other++) std::printf("  (%d, %d): %016llx, the game's %016llx\n", x, y, static_cast<unsigned long long>(has), static_cast<unsigned long long>(game));
                    }
                    else if (hud == kPair) {
                        const Rgb &g = im->at(x, y), &w = still_truth.at(x, y);
                        worst = std::max({worst, std::fabs(g.r - (w.r * 0.5 + o.c.r * 0.5)), std::fabs(g.g - (w.g * 0.5 + o.c.g * 0.5)), std::fabs(g.b - (w.b * 0.5 + o.c.b * 0.5))});
                    }
                }
                EXPECT(other == 0, "%s, %.0f%%: %d solid HUD pixels are not the game's", name.c_str(), pct, other);
                if (hud == kPair && k.peak < 1) EXPECT(worst < 0.06, "%s, %.0f%%: the see-through HUD over the scenery now there is off by %.3f", name.c_str(), pct, worst);
            }
            if (!t.warps) { t.done(); continue; }
            // turning: the margin at the edge is this many degrees
            const double tx = kTan * 1280 / 720, margin = (std::atan(tx * t.zoom) - std::atan(tx)) / kDeg;
            const int m = strip(1280, pct);
            for (const double yaw : {margin * 0.9, -margin * 0.9, margin * 1.6}) {
                const Image got = t.show(yaw), truth = draw(1280, 720, kTan, yaw, k.peak);
                const bool inside = std::fabs(yaw) < margin;
                // (turned right by more than the margin: only the strip at the right that far is new - the rest is as inside)
                const double reach = (std::tan(std::atan(tx) + yaw * kDeg) - tx * t.zoom) / 1;  // (tangent past the wide picture's edge)
                const int lost = reach > 0 ? int(std::ceil((tx - std::tan(std::atan(tx * t.zoom) - yaw * kDeg)) / (2 * tx) * 1280)) + 2 : 0;
                const Places p = places(got, truth, yaw, [&] { auto o = crosses; if (lost) o.push_back({1280 - lost, 0, 1280, 720, {}, 0}); return o; }());
                const double edge = psnr(got, truth, crosses, yaw > 0 ? 1280 - lost - m : 0, 0, yaw > 0 ? 1280 - lost : m, 720), middle = psnr(got, truth, crosses, 200, 100, 1080, 620);
                std::printf("  turned %.2f deg (margin %.2f): off by %.3f px at most (mean %.3f, %d lost at %.0f, %.0f); strip %.1f dB, middle %.1f dB%s\n", yaw, margin, p.most, p.mean, p.lost, p.x, p.y, edge, middle, lost ? (", " + std::to_string(lost) + " px past the edge").c_str() : "");
                EXPECT(inside == (lost == 0), "margin (%d)", lost);
                // (Latewarp moves the picture by whole pixels: places are off by 0.65 px at most and 0.31 on average at 0% too, and a dot lying on such
                // a seam loses some of its width)
                EXPECT(p.most < 1.1 && p.mean < 0.45 && p.lost * 100 <= p.n && edge > middle - 4, "%s, %.0f%%, turned %.2f deg: scenery to the edge (%.3f px, %d lost, strip %.1f dB, middle %.1f dB)", name.c_str(), pct, yaw, p.most, p.lost, edge, middle);
                if (!pictures.empty() && &k == kinds && hud == kPair && yaw > 0) { save(got, pictures / ("turned_" + std::to_string(int(pct)) + (inside ? "_inside.ppm" : "_past.ppm"))); save(truth, pictures / ("turned_" + std::to_string(int(pct)) + (inside ? "_inside_true.ppm" : "_past_true.ppm"))); }
            }
            t.done();
        }
        if (t.warps) {  // the same turn at 0%: what it looks like without
            t.percent = 0; t.zoom = 1;
            t.step(hud);
            const double tx = kTan * 1280 / 720, yaw = 0.9 * (std::atan(tx * overscan_zoom(5)) - std::atan(tx)) / kDeg;
            const Image got = t.show(yaw), truth = draw(1280, 720, kTan, yaw, k.peak);
            const Places p = places(got, truth, yaw, [&] { auto o = crosses; o.push_back({1280 - 66, 0, 1280, 720, {}, 0}); return o; }());
            std::printf("  0%%, turned %.2f deg: off by %.3f px at most (mean %.3f, %d lost); strip %.1f dB, middle %.1f dB\n", yaw, p.most, p.mean, p.lost, psnr(got, truth, crosses, 1280 - 64, 0, 1280, 720), psnr(got, truth, crosses, 200, 100, 1080, 620));
            if (!pictures.empty() && &k == kinds && hud == kPair) save(got, pictures / "turned_0.ppm");
            t.done();
        }
    }
    if (part >= 0 && part != 3) return;
    {   // the hands: with the scenery, as much enlarged, and still while it turns
        t.use({}); t.peak = 0.95; t.hud = kHudBoxes; t.with_hands = true; t.use({});
        t.renderer.set_viewmodel(true); t.hands.cover = t.cover.Get(); t.producer.set_frame_tap(0, &t.hands);
        t.percent = 5; t.zoom = overscan_zoom(5);
        for (const Hud hud : {kPair, kHudlessOnly}) {
            for (int i = 0; i < 6; ++i) { t.step(hud, i * 0.4); (void)t.show(i * 0.4); t.done(); }
            t.step(hud, 2.4);
            const auto edges = [&](const Image& im, double& left, double& right, double& top) {
                const auto blue = [&](int x, int y) { const Rgb& p = im.at(x, y); return p.b - p.r > 0.33f ? 1.0 : 0.0; };
                double n = 0, sx = 0, sy = 0; for (int x = 480; x < 840; ++x) { const double v = blue(x, 650); n += v; sx += v * (x + 0.5); }
                left = sx / n - n / 2; right = sx / n + n / 2; for (int y = 400; y < 720; ++y) sy += blue(700, y); top = 720 - sy;
            };
            const double z = t.zoom, want[3] = {640 + (560 - 640) * z, 640 + (760 - 640) * z, 360 + (520 - 360) * z};
            for (const bool warp : {false, true}) {
                if (warp && !t.warps) continue;
                const Image im = t.show(warp ? 3.6 : 2.4, warp);
                double l, r, top; edges(im, l, r, top);
                std::printf("hands, %s%s: %.2f to %.2f, top %.2f (expected %.2f to %.2f, %.2f)\n", hud == kPair ? "own layer" : "two pictures", warp ? ", turned 1.2 deg" : ", as it is", l, r, top, want[0], want[1], want[2]);
                EXPECT(std::fabs(l - want[0]) < 1 && std::fabs(r - want[1]) < 1 && std::fabs(top - want[2]) < 1.5, "the hands are enlarged with the scenery and hold still");
                if (warp && !pictures.empty() && hud == kPair) save(im, pictures / "hands_5.ppm");
            }
            t.done();
        }
        t.hands.cover = nullptr; t.producer.set_frame_tap(0, nullptr); t.renderer.set_viewmodel(false); t.with_hands = false;
    }
    {   // a menu over all of it, not in the game's layer: nothing of it cut
        t.use({}); t.percent = 5; t.zoom = overscan_zoom(5); t.menu = true;
        t.hud = {{0, 0, 1280, 720, {0.1f, 0.12f, 0.14f}, 1}, {0, 0, 200, 40, {1, 0.8f, 0}, 1}, {1100, 700, 1280, 720, {1, 0.8f, 0}, 1}};
        t.step(kHudlessOnly);
        const Image im = t.show(0, false);
        std::size_t off = 0;
        for (std::size_t i = 0; i < im.raw.size(); ++i) off += im.raw[i] != t.shown_frame.raw[i];
        EXPECT(off == 0, "a menu over everything is shown whole (%zu pixels off)", off);
        t.done();
        t.menu = false; t.hud = kHudBoxes;
    }
    {   // no HUD known apart: as the game drew it
        t.step(kUnknown);
        const Image im = t.show(0, false);
        EXPECT(im.raw == t.shown_frame.raw, "a HUD that is not known apart: nothing cropped");
        t.done();
    }
}

void cost(Test& t) {
    Setup big; big.w = big.pw = 3440; big.h = big.ph = 1440;
    t.use(big);
    t.hud = {{0, 0, 600, 120, {0, 0.9f, 0.1f}, 1}, {2900, 1300, 3440, 1440, {1, 1, 1}, 0.5f}};
    const auto measure = [&](const char* name) {
        t.step(kPair);
        std::vector<float> ms;
        for (int i = 0; i < 6000; ++i) {  // (without a pause: idle, the GPU goes down to a lower clock and the numbers up to four times as high)
            t.renderer.finish_frame(false, 0, true);
            t.list = t.renderer.begin_frame();
            if (i > 2000) ms.push_back(t.renderer.last_gpu_ms());
        }
        t.done();
        std::sort(ms.begin(), ms.end());
        std::printf("%-28s median %.3f ms, 10%% %.3f, 90%% %.3f (%zu)\n", name, ms[ms.size() / 2], ms[ms.size() / 10], ms[ms.size() * 9 / 10], ms.size());
        return ms[ms.size() / 2];
    };
    for (int round = 0; round < 3; ++round) {
        t.percent = 0; t.zoom = 1; const float a = measure("0%");
        t.percent = 5; t.zoom = overscan_zoom(5); const float b = measure("5%, the game's own layer");
        std::printf("the crop: %.3f ms more\n", b - a);
    }
}
#endif

// Every presented picture at 0%, as a hash (FNV-1a of its bytes).
void dump(Test& t, const char* file, int part) {
    FILE* f = nullptr;
    if (fopen_s(&f, file, "w") || !f) { ++g_failures; return; }
    const auto say = [&](const std::string& name, const Image& im) {
        std::uint64_t h = 14695981039346656037ull;
        for (const std::uint64_t v : im.raw) for (int k = 0; k < 8; ++k) { h ^= (v >> (8 * k)) & 255; h *= 1099511628211ull; }
        // (what Latewarp invents where it has nothing, at the sides of a large turn and beside the hands, is not the same twice: the picture without those too)
        std::uint64_t inner = 14695981039346656037ull;
        const UINT x0 = im.w == 1720 ? 220 : 0;
        for (UINT y = 60; y < 660; ++y) for (UINT x = x0 + 120; x < x0 + 1160; ++x) { if (y >= 480 && x >= x0 + 400 && x < x0 + 920) continue; inner ^= im.raw[std::size_t(y) * im.w + x]; inner *= 1099511628211ull; }
        std::fprintf(f, "%016llx %016llx %s\n", static_cast<unsigned long long>(h), static_cast<unsigned long long>(inner), name.c_str());
    };
    const Setup setups[] = {{}, {1280, 720, 0, 0, 1280, 720, DXGI_FORMAT_R10G10B10A2_UNORM, 12}, {1280, 720, 0, 0, 1280, 720, DXGI_FORMAT_R16G16B16A16_FLOAT, 1},
                            {1720, 720, 220, 0, 1280, 720}};
    const char* const names[] = {"8 bits", "10 bits", "scRGB", "bars"};
    const char* const huds[] = {"no HUD", "own layer", "two pictures", "unknown HUD"};
    for (int i = 0; i < 4; ++i) for (const bool hands : {false, true}) {
        if (part >= 0 && part != i) continue;
        t.with_hands = hands; t.hud = kHudBoxes; t.peak = i == 2 ? 3.0 : 0.95;
        t.use(setups[i]);
        t.renderer.set_viewmodel(hands); t.hands.cover = hands ? t.cover.Get() : nullptr; t.producer.set_frame_tap(0, hands ? &t.hands : nullptr);
        auto& p = const_cast<Shared*>(t.producer.shared())->presenter;
        p.pid = 1; p.picture_w = i == 3 ? 1280 : 0; p.picture_h = i == 3 ? 720 : 0;
        if (i == 3) for (int k = 0; k < 16; ++k) { t.step(kUnknown); (void)t.show(0, false); t.done(); }
        for (const Hud hud : {kNoHud, kPair, kHudlessOnly, kUnknown}) {
            if (hands && hud == kUnknown) continue;
            const std::string name = std::string(names[i]) + (hands ? ", hands, " : ", ") + huds[hud];
            for (int k = 0; k < 4; ++k) {
                t.step(hud, k * 0.7);
                say(name + ", frame " + std::to_string(k) + " as it is", t.show(k * 0.7, false));
                if (t.warps) for (const double yaw : {0.0, 0.2, 2.5, -4.0}) { char at[24]; std::snprintf(at, sizeof(at), ", turned %.1f", yaw); say(name + ", frame " + std::to_string(k) + at, t.show(k * 0.7 + yaw)); }
                t.done();
            }
        }
    }
    std::fclose(f);
}
}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::filesystem::path dir = std::filesystem::path(exe).parent_path(), logs = dir / L"logs", pictures;
    const char* dump_to = nullptr; bool only_cost = false; int part = -1;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--latewarp-dir" && i + 1 < argc) dir = argv[++i];
        else if (a == "--dump" && i + 1 < argc) dump_to = argv[++i];
        else if (a == "--pictures" && i + 1 < argc) { pictures = argv[++i]; std::filesystem::create_directories(pictures); }
        else if (a == "--part" && i + 1 < argc) part = std::atoi(argv[++i]);  // 0 8 bits, 1 10 bits, 2 scRGB, 3 the rest (--dump: bars)
        else if (a == "--cost") only_cost = true;
    }
#if OVERSCAN
    if (!dump_to && !only_cost) rule();
#endif
    ComPtr<IDXGIAdapter1> adapter = fw_test::find_nvidia_adapter();
    if (!adapter) { std::printf("SKIP: no NVIDIA adapter\n"); return g_failures ? 1 : 0; }
    auto owned = std::make_unique<Test>();
    Test& t = *owned;
    ComPtr<ID3D12Device> device;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) { std::printf("FAIL device\n"); return 1; }
    t.game.init(device.Get());
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"FwOverscanTest";
    RegisterClassW(&wc);
    t.window = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, wc.lpszClassName, L"LARR overscan test", WS_POPUP, 0, 0, 1280, 720, nullptr, nullptr, wc.hInstance, nullptr);
    EXPECT(t.producer.attach(device.Get()), "producer attach");
    t.producer.set_swapchain(t.window, 1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM, 0);
    const Shared& sh = *t.producer.shared();
    std::string error;
    if (!t.renderer.init(sh.adapter, t.window, 1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM, 0, error)) { std::printf("FAIL renderer: %s\n", error.c_str()); return 1; }
    EXPECT(t.renderer.open_session(sh.producer_pid, sh.session, error), "open session: %s", error.c_str());
    t.renderer.set_ui_from_hudless(true);
    t.own.init(t.renderer.device());
    t.renderer.device()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&t.bench_fence));
    t.warps = !only_cost && std::filesystem::exists(dir / L"nvngx_latewarp.dll") && t.latewarp.initialize(t.renderer.device(), dir, logs);
    if (!t.warps && !only_cost) std::printf("no Latewarp (--latewarp-dir): nothing warped here\n");
    if (dump_to) dump(t, dump_to, part);
#if OVERSCAN
    else if (only_cost) cost(t);
    else judge(t, pictures, part);
#endif
    t.renderer.print_debug_messages();
    for (const auto& note : t.renderer.take_notes()) if (note.find("opened shared") == std::string::npos) std::printf("  note: %s\n", note.c_str());
    EXPECT(t.renderer.device_removed_reason() == S_OK, "the device survived");
    t.renderer.wait_idle();
    t.latewarp.shutdown();
    DestroyWindow(t.window);
    std::printf("overscan_tests: %d failures\n", g_failures);
    return g_failures ? 1 : 0;
}
