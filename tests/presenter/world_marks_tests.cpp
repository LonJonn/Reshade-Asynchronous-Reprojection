// E118: WorldMarks on the GPU - a camera turning over a plain wall, a HUD with a panel that holds still and a mark that sits on the wall. The
// mark must go from the layer to the picture, at its object, also when the picture was turned ahead of the HUD; everything else must stay.
#include "support/gpu_test_helpers.hpp"
#include "presenter/render/world_marks.hpp"
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;
namespace {
int g_failed = 0;
#define EXPECT(x, ...) do { if (!(x)) { ++g_failed; std::printf("FAILED %s:%d ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)
#define NEED(x) FW_TEST_NEED(x)
constexpr UINT W = 512, H = 256;
constexpr float kScale[2] = {1, 2};
constexpr double kStep = 0.04;  // radians a frame, about 10 pixels
constexpr std::uint32_t kWall = 0xFF402010u;

struct Gpu : fw_test::GpuContext {
    Gpu() { init(nullptr, false, true, false); }
    template <class T, class F> ComPtr<ID3D12Resource> texture(DXGI_FORMAT format, F value_at) {
        ComPtr<ID3D12Resource> from = upload_texture<T>(format, W, H, value_at), to;
        D3D12_RESOURCE_DESC d = from->GetDesc();
        d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        NEED(SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&to))));
        auto a = fw_test::transition_barrier(from.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->ResourceBarrier(1, &a);
        list->CopyResource(to.Get(), from.Get());
        a = fw_test::transition_barrier(to.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        list->ResourceBarrier(1, &a);
        go();
        return to;
    }
};

fw::ViewAxes axes(double yaw) {
    const float c = float(std::cos(yaw)), s = float(std::sin(yaw));
    return {{c, 0, -s}, {0, 1, 0}, {s, 0, c}};
}
double across(double direction, double yaw) { return W / 2.0 * (1 + kScale[0] * std::tan(direction - yaw)); }

void turns() {
    float there[12], back[12];
    fw::WorldMarks::turn(axes(0.1), axes(0.1), kScale, W, H, there);
    EXPECT(std::fabs(there[0] / there[10] - 1) < 1e-5 && std::fabs(there[8]) < 1e-2, "one view: every pixel where it is");
    fw::WorldMarks::turn(axes(0.1), axes(0.16), kScale, W, H, there);
    fw::WorldMarks::turn(axes(0.16), axes(0.1), kScale, W, H, back);
    const auto at = [](const float* m, double x, double y, double out[2]) {
        const double w = x * m[2] + y * m[6] + m[10];
        out[0] = (x * m[0] + y * m[4] + m[8]) / w; out[1] = (x * m[1] + y * m[5] + m[9]) / w;
    };
    double p[2], q[2];
    at(there, across(0.3, 0.1), H / 2.0, p);
    EXPECT(std::fabs(p[0] - across(0.3, 0.16)) < 0.01 && std::fabs(p[1] - H / 2.0) < 0.01, "a direction where the other view has it: %.2f, not %.2f", p[0], across(0.3, 0.16));
    at(there, 100, 40, p); at(back, p[0], p[1], q);
    EXPECT(std::fabs(q[0] - 100) < 0.01 && std::fabs(q[1] - 40) < 0.01, "there and back");
    const fw::ViewAxes none{};
    fw::WorldMarks::turn(none, axes(0), kScale, W, H, there);
    EXPECT(there[0] == 1 && there[5] == 1 && there[10] == 1 && there[8] == 0, "no axes: nothing moved");
}

struct Seen { double scene_x = 0; int scene = 0, layer = 0, panel_wrong = 0, wall_wrong = 0; };
}  // namespace

