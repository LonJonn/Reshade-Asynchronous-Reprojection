// E149: PictureWatch on the GPU - a made-up scenery seen from a turning camera, with a weapon and a HUD that stay on the screen. What LARR would show
// wrong must be named, and nothing where it would be right - with the game's light changing and someone walking through as well.
#include "support/gpu_test_helpers.hpp"
#include "presenter/camera/pose.hpp"
#include "presenter/render/picture_watch.hpp"
#include "shared/camera_motion.hpp"
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;
using namespace fw;
namespace {
int g_failed = 0;
#define EXPECT(x, what) do { if (!(x)) { ++g_failed; std::printf("FAILED %s:%d %s: %s\n", __FILE__, __LINE__, c.name, what); } } while (0)
#define NEED(x) FW_TEST_NEED(x)
constexpr UINT W = 960, H = 544;
constexpr int kViews = 8;           // (there and back over these: every step the same turn)
constexpr double kTurn = 0.03;      // radians an image

struct Gpu : fw_test::GpuContext { Gpu() { init(nullptr, false, true, false); } };

struct Case {
    const char* name;
    bool weapon = false, weapon_held = false, hud = false, hold_scenery = false, light = false, walker = false, linear = false;
    double turned = 1;              // the part of the turn LARR's camera tells
    int fault = PictureJudge::kNone;
};

double hash(int x, int y) { std::uint32_t h = std::uint32_t(x) * 374761393u + std::uint32_t(y) * 668265263u; h = (h ^ (h >> 13)) * 1274126177u; return ((h ^ (h >> 16)) & 0xffff) / 65535.0; }
double noise(double x, double y) {
    const int ix = int(std::floor(x)), iy = int(std::floor(y));
    const double fx = x - ix, fy = y - iy;
    return (hash(ix, iy) * (1 - fx) + hash(ix + 1, iy) * fx) * (1 - fy) + (hash(ix, iy + 1) * (1 - fx) + hash(ix + 1, iy + 1) * fx) * fy;
}
CameraBasis looking(double yaw) {
    CameraBasis b{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    b.fwd = {std::sin(yaw), 0, std::cos(yaw)};
    b.right = {std::cos(yaw), 0, -std::sin(yaw)};
    return b;
}
// The one view's clip space -> the other's.
bool view_to_view(const float shown_view[16], const float frame_view[16], const float projection[16], float out[16]) {
    const M4 proj = m4_from(projection), view = m4_from(frame_view);
    M4 from_proj{}, from_view{};
    if (!invert(proj, from_proj) || !invert(m4_from(shown_view), from_view)) return false;
    for (int i = 0; i < 4; ++i) {
        const auto row = mul(mul(mul(from_proj[i], from_view), view), proj);
        for (int j = 0; j < 4; ++j) { out[i * 4 + j] = float(row[j]); if (!std::isfinite(out[i * 4 + j])) return false; }
    }
    return true;
}
// 90 degrees across
bool between(double from, double to, float out[16]) {
    const float proj[16] = {1, 0, 0, 0, 0, float(W) / H, 0, 0, 0, 0, 0, 1, 0, 0, 0.1f, 0};
    return view_to_view(view_matrix(looking(from), {}).data(), view_matrix(looking(to), {}).data(), proj, out);
}
bool in_weapon(UINT x, UINT y) { return x >= 560 && x < 800 && y >= 330 && x + y > 960; }
bool in_hud(UINT x, UINT y) { return x >= 60 && x < 300 && y >= 440 && y < 510; }
bool in_held(UINT x, UINT y) { return x >= 300 && x < 560 && y >= 100 && y < 300; }

struct Pictures { ComPtr<ID3D12Resource> view[kViews][2]; };  // (the second: in other light)
std::uint32_t pixel(const Case& c, UINT x, UINT y, int view, bool bright) {
    const double yaw = (view - kViews / 2) * kTurn, sx = (x + 0.5) / W * 2 - 1, sy = (1 - (y + 0.5) / H * 2) * H / W;
    const double a = std::atan(sx) + yaw, b = sy / std::sqrt(1 + sx * sx);
    double v = 0.15 + 0.35 * noise(a * 45, b * 45) + 0.3 * noise(a * 12 + 40, b * 12);
    if (c.walker && std::abs(int(x) - (200 + view * 45)) < 40 && y > 150 && y < 400) v = 0.2 + 0.6 * noise(x / 9.0 - view * 5.0, y / 9.0);
    if (c.light && bright) v *= 1.12;
    if (c.weapon && in_weapon(x, y)) v = 0.1 + 0.5 * noise(x / 11.0 + 100, y / 11.0);
    if (c.hud && in_hud(x, y) && (x / 7 + y / 9) % 3 == 0) v = 0.95;
    if (c.linear) v = std::pow(v, 2.2);
    const auto u = std::uint32_t(std::clamp(v, 0.0, 1.0) * 255 + 0.5);
    return u | u << 8 | u << 16 | 0xff000000u;
}

void play(Gpu& g, const Case& c) {
    PictureWatch watch;
    PictureJudge judge;
    Pictures p;
    for (int i = 0; i < kViews; ++i) for (int bright = 0; bright < (c.light ? 2 : 1); ++bright)
        p.view[i][bright] = g.upload_texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, [&](UINT x, UINT y) { return pixel(c, x, y, i, bright != 0); });
    const auto held = g.upload_texture<std::uint8_t>(DXGI_FORMAT_R8_UNORM, W, H, [&](UINT x, UINT y) {
        return std::uint8_t((c.weapon_held && in_weapon(x, y)) || (c.hold_scenery && in_held(x, y)) ? 255 : 0); });
    // (half the picture's size, and not from its corner: as a game that renders smaller has it)
    const auto depth = g.upload_texture<float>(DXGI_FORMAT_R32_FLOAT, W / 2 + 16, H / 2 + 8, [](UINT, UINT) { return 0.0001f; });
    const auto compile = [](const char* entry, std::string& error) {
        ComPtr<ID3DBlob> code, messages;
        const char* s = PictureWatch::shaders();
        if (FAILED(D3DCompile(s, std::strlen(s), "watch", nullptr, nullptr, entry, "cs_5_1", 0, 0, &code, &messages))) error = messages ? static_cast<const char*>(messages->GetBufferPointer()) : "?";
        return code;
    };
    std::vector<ComPtr<ID3D12Resource>> old;
    const auto retire = [&](ComPtr<ID3D12Resource>& t) { old.push_back(t); };
    const auto at = [](int n) { const int k = n % (2 * kViews - 2); return k < kViews ? k : 2 * kViews - 2 - k; };
    std::string said;
    int first = 0, tiles = 0;
    for (int n = 0; n < 200; ++n) {
        const unsigned slot = unsigned(n) % PictureWatch::kSlots;
        const int view = at(n), was = at(n ? n - 1 : 0);
        PictureWatch::Frame f;
        f.picture = p.view[view][c.light && n % 3 == 0 ? 1 : 0].Get();
        f.depth = depth.Get();
        if (c.weapon_held || c.hold_scenery) f.held = held.Get();
        f.depth_rect[0] = 16; f.depth_rect[1] = 8; f.depth_rect[2] = W / 2; f.depth_rect[3] = H / 2;
        NEED(between(view * kTurn, (view + (was - view) * c.turned) * kTurn, f.clip_to_prev));
        f.linear = c.linear;
        f.cut = n == 0;
        f.show = n >= 196;  // (its two buffers take two images)
        int waits = 0;
        while (!watch.run(g.device.Get(), g.list.Get(), f, slot, compile, retire) && watch.note().empty() && waits < 9) ++waits;
        if (!watch.note().empty()) { std::printf("%s\n", watch.note().c_str()); EXPECT(false, "it runs"); return; }
        EXPECT(waits == (n ? 0 : 5), "its six textures one a call, and then no more");
        g.go();
        const std::uint32_t* v = watch.read(slot);
        EXPECT((v != nullptr) == (n > 0), "sums from the second image on");
        EXPECT(!watch.read(slot), "...and once");
        std::vector<std::uint32_t> px;
        EXPECT(watch.shown(slot, px) == (n >= 197), "pictures where they were wanted");
        if (n == 199) {  // what is wrong is wrong in them, in its place, and nothing else is
            const std::size_t size = std::size_t(W) * H;
            EXPECT(px.size() == 2 * size && watch.width() == int(W) && watch.height() == int(H), "both pictures");
            double off[2] = {}; std::size_t count[2] = {}, unknown = 0;
            for (UINT y = 2; y < H - 2; ++y) for (UINT x = 2; x < W - 2; ++x) {
                const std::size_t i = std::size_t(y) * W + x;
                if ((px[i] >> 24) & 2) { ++unknown; continue; }
                const bool place = c.weapon ? in_weapon(x, y) : c.hud ? in_hud(x, y) : c.hold_scenery ? in_held(x, y) : false;
                off[place] += std::abs(int(px[i] & 255) - int(px[size + i] & 255)); ++count[place];
            }
            const double here = count[1] ? off[1] / count[1] : 0, else_ = off[0] / double(count[0]);
            std::printf("  as shown against the next image: %.1f of 255 where the fault is, %.1f elsewhere, %.1f %% not known\n", here, else_, 100.0 * unknown / size);
            const bool one_place = c.fault == PictureJudge::kCarried || c.fault == PictureJudge::kStuck;
            EXPECT(unknown < size / 5, "nearly all of it is known");
            if (one_place) EXPECT(here > 3 * else_, "wrong in its place");
            else if (c.fault) EXPECT(else_ > 4, "wrong everywhere");  // (a sound one is 0.2 to 0.6 off, where the light stays)
            else EXPECT(here < 8, "what is held is right");
        }
        if (v) judge.image(v, watch.across(), watch.down());
        tiles = watch.across() * watch.down();
        if (const auto s = judge.said(); !s.empty()) { said += "  " + s + "\n"; if (!first) first = n; }
    }
    const auto& a = judge.now(PictureJudge::kCarried);
    const auto& b = judge.now(PictureJudge::kStuck);
    std::printf("%s: %llu images judged, %d tiles; carried %.1f %% (%.2f, %.2f), stuck %.1f %% (%.2f, %.2f), too little %.0f %%, too far %.0f %%; first said at image %d\n%s", c.name,
                static_cast<unsigned long long>(judge.images()), tiles, 100 * a.share, a.x, a.y, 100 * b.share, b.x, b.y,
                100 * judge.now(PictureJudge::kTooLittle).share, 100 * judge.now(PictureJudge::kTooFar).share, first, said.c_str());
    EXPECT(judge.images() > 180, "every turn is judged");
    for (int k = 1; k < PictureJudge::kFaults; ++k) EXPECT(judge.standing(k) == (k == c.fault), PictureJudge::text(k));
    if (c.fault != PictureJudge::kNone) EXPECT(first <= 130, "within some two seconds of turning at 60");
    if (c.weapon && c.fault == PictureJudge::kCarried) EXPECT(std::abs(a.x - 0.74) < 0.08 && std::abs(a.y - 0.82) < 0.1, "where the weapon is");
    if (c.hud && c.fault == PictureJudge::kCarried) EXPECT(std::abs(a.x - 0.19) < 0.06 && std::abs(a.y - 0.87) < 0.08, "where the HUD is");
    if (c.hold_scenery) EXPECT(std::abs(b.x - 0.45) < 0.08 && std::abs(b.y - 0.37) < 0.08, "where the scenery is held");
    // Another size in between, and let go: nothing is left, and it starts again.
    watch.release(retire);
    EXPECT(!watch.allocated() && !watch.read(0), "released");
}
}  // namespace

int main() {
    Gpu g;
    using J = PictureJudge;
    const Case cases[] = {
        {"scenery alone"},
        {"weapon held", true, true},
        {"weapon let go", true, false, false, false, false, false, false, 1, J::kCarried},
        {"HUD let go", false, false, true, false, false, false, false, 1, J::kCarried},
        {"scenery held", false, false, false, true, false, false, false, 1, J::kStuck},
        {"turned a fifth too little", false, false, false, false, false, false, false, 0.8, J::kTooLittle},
        {"turned a quarter too far", false, false, false, false, false, false, false, 1.25, J::kTooFar},
        {"light that flickers", true, true, false, false, true},
        {"someone walking", true, true, false, false, false, true},
        {"linear light, weapon let go", true, false, false, false, false, false, true, 1, J::kCarried},
        {"linear light, sound", true, true, false, false, true, true, true},
    };
    for (const auto& c : cases) play(g, c);
    std::printf(g_failed ? "%d FAILED\n" : "picture_watch_tests: all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
