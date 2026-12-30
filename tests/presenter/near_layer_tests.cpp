// The hands and weapon by the layer of depth they fill (detect/near_layer.hpp): the rule on made-up bins, then the whole path through the
// presenter's renderer, on the software adapter (--nvidia: on the card).
//   --rules-only: the rule alone, no device at all.
//   near_layer_tests <capture prefix>...   recorded captures (<prefix>_depth.f16 ...) in turn through the same path, what was learned kept from
//   one to the next: how the mask of each one's last frame compares with the adapter's, where that was saved. "forget" between two starts over.
#include "addon/transport/producer.hpp"
#include "support/gpu_test_helpers.hpp"
#include "presenter/render/renderer.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace fw;
using Microsoft::WRL::ComPtr;

namespace {
int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// --- the rule ---
struct Bins {
    std::uint32_t v[NearLayer::kValues] = {};
    // pixels from lo to hi near planes away; of them told, of these staying and going with the camera (shares; goes: the rest)
    Bins& put(double lo, double hi, double pixels, double told, double stays, double goes = -1) {
        if (goes < 0) goes = 1 - stays;
        const auto bin = [](double z) { return std::min(NearLayer::kBins, int(std::floor(8 * std::log2(z)))); };
        const int a = bin(lo), b = bin(hi);
        for (int k = a; k <= b; ++k) {
            const double n = pixels / (b - a + 1);
            v[k * 4] += std::uint32_t(n); v[k * 4 + 1] += std::uint32_t(n * told); v[k * 4 + 2] += std::uint32_t(n * told * stays); v[k * 4 + 3] += std::uint32_t(n * told * goes);
        }
        return *this;
    }
};
Bins scene(double told) { return Bins{}.put(100, 1000, 90000, told, 0); }

void rule() {
    const Bins turning = scene(1).put(3.4, 13, 9000, 1, 0.98), still = scene(0).put(3.4, 13, 9000, 0, 0);
    {   // proof first, then held also at rest
        NearLayer l;
        for (int i = 0; i < 50; ++i) EXPECT(!l.add(still.v), "no turn: nothing is known");
        for (int i = 1; i < NearLayer::kProve; ++i) EXPECT(!l.add(turning.v), "frame %d: not proven yet", i);
        EXPECT(l.add(turning.v), "proven");
        EXPECT(l.cut() < 1 / 13.0f && l.cut() > 1 / 26.0f, "the cut lies in the gap: %.4f", l.cut());
        for (int i = 0; i < 1000; ++i) EXPECT(l.add(still.v), "held at rest");
        for (int i = 0; i < 5; ++i)
            EXPECT(!l.add(scene(0).v) && l.why() == NearLayer::kNoneNear && l.cut() < 1 / 13.0f && l.cut() > 1 / 26.0f, "nothing in the hands: ready for them, the scenery beyond (%.4f)", l.cut());
        EXPECT(!l.add(Bins{}.v) && l.cut() == 0, "no picture: nothing ready");
        EXPECT(l.add(still.v), "...and back");
        const Bins reload = scene(1).put(3.4, 13, 9000, 1, 0.3, 0.05);
        for (int i = 0; i < 200; ++i) EXPECT(l.add(reload.v), "a reload: neither stays nor goes, still held");
        // a wall within the hands' reach: at rest it cannot be told by its motion, but by its size; turning, at once
        EXPECT(!l.add(Bins{}.put(3.4, 13, 95000, 0, 0).v), "a wall filling the view at the hands' distance");
        Bins wall = Bins{}.put(3.4, 13, 9000, 1, 1).put(3.4, 13, 60000, 1, 0);
        EXPECT(!l.add(wall.v) && l.why() == NearLayer::kTouching, "a wall that fills the view and goes with it: at once, by its size");
        EXPECT(l.add(turning.v), "...and back");
        // an odd frame: the gun's layer as large as ever, half of it going with the scenery
        const Bins odd = scene(1).put(3.4, 13, 9000, 1, 0.5);
        const auto ridden = l.ridden();
        for (int i = 1; i < NearLayer::kDoubt; ++i) EXPECT(l.add(odd.v), "odd frame %d: ridden out", i);
        EXPECT(l.add(turning.v) && l.doubts() == 0 && l.ridden() == ridden + 1, "...a good one clears the doubt");
        for (int i = 1; i < NearLayer::kDoubt; ++i) EXPECT(l.add(odd.v) && l.add(still.v), "...one at rest does not");
        EXPECT(!l.add(odd.v), "the third with no proof between: let go");
        EXPECT(!l.add(still.v) && l.why() == NearLayer::kContradicted, "...and it stays out until proven again");
        EXPECT(!l.add(scene(0).v) && l.why() == NearLayer::kNoneNear && l.cut() == 0, "...nor is it ready with nothing near");
        EXPECT(l.add(turning.v), "...by one frame");
        EXPECT(!l.add(Bins(still).put(13, 40, 30000, 0, 0).v) && l.why() == NearLayer::kTouching, "no gap to the scenery: not held");
        // a longer weapon has to prove itself
        const Bins longer = scene(1).put(4, 22, 7000, 1, 0.99), longer_still = scene(0).put(4, 22, 7000, 0, 0);
        EXPECT(!l.add(longer_still.v), "a longer weapon at rest: not known");
        for (int i = 1; i < NearLayer::kProve; ++i) EXPECT(!l.add(longer.v), "a longer weapon: proving");
        EXPECT(l.add(longer.v) && l.add(longer_still.v) && l.add(still.v), "...then both");
        for (int i = 0; i < NearLayer::kDrop; ++i) l.add(scene(1).put(3.4, 13, 9000, 1, 0).v);
        EXPECT(!l.proven(), "contradicted time and again: forgotten");
    }
    {   // the weapon in the hands reaches a little further than learned (E147: S.T.A.L.K.E.R. 2, 13.4 near planes known, 17.4 seen, all of it staying
        // with the camera: half a second without it, though that very frame proved it)
        const Bins further = scene(1).put(3.4, 17, 9300, 1, 1), further_still = scene(0).put(3.4, 17, 9300, 0, 0), wall = scene(1).put(3.4, 13, 9000, 1, 1).put(13, 17, 9000, 1, 0);
        NearLayer l;
        for (int i = 0; i < 2 * NearLayer::kProve; ++i) l.add(turning.v);
        EXPECT(!l.add(further_still.v) && l.why() == NearLayer::kTouching, "at rest it may be a wall: not held");
        EXPECT(l.add(further.v) && l.cut() < 1 / 17.0f && l.cut() > 1 / 30.0f, "the frame that proves all of it: held at once, whole (%.4f)", l.cut());
        for (int i = 0; i < 30; ++i) EXPECT(l.add(further_still.v), "...and at rest after it");
        EXPECT(l.add(turning.v) && l.add(still.v) && !l.add(further_still.v), "...until it is short again");
        l.add(further.v);
        for (int i = 0; i < 5; ++i) l.add(wall.v);
        EXPECT(!l.add(wall.v), "a wall there instead: let go");
    }
    {   // a weapon that lags behind as a turn begins (E139): it goes with the scenery, but looks as it always did
        const Bins sways = scene(1).put(3.4, 13, 9000, 1, 0.05), wall = scene(1).put(3.4, 13, 14000, 1, 0);
        NearLayer l;
        for (int i = 0; i < 2 * NearLayer::kProve; ++i) l.add(turning.v);
        for (int i = 1; i < NearLayer::kSway; ++i) EXPECT(l.add(sways.v), "a lagging weapon, frame %d: held", i);
        EXPECT(!l.add(sways.v), "...not for ever");
        for (int i = 0; i < 2 * NearLayer::kProve; ++i) l.add(turning.v);
        for (int i = 1; i < NearLayer::kDoubt; ++i) l.add(wall.v);
        EXPECT(!l.add(wall.v), "a wall in its place, larger: let go as before");
        for (int i = 0; i < 2 * NearLayer::kProve; ++i) l.add(turning.v);
        for (int i = 1; i < NearLayer::kDoubt; ++i) l.add(sways.v, false);
        EXPECT(!l.add(sways.v, false), "no turn, no lag: let go as before");
        NearLayer walked;
        for (int i = 0; i < 5 * NearLayer::kKeep; ++i) walked.add(turning.v, false);
        EXPECT(walked.add(turning.v, false) && walked.worth() < 0, "proven by walking alone: held, and not worth remembering");
        for (int i = 1; i < NearLayer::kDoubt; ++i) walked.add(sways.v);
        EXPECT(!walked.add(sways.v), "...and let go as before");
    }
    {   // what is remembered (E139)
        NearLayer l;
        for (int i = 0; i < NearLayer::kProve + NearLayer::kKeep - 1; ++i) { l.add(turning.v); EXPECT(l.worth() < 0, "not sure yet"); }
        l.add(turning.v);
        const int bin = l.worth();
        EXPECT(bin >= 0, "sure of it");
        l.rest();
        EXPECT(l.proven() && l.recalled() && l.cut() == 0 && l.add(still.v), "switched off and on: held from the first frame");
        NearLayer next;
        next.recall(bin);
        EXPECT(next.add(still.v) && next.add(turning.v) && !next.recalled(), "the next start: held at once, then proven");
        next.recall(bin);
        EXPECT(next.add(still.v) && !next.add(scene(1).put(3.4, 13, 9000, 1, 0).v), "wrong: let go at the first frame that says so");
        for (int i = 1; i < NearLayer::kDrop; ++i) next.add(scene(1).put(3.4, 13, 9000, 1, 0).v);
        EXPECT(!next.proven() && next.dropped() && next.worth() < 0, "...and forgotten");
        for (int i = 0; i < NearLayer::kProve; ++i) next.add(turning.v);
        EXPECT(next.add(still.v) && !next.dropped(), "...then learned like new");
        // too long, from another weapon or depth range: somebody inside it, the gun before them
        next.recall(40);
        const Bins somebody = Bins{}.put(100, 1000, 80000, 1, 0).put(3.4, 6, 9000, 1, 1).put(16, 20, 9000, 1, 0);
        EXPECT(next.add(somebody.v) && next.cut() > 1 / 16.0f, "the gun is held, not who stands behind it (%.3f)", next.cut());
        EXPECT(next.add(somebody.v, false) && next.cut() > 1 / 16.0f && next.reach() < 8, "...and the reach is put right (%.1f)", next.reach());
        next.recall(18);
        EXPECT(!next.add(still.v) && next.why() == NearLayer::kTouching, "too short: not held");
        for (int i = 0; i < NearLayer::kProve; ++i) next.add(turning.v);
        EXPECT(next.add(still.v), "...until the longer one is proven");
        next.recall(-1); EXPECT(!next.proven(), "nothing remembered");
        next.recall(1000); EXPECT(!next.proven(), "nonsense is not taken");
        // grass that runs on into the scenery, the weapon away: not held, and nothing is forgotten for it
        for (int i = 0; i < 2 * NearLayer::kProve; ++i) next.add(turning.v);
        for (int i = 0; i < 5 * NearLayer::kDrop; ++i) EXPECT(!next.add(Bins{}.put(8, 1000, 90000, 1, 0).v), "grass: not held");
        EXPECT(next.proven(), "...and the hands still known");
    }
    const auto never = [](const char* what, const Bins& b) {
        NearLayer l;
        for (int i = 0; i < 200; ++i) l.add(b.v);
        EXPECT(!l.proven() && l.cut() == 0, "%s: never held", what);
    };
    never("a person that near, walking along", scene(1).put(10, 20, 9000, 1, 0.5));
    never("a weapon that never rests", scene(1).put(3.4, 13, 9000, 1, 0.3, 0.05));
    never("leaves before the eyes", scene(1).put(5, 9, 9000, 1, 0));
    never("scenery right behind the hands", Bins{}.put(3.4, 13, 9000, 1, 1).put(13, 1000, 90000, 1, 0));
    never("a picture that ignores the camera", Bins{}.put(3.4, 13, 9000, 1, 1).put(100, 1000, 90000, 1, 1));
    never("nothing but the hands tells", scene(0).put(3.4, 13, 9000, 1, 1));
    never("a speck", scene(1).put(5, 6, 100, 1, 1));
    never("no picture", Bins{});
    NearLayer squeezed;
    for (int i = 0; i < NearLayer::kProve; ++i) squeezed.add(scene(1).put(2.4, 60, 50000, 1, 0).put(1.01, 1.05, 9000, 1, 1).v);
    EXPECT(squeezed.cut() > 1 / 1.5f && squeezed.cut() < 1 / 1.09f, "a squeezed depth range: %.3f", squeezed.cut());
}

// The hands lost to scenery that comes near, and taken up again: the scenery is never held with them, and nothing is forgotten for it.
void scenery_comes_near() {
    // (hands from 3.4 to 13 near planes away, a wall that fills the rest of the view)
    const auto view = [](double wall, bool turning) { return Bins{}.put(3.4, 13, 9000, turning, 0.98).put(wall, wall * 1.3, 90000, turning, 0); };
    const auto known = [&](NearLayer& l) { for (int i = 0; i < 2 * NearLayer::kProve; ++i) l.add(view(100, true).v); return l.proven(); };
    for (const bool turning : {false, true}) {
        NearLayer l;
        EXPECT(known(l), "known in the open");
        for (int visit = 0; visit < 20; ++visit) {
            for (const double wall : {60.0, 40.0, 30.0, 20.0}) for (int i = 0; i < 20; ++i)
                EXPECT(l.add(view(wall, turning).v) && l.cut() > 1 / wall && l.cut() < 1 / 13.0, "a wall at %.0f, turning %d: the hands alone (cut %.4f)", wall, turning, l.cut());
            for (const double wall : {16.0, 14.0}) for (int i = 0; i < 40; ++i)
                EXPECT(!l.add(view(wall, turning).v) && l.cut() == 0 && l.why() == NearLayer::kTouching, "a wall at %.0f, turning %d: no gap, nothing held (%u)", wall, turning, l.why());
            EXPECT(l.proven(), "the hands are still known (visit %d)", visit);
            if (turning) EXPECT(l.add(view(20, true).v), "a step back while turning: held with the first frame");
            else EXPECT(l.add(view(20, false).v), "a step back at rest: held with the first frame");
        }
    }
    // a cut to a loading screen (no picture), then another place: held at once, by a cut that fits the new scenery
    NearLayer l;
    EXPECT(known(l), "known before the cut");
    for (int i = 0; i < 300; ++i) EXPECT(!l.add(Bins{}.v) && l.cut() == 0, "nothing on the screen: nothing held");
    EXPECT(l.add(view(20, false).v) && l.cut() > 1 / 20.0, "after it: the hands at once, without the wall behind them");
}

// Automatic (E147): the exact outline where an adapter gives it, else this layer wherever the game hands over its HUD - there it was no way at
// all, and the weapon turned with the scenery (S.T.A.L.K.E.R. 2 without its adapter). Elsewhere what moves with the camera, as before.
void automatic() {
    Settings s{};
    s.keep_attached = 1;
    EXPECT(hands_way(s, true) == kHandsByLayer && hands_way(s, false) == kHandsByItself, "automatic: by the layer only beside the game's own HUD");
    for (const std::uint32_t chosen : {kHandsByMotion, kHandsByLayer}) for (const bool hud : {false, true}) {
        s.hands_by_motion = chosen;
        EXPECT(hands_way(s, hud) == chosen, "a way chosen by hand is kept");
    }
    s.hands_by_motion = hands_way(Settings{}, true);
    EXPECT(hands_by_layer(s), "looked for by its layer");
    s.viewmodel_mask = 1;
    EXPECT(!hands_by_layer(s), "an adapter's outline goes before it");
    s.viewmodel_mask = 0; s.keep_attached = 0;
    EXPECT(!hands_by_layer(s), "not held where it is not to be");
}

// --- the whole path ---
struct Rig {
    static constexpr DXGI_FORMAT kColour = DXGI_FORMAT_R8G8B8A8_UNORM;
    UINT W, H;
    fw_test::GpuContext gpu;
    std::unique_ptr<fw_test::TestWindow> window;
    Producer producer;
    Renderer renderer;
    ComPtr<ID3D12Resource> picture;
    std::uint64_t id = 0;
    bool ok = false;
    Rig(UINT w, UINT h, bool nvidia) : W(w), H(h) {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> warp;
        ComPtr<IDXGIAdapter1> card = nvidia ? fw_test::find_nvidia_adapter() : nullptr;
        ComPtr<ID3D12Device> device;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))) return;
        if (FAILED(D3D12CreateDevice(card ? static_cast<IUnknown*>(card.Get()) : warp.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) return;
        gpu.init(device.Get(), false, true, false);
        window = std::make_unique<fw_test::TestWindow>(L"FwNearLayer", int(W), int(H));
        if (!producer.attach(device.Get())) { std::printf("producer\n"); return; }
        producer.set_swapchain(*window, W, H, kColour, 0);
        picture = gpu.upload_texture<std::uint32_t>(kColour, W, H, [](UINT, UINT) { return 0xFF406080u; }, D3D12_RESOURCE_STATE_COMMON);
        const Shared& sh = *producer.shared();
        std::string error;
        if (!renderer.init(sh.adapter, *window, W, H, kColour, 0, error) || !renderer.open_session(sh.producer_pid, sh.session, error)) { std::printf("renderer: %s\n", error.c_str()); return; }
        renderer.set_near_layer(true);
        ok = true;
    }
    struct Frame { UINT w, h; std::function<float(UINT, UINT)> depth; std::function<void(UINT, UINT, float*)> motion; float to_prev[16], proj[16]; float mv[2]; bool inverted; Rect2 rect; };
    // (Renderer::wait_idle gives up after two seconds, which the software adapter can need for a full-size frame: a mask read then is half drawn)
    void settle() { while (!renderer.wait_idle()) ++slow; }
    int slow = 0;
    // The mask handed to the warp for this frame; empty: none.
    std::vector<std::uint8_t> run(const Frame& f, bool fit_only = true, bool look = true) {
        Shared& sh = const_cast<Shared&>(*producer.shared());
        for (auto& s : sh.slots) s.state = kFree;
        struct Pair { float x, y; };
        auto depth = gpu.upload_texture<float>(DXGI_FORMAT_R32_FLOAT, f.w, f.h, f.depth, D3D12_RESOURCE_STATE_COMMON);
        auto motion = gpu.upload_texture<Pair>(DXGI_FORMAT_R32G32_FLOAT, f.w, f.h, [&](UINT x, UINT y) { float m[2]; f.motion(x, y, m); return Pair{m[0], m[1]}; }, D3D12_RESOURCE_STATE_COMMON);
        Camera cam{};
        std::memcpy(cam.view_to_clip, f.proj, sizeof(f.proj));
        std::memcpy(cam.clip_to_prev_clip, f.to_prev, sizeof(f.to_prev));
        cam.right[1] = 1; cam.up[2] = 1; cam.fwd[0] = 1;
        cam.near_plane = 1; cam.fov = 1.5f; cam.aspect = float(W) / H; cam.depth_inverted = f.inverted;
        ++id;
        producer.on_constants(id, cam);
        producer.on_tag(id, kDepth, depth.Get(), D3D12_RESOURCE_STATE_COMMON, f.rect.x, f.rect.y, f.rect.w, f.rect.h, gpu.list.Get());
        producer.on_tag(id, kMotion, motion.Get(), D3D12_RESOURCE_STATE_COMMON, f.rect.x, f.rect.y, f.rect.w, f.rect.h, gpu.list.Get());
        const auto token = producer.begin_present(picture.Get(), gpu.list.Get());
        gpu.submit();
        producer.finish_present(gpu.queue.Get(), token);
        gpu.wait();
        gpu.open();
        int slot = -1;
        for (int i = 0; i < kSlots; ++i) if (sh.slots[i].state == kReady && sh.slots[i].frame_id == id) slot = i;
        EXPECT(slot >= 0, "a frame published");
        if (slot < 0) return {};
        renderer.begin_frame();
        const IngestedSource src = renderer.ingest(sh, slot);
        EXPECT(src.has_depth && src.has_motion, "depth and motion taken in");
        renderer.analyze_motion(src, f.to_prev, f.mv[0], f.mv[1], true, f.inverted, true, true, id, 0.0f, fit_only);
        EXPECT(src.has_viewmodel == (renderer.viewmodel_cover_mask(src) != nullptr), "a mask where one is said to be");
        // (E147: what the menu says of the weapon. With the game's HUD layers only the camera is fitted, and it said "Look around to find it")
        EXPECT((renderer.character_source() == 3) == src.has_viewmodel, "the menu told of it (%u, %s)", renderer.character_source(), fit_only ? "the camera alone fitted" : "all analysed");
        source = renderer.character_source();
        renderer.finish_frame(false, 0);
        settle();
        std::vector<std::uint8_t> mask;
        if (!src.has_viewmodel || !look) return mask;
        std::vector<std::uint16_t> px;
        std::uint32_t w = 0, h = 0;
        for (bool whole = false; !whole;) {  // (it waits no longer either, and says nothing of it: what took that long is read again)
            const auto from = std::chrono::steady_clock::now();
            EXPECT(renderer.read_back(23, px, w, h) && w == W && h == H, "the mask read back");
            whole = std::chrono::steady_clock::now() - from < std::chrono::milliseconds(1900);
            settle();
        }
        for (std::size_t i = 0; i < px.size(); i += 4) mask.push_back(fw_test::half_to_float(px[i]) > 0.5f);
        return mask;
    }
    std::uint32_t source = 0;
};

