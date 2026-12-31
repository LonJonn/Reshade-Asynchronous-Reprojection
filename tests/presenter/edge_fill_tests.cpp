// E148: EdgeFill on the GPU - a frame with a ramp along each axis, warped as Latewarp leaves it (unturned where the frame has nothing). The strip
// must run on from the picture beside it, nothing twice, the HUD must stay where it is, and a view not turned must not change at all.
// --rules-only: how far in it reaches, without the GPU.
#include "support/gpu_test_helpers.hpp"
#include "presenter/camera/pose.hpp"
#include "presenter/render/edge_fill.hpp"
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;
using namespace fw;
namespace {
int g_failed = 0;
#define EXPECT(x, what) do { if (!(x)) { ++g_failed; std::printf("FAILED %s:%d %s\n", __FILE__, __LINE__, what); } } while (0)
#define NEED(x) FW_TEST_NEED(x)
constexpr UINT W = 512, H = 256;
constexpr float kFar = 0.0001f;

struct Gpu : fw_test::GpuContext {
    Gpu() { init(nullptr, false, true, false); }
};

// The shown view's clip space -> the frame's, turned by yaw (right) and pitch (up), 90 degrees across.
bool view(double yaw, double pitch, float out[16]) {
    const float proj[16] = {1, 0, 0, 0, 0, float(W) / H, 0, 0, 0, 0, 0, 1, 0, 0, 0.1f, 0};
    CameraBasis frame{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, shown = frame;
    shown.fwd = {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
    shown.right = {std::cos(yaw), 0, -std::sin(yaw)};
    shown.up = cross(shown.fwd, shown.right);
    return EdgeFill::between(view_matrix(shown, {}).data(), view_matrix(frame, {}).data(), proj, out);
}

void rules() {
    float m[16];
    std::uint32_t b[4];
    EXPECT(view(0, 0, m), "the way between the views");
    EdgeFill::bands(m, true, W, H, b);
    EXPECT(!(b[0] | b[1] | b[2] | b[3]), "nothing to do where the view is not turned");
    view(0.1, 0, m);
    EdgeFill::bands(m, true, W, H, b);
    // (at the edge of 90 degrees a tenth of a radian is 2 / 11 of half the width: 46 px, and more towards the corners)
    EXPECT(!b[0] && b[1] > 46 * 2.5 && b[1] < 60 * 2.5 + 20, "turned right: the right side, the strip and its band");
    view(-0.1, 0, m);
    EdgeFill::bands(m, true, W, H, b);
    EXPECT(b[0] > 46 * 2.5 && !b[1], "turned left: the left side");
    view(0, 0.05, m);
    EdgeFill::bands(m, true, W, H, b);
    EXPECT(b[2] && !b[3], "looking up: the top");
    view(0, -0.05, m);
    EdgeFill::bands(m, true, W, H, b);
    EXPECT(!b[2] && b[3], "looking down: the bottom");
}

struct Half4 { std::uint16_t v[4]; };
struct Result { std::vector<Half4> px; bool drawn = false; float at(UINT x, UINT y, int c) const { return fw_test::half_to_float(px[std::size_t(y) * W + x].v[c]); } };
Result run(Gpu& g, EdgeFill& edges, double yaw, double pitch, bool hud, bool masked) {
    float m[16];
    NEED(view(yaw, pitch, m));
    const auto half = [](float v) { std::uint32_t u; std::memcpy(&u, &v, 4); const int e = int(u >> 23 & 255) - 112; return std::uint16_t(v <= 0 || e <= 0 ? 0 : e << 10 | (u >> 13 & 1023)); };
    const auto ramp = [&](double x, double y) { return Half4{{half(float(0.1 + 0.8 * x / W)), half(float(0.1 + 0.8 * y / H)), half(0.25f), half(1.0f)}}; };
    const auto scene = g.upload_texture<Half4>(DXGI_FORMAT_R16G16B16A16_FLOAT, W, H, [&](UINT x, UINT y) { return ramp(x, y); });
    const auto in_hud = [&](UINT x, UINT y) { return hud && x >= W - 24 && x < W - 8 && y >= 100 && y < 140; };
    const auto ui = g.upload_texture<Half4>(DXGI_FORMAT_R16G16B16A16_FLOAT, W, H, [&](UINT x, UINT y) { return in_hud(x, y) ? Half4{{0, 0, half(0.75f), half(1.0f)}} : Half4{}; });
    const auto mask = g.upload_texture<std::uint8_t>(DXGI_FORMAT_R8_UNORM, W, H, [&](UINT x, UINT y) { return std::uint8_t(in_hud(x, y) ? 255 : 0); });
    const auto depth = g.upload_texture<float>(DXGI_FORMAT_R32_FLOAT, W, H, [](UINT, UINT) { return kFar; });
    // As Latewarp leaves it: turned where the frame reaches, else the frame as it stood.
    const auto start = g.upload_texture<Half4>(DXGI_FORMAT_R16G16B16A16_FLOAT, W, H, [&](UINT x, UINT y) {
        if (in_hud(x, y)) return Half4{{0, 0, half(0.75f), half(1.0f)}};
        const double cx = (x + 0.5) / W * 2 - 1, cy = 1 - (y + 0.5) / H * 2;
        const double qx = cx * m[0] + cy * m[4] + m[12], qy = cx * m[1] + cy * m[5] + m[13], qw = cx * m[3] + cy * m[7] + m[15];
        const double u = (qx / qw * 0.5 + 0.5) * W - 0.5, v = (0.5 - qy / qw * 0.5) * H - 0.5;
        return u < 0 || v < 0 || u > W - 1 || v > H - 1 ? ramp(x, y) : ramp(u, v);
    });
    D3D12_RESOURCE_DESC d = start->GetDesc();
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const auto output = g.make(D3D12_HEAP_TYPE_DEFAULT, d, D3D12_RESOURCE_STATE_COPY_DEST);
    constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    auto change = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) { const auto x = fw_test::transition_barrier(r, a, b); g.list->ResourceBarrier(1, &x); };
    change(start.Get(), kRead, D3D12_RESOURCE_STATE_COPY_SOURCE);
    g.list->CopyResource(output.Get(), start.Get());
    change(start.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, kRead);
    change(output.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    EdgeFill::Frame f;
    f.scene = scene.Get(); f.depth = depth.Get(); f.output = output.Get(); f.premultiplied = true;
    if (masked) f.mask = mask.Get(); else f.ui = ui.Get();
    f.depth_rect[2] = W; f.depth_rect[3] = H;
    std::memcpy(f.to_frame, m, sizeof(m));
    Result r;
    r.drawn = edges.draw(g.device.Get(), g.list.Get(), f, [](const char* entry, std::string& error) {
        ComPtr<ID3DBlob> code, messages;
        const char* s = EdgeFill::shaders();
        if (FAILED(D3DCompile(s, std::strlen(s), "edges", nullptr, nullptr, entry, "cs_5_1", 0, 0, &code, &messages))) error = messages ? static_cast<const char*>(messages->GetBufferPointer()) : "?";
        return code;
    });
    if (!edges.note().empty()) std::printf("%s\n", edges.note().c_str());
    change(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead);
    g.go();
    r.px = g.read_texture<Half4>(output.Get());
    return r;
}
}  // namespace

int main(int argc, char** argv) {
    rules();
    if (argc == 2 && !std::strcmp(argv[1], "--rules-only")) {
        std::printf("rules only: the edges themselves were not tested\n%s\n", g_failed ? "FAILED" : "all passed");
        return g_failed ? 1 : 0;
    }
    Gpu g;
    EdgeFill edges;
    EXPECT(!run(g, edges, 0, 0, false, false).drawn, "a view not turned is not touched");
    const struct { double yaw, pitch; int axis; const char* what; } turns[] = {{0.1, 0, 0, "right"}, {-0.1, 0, 0, "left"}, {0, 0.06, 1, "up"}, {0, -0.06, 1, "down"}, {0.1, 0.06, 0, "right and up"}, {-0.08, -0.05, 1, "left and down"}};
    for (const auto& t : turns) {
        const auto r = run(g, edges, t.yaw, t.pitch, false, false);
        EXPECT(r.drawn, t.what);
        // The ramp rises all the way along the axis, never back (what is there twice falls back), and by no jump.
        double back = 0, jump = 0;
        const UINT n = t.axis ? H : W;
        for (UINT other = 20; other < (t.axis ? W : H) - 20; other += 12)
            for (UINT i = 1; i < n; ++i) {
                const double a = t.axis ? r.at(other, i - 1, 1) : r.at(i - 1, other, 0), b = t.axis ? r.at(other, i, 1) : r.at(i, other, 0);
                back = std::max(back, a - b); jump = std::max(jump, b - a);
            }
        const double pixel = 0.8 / n;
        std::printf("turned %s: falls back by %.2f px at most, jumps by %.2f\n", t.what, back / pixel, jump / pixel);
        EXPECT(back < 0.5 * pixel, "nothing is there twice");
        EXPECT(jump < 3 * pixel, "no line between the picture and its strip");
    }
    for (const bool masked : {false, true}) {
        const auto r = run(g, edges, 0.1, 0, true, masked);
        int hud = 0, spread = 0;
        for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) {
            const bool in = x >= W - 24 && x < W - 8 && y >= 100 && y < 140;
            const bool blue = r.at(x, y, 2) > 0.5f;
            hud += in && !blue; spread += !in && blue;
        }
        EXPECT(!hud, masked ? "what the mask holds stays" : "the HUD stays where it is");
        EXPECT(!spread, "and is not stretched with the picture");
    }
    std::printf(g_failed ? "%d FAILED\n" : "edge_fill_tests: all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