int main() {
    turns();
    Gpu g;
    const auto compile = [](const char* entry, std::string& error) {
        ComPtr<ID3DBlob> code, messages;
        const char* s = fw::WorldMarks::shaders();
        if (FAILED(D3DCompile(s, std::strlen(s), "marks", nullptr, nullptr, entry, "cs_5_1", 0, 0, &code, &messages))) error = messages ? static_cast<const char*>(messages->GetBufferPointer()) : "?";
        return code;
    };
    const auto retire = [](ComPtr<ID3D12Resource>&) {};  // (the list is always finished here)
    constexpr double kObject = 0.5;                      // the mark's direction
    const auto panel = [](UINT x, UINT y) { return x >= 20 && x < 90 && y >= 200 && y < 240; };
    // One game frame: the view at `yaw`, the picture turned `ahead` of the HUD; `before`: the picture's yaw in the frame before.
    const auto frame = [&](fw::WorldMarks& marks, double yaw, double ahead, double before, bool cut, bool hands) {
        const double mark_x = across(kObject, yaw);
        const auto hud_at = [&](UINT x, UINT y) -> std::uint32_t {
            if (panel(x, y)) return ((x / 6 + y / 6) & 1) ? 0xFF30C030u : 0x80204020u;
            const double dx = x + 0.5 - mark_x, dy = y + 0.5 - 100;
            return dx * dx + dy * dy < 49 ? 0xFFFFFFFFu : 0u;
        };
        auto scene = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, [](UINT, UINT) { return kWall; });
        auto layer = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, hud_at);
        auto hud = g.texture<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM, hud_at);
        auto depth = g.texture<float>(DXGI_FORMAT_R32_FLOAT, [](UINT, UINT) { return 0.01f; });
        auto cover = g.texture<std::uint8_t>(DXGI_FORMAT_R8_UNORM, [&](UINT, UINT) { return std::uint8_t(hands ? 255 : 0); });
        fw::WorldMarks::Frame f;
        f.scene = scene.Get(); f.layer = layer.Get(); f.hud = hud.Get(); f.depth = depth.Get(); f.cover = cover.Get();
        f.depth_rect[2] = W; f.depth_rect[3] = H;
        f.scale[0] = kScale[0]; f.scale[1] = kScale[1];
        // (a turn alone: clip -> view -> the view before -> clip, whatever the depth)
        const double t = yaw + ahead - before, c = std::cos(t), s = std::sin(t);
        const double m[16] = {c, 0, 0, -s / kScale[0], 0, 1, 0, 0, 0, 0, 0, 0, s * kScale[0], 0, 0, c};
        for (int i = 0; i < 16; ++i) f.clip_to_prev[i] = float(m[i]);
        f.update.active = ahead != 0;
        f.update.game = axes(yaw); f.update.render = axes(yaw + ahead);
        f.cut = cut;
        NEED(marks.run(g.device.Get(), g.list.Get(), f, compile, retire));
        g.go();
        const auto now = g.read_texture<std::uint32_t>(scene.Get()), left = g.read_texture<std::uint32_t>(layer.Get());
        Seen r;
        for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) {
            const UINT i = y * W + x;
            if (panel(x, y)) { r.panel_wrong += left[i] != hud_at(x, y) || now[i] != kWall; continue; }
            if ((now[i] & 255) > 0x80) { ++r.scene; r.scene_x += x + 0.5; }
            else if (now[i] != kWall && y < 85) ++r.wall_wrong;
            r.layer += (left[i] >> 24) != 0;
        }
        if (r.scene) r.scene_x /= r.scene;
        return r;
    };
    const double full = 154;  // (the mark's pixels)
    // still, then turning; the picture as the HUD, then turned ahead of it by a changing amount
    for (const double most : {0.0, 0.05}) {
        fw::WorldMarks marks;
        double before = 0;
        for (int n = 0; n < 14; ++n) {
            const double yaw = n < 3 ? 0 : (n - 2) * kStep, ahead = most ? most - (n & 1) * 0.02 : 0;
            const Seen r = frame(marks, yaw, ahead, n ? before : yaw + ahead, n == 0, false);
            before = yaw + ahead;
            EXPECT(!r.panel_wrong, "frame %d: the panel stays in the layer (%d pixels)", n, r.panel_wrong);
            EXPECT(!r.wall_wrong, "frame %d: the wall as it is", n);
            if (n < 4) EXPECT(r.scene == 0 && std::abs(r.layer - full) < 20, "frame %d: not yet known, in the layer (%d there, %d in the picture)", n, r.layer, r.scene);
            if (n >= 5) {
                EXPECT(r.layer == 0 && std::abs(r.scene - full) < 25, "ahead %.2f, frame %d: the mark is in the picture (%d pixels, %d in the layer)", most, n, r.scene, r.layer);
                EXPECT(std::fabs(r.scene_x - across(kObject, yaw + ahead)) < 0.6, "frame %d: at its object: %.2f, not %.2f", n, r.scene_x, across(kObject, yaw + ahead));
            }
        }
        // (the camera stops: it stays known; a cut: not)
        const double yaw = 11 * kStep;
        double ahead = most;
        Seen r = frame(marks, yaw, ahead, before, false, false);
        EXPECT(r.layer == 0 && r.scene > 100, "still again: the mark stays with the picture");
        r = frame(marks, yaw, ahead, yaw + ahead, true, false);
        EXPECT(r.scene == 0 && r.layer > 100, "a cut forgets");
    }
    {
        fw::WorldMarks marks;
        for (int n = 0; n < 8; ++n) {
            const Seen r = frame(marks, n * kStep, 0, (n - 1) * kStep, n == 0, true);
            EXPECT(r.scene == 0 && r.layer > 100 && !r.panel_wrong, "over the hands: all of it stays in the layer");
        }
    }
    std::printf(g_failed ? "%d FAILED\n" : "world_marks_tests: all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