// A made-up game: scenery 100 near planes away, a gun on the lower right, the view turned by `turn` since the frame before.
struct Made { double turn = 0, step = 0; float gun = 5, wall = 100; bool gun_out = true, inverted = true; };
constexpr UINT DW = 320, DH = 180;
bool gun_at(double u, double v) { return u > 0.6 && u < 0.9 && v > 0.55; }
Rig::Frame made(const Made& g) {
    Rig::Frame f{};
    f.w = DW; f.h = DH; f.rect = {0, 0, DW, DH}; f.inverted = g.inverted; f.mv[0] = f.mv[1] = 1;
    const auto raw = [g](double z) { return float(g.inverted ? 1 / z : 1 - 1 / z); };
    f.depth = [=](UINT x, UINT y) { return raw(g.gun_out && gun_at((x + .5) / DW, (y + .5) / DH) ? g.gun : g.wall); };
    const double c = std::cos(g.turn), s = std::sin(g.turn), sx = 0.9;
    const double side = g.step * sx;  // (times the nearness: with standard depth that is 1 - depth)
    const double m[16] = {c, 0, 0, -s / sx, 0, 1, 0, 0, g.inverted ? side : -side, 0, 1, 0, s * sx + (g.inverted ? 0 : side), 0, 0, c};
    for (int i = 0; i < 16; ++i) { f.to_prev[i] = float(m[i]); f.proj[i] = 0; }
    f.proj[0] = float(sx); f.proj[5] = 1.6f; f.proj[11] = 1; f.proj[14] = 1;
    f.motion = [=](UINT x, UINT y, float* out) {
        out[0] = out[1] = 0;
        const double u = (x + .5) / DW, v = (y + .5) / DH, X = u * 2 - 1, Y = 1 - v * 2;
        if (g.gun_out && gun_at(u, v)) return;
        const double w = X * m[3] + c;
        out[0] = float((X * m[0] + s * sx + side / g.wall) / w * .5 + .5 - u); out[1] = float(.5 - Y / w * .5 - v);
    };
    return f;
}
void path(bool nvidia) {
    for (const bool inverted : {true, false}) {
        Rig rig(640, 360, nvidia);
        if (!rig.ok) { EXPECT(false, "no device to run on"); return; }
        Made g;
        g.inverted = inverted;
        const auto wrong = [&](const std::vector<std::uint8_t>& m) {  // pixels off, further than the render pixel it is widened by
            int n = 0;
            for (UINT y = 0; y < rig.H; ++y) for (UINT x = 0; x < rig.W; ++x) {
                bool in = true, beside = false;
                for (int dy = -4; dy <= 4; ++dy) for (int dx = -4; dx <= 4; ++dx) {
                    const bool a = gun_at((int(x) + dx + .5) / rig.W, std::min((int(y) + dy + .5) / rig.H, .999));
                    in = in && a; beside = beside || a;
                }
                n += m[y * rig.W + x] ? !beside : in;
            }
            return n;
        };
        for (int i = 0; i < 6; ++i) EXPECT(rig.run(made(g)).empty(), "at rest: nothing known");
        g.turn = 0.05;
        for (int i = 0; i < NearLayer::kProve; ++i) EXPECT(rig.run(made(g)).empty(), "turning, frame %d: proving", i);
        for (int i = 0; i < 3; ++i) rig.run(made(g));  // (the values come back once the slot comes round)
        auto m = rig.run(made(g), false);
        EXPECT(!m.empty() && wrong(m) == 0, "turning: the gun's outline (%d pixels off)", m.empty() ? -1 : wrong(m));
        EXPECT(rig.source == 3, "the analysis takes the same layer (%u)", rig.source);
        g.turn = 0;
        for (int i = 0; i < 8; ++i) { m = rig.run(made(g)); EXPECT(!m.empty() && wrong(m) == 0, "at rest: still held"); }
        g.gun_out = false;
        for (int i = 0; i < 4; ++i) m = rig.run(made(g));
        EXPECT(std::count(m.begin(), m.end(), 1) == 0, "nothing in the hands: nothing held");
        // a sprint (E144): the hands out of the picture and back, each time held in the frame that brings them back
        for (int swing = 0; swing < 3; ++swing) {
            g.gun_out = true;
            for (int i = 0; i < 6; ++i) { m = rig.run(made(g)); EXPECT(!m.empty() && wrong(m) == 0, "swing %d, frame %d back: held", swing, i); }
            g.gun_out = false;
            for (int i = 0; i < 6; ++i) m = rig.run(made(g));
            EXPECT(std::count(m.begin(), m.end(), 1) == 0, "swing %d: away, nothing held", swing);
        }
        g.wall = 5; g.turn = 0.05;
        for (int i = 0; i < 4; ++i) m = rig.run(made(g));
        EXPECT(m.empty(), "a wall at the gun's distance: not held");
        rig.renderer.set_near_layer(false);
        g = Made{}; g.inverted = inverted;
        EXPECT(rig.run(made(g)).empty() && rig.run(made(g)).empty(), "switched off: nothing");
        rig.renderer.set_near_layer(true);
        for (int i = 0; i < 6; ++i) m = rig.run(made(g));  // (the first counts come back once the slot comes round)
        EXPECT(!m.empty() && wrong(m) == 0, "...and on again: held without a turn (known %d, why %u, reach %.1f)", int(rig.renderer.near_layer().proven()), rig.renderer.near_layer().why(), rig.renderer.near_layer().reach());
        // walking sideways, the view not turned: the scenery goes by, the gun stays (E139)
        rig.renderer.set_near_memory(-1, inverted);
        g.step = 1; g.wall = 20;
        for (int i = 0; i < NearLayer::kProve; ++i) EXPECT(rig.run(made(g)).empty(), "sideways, frame %d: proving", i);
        for (int i = 0; i < 4; ++i) m = rig.run(made(g));
        EXPECT(!m.empty() && wrong(m) == 0, "sideways: the gun's outline");
        for (const bool same : {true, false}) {  // (a memory of the other kind of depth is of no use)
            rig.renderer.set_near_memory(20, same ? inverted : !inverted);
            g = Made{}; g.inverted = inverted;
            for (int i = 0; i < 4; ++i) m = rig.run(made(g));
            EXPECT(m.empty() != same && rig.renderer.near_layer().proven() == same, "remembered, the depth %s", same ? "as it was" : "the other way round");
        }
    }
}

