// E077: things moving by themselves carried on between the game's frames (presenter/render/object_motion.hpp), on the GPU.
#include "support/gpu_test_helpers.hpp"
#include "presenter/render/object_motion.hpp"
#include "presenter/camera/pose.hpp"
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace {
int g_failed = 0;
#define EXPECT(x, what) do { if (!(x)) { ++g_failed; std::printf("FAILED %s:%d %s\n", __FILE__, __LINE__, what); } } while (0)
#define NEED(x) FW_TEST_NEED(x)

struct Gpu : fw_test::GpuContext {
    Gpu() { init(nullptr, true, true, false); }
    template <class T, class F> ComPtr<ID3D12Resource> texture(DXGI_FORMAT format, UINT w, UINT h, F value_at) {
        return upload_texture<T>(format, w, h, value_at);
    }
    template <class T> std::vector<T> read(ID3D12Resource* t) { return read_texture<T>(t); }
};
constexpr UINT W = 1290, H = 540, GW = 860, GH = 360;  // the picture, and what the game draws depth and vectors at
constexpr double kRx = 38, kRy = 70;                  // the thing that moves: an ellipse
struct P { double x, y; };
double wave(double v) { return 0.5 + 0.5 * std::sin(v); }
// What one game frame shows. `at`: the thing's middle; `pan`: how far the scenery has gone to the left by the camera's turning.
struct Scene {
    P at{}; double pan = 0;
    bool hand = false, post = false, still = false;  // still: no thing at all
    int grass = 0;                                   // blades one or two pixels wide, each going its own way (> 0: the frame's number)
    static bool is_hand(double x, double y) { return x > 700 && x < 900 && y > 330; }
    static bool is_post(double x) { return x > 560 && x < 590; }
    double cover(double x, double y) const {         // how much of the pixel the thing covers
        if (still) return 0;
        const double dx = x - at.x, dy = y - at.y;
        if (std::fabs(dx) > kRx + 2.0 || std::fabs(dy) > kRy + 2.0) return 0;
        const double r = std::hypot(dx / kRx, dy / kRy);
        return std::clamp((1 - r) * kRx + 0.5, 0.0, 1.0);
    }
    std::uint32_t colour(double x, double y) const {
        auto rgb = [](double r, double g, double b) { return 0xFF000000u | std::uint32_t(std::lround(r)) | std::uint32_t(std::lround(g)) << 8 | std::uint32_t(std::lround(b)) << 16; };
        if (hand && is_hand(x, y)) return rgb(0, 40 + 60 * wave(x * 0.3), 30);
        if (post && is_post(x)) return rgb(0, 120, 220 * wave(y * 0.2));
        const double wx = x + pan, c = cover(x, y);
        const double g = 60 + 90 * wave(wx * 0.11 + 2 * std::sin(y * 0.03)), b = 50 + 100 * wave(y * 0.13 + wx * 0.05);
        if (c == 0.0) return rgb(0, g, b);
        return rgb(255 * c, g + (200 * wave((x - at.x) * 0.25) - g) * c, b + (120 * wave((y - at.y) * 0.2) - b) * c);
    }
    bool blade(double x) const { return grass && std::fmod(x + pan, 9.0) < 2.2; }
    float depth(double x, double y) const { return hand && is_hand(x, y) ? 0.6f : post && is_post(x) ? 0.1f : cover(x, y) >= 0.5 ? 0.03f : 0.005f; }
};
std::uint16_t half(float f) {
    std::uint32_t u; std::memcpy(&u, &f, 4);
    const int e = int(u >> 23 & 255) - 112;
    if (e <= 0) return std::uint16_t(u >> 16 & 0x8000);
    return std::uint16_t((u >> 16 & 0x8000) | e << 10 | (u >> 13 & 1023));
}
std::uint32_t half2(double x, double y) { return half(float(x)) | std::uint32_t(half(float(y))) << 16; }

using Picture = std::vector<std::uint32_t>;
struct Made { ComPtr<ID3D12Resource> picture, with_hud, depth, motion, cover; Picture pixels; std::vector<float> depth_px; Scene scene; };
Made draw(Gpu& g, const Scene& s, P step, double pan_step) {
    Made m; m.scene = s;
    const double kx = double(W) / GW, ky = double(H) / GH;
    m.pixels.resize(W * H);
    for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) m.pixels[y * W + x] = s.colour(x + 0.5, y + 0.5);
    m.depth_px.resize(GW * GH);
    for (UINT y = 0; y < GH; ++y) for (UINT x = 0; x < GW; ++x) m.depth_px[y * GW + x] = s.depth((x + 0.5) * kx, (y + 0.5) * ky);
    m.picture = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, [&](UINT x, UINT y) { return m.pixels[y * W + x]; });
    m.depth = g.texture<float>(DXGI_FORMAT_R32_FLOAT, GW, GH, [&](UINT x, UINT y) { return m.depth_px[y * GW + x]; });
    m.motion = g.texture<std::uint32_t>(DXGI_FORMAT_R16G16_FLOAT, GW, GH, [&](UINT ix, UINT iy) {  // (in depth pixels, towards the frame before)
        const double x = (ix + 0.5) * kx;
        const float d = m.depth_px[iy * GW + ix];
        if (d == 0.6f) return 0u;
        if (d == 0.03f) return half2(-step.x / kx, -step.y / ky);
        if (d == 0.005f && s.blade(x)) { const double a = std::floor((x + s.pan) / 9) * 2.4 + s.grass; return half2((pan_step + 6 * std::sin(a)) / kx, 3 * std::cos(a) / ky); }
        return half2(pan_step / kx, 0);
    });
    m.cover = g.texture<std::uint8_t>(DXGI_FORMAT_R8_UNORM, W, H, [&](UINT x, UINT y) { return std::uint8_t(s.hand && Scene::is_hand(x + 0.5, y + 0.5) ? 255 : 0); });
    return m;
}
ComPtr<ID3DBlob> compile(const char* entry, std::string& error) {
    static std::unordered_map<std::string, ComPtr<ID3DBlob>> cache;
    if (const auto it = cache.find(entry); it != cache.end()) return it->second;
    ComPtr<ID3DBlob> code, messages;
    const char* s = fw::ObjectMotion::shaders();
    if (FAILED(D3DCompile(s, std::strlen(s), "objects", nullptr, nullptr, entry, "cs_5_1", 0, 0, &code, &messages))) error = messages ? static_cast<const char*>(messages->GetBufferPointer()) : "?";
    else cache.emplace(entry, code);
    return code;
}
const auto retire = [](ComPtr<ID3D12Resource>&) {};  // (the list is always finished here)
bool find(Gpu& g, fw::ObjectMotion& o, const Made& m, double pan_step, bool cut = false) {
    fw::ObjectMotion::Frame f;
    f.hudless = m.picture.Get(); f.frame = m.with_hud ? m.with_hud.Get() : m.picture.Get(); f.depth = m.depth.Get(); f.motion = m.motion.Get(); f.cover = m.cover.Get();
    f.depth_rect[2] = GW; f.depth_rect[3] = GH;
    for (int i = 0; i < 4; ++i) f.clip_to_prev[i * 5] = 1;
    f.clip_to_prev[12] = float(2 * pan_step / W);
    f.mv_scale[0] = 1.0f / GW; f.mv_scale[1] = 1.0f / GH;
    f.cut = cut;
    const bool ok = o.find(g.device.Get(), g.list.Get(), f, compile, retire);
    if (!ok) std::printf("%s\n", o.note().c_str());
    g.go();
    return ok;
}
P middle(const Picture& p) {  // of the thing: only it is red
    double n = 0, x = 0, y = 0;
    for (UINT j = 0; j < H; ++j) for (UINT i = 0; i < W; ++i) { const double r = p[j * W + i] & 255; if (r > 8) { n += r; x += r * (i + 0.5); y += r * (j + 0.5); } }
    return n > 0 ? P{x / n, y / n} : P{-1, -1};
}
int off(std::uint32_t a, std::uint32_t b) {
    int m = 0;
    for (int s = 0; s < 24; s += 8) m = std::max(m, std::abs(int(a >> s & 255) - int(b >> s & 255)));
    return m;
}
int wrong(const Picture& p, const Picture& truth) {  // pixels visibly not what is there
    int n = 0;
    for (UINT i = 0; i < W * H; ++i) n += off(p[i], truth[i]) > 24;
    return n;
}
void write(const std::wstring& path, const Picture& p) {
    if (path.empty()) return;
    std::ofstream f(path, std::ios::binary);
    f << "P6 " << W << " " << H << " 255\n";
    for (const auto v : p) { const char c[3] = {char(v), char(v >> 8), char(v >> 16)}; f.write(c, 3); }
}
constexpr double kTimes[4] = {0, 0.25, 0.5, 0.75};  // a 60 fps game at 240 Hz
struct Score { double was_mean = 0, was_max = 0, mean = 0, max = 0, wrong_was = 0, wrong_now = 0; int n = 0; };
// One way of moving, frame by frame: how far the thing is shown from where it is, today and carried on. `way`: against the scenery.
Score run(Gpu& g, const char* name, const std::function<P(double)>& way, double pan_step, const Scene& base, int first, int last, const std::wstring& out = {}) {
    fw::ObjectMotion o;
    Score s;
    for (int n = 0; n <= last; ++n) {
        // (in this frame's camera: the turn is the warp's to do)
        const auto path = [&](double t) { const P p = way(t); return P{p.x - n * pan_step, p.y}; };
        Scene c = base; c.at = path(n); c.pan = n * pan_step;
        const P before = path(n - 1);
        const Made m = draw(g, c, {c.at.x - before.x - pan_step, c.at.y - before.y}, pan_step);
        NEED(find(g, o, m, pan_step));
        if (n < first) continue;
        const auto& today = m.pixels;
        for (int k = 0; k < 4; ++k) {
            const bool moved = o.carry(g.list.Get(), float(kTimes[k]));
            g.go();
            const Picture now = moved ? g.read<std::uint32_t>(o.hudless()) : today;
            if (moved && k == 3) EXPECT(g.read<std::uint32_t>(o.frame()) == now, "the picture with the HUD likewise");
            Scene then = c; then.at = path(n + kTimes[k]);
            // Only pixels inside the old or new ellipse bounding box differ from `today`.
            Picture truth = today;
            auto repaint = [&](P pt) {
                const UINT x0 = UINT(std::max(0.0, std::floor(pt.x - kRx - 3))), x1 = UINT(std::min<double>(W, std::ceil(pt.x + kRx + 3)));
                const UINT y0 = UINT(std::max(0.0, std::floor(pt.y - kRy - 3))), y1 = UINT(std::min<double>(H, std::ceil(pt.y + kRy + 3)));
                for (UINT j = y0; j < y1; ++j) for (UINT i = x0; i < x1; ++i) truth[j * W + i] = then.colour(i + 0.5, j + 0.5);
            };
            repaint(c.at);
            repaint(then.at);
            const P was = middle(today), is = middle(now), want = path(n + kTimes[k]);
            const double a = std::hypot(was.x - want.x, was.y - want.y), b = std::hypot(is.x - want.x, is.y - want.y);
            s.was_mean += a; s.mean += b; s.was_max = std::max(s.was_max, a); s.max = std::max(s.max, b);
            s.wrong_was += wrong(today, truth); s.wrong_now += wrong(now, truth); ++s.n;
            if (n == last && k == 3 && !out.empty()) {
                write(out + L"_today.ppm", today); write(out + L"_carried.ppm", now);
                write(out + L"_truth.ppm", truth);
            }
        }
    }
    s.was_mean /= s.n; s.mean /= s.n; s.wrong_was /= s.n; s.wrong_now /= s.n;
    std::printf("%-34s place off, px: today %5.2f mean %5.2f worst | carried %5.2f mean %5.2f worst | wrong px: today %5.0f carried %5.0f\n",
                name, s.was_mean, s.was_max, s.mean, s.max, s.wrong_was, s.wrong_now);
    return s;
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
    std::wstring out;
    for (int i = 1; i + 1 < argc; i += 2) if (!std::wcscmp(argv[i], L"--out")) out = argv[i + 1];
    const auto to = [&](const wchar_t* n) { return out.empty() ? std::wstring() : out + L"/" + n; };
    Gpu g;
    const Scene plain;
    const auto straight = [](double vx, double vy, double x = 300) { return [=](double n) { return P{x + vx * n, 250 + vy * n}; }; };
    auto s = run(g, "straight, 12 px a frame", straight(12, 2), 0, plain, 5, 9, to(L"straight"));
    EXPECT(s.mean < 0.35 && s.max < 0.8, "a steady thing is where it should be at every refresh");
    EXPECT(s.wrong_now < 0.35 * s.wrong_was, "and the picture is nearer the truth");
    s = run(g, "straight, 40 px a frame", straight(40, 0), 0, plain, 5, 9, to(L"fast"));
    EXPECT(s.mean < 0.6 && s.wrong_now < 0.35 * s.wrong_was, "a fast one too");
    s = run(g, "...the camera turning 60 px a frame", straight(12, 2, 800), 60, plain, 5, 9, to(L"camera"));
    EXPECT(s.mean < 0.35, "with the camera turning");
    s = run(g, "turning, 18 degrees a frame", [](double n) { return P{600 + 60 * std::cos(n * 0.314), 260 + 60 * std::sin(n * 0.314)}; }, 0, plain, 5, 15);
    EXPECT(s.mean < 0.5 * s.was_mean, "one that turns");
    s = run(g, "stops dead at frame 7", [](double n) { return P{300 + 12 * std::min(n, 7.0), 250}; }, 0, plain, 5, 9);
    EXPECT(s.max < 9.8, "a stop: past it by what a frame's age was, for one frame");
    Scene sc; sc.post = true;
    s = run(g, "behind a post", straight(12, 0), 0, [&] { sc.at = {}; return sc; }(), 15, 27, to(L"post"));
    EXPECT(s.wrong_now < 0.6 * s.wrong_was, "going behind something nearer");

    // What must not change.
    const auto same = [&](const char* what, Scene c, P step, double pan, bool cut_last, bool jump) {
        fw::ObjectMotion o;
        int changed = 0, hands = 0;
        for (int n = 0; n < 8; ++n) {
            Scene x = c; x.at = {c.at.x + step.x * n + (jump && n == 7 ? 300 : 0), c.at.y + step.y * n}; x.pan = n * pan;
            if (x.grass) x.grass = n + 1;
            const Made m = draw(g, x, jump && n == 7 ? P{step.x + 60, step.y} : step, pan);
            NEED(find(g, o, m, pan, cut_last && n == 7));
            if (n < 5 || ((cut_last || jump) && n < 7)) continue;
            const bool moved = o.carry(g.list.Get(), 0.75f);
            g.go();
            if (!moved) continue;
            const auto now = g.read<std::uint32_t>(o.hudless());
            const auto d1 = g.read<float>(o.depth());
            for (UINT i = 0; i < W * H; ++i) if (m.pixels[i] != now[i]) { ++changed; hands += Scene::is_hand(i % W + 0.5, i / W + 0.5); }
            for (UINT i = 0; i < GW * GH; ++i) if (m.depth_px[i] != d1[i]) ++changed;
        }
        std::printf("%-34s changed pixels %d, of the hands %d (found moving %u)\n", what, changed, hands, o.moving());
        return std::pair{changed, hands};
    };
    Scene q; q.still = true;
    EXPECT(same("still scenery, camera turning", q, {}, 60, false, false).first == 0, "nothing moves: nothing changes");
    q.grass = 1;
    EXPECT(same("grass in the wind", q, {}, 0, false, false).first < 3 * W * H / 200, "grass is left alone");
    Scene c; c.at = {300, 250};
    EXPECT(same("a cut", c, {12, 0}, 0, true, false).first == 0, "a cut: nothing is made up");
    EXPECT(same("a jump", c, {4, 0}, 0, false, true).first == 0, "motion that was not there a frame ago: left alone");
    c.hand = true; c.at = {680, 330};
    const auto hands = same("going behind the hands", c, {12, 0}, 0, false, false);
    EXPECT(hands.first > 0 && hands.second == 0, "the hands stay as they are");
    {   // A HUD line right across it: still there, the thing carried on beneath.
        fw::ObjectMotion o;
        Made m;
        const auto line = [](UINT y) { return y >= 240 && y < 250; };
        for (int n = 0; n < 6; ++n) {
            Scene x; x.at = {300.0 + 12 * n, 250};
            m = draw(g, x, {12, 0}, 0);
            m.with_hud = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, [&](UINT i, UINT j) { return line(j) ? 0xFFFFFFFFu : x.colour(i + 0.5, j + 0.5); });
            NEED(find(g, o, m, 0));
        }
        NEED(o.carry(g.list.Get(), 0.75f));
        g.go();
        const auto now = g.read<std::uint32_t>(o.frame()), beneath = g.read<std::uint32_t>(o.hudless());
        int hud = 0, else_ = 0;
        for (UINT i = 0; i < W * H; ++i) if (line(i / W)) hud += now[i] != 0xFFFFFFFFu; else else_ += now[i] != beneath[i];
        std::printf("%-34s changed pixels of the HUD %d, beside it not as beneath %d\n", "a HUD over it", hud, else_);
        EXPECT(hud == 0 && else_ == 0, "the HUD stays, the rest goes along");
    }

    fw::ObjectClock clock;
    double worst = 0;
    for (int r = 0; r < 240; ++r) {  // (60 fps at 240 Hz, 22 ms from the game to the screen, its frames up to 2 ms early or late in being shown)
        const double t = r / 240.0, wobble = 0.002 * std::sin(r / 4 * 1.7);
        const int n = int(std::floor((t - 0.022 - wobble) * 60));
        const double shown = n + clock.at(t, n / 60.0, 1 / 60.0);
        if (r > 60) worst = std::max(worst, std::fabs(shown - (t - 0.020) * 60));
    }
    std::printf("the clock: worst %.3f of a frame off even motion\n", worst);
    EXPECT(worst < 0.3, "evenly in time");
    EXPECT(clock.at(1.0, 0.9, 0.0) == 0 && clock.at(9.0, 1.0, 1 / 60.0) == 0, "no time between frames, or a frame long gone: none");
    std::printf(g_failed ? "%d FAILED\n" : "object motion: all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