// --- recorded captures ---
struct Half { UINT w = 0, h = 0; std::vector<std::uint16_t> v; float at(UINT x, UINT y, int c) const { return fw_test::half_to_float(v[(std::size_t(y) * w + x) * 4 + c]); } };
bool load(const std::string& path, Half& out) {
    std::ifstream f(path, std::ios::binary);
    std::uint32_t head[2];
    if (!f.read(reinterpret_cast<char*>(head), 8)) return false;
    out.w = head[0]; out.h = head[1]; out.v.resize(std::size_t(out.w) * out.h * 4);
    return bool(f.read(reinterpret_cast<char*>(out.v.data()), std::streamsize(out.v.size() * 2)));
}
int replay(int argc, char** argv, bool nvidia) {
    constexpr UINT W = 3440, H = 1440;
    Rig rig(W, H, nvidia);
    if (!rig.ok) return 1;
    for (int a = 1; a < argc; ++a) {
        const std::string prefix = argv[a];
        if (prefix[0] == '-') continue;
        if (prefix == "forget") { rig.renderer.set_near_memory(-1, false); continue; }
        Half depth[2], motion[2], exact;
        Rig::Frame f[2]{};
        const char* const when[2] = {"prev", "current"};
        const char* const part[2] = {"_prev_", "_"};
        bool ok = true;
        for (int k = 0; k < 2; ++k) ok = ok && load(prefix + part[k] + "depth.f16", depth[k]) && load(prefix + part[k] + "motion.f16", motion[k]);
        std::ifstream cams(prefix + "_cameras.txt");
        for (std::string line; std::getline(cams, line);) {
            std::istringstream in(line);
            std::string name, what;
            in >> name >> what;
            for (int k = 0; k < 2; ++k) if (name == when[k]) {
                if (what == "frame") for (std::string t; in >> t;) {
                    if (t == "depth_rect") in >> f[k].rect.x >> f[k].rect.y >> f[k].rect.w >> f[k].rect.h;
                    else if (t == "mv_scale") in >> f[k].mv[0] >> f[k].mv[1];
                    else if (t == "depth_inverted") in >> f[k].inverted;
                } else if (what == "view_to_clip") for (float& v : f[k].proj) in >> v;
                else if (what == "clip_to_prev_clip") for (float& v : f[k].to_prev) in >> v;
            }
        }
        if (!ok || !f[1].rect.w) { std::printf("%s: not read\n", prefix.c_str()); return 1; }
        for (int k = 0; k < 2; ++k) {
            f[k].w = depth[k].w; f[k].h = depth[k].h;
            f[k].depth = [d = &depth[k]](UINT x, UINT y) { return d->at(x, y, 0); };
            f[k].motion = [m = &motion[k]](UINT x, UINT y, float* o) { x = std::min(x, m->w - 1); y = std::min(y, m->h - 1); o[0] = m->at(x, y, 0); o[1] = m->at(x, y, 1); };
        }
        const bool knew = rig.renderer.near_layer().proven();
        for (int i = 0; i < NearLayer::kProve + 3; ++i) rig.run(f[i & 1], true, false);
        const auto mask = rig.run(f[1]);
        const NearLayer& l = rig.renderer.near_layer();
        static const char* const why[] = {"learning", "in use", "nothing near", "touching", "contradicted"};
        std::printf("%s | %s, now %s, reach %.2f, held %.2f%%", prefix.substr(prefix.find_last_of('/') + 1).c_str(), knew ? "knew the layer" : "new", why[l.why()], l.reach(),
                    mask.empty() ? 0.0 : 100.0 * double(std::count(mask.begin(), mask.end(), 1)) / double(mask.size()));
        if (load(prefix + "_viewmodel.f16", exact) && exact.w == W && exact.h == H) {
            std::size_t gun = 0, missed = 0, beyond = 0;
            for (std::size_t i = 0; i < exact.v.size() / 4; ++i) {
                const bool e = fw_test::half_to_float(exact.v[i * 4]) > 0.5f, held = !mask.empty() && mask[i];
                gun += e; missed += e && !held; beyond += held && !e;
            }
            std::printf(" | the adapter's %zu px: missed %.2f%%, beyond it %.2f%%", gun, 100.0 * missed / std::max<std::size_t>(1, gun), 100.0 * beyond / std::max<std::size_t>(1, gun));
        }
        std::printf("\n");
        std::fflush(stdout);
    }
    std::printf("waits that ran out: %d\n", rig.slow);
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc == 2 && !std::strcmp(argv[1], "--rules-only")) {
        rule();
        scenery_comes_near();
        automatic();
        std::printf("rules only: the path through the renderer was not tested\n");
        if (!failures) std::printf("near_layer_tests: all passed\n");
        return failures ? 1 : 0;
    }
    bool nvidia = false, captures = false;
    for (int i = 1; i < argc; ++i) (std::strcmp(argv[i], "--nvidia") == 0 ? nvidia : captures) = true;
    if (captures) return replay(argc, argv, nvidia);
    rule();
    scenery_comes_near();
    automatic();
    path(nvidia);
    if (!failures) std::printf("near_layer_tests: all passed\n");
    return failures ? 1 : 0;
}
