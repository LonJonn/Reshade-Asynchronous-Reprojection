// The game adapters' host without a game (addon/adapters/host_logic.hpp): which adapter a game gets, when it is
// trusted and when let go, its switches, and that nothing is registered for a game without one. And the X-Ray adapter
// (addon/adapters/xray.cpp) fed recorded-style frames as plain events.
#include "addon/adapters/host_logic.hpp"
#include "addon/adapters/rtti.hpp"
#include "addon/adapters/xray.hpp"
#include "addon/adapters/stalker2.hpp"
#include "addon/adapters/toolkit/aim.hpp"
#include "addon/adapters/xray_view_layout.hpp"
#include "addon/input_feed.hpp"
#include "addon/ui_layer_aside.hpp"
#include "presenter/camera_update.hpp"
#include "presenter/hud_learn_rules.hpp"
#include "presenter/mouse_arbiter.hpp"
#include "shared/input_feed.hpp"
#include "shared/direct_camera.hpp"
#include <array>
#include <cmath>
#include <cstdio>
#include <map>

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

using namespace fw::adapters;

namespace {

// An adapter whose verdict for each frame is set by the test.
struct FakeAdapter final : GameAdapter {
    static inline Verdict next = Verdict::kNotSeen;
    static inline int events = 0, resets = 0;
    std::uint32_t capabilities() const override { return kCapHud | kCapFirstPerson | kCapInputFeed | kCapViewTurn; }
    void on_event(const AdapterEvent& e, Output& out) override {
        ++events;
        if (e.kind == EventKind::kDraw) out.hud_before_d3d11(e.context, 0xBB, HudBefore::kCopyNow);  // (each draw says something)
    }
    Verdict end_frame() override { return next; }
    void reset() override { ++resets; }
    bool first_person_draw(const AdapterEvent& e) const override { return e.kind == EventKind::kDraw; }  // (every draw)
    bool first_person_depth(float& lo, float& hi) const override { lo = 0.0f; hi = 0.02f; return true; }
};

bool matches_fake(const GameInfo& game) { return exe_name(game.exe_path) == L"fakegame.exe"; }
bool matches_other(const GameInfo& game) { return exe_name(game.exe_path) == L"other.exe"; }
std::unique_ptr<GameAdapter> create_fake() { return std::make_unique<FakeAdapter>(); }

const std::vector<AdapterDescriptor> kTable = {
    {"fake", "Fake engine", matches_fake, create_fake},
    {"other", "Other engine", matches_other, create_fake},
};

struct CountingRegistrar final : Registrar {
    int registered = 0, unregistered = 0;
    void register_events() override { ++registered; }
    void unregister_events() override { ++unregistered; }
};

std::function<std::string(const std::string&)> settings(std::map<std::string, std::string> values) {
    return [values](const std::string& key) {
        const auto it = values.find(key);
        return it == values.end() ? std::string() : it->second;
    };
}

void present(HostCore& host, Verdict v) {
    FakeAdapter::next = v;
    AdapterEvent e;
    e.kind = EventKind::kPresent;
    host.on_event(e);
}

void test_selection() {
    EXPECT(exe_name(L"C:\\Games\\Bin\\FakeGame.EXE") == L"fakegame.exe", "the file name, lower case");
    const GameInfo fake{L"C:\\Games\\FakeGame.exe"}, unknown{L"C:\\Games\\Unknown.exe"};
    EXPECT(select_adapter(kTable, fake, "") == 0, "auto (empty) picks the matching adapter");
    EXPECT(select_adapter(kTable, fake, "auto") == 0, "auto picks the matching adapter");
    EXPECT(select_adapter(kTable, GameInfo{L"D:\\other.exe"}, "auto") == 1, "auto picks the second when it matches");
    EXPECT(select_adapter(kTable, unknown, "auto") == -1, "no adapter for an unknown game");
    EXPECT(select_adapter(kTable, fake, "off") == -1, "off: none, even for a matching game");
    EXPECT(select_adapter(kTable, unknown, "other") == 1, "an id forces that adapter on any game");
    EXPECT(select_adapter(kTable, fake, "nonsense") == -1, "an unknown id: none");
    EXPECT(select_adapter({}, fake, "auto") == -1, "an empty table: none");
}

void test_registration() {
    CountingRegistrar reg;
    HostCore host;
    host.init(kTable, GameInfo{L"C:\\Games\\Unknown.exe"}, settings({}), reg);
    EXPECT(!host.active() && reg.registered == 0, "no adapter: no events registered");
    host.shutdown();
    EXPECT(reg.unregistered == 0, "nothing to unregister");

    host.init({}, GameInfo{L"C:\\Games\\FakeGame.exe"}, settings({}), reg);
    EXPECT(!host.active() && reg.registered == 0, "empty table: no events registered");

    host.init(kTable, GameInfo{L"C:\\Games\\FakeGame.exe"}, settings({{"Adapter", "off"}}), reg);
    EXPECT(!host.active() && reg.registered == 0, "Adapter=off: no events registered");

    host.init(kTable, GameInfo{L"C:\\Games\\FakeGame.exe"}, settings({}), reg);
    EXPECT(host.active() && reg.registered == 1, "a matching adapter registers once");
    EXPECT(std::string(host.name()) == "Fake engine", "its name");
    host.shutdown();
    EXPECT(reg.unregistered == 1 && !host.active(), "shutdown unregisters");
}

void test_health() {
    CountingRegistrar reg;
    HostCore host;
    host.init(kTable, GameInfo{L"FakeGame.exe"}, settings({}), reg);
    EXPECT(host.health() == Health::kProbation && !host.gives(kCapHud), "starts on probation, nothing used");

    for (int i = 0; i < 500; ++i) present(host, Verdict::kNotSeen);
    EXPECT(host.health() == Health::kProbation, "frames without a verdict (menus, loading) change nothing");

    for (int i = 0; i < Health::kConfirmFrames - 1; ++i) present(host, Verdict::kConfirmed);
    EXPECT(host.health() == Health::kProbation, "not trusted before %d confirmed frames", Health::kConfirmFrames);
    present(host, Verdict::kConfirmed);
    EXPECT(host.health() == Health::kHealthy && host.gives(kCapHud) && !host.gives(kCapFirstPerson), "HUD alone trusted after HUD evidence");
    EXPECT(!host.gives(kCapSceneBehind), "a capability it does not offer is never given");

    // Occasional contradictions (a glitch) do not let it go.
    for (int i = 0; i < 200; ++i) present(host, i % 10 == 0 ? Verdict::kContradicted : Verdict::kConfirmed);
    EXPECT(host.health() == Health::kHealthy, "one in ten contradicted: still trusted");

    // A reset (resolution change) puts it back on probation.
    const int resets = FakeAdapter::resets;
    host.reset();
    EXPECT(host.health() == Health::kProbation && FakeAdapter::resets == resets + 1, "reset: probation, the adapter told");

    // Contradicted on many recent frames: let go for good.
    for (int i = 0; i < Health::kContradictLimit; ++i) present(host, Verdict::kContradicted);
    EXPECT(host.health() == Health::kDetached && !host.gives(kCapHud), "let go after %d contradictions", Health::kContradictLimit);
    const int events = FakeAdapter::events;
    present(host, Verdict::kConfirmed);
    EXPECT(FakeAdapter::events > events && host.gives(kCapInputFeed) && host.gives(kCapViewTurn),
           "HUD contradictions do not stop independent input and view checks");
    AdapterEvent draw{};
    draw.kind = EventKind::kDraw;
    draw.deferred = true;
    for (int i = 0; i < Health::kConfirmFrames; ++i) { host.on_event(draw); present(host, Verdict::kNotSeen); }
    EXPECT(!host.gives(kCapFirstPerson), "deferred draws cannot qualify immediate replay");
    draw.deferred = false;
    for (int i = 0; i < Health::kConfirmFrames; ++i) { host.on_event(draw); present(host, Verdict::kNotSeen); }
    EXPECT(host.gives(kCapFirstPerson) && !host.gives(kCapHud), "first-person detection independent of HUD");

    host.reset();
    EXPECT(host.health() == Health::kDetached, "a reset does not bring it back");
    host.shutdown();

    // A fault inside the adapter (the host's guard calls detach).
    host.init(kTable, GameInfo{L"FakeGame.exe"}, settings({}), reg);
    host.detach();
    const int before = FakeAdapter::events;
    present(host, Verdict::kConfirmed);
    EXPECT(host.faulted() && FakeAdapter::events == before && !host.gives(kCapInputFeed) && !host.gives(kCapViewTurn),
           "an adapter fault stops all paths");
    host.shutdown();
}

void test_switches() {
    EXPECT(enabled_capabilities(kCapHud | kCapFirstPerson, nullptr) == (kCapHud | kCapFirstPerson), "all on by default");
    EXPECT(enabled_capabilities(kCapHud | kCapFirstPerson, [](const std::string& k) { return k == "AdapterHud" ? '0' : '\0'; }) == kCapFirstPerson,
           "AdapterHud=0 turns the HUD off");
    EXPECT(enabled_capabilities(kCapHud, [](const std::string&) { return '1'; }) == kCapHud, "=1 keeps it on");
    EXPECT(enabled_capabilities(0, nullptr) == 0, "nothing offered, nothing on");

    CountingRegistrar reg;
    HostCore host;
    host.init(kTable, GameInfo{L"FakeGame.exe"}, settings({{"AdapterFirstPerson", "0"}}), reg);
    for (int i = 0; i < Health::kConfirmFrames; ++i) present(host, Verdict::kConfirmed);
    EXPECT(host.gives(kCapHud) && !host.gives(kCapFirstPerson), "a switched-off capability is not given while trusted");
    host.shutdown();
}

// E030: the direct camera is given from the start (each frame is checked as captured and proven by the presenter, not by the HUD's
// trust), unless switched off; never once the adapter faulted. The X-Ray adapter offers it.
struct DirectAdapter final : GameAdapter {
    std::uint32_t capabilities() const override { return kCapHud | kCapDirectCamera; }
    void on_event(const AdapterEvent&, Output&) override {}
    Verdict end_frame() override { return Verdict::kContradicted; }
};
std::unique_ptr<GameAdapter> create_direct() { return std::make_unique<DirectAdapter>(); }
void test_direct_camera_capability() {
    EXPECT(std::string(capability_name(7)) == "DirectCamera" && kCapDirectCamera == (1u << 7) && kCapabilityCount == 8, "its name and bit");
    const std::vector<AdapterDescriptor> table = {{"direct", "Direct", matches_fake, create_direct}};
    CountingRegistrar reg;
    HostCore host;
    host.init(table, GameInfo{L"FakeGame.exe"}, settings({}), reg);
    EXPECT(host.gives(kCapDirectCamera) && !host.gives(kCapHud), "given while the HUD is still being checked");
    for (int i = 0; i < Health::kWindow; ++i) present(host, Verdict::kContradicted);
    EXPECT(host.health() == Health::kDetached && host.gives(kCapDirectCamera), "...and when the HUD was let go: its own checks decide");
    host.detach();
    EXPECT(!host.gives(kCapDirectCamera), "never once the adapter faulted");
    host.init(table, GameInfo{L"FakeGame.exe"}, settings({{"AdapterDirectCamera", "0"}}), reg);
    EXPECT(!host.gives(kCapDirectCamera) && !(host.enabled() & kCapDirectCamera), "AdapterDirectCamera=0 switches it off");
    host.shutdown();
    EXPECT(XRayAdapter().capabilities() & kCapDirectCamera, "the X-Ray adapter offers it");
}

// What an adapter says reaches the producer only while it is trusted and the capability is on.
void test_output_gate() {
    CountingRegistrar reg;
    HostCore host;
    host.init(kTable, GameInfo{L"FakeGame.exe"}, settings({}), reg);
    AdapterEvent draw;
    draw.kind = EventKind::kDraw;
    draw.context = 7;
    host.on_event(draw);
    EXPECT(host.take_outputs().empty(), "nothing handed on while on probation");
    float lo = 0, hi = 0;
    EXPECT(!host.first_person(draw) && !host.first_person_depth(lo, hi), "no first-person draws while on probation");
    for (int i = 0; i < Health::kConfirmFrames; ++i) { host.on_event(draw); present(host, Verdict::kConfirmed); }
    EXPECT(host.first_person(draw) && host.first_person_depth(lo, hi) && hi == 0.02f, "first-person draws and their depth range once trusted");
    host.on_event(draw);
    const auto out = host.take_outputs();
    EXPECT(out.size() == 1 && out[0].context == 7 && out[0].picture == 0xBB && out[0].kind == HudBefore::kCopyNow,
           "handed on once trusted (got %zu)", out.size());
    EXPECT(host.take_outputs().empty(), "taken once");
    host.shutdown();

    HostCore off;
    off.init(kTable, GameInfo{L"FakeGame.exe"}, settings({{"AdapterHud", "0"}}), reg);
    for (int i = 0; i < Health::kConfirmFrames; ++i) present(off, Verdict::kConfirmed);
    off.on_event(draw);
    EXPECT(off.take_outputs().empty(), "nothing handed on with the capability switched off");
    off.shutdown();

    HostCore no_fp;
    no_fp.init(kTable, GameInfo{L"FakeGame.exe"}, settings({{"AdapterFirstPerson", "0"}}), reg);
    for (int i = 0; i < Health::kConfirmFrames; ++i) present(no_fp, Verdict::kConfirmed);
    EXPECT(!no_fp.first_person(draw) && !no_fp.first_person_depth(lo, hi), "no first-person draws with the capability switched off");
    no_fp.shutdown();
}

// The X-Ray adapter, fed a frame the way the host tells it (plain events).
struct Recorder final : Output {
    struct Said { std::uint64_t context, picture; HudBefore kind; };
    std::vector<Said> said;
    void hud_before_d3d11(std::uint64_t context, std::uint64_t picture, HudBefore kind) override { said.push_back({context, picture, kind}); }
};
constexpr std::uint64_t kCtx = 0x10, kBackBuffer = 0xB0, kSceneTarget = 0x50, kPictureShader = 0x900, kHudShader = 0x901;
void bind(XRayAdapter& a, Recorder& r, std::uint64_t target, bool back_buffer, bool depth = true, std::uint64_t context = kCtx) {
    AdapterEvent e;
    e.kind = EventKind::kBindTargets;
    e.context = context;
    e.target_count = target ? 1 : 0;
    e.targets[0].resource = target;
    e.targets[0].back_buffer = back_buffer;
    if (depth) e.depth.resource = 0xD0;
    a.on_event(e, r);
}
void draw(XRayAdapter& a, Recorder& r, std::uint32_t vertices, Blend blend, std::uint64_t shader, bool writes_colour = true) {
    AdapterEvent e;
    e.kind = EventKind::kDraw;
    e.context = kCtx;
    e.vertices = vertices;
    e.blend = blend;
    e.pixel_shader = shader;
    e.writes_colour = writes_colour;
    a.on_event(e, r);
}
void viewport(XRayAdapter& a, Recorder& r, float max_depth, std::uint64_t context = kCtx) {
    AdapterEvent e;
    e.kind = EventKind::kViewport;
    e.context = context;
    e.max_depth = max_depth;
    a.on_event(e, r);
}
// A draw as draw() makes it, and whether the adapter calls it first-person.
bool fp_draw(XRayAdapter& a, Recorder& r, std::uint32_t vertices = 3000, Blend blend = Blend::kNone,
             std::uint64_t context = kCtx, bool writes_colour = true) {
    AdapterEvent e;
    e.kind = EventKind::kDraw;
    e.context = context;
    e.vertices = vertices;
    e.blend = blend;
    e.writes_colour = writes_colour;
    a.on_event(e, r);
    return a.first_person_draw(e);
}
Verdict end(XRayAdapter& a, Recorder& r) {
    AdapterEvent e;
    e.kind = EventKind::kPresent;
    a.on_event(e, r);
    return a.end_frame();
}

void test_xray() {
    EXPECT(xray_matches(GameInfo{L"D:\\Anomaly\\bin\\AnomalyDX11AVX.exe"}) && xray_matches(GameInfo{L"AnomalyDX11.exe"}),
           "matches Anomaly's Direct3D 11 executables");
    EXPECT(!xray_matches(GameInfo{L"AnomalyDX9.exe"}) && !xray_matches(GameInfo{L"game.exe"}), "nothing else");

    {  // a frame with a HUD: the copy at the first alpha-blended draw after the picture draw
        XRayAdapter a;
        Recorder r;
        bind(a, r, kSceneTarget, false);
        draw(a, r, 30000, Blend::kNone, 0x1);   // (the 3D scene, not on the back buffer)
        draw(a, r, 3, Blend::kAlpha, 0x2);      // (a blended draw into another target: nothing)
        bind(a, r, kBackBuffer, true);
        draw(a, r, 36, Blend::kNone, 0x3, false);  // (an occlusion query on the back buffer: writes no colour)
        draw(a, r, 6, Blend::kNone, kPictureShader);
        draw(a, r, 6, Blend::kOther, 0x4);  // (an additive draw after the picture: neither the picture nor the HUD)
        EXPECT(r.said.empty(), "nothing said before the HUD starts");
        draw(a, r, 120, Blend::kAlpha, kHudShader);
        draw(a, r, 60, Blend::kAlpha, kHudShader);
        draw(a, r, 6, Blend::kNone, kHudShader);  // (an opaque part of the HUD: another shader - kept)
        EXPECT(r.said.size() == 1 && r.said[0].kind == HudBefore::kCopyNow && r.said[0].picture == kBackBuffer && r.said[0].context == kCtx,
               "one copy of the back buffer, at the HUD's first draw (said %zu)", r.said.size());
        EXPECT(end(a, r) == Verdict::kConfirmed && r.said.size() == 1, "the frame confirms it; nothing more at the present");

        r.said.clear();  // the next frame, no HUD: the back buffer itself
        bind(a, r, kBackBuffer, true);
        draw(a, r, 6, Blend::kNone, kPictureShader);
        EXPECT(end(a, r) == Verdict::kConfirmed && r.said.size() == 1 && r.said[0].kind == HudBefore::kNoHudThisFrame &&
                   r.said[0].picture == kBackBuffer,
               "no HUD: said at the present");

        r.said.clear();  // the picture drawn again after the copy: given up
        bind(a, r, kBackBuffer, true);
        draw(a, r, 6, Blend::kNone, kPictureShader);
        draw(a, r, 120, Blend::kAlpha, kHudShader);
        draw(a, r, 6, Blend::kNone, kPictureShader);
        EXPECT(r.said.size() == 2 && r.said[1].kind == HudBefore::kGivenUp, "the copy given up");
        EXPECT(end(a, r) == Verdict::kContradicted, "a given-up copy contradicts the adapter");

        r.said.clear();  // a menu: nothing drawn onto the back buffer the expected way
        bind(a, r, kBackBuffer, true);
        draw(a, r, 400, Blend::kNone, 0x7);  // (more than a full-screen draw: not the picture)
        draw(a, r, 60, Blend::kAlpha, kHudShader);
        EXPECT(end(a, r) == Verdict::kNotSeen && r.said.empty(), "a frame without the pattern is not a verdict");
    }
    {  // first person: the draws with viewport 0 squashed into the near depth, before the HUD copy
        XRayAdapter a;
        Recorder r;
        EXPECT((a.capabilities() & kCapFirstPerson) != 0, "X-Ray offers first-person draws");
        float lo = 1, hi = 0;
        EXPECT(a.first_person_depth(lo, hi) && lo == 0.0f && hi == XRayAdapter::kFirstPersonMaxDepth, "their depth range [0, 0.0201]");
        bind(a, r, kSceneTarget, false);
        viewport(a, r, 1.0f);
        EXPECT(!fp_draw(a, r), "a draw with the full depth range: scenery");
        viewport(a, r, 0.02f);
        EXPECT(fp_draw(a, r), "a draw squashed into the near depth: first-person");
        EXPECT(!fp_draw(a, r, 3000, Blend::kNone, kCtx, false), "...but not one writing no colour");
        EXPECT(!fp_draw(a, r, 3000, Blend::kNone, 0x20), "another context (its own viewport, never squashed): not first-person");
        viewport(a, r, 1.0f, 0x20);
        viewport(a, r, 0.02f);
        bind(a, r, kBackBuffer, true);
        draw(a, r, 6, Blend::kNone, kPictureShader);
        draw(a, r, 120, Blend::kAlpha, kHudShader);  // (the HUD copy)
        EXPECT(!fp_draw(a, r, 3000, Blend::kAlpha), "after the frame's HUD copy: the HUD's, not first-person");
        end(a, r);
        EXPECT(fp_draw(a, r), "the next frame: first-person again");
        a.reset();
        EXPECT(!fp_draw(a, r), "reset: the viewport forgotten");
    }
    {  // GAMMA (ui_probe_2): the weapon's nine draws with depth, then two screen passes still in the squashed viewport
        XRayAdapter a;
        Recorder r;
        bind(a, r, 0, false, false);  // (targets: none)
        viewport(a, r, 0.02f);
        bind(a, r, 0x49, false);  // (T49 + depth)
        int weapon = 0;
        for (int i = 0; i < 9; ++i) weapon += fp_draw(a, r) ? 1 : 0;
        EXPECT(weapon == 9, "the nine weapon draws with a depth buffer: first-person (%d)", weapon);
        viewport(a, r, 1.0f);
        viewport(a, r, 0.02f);
        bind(a, r, 0, false, false);
        bind(a, r, 0x50, false, false);  // (T50, no depth)
        EXPECT(!fp_draw(a, r, 6), "the first screen pass (6 vertices, overwriting, no depth): not first-person");
        bind(a, r, 0, false, false);
        bind(a, r, 0x51, false, false);  // (T51, no depth)
        EXPECT(!fp_draw(a, r, 6), "the second screen pass: not first-person");
        viewport(a, r, 1.0f);
        EXPECT(!fp_draw(a, r, 6), "the full depth range after: not first-person either");
        end(a, r);
    }
    {  // the two screen passes alone (the earlier run): neither is first-person
        XRayAdapter a;
        Recorder r;
        viewport(a, r, 0.02f);
        bind(a, r, 0x50, false, false);
        const bool first = fp_draw(a, r, 6);
        bind(a, r, 0x51, false, false);
        const bool second = fp_draw(a, r, 6);
        EXPECT(!first && !second, "a depthless overwriting quad pair: no first-person coverage");
        EXPECT(!fp_draw(a, r, 3), "fewer than 6 vertices the same way: left out too");
    }
    {  // what stays first-person in the squashed viewport
        XRayAdapter a;
        Recorder r;
        viewport(a, r, 0.02f);
        EXPECT(fp_draw(a, r, 6), "no targets known on the context yet: a small draw kept");
        bind(a, r, kSceneTarget, false);  // (with depth)
        EXPECT(fp_draw(a, r, 6) && fp_draw(a, r, 3), "small draws with a depth buffer bound: kept");
        bind(a, r, kSceneTarget, false, false);  // (no depth)
        EXPECT(fp_draw(a, r, XRayAdapter::kMaxPictureVertices + 1), "a depthless draw of more than a quad: kept");
        EXPECT(fp_draw(a, r, 6, Blend::kAlpha), "a depthless alpha-blended quad: kept");
        EXPECT(fp_draw(a, r, 6, Blend::kOther), "a depthless additively blended quad: kept");
        EXPECT(!fp_draw(a, r, 6), "...but a depthless overwriting quad: left out");
    }
    {  // the depth buffer followed per context, bind by bind
        XRayAdapter a;
        Recorder r;
        constexpr std::uint64_t kOther = 0x20;
        viewport(a, r, 0.02f);
        viewport(a, r, 0.02f, kOther);
        bind(a, r, kSceneTarget, false, true);
        EXPECT(fp_draw(a, r, 6), "depth bound: a quad kept");
        bind(a, r, kSceneTarget, false, false);
        EXPECT(!fp_draw(a, r, 6), "the depth buffer unbound: left out");
        bind(a, r, kSceneTarget, false, true);
        EXPECT(fp_draw(a, r, 6), "bound again: kept again");
        bind(a, r, 0x51, false, false);
        bind(a, r, kSceneTarget, false, true, kOther);
        EXPECT(fp_draw(a, r, 6, Blend::kNone, kOther), "another context with its own depth buffer: kept");
        EXPECT(!fp_draw(a, r, 6), "...while this one, without, is left out");
        bind(a, r, 0x52, false, false, kOther);
        EXPECT(!fp_draw(a, r, 6, Blend::kNone, kOther), "the other context without one: left out");
        bind(a, r, kSceneTarget, false, true);
        EXPECT(fp_draw(a, r, 6), "this one with one again: kept");
        viewport(a, r, 1.0f);
        bind(a, r, kSceneTarget, false, false);
        EXPECT(!fp_draw(a, r, 3000), "the full depth range: scenery whatever is bound");
        viewport(a, r, 0.02f);
        EXPECT(fp_draw(a, r, 3000) && !fp_draw(a, r, 6), "squashed again: a mesh kept, a depthless quad not");
        a.reset();
        viewport(a, r, 0.02f);
        EXPECT(fp_draw(a, r, 6), "reset: the bound targets forgotten (a small draw kept, as with none known)");
    }
    {  // before the HUD was ever seen drawn this way, a picture draw alone says nothing
        XRayAdapter a;
        Recorder r;
        bind(a, r, kBackBuffer, true);
        draw(a, r, 6, Blend::kNone, kPictureShader);
        EXPECT(end(a, r) == Verdict::kNotSeen && r.said.empty(), "no \"no HUD\" before the pattern was seen");
    }
}

}  // namespace

// A class for find_vtable to find in this very program.
class RttiProbe {
public:
    virtual ~RttiProbe() = default;
    virtual int first() { return 1; }
    virtual int second() { return 2; }
};
static void test_rtti() {
    RttiProbe probe;
    RttiProbe* volatile p = &probe;
    EXPECT(p->first() + p->second() == 3, "the probe's functions");
    const rtti::Vtable v = rtti::find_vtable(GetModuleHandleW(nullptr), ".?AVRttiProbe@@");
    void** const actual = *reinterpret_cast<void***>(&probe);
    EXPECT(v.table == actual, "the table found by name is the object's (%p, %p)", static_cast<void*>(v.table), static_cast<void*>(actual));
    EXPECT(v.count == 3, "its three functions counted (%d)", v.count);
    EXPECT(rtti::find_vtable(GetModuleHandleW(nullptr), ".?AVNoSuchClass@@").table == nullptr, "no such class: nothing");
}

static void test_view_math() {
    using namespace fw::adapters::xray_view;
    const Vec position{310.5, 4.25, -122.0};
    const Matrix level = view_from({1, 0, 0}, {0, 1, 0}, {0, 0, 1}, position);
    const Vec back = camera_position(level);
    EXPECT(std::fabs(back.x - position.x) + std::fabs(back.y - position.y) + std::fabs(back.z - position.z) < 1e-3, "position from the view");
    const Matrix t = turned(level, 0.3, 0.2);
    const Vec f = column(t, 2), r = column(t, 0), u = column(t, 1), at = camera_position(t);
    EXPECT(std::fabs(yaw_of(f) - 0.3) < 1e-6 && std::fabs(pitch_of(f) - 0.2) < 1e-6, "turned by yaw and pitch: %f, %f", yaw_of(f), pitch_of(f));
    EXPECT(std::fabs(dot(f, r)) < 1e-6 && std::fabs(dot(f, u)) < 1e-6 && std::fabs(dot(r, r) - 1) < 1e-6 && std::fabs(r.y) < 1e-6,
           "the basis stays square and level");
    EXPECT(std::fabs(at.x - position.x) + std::fabs(at.y - position.y) + std::fabs(at.z - position.z) < 1e-3, "turned where it stands");
    // (a full transform as the engine's: view, then a projection; its inverse)
    Matrix projection{};
    projection.m[0][0] = 0.6f; projection.m[1][1] = 1.4f; projection.m[2][2] = 1.0002f; projection.m[2][3] = 1.0f; projection.m[3][2] = -0.2f;
    const Matrix full = multiply(t, projection);
    Matrix inv, identity{};
    for (int i = 0; i < 4; ++i) identity.m[i][i] = 1.0f;
    EXPECT(inverse(full, inv) && close(multiply(full, inv), identity, 1e-2), "the full transform's inverse");

    Gain g;
    EXPECT(!g.following() && g.gain() == 0.0, "nothing measured yet");
    for (int i = 0; i < 6; ++i) g.add(20 + i, (20 + i) * 0.0021);
    g.add(1, 0.5);  // (too few counts to measure by)
    EXPECT(g.following() && std::fabs(g.gain() - 0.0021) < 1e-9, "the gain from the game's turns: %f", g.gain());
    EXPECT(Gain{}.told() == 0.0f && g.told() == float(g.gain()), "told to the presenter once measured");
    g.add(30, 0.0);
    EXPECT(g.following(), "one frame that did not turn");
    g.add(30, 0.0);
    EXPECT(!g.following() && g.told() == 0.0f, "two: the game is not turning with the mouse (a cursor, a cutscene), and none is told");
    g.add(25, 25 * 0.0021);
    EXPECT(g.following(), "it turns again");
    for (int i = 0; i < 3; ++i) g.add(40, 40 * 0.0007);  // (zoomed in: a third of the sensitivity)
    EXPECT(std::fabs(g.gain() - 0.0007) < 1e-9 && g.following(), "the zoom's sensitivity taken up: %f", g.gain());
}

// The forecast a turn reports (toolkit/aim.hpp axis_turn after view_target): only what it adds beyond the measured counts that passed
// view_target's gates. Steep pitch (pitch_ok 0) with unread pitch and measured yaw only is a late turn, not a forecast (the 14 rows
// of the second E007 trial reported -unread pitch as forecast and were labelled predictive).
static void test_forecast_report() {
    using namespace fw;
    namespace x = fw::adapters::toolkit;
    static PredictFeed f{};
    const std::int64_t freq = 10000000, ms = freq / 1000, now = 50 * freq;
    for (int i = 0; i < 40; ++i) f.raw[i] = {now - 14 * ms - (39 - i) * ms, 4, 6};  // (newest 14 ms old: past the forecast's cutoff)
    f.raw_count = 40;
    f.ok = 1; f.pitch_ok = 0; f.reason = kFeedOn; f.horizon_ms = 30; f.published_qpc = now;
    Settings s{};
    s.enabled = 1; s.predict_camera = kCameraPredict; s.predict_strength = 1;
    const double unread[2] = {37, -21};
    const double gain = 0.0008;
    auto turns = [&](CameraUpdate& u, x::AxisTurn t[2]) {
        double target[2];
        LONG reason = kFeedOff;
        const bool ok = fw::view_target(f, s, false, true, now, now - 2 * ms, freq, unread, target, reason, &u) && reason == kFeedOn;
        bool predicted = false;
        for (int a = 0; a < 2; ++a) {
            t[a] = x::axis_turn(target[a], u.forecast[a], gain);
            predicted |= t[a].forecast != 0;
        }
        EXPECT(ok, "view target (reason %ld)", long(reason));
        return predicted;
    };
    CameraUpdate u{};
    x::AxisTurn t[2];
    EXPECT(!turns(u, t) && t[0].counts == 37 && t[1].counts == 0 && t[0].forecast == 0 && t[1].forecast == 0,
           "steep pitch, measured yaw only: late (yaw %ld %.0f, pitch %ld %.0f)", t[0].counts, t[0].forecast, t[1].counts, t[1].forecast);
    for (int i = 0; i < 40; ++i) f.raw[i].qpc += 14 * ms;  // (fresh reports: a yaw forecast)
    u = {};
    EXPECT(turns(u, t) && t[0].forecast > 0 && t[0].counts == 37 + std::lround(t[0].forecast) && t[1].counts == 0 && t[1].forecast == 0,
           "steep pitch with a yaw forecast: pitch still reports none (%.0f)", t[1].forecast);
    s.predict_strength = 0;
    f.pitch_ok = 1;
    u = {};
    EXPECT(!turns(u, t) && t[0].counts == 37 && t[1].counts == -21,
           "no forecast to apply: the measured counts on both axes alone (the internal late fallback)");
    s.predict_strength = 1;
    // The cap and rounding: what the capped turn adds beyond the capped measured counts (limit 500 at 0.001).
    EXPECT(x::axis_turn(700, 100, 0.001).forecast == 0 && x::axis_turn(700, 100, 0.001).counts == 500, "both capped");
    EXPECT(x::axis_turn(550, 100, 0.001).forecast == 50 && x::axis_turn(-550, -100, 0.001).forecast == -50, "forecast capped");
}

// Saved CameraUpdate values (ReShade.ini) to the panel's choice: 2 stays the predictive view; Late view (1), the retired legacy
// mouse input (3) and anything unknown, negative, fractional or not finite read as Off.
static void test_camera_migration() {
    using namespace fw;
    EXPECT(camera_selection(2.0) == kCameraPredict, "CameraUpdate=2 stays the predictive view");
    for (const double v : {0.0, 1.0, 3.0, 4.0, 255.0, -1.0, 2.5, 1e9, double(NAN), double(INFINITY)})
        EXPECT(camera_selection(v) == kCameraOff, "CameraUpdate=%g reads as Off", v);
    EXPECT(std::strcmp(camera_mode_name(3), "off") == 0, "the retired value has no mode name of its own");
}

static void test_view_layout() {
    using namespace fw::adapters::xray_view;
    // Same field spacing as SSS 24 RC6. Keep the expected affine projection
    // independent of the solver: scale the three axes and undo translation.
    std::uint8_t storage[48 + kInverseTo]{};
    auto* device = storage + 48;
    auto put = [&](int offset, const Matrix& value) { std::memcpy(device + offset, &value, sizeof value); };
    constexpr int saved = 1196, inverses = 2204;
    const float pos[]{71.06f, 21.6f, 1.28f};
    const auto view = turned(view_from({1,0,0}, {0,1,0}, {0,0,1}, {pos[0],pos[1],pos[2]}), 1.4, -0.3);
    const float dir[]{view.m[0][2], view.m[1][2], view.m[2][2]};
    std::memcpy(device - 48, pos, sizeof pos);
    std::memcpy(device - 36, dir, sizeof dir);
    Matrix proj{};
    proj.m[0][0] = 0.5455362f; proj.m[1][1] = 1.303225f; proj.m[2][2] = 1.0002f;
    proj.m[2][3] = 1; proj.m[3][2] = -0.2f;
    Matrix affine{};
    for (int a = 0; a < 3; ++a) affine.m[a][a] = 1 / proj.m[a][a];
    affine.m[3][2] = -proj.m[3][2] / proj.m[2][2];
    affine.m[3][3] = 1;
    const auto full = multiply(view, proj);
    Matrix inv_view{}, inv_proj{}, inv_full{};
    EXPECT(inverse(view, inv_view) && inverse(proj, inv_proj) && inverse(full, inv_full), "fixture inverses");
    EXPECT(!close(affine, inv_proj, 1e-3), "the former 4x4-only probe rejects the engine's 4x3 projection inverse");
    Matrix hud = proj;
    hud.m[0][0] *= 1.5f; hud.m[1][1] *= 1.5f;
    put(0, view); put(64, view); put(192, proj); put(256, hud);
    put(384, full); put(448, multiply(view, hud));
    put(saved, view); put(saved + 64, proj); put(saved + 128, full);
    put(inverses, inv_view); put(inverses + 64, affine); put(inverses + 192, inv_full);
    auto check = check_layout(device);
    EXPECT(!check.failure && check.affine && check.layout.view_saved == saved && check.layout.full_saved() == saved + 128 &&
           check.layout.inverse_view == inverses && check.layout.inverse_full() == inverses + 192, "SSS camera layout");
    put(inverses + 64, inv_proj);
    check = check_layout(device);
    EXPECT(!check.failure && !check.affine, "a true projection inverse remains supported");
    put(inverses + 64, {});
    check = check_layout(device);
    EXPECT(check.failure && check.views == 1 && !check.projections, "unrelated projection refused");
    Matrix corrupt = affine;
    corrupt.m[2][2] = NAN;
    put(inverses + 64, corrupt);
    EXPECT(check_layout(device).failure, "non-finite projection inverse refused");
    put(inverses + 64, affine);
    put(inverses + 192, affine);
    check = check_layout(device);
    EXPECT(check.failure && check.projections == 1 && !check.matches, "the full transform must have a real 4x4 inverse");
    put(inverses + 192, inv_full);
    std::memcpy(device + 2660, device + inverses, 256);
    check = check_layout(device);
    EXPECT(check.failure && check.matches == 2, "ambiguous inverse groups refused");
    std::memset(device + 2660, 0, 256);
    std::memcpy(device + 1600, device + saved, 192);
    check = check_layout(device);
    EXPECT(check.failure && check.saved == 2, "ambiguous saved camera refused");
    std::memset(device + 1600, 0, 192);
    put(saved + 64, hud);
    EXPECT(check_layout(device).failure, "saved projection must be the world projection");
    put(saved + 64, proj);
    put(64, turned(view, 0.01, 0));
    EXPECT(check_layout(device).failure, "mismatched HUD camera refused");
    put(64, view);
    EXPECT(!check_layout(device).failure, "a later valid frame can qualify");
    // (E030: what the direct camera's capture reads from this layout passes its checks - the view, the engine's position, SSS's projection)
    namespace dc = fw::direct_camera;
    dc::M4 v4, p4;
    std::memcpy(v4.m, &view, sizeof v4.m);
    std::memcpy(p4.m, &proj, sizeof p4.m);
    dc::Projection shape;
    EXPECT(dc::check_view(v4, pos) == dc::kOk, "the layout's view at the engine's position");
    EXPECT(dc::projection_of(p4, shape) == dc::kOk && shape.standard && std::fabs(shape.plane - 0.2) < 1e-6,
           "SSS's projection: standard depth, near 0.2 m");
    EXPECT(close(multiply(view, proj), full, 1e-3), "full = view * projection, as the capture checks it");
    const float away[3] = {pos[0] + 1.0f, pos[1], pos[2]};
    EXPECT(dc::check_view(v4, away) == dc::kPosition, "a position that is not the view's refused");
}

static void test_camera_update() {
    using namespace fw;
    namespace x = fw::adapters::xray_view;
    // The estimator uses Z up, the engine uses Y up. Include roll, zoom
    // changes, two-axis turns and frames without a turn.
    auto observed = [](const x::Matrix& view) {
        auto axis = [&](int i) {
            const auto v = x::column(view, i);
            return Vec3{v.z, v.x, v.y};
        };
        return CameraBasis{{6, 3, -1}, axis(0), axis(1), axis(2)};
    };
    double worst = 0;
    CameraUpdate u{};
    u.active = u.requested = kCameraPredict;
    const Vec3 up{0, 0, 1};
    for (double roll : {-0.4, 0.0, 0.3}) {
        const auto basis = x::view_from({std::cos(roll), std::sin(roll), 0}, {-std::sin(roll), std::cos(roll), 0},
                                        {0, 0, 1}, {3, -1, 6});
        for (double yaw : {-3.13, 0.0, 2.99}) for (double pitch : {-1.2, 0.0, 1.1}) for (double gain : {0.0005, 0.00025}) {
            const auto raw = x::turned(basis, yaw, pitch);
            const auto turned = x::turned(raw, 120 * gain, -35 * gain);
            u.game = x::axes(raw);
            u.render = x::axes(turned);
            const auto render = observed(turned), game = observed(raw);
            const auto recovered = game_basis(render, u);
            worst = std::max({worst, length(recovered.fwd - game.fwd), length(recovered.right - game.right),
                              length(recovered.up - game.up), length(recovered.pos - game.pos)});
            Prediction p{game};
            const auto relative = from_render(p, render, up);
            EXPECT(std::fabs(relative.yaw + 120 * gain) < 1e-6 && std::fabs(relative.pitch - 35 * gain) < 1e-6, "render-relative turn");
            EXPECT(length(game_basis(render, {}).fwd - render.fwd) == 0, "unchanged on inactive frames");
            RenderHistory history;
            history.advance(game, {}, 4, u, 5, false);
            double d[2];
            history.delta(render, up, d);
            EXPECT(history.corrected && std::fabs(d[0] - relative.yaw) < 1e-9, "Auto 6 uses previous shown image");
            history.advance(game, u, 5, {}, 7, false);
            history.delta(render, up, d);
            EXPECT(history.corrected && !d[0] && !d[1], "no edge credit for dropped image");
        }
    }
    std::printf("camera pair: 54 cases, max axis error %.9g\n", worst);
    EXPECT(worst < 3e-7, "recover actual game orientation across sensitivity changes");
    EXPECT(!x::valid_view({}), "degenerate camera rejected");
    static Shared sh{};
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    sh.qpc_frequency = frequency.QuadPart;
    auto& s = sh.settings;
    s.enabled = 1;
    s.predict_strength = 1;
    s.predict_horizon_ms = 30;
    auto& f = sh.feed;
    f.ok = f.pitch_ok = 1;
    f.published_qpc = qpc_now();
    for (int i = 0; i < 32; ++i) f.raw[i] = {f.published_qpc - (31 - i) * sh.qpc_frequency / 1000, 4, 0};
    f.raw_count = 32;
    input_feed::set_shared(&sh);
    input_feed::set_allowed(true);
    input_feed::set_view_allowed(true);
    for (const std::uint32_t mode : {1u, 3u, std::uint32_t(kCameraOff), std::uint32_t(kCameraPredict)}) {  // (Predict last: used below)
        s.predict_camera = mode;
        for (bool ready : {false, true}) {
            input_feed::set_view_status(ready ? kFeedOn : kViewUnavailable);
            const auto gate = input_feed::begin_view();
            if (!ready && mode == kCameraPredict) EXPECT(gate.reason == kViewUnavailable, "missing hook is explicit");
            if (mode != kCameraPredict) EXPECT(gate.reason == kFeedOff && !input_feed::observe_reads(), "selection %u: no view update", mode);
            input_feed::end_view();
        }
    }
    EXPECT(std::strcmp(feed_status_text(kFeedOn), "ready") == 0, "feed readiness does not claim a camera update");
    input_feed::set_view_status(kViewFault);
    EXPECT(!input_feed::observe_reads() && input_feed::capture(6, sh).reason == kViewFault, "adapter fault survives a missing scope");
    input_feed::set_view_status(kViewLayoutFailed);
    s.predict_camera = kCameraPredict;
    EXPECT(!input_feed::observe_reads() && input_feed::begin_view().reason == kViewLayoutFailed &&
           input_feed::capture(7, sh).reason == kViewLayoutFailed &&
           input_feed::stats().view_status == kViewLayoutFailed, "layout failure persists");
    input_feed::set_view_status(kFeedOn);
    const auto warmup = input_feed::begin_view();
    EXPECT(warmup.reason == kViewUnpaired && !warmup.active, "no turn before confirming frame association");
    input_feed::publish_view(warmup);
    input_feed::capture(8, sh);
    input_feed::end_view();
    EXPECT(input_feed::begin_view().reason == kFeedOn, "a matched scope qualifies the next frame");
    input_feed::publish_view(u);
    EXPECT(input_feed::capture(10, sh).active == kCameraPredict && input_feed::capture(10, sh).active == kCameraPredict,
           "same frame token gets the same pair");
    EXPECT(input_feed::stats().predicted_frames == 1 && !input_feed::stats().late_frames, "count a paired turn just once");
    EXPECT(input_feed::capture(11, sh).reason == kViewUnpaired, "second token cannot use first frame's turn");
    input_feed::end_view();
    EXPECT(input_feed::begin_view().reason == kViewUnpaired, "ambiguity disqualifies the next frame");
    input_feed::publish_view(warmup);
    input_feed::end_view();
    EXPECT(input_feed::begin_view().reason == kViewUnpaired, "dropped frame cannot qualify a turn");
    EXPECT(!input_feed::capture(12, sh).active, "no stale turn");
    input_feed::publish_view(warmup);
    input_feed::capture(13, sh);
    input_feed::end_view();
    auto fallback = input_feed::begin_view();
    fallback.active = kCameraLate;
    fallback.reason = kViewNoForecast;
    input_feed::publish_view(fallback);
    input_feed::capture(14, sh);
    input_feed::end_view();
    EXPECT(input_feed::stats().late_frames == 1 && input_feed::stats().predicted_frames == 1,
           "late-only turns stay separate from forecasts in predictive mode");
    // The report times are always used (E020).
    {
        CameraUpdate v{};
        v.requested = kCameraPredict;
        v.render_qpc = qpc_now();
        v.read_qpc = v.render_qpc - sh.qpc_frequency / 500;
        double target[2];
        input_feed::view_target(v, target);
        EXPECT(v.report_times == 1, "report times always");
    }
    // A value the panel can no longer choose (an unmigrated 3, the legacy mouse input) selects nothing and feeds nothing.
    s.predict_camera = 3;
    EXPECT(input_feed::begin_view().reason == kFeedOff, "a retired selection is off");
    EXPECT(!input_feed::stats().predicted_frames && !input_feed::stats().late_frames, "clear last selection's counts");
    const auto off = input_feed::capture(15, sh);
    EXPECT(!off.active && off.reason == kFeedOff, "no turn for the retired selection");
    input_feed::set_shared(nullptr);
}

// (E030) The host's draw filter: X-Ray's draws_matter leaves out only draws that change nothing. Two adapters fed the same
// random frames - one every draw, the other only the draws on a context whose last bind or viewport left draws_matter true
// (as host.cpp keeps it, every context true again after a reset) - say the same, frame by frame, and call the same draws
// first-person.
void test_xray_draw_filter() {
    {  // what matters, by hand
        XRayAdapter a;
        Recorder r;
        EXPECT(!a.draws_matter(kCtx), "a context never told of: no draw can matter");
        bind(a, r, kSceneTarget, false);
        EXPECT(!a.draws_matter(kCtx), "the 3D scene's target: its draws do not matter");
        viewport(a, r, 0.02f);
        EXPECT(a.draws_matter(kCtx), "the near viewport: first-person draws matter");
        viewport(a, r, 1.0f);
        EXPECT(!a.draws_matter(kCtx), "the full depth range again: not");
        bind(a, r, kBackBuffer, true);
        EXPECT(a.draws_matter(kCtx), "a back buffer bound: the HUD's steps matter");
        EXPECT(!a.draws_matter(0x20), "another context: its own state");
        bind(a, r, 0, true);
        EXPECT(!a.draws_matter(kCtx), "no render target: not");
        a.reset();
        EXPECT(!a.draws_matter(kCtx), "reset: forgotten");
        EXPECT(!a.needs_target_details(), "X-Ray reads render target 0 and the depth buffer's presence only");
        FakeAdapter f;
        EXPECT(f.draws_matter(kCtx) && f.needs_target_details(), "the default: every draw, every detail");
    }
    std::uint32_t seed = 12345;
    const auto rnd = [&seed](std::uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
    constexpr std::uint64_t kContexts[2] = {kCtx, 0x20};
    constexpr std::uint64_t kTargets[4] = {0, kSceneTarget, kBackBuffer, 0x51};
    constexpr std::uint32_t kVerts[5] = {3, 6, 7, 36, 3000};
    constexpr std::uint64_t kShaders[3] = {kPictureShader, kHudShader, 0x77};
    for (int run = 0; run < 40; ++run) {
        XRayAdapter all, some;
        Recorder ra, rs;
        std::map<std::uint64_t, bool> matters;  // (absent: true - the host's default)
        int passed = 0, skipped = 0, fp = 0;
        bool same = true;
        for (int frame = 0; frame < 30; ++frame) {
            const int events = 20 + static_cast<int>(rnd(60));
            for (int i = 0; i < events; ++i) {
                AdapterEvent e;
                e.context = kContexts[rnd(2)];
                const std::uint32_t what = rnd(10);
                if (what < 2) {
                    e.kind = EventKind::kBindTargets;
                    const std::uint64_t t = kTargets[rnd(4)];
                    e.target_count = t ? 1 : 0;
                    e.targets[0].resource = t;
                    e.targets[0].back_buffer = t == kBackBuffer;
                    e.depth.resource = rnd(3) ? 0xD0 : 0;
                } else if (what < 3) {
                    e.kind = EventKind::kViewport;
                    e.max_depth = rnd(3) ? 1.0f : 0.02f;
                } else {
                    e.kind = EventKind::kDraw;
                    e.vertices = kVerts[rnd(5)];
                    e.blend = static_cast<Blend>(rnd(3));
                    e.pixel_shader = kShaders[rnd(3)];
                    e.writes_colour = rnd(8) != 0;
                }
                all.on_event(e, ra);
                const bool fp_all = e.kind == EventKind::kDraw && all.first_person_draw(e);
                if (e.kind != EventKind::kDraw) {
                    some.on_event(e, rs);
                    matters[e.context] = some.draws_matter(e.context);
                    continue;
                }
                const auto m = matters.find(e.context);
                if (m != matters.end() && !m->second) {
                    ++skipped;
                    same = same && !fp_all;
                    continue;
                }
                ++passed;
                some.on_event(e, rs);
                same = same && fp_all == some.first_person_draw(e);
                fp += fp_all ? 1 : 0;
            }
            AdapterEvent p;
            p.kind = EventKind::kPresent;
            all.on_event(p, ra);
            some.on_event(p, rs);
            same = same && all.end_frame() == some.end_frame();
            if (rnd(15) == 0) {  // (a resize: both forget, the host passes every draw on again)
                all.reset();
                some.reset();
                matters.clear();
            }
        }
        same = same && ra.said.size() == rs.said.size();
        for (std::size_t i = 0; same && i < ra.said.size(); ++i)
            same = ra.said[i].context == rs.said[i].context && ra.said[i].picture == rs.said[i].picture && ra.said[i].kind == rs.said[i].kind;
        EXPECT(same, "run %d: the filtered adapter says the same and calls the same draws first-person (passed %d, left out %d)", run, passed, skipped);
        EXPECT(skipped > 0 && passed > 0 && (run > 0 || fp > 0), "run %d: the filter left some out (%d) and passed some on (%d)", run, skipped, passed);
    }
}

// E036D: Game-agnostic startup (no matching adapter or Adapter=off), independent partial capabilities,
// and capability loss/return within one session â€” using only production HostCore, ui_layer::Aside,
// hudlearn::Rules, and MouseArbiter without Anomaly-specific assumptions.
struct PartialCapAdapter final : GameAdapter {
    static inline std::uint32_t next_caps = 0;
    static inline Verdict next_hud = Verdict::kNotSeen;
    static inline bool next_fp_draw = false;
    static inline float next_fp_lo = 0.0f;
    static inline float next_fp_hi = 0.02f;
    static inline int reset_calls = 0;

    std::uint32_t caps = next_caps;
    std::uint32_t capabilities() const override { return caps; }
    void on_event(const AdapterEvent& e, Output& out) override {
        if ((caps & kCapHud) && e.kind == EventKind::kDraw) out.hud_before_d3d11(e.context, 0xCC, HudBefore::kCopyNow);
    }
    Verdict end_frame() override { return (caps & kCapHud) ? next_hud : Verdict::kNotSeen; }
    void reset() override { ++reset_calls; }
    bool first_person_draw(const AdapterEvent& e) const override {
        return (caps & kCapFirstPerson) && e.kind == EventKind::kDraw && next_fp_draw;
    }
    bool first_person_depth(float& lo, float& hi) const override {
        if (!(caps & kCapFirstPerson)) return false;
        lo = next_fp_lo;
        hi = next_fp_hi;
        return true;
    }
};
std::unique_ptr<GameAdapter> create_partial() { return std::make_unique<PartialCapAdapter>(); }

static fw::hudlearn::ProbeFrame generic_hud_frame(std::uint32_t cand, double area, double same, double world) {
    fw::hudlearn::ProbeFrame f;
    f.cand = cand;
    f.area = area;
    f.tiles = 240.0 * 135.0;
    f.same_max = 400.0;
    f.same_min = 400.0 * same;
    f.world_max = 400.0;
    f.world_min = 400.0 * world;
    return f;
}

void test_adapter_free_startup() {
    CountingRegistrar reg;
    const std::vector<AdapterDescriptor> table = {
        {"xray", "X-Ray", xray_matches, xray_create},
        {"other", "Other", matches_other, create_fake},
    };
    const struct { const wchar_t* exe; const char* setting; const char* label; } cases[] = {
        {L"C:\\Games\\GenericTitle\\GenericGame.exe", "auto", "unknown game"},
        {L"C:\\Games\\Anomaly\\AnomalyDX11AVX.exe", "off", "Adapter=off"},
    };
    for (const auto& c : cases) {
        HostCore host;
        host.init(table, GameInfo{c.exe}, settings({{"Adapter", c.setting}}), reg);
        EXPECT(!host.active() && !host.faulted() && host.offered() == 0 && host.enabled() == 0,
               "%s: no adapter active or enabled", c.label);
        EXPECT(host.draws_matter(kCtx) && host.needs_target_details(),
               "%s: default safe event handling without an adapter", c.label);
        for (int bit = 0; bit < kCapabilityCount; ++bit) {
            const auto cap = static_cast<Capability>(1u << bit);
            EXPECT(!host.gives(cap), "%s: capability %s not given", c.label, capability_name(bit));
        }
        AdapterEvent draw{};
        draw.kind = EventKind::kDraw;
        draw.context = kCtx;
        host.on_event(draw);
        float lo = 0, hi = 0;
        EXPECT(!host.first_person(draw) && !host.first_person_depth(lo, hi) && host.take_outputs().empty(),
               "%s: no adapter HUD or first-person output", c.label);

        // Generic HUD discovery does not stand aside when no adapter gives HUD.
        fw::ui_layer::Aside aside;
        EXPECT(aside.update(host.gives(kCapHud), true) == fw::ui_layer::Aside::Change::kNone &&
                   !aside.on && aside.entered == 0 && aside.left == 0,
               "%s: generic HUD discovery remains active", c.label);

        // Generic HUD learning still picks a valid HUD candidate without any adapter.
        fw::hudlearn::Rules rules;
        constexpr std::uint32_t kGenericHud = 0x1001u;
        for (int i = 0; i < 40; ++i) rules.add(generic_hud_frame(kGenericHud, 0.12, 0.97, 0.45));
        EXPECT(rules.pick() == kGenericHud, "%s: generic HUD learning picks candidate without adapter", c.label);

        // Generic background mouse arbiter works without a foreground channel (and stays silent with no mouse/controller-only).
        constexpr std::int64_t kFreq = 10'000'000;
        long total_x = 0, total_y = 0;
        int emitted = 0;
        fw::MouseArbiter arbiter(kFreq, [&](const fw::MouseArbiter::Out& o) {
            total_x += o.dx;
            total_y += o.dy;
            ++emitted;
        });
        arbiter.set_foreground(0, false, fw::fgmouse::kFallbackNoChannel, 0);
        arbiter.tick(kFreq / 10);
        EXPECT(arbiter.active() == fw::fgmouse::kSourceBackground && emitted == 0,
               "%s: controller-only / zero mouse emits nothing in background mode", c.label);
        for (int i = 1; i <= 5; ++i) arbiter.background(i * (kFreq / 125), 4, -2);
        EXPECT(arbiter.active() == fw::fgmouse::kSourceBackground && total_x == 20 && total_y == -10 && emitted == 5,
               "%s: generic background mouse passes all movement through", c.label);

        host.shutdown();
    }
    EXPECT(reg.registered == 0 && reg.unregistered == 0, "adapter-free startup never registers or unregisters adapter events");
}

void test_partial_capabilities_independent() {
    const std::vector<AdapterDescriptor> table = {{"partial", "Partial", matches_fake, create_partial}};
    CountingRegistrar reg;

    // 1. HUD-only adapter (no direct camera, no first-person, no mouse/view hooks).
    {
        PartialCapAdapter::next_caps = kCapHud;
        PartialCapAdapter::next_hud = Verdict::kConfirmed;
        PartialCapAdapter::next_fp_draw = false;
        HostCore host;
        host.init(table, GameInfo{L"FakeGame.exe"}, settings({}), reg);
        fw::ui_layer::Aside aside_d3d11, aside_d3d12;
        EXPECT(host.active() && !host.gives(kCapHud) && !host.gives(kCapDirectCamera) && !host.gives(kCapFirstPerson),
               "HUD-only starts on probation without camera or first-person");
        for (int i = 0; i < Health::kConfirmFrames; ++i) {
            AdapterEvent p{};
            p.kind = EventKind::kPresent;
            host.on_event(p);
        }
        EXPECT(host.gives(kCapHud) && !host.gives(kCapDirectCamera) && !host.gives(kCapFirstPerson) &&
                   !host.gives(kCapInputFeed) && !host.gives(kCapViewTurn) && !host.gives(kCapForegroundMouse),
               "HUD-only gives only HUD once confirmed");
        EXPECT(aside_d3d11.update(host.gives(kCapHud), true) == fw::ui_layer::Aside::Change::kEnter && aside_d3d11.on,
               "HUD-only lets D3D11 generic HUD discovery stand aside once trusted");
        EXPECT(aside_d3d12.update(host.gives(kCapHud), false) == fw::ui_layer::Aside::Change::kNone && !aside_d3d12.on,
               "non-D3D11 generic HUD discovery never stands aside");
        host.shutdown();
    }

    // 2. Camera-only adapter (direct camera with no HUD and no exact weapon coverage).
    {
        PartialCapAdapter::next_caps = kCapDirectCamera;
        PartialCapAdapter::next_hud = Verdict::kNotSeen;
        PartialCapAdapter::next_fp_draw = false;
        HostCore host;
        host.init(table, GameInfo{L"FakeGame.exe"}, settings({}), reg);
        fw::ui_layer::Aside aside;
        EXPECT(host.gives(kCapDirectCamera) && !host.gives(kCapHud) && !host.gives(kCapFirstPerson),
               "camera-only gives direct camera immediately without HUD or weapon coverage");
        AdapterEvent draw{};
        draw.kind = EventKind::kDraw;
        draw.context = kCtx;
        float lo = 0, hi = 0;
        EXPECT(!host.first_person(draw) && !host.first_person_depth(lo, hi),
               "camera-only exposes no first-person draws or depth");
        EXPECT(aside.update(host.gives(kCapHud), true) == fw::ui_layer::Aside::Change::kNone && !aside.on,
               "camera-only keeps generic HUD discovery active");
        host.shutdown();
    }

    // 3. First-person contradiction detaches weapon coverage without affecting HUD or direct camera.
    {
        PartialCapAdapter::next_caps = kCapHud | kCapFirstPerson | kCapDirectCamera;
        PartialCapAdapter::next_hud = Verdict::kConfirmed;
        PartialCapAdapter::next_fp_draw = true;
        PartialCapAdapter::next_fp_lo = 0.0f;
        PartialCapAdapter::next_fp_hi = 0.02f;
        HostCore host;
        host.init(table, GameInfo{L"FakeGame.exe"}, settings({}), reg);
        AdapterEvent draw{};
        draw.kind = EventKind::kDraw;
        draw.context = kCtx;
        AdapterEvent pres{};
        pres.kind = EventKind::kPresent;
        for (int i = 0; i < Health::kConfirmFrames; ++i) {
            host.on_event(draw);
            host.on_event(pres);
            host.take_outputs();
        }
        EXPECT(host.gives(kCapHud) && host.gives(kCapFirstPerson) && host.gives(kCapDirectCamera),
               "all three capabilities qualified");

        // Invalid depth range contradicts first-person only.
        PartialCapAdapter::next_fp_lo = 0.5f;
        PartialCapAdapter::next_fp_hi = 0.1f;
        for (int i = 0; i < Health::kContradictLimit; ++i) {
            host.on_event(draw);
            host.on_event(pres);
            host.take_outputs();
        }
        float lo = 0, hi = 0;
        EXPECT(host.first_health() == Health::kDetached && !host.gives(kCapFirstPerson) && !host.first_person(draw) &&
                   !host.first_person_depth(lo, hi),
               "invalid first-person depth detaches weapon coverage");
        EXPECT(host.health() == Health::kHealthy && host.gives(kCapHud) && host.gives(kCapDirectCamera),
               "HUD and direct camera remain usable after first-person detachment");
        host.shutdown();
    }
}

void test_capability_loss_and_return_session() {
    const std::vector<AdapterDescriptor> table = {{"partial", "Partial", matches_fake, create_partial}};
    CountingRegistrar reg;
    PartialCapAdapter::next_caps = kCapHud | kCapFirstPerson | kCapDirectCamera;
    PartialCapAdapter::next_hud = Verdict::kConfirmed;
    PartialCapAdapter::next_fp_draw = true;
    PartialCapAdapter::next_fp_lo = 0.0f;
    PartialCapAdapter::next_fp_hi = 0.02f;

    HostCore host;
    host.init(table, GameInfo{L"FakeGame.exe"}, settings({}), reg);
    fw::ui_layer::Aside aside;
    AdapterEvent draw{};
    draw.kind = EventKind::kDraw;
    draw.context = kCtx;
    AdapterEvent pres{};
    pres.kind = EventKind::kPresent;

    // 1. Qualify HUD and first-person in session.
    for (int i = 0; i < Health::kConfirmFrames; ++i) {
        host.on_event(draw);
        host.on_event(pres);
        host.take_outputs();
    }
    EXPECT(host.gives(kCapHud) && host.gives(kCapFirstPerson) && host.gives(kCapDirectCamera),
           "session start: all three capabilities active");
    EXPECT(aside.update(host.gives(kCapHud), true) == fw::ui_layer::Aside::Change::kEnter && aside.on && aside.entered == 1,
           "generic HUD stands aside while adapter HUD is trusted");

    // 2. Temporary absence of weapon draws (e.g. weapon holstered) does not demote first-person trust.
    PartialCapAdapter::next_fp_draw = false;
    for (int i = 0; i < 40; ++i) {
        host.on_event(draw);
        host.on_event(pres);
        host.take_outputs();
    }
    EXPECT(host.first_health() == Health::kHealthy && host.gives(kCapFirstPerson),
           "missing first-person draws keep weapon trust intact");

    // 3. Swapchain reset causes temporary capability loss (probation) and immediate generic HUD resume.
    const int resets_before = PartialCapAdapter::reset_calls;
    host.reset();
    EXPECT(PartialCapAdapter::reset_calls == resets_before + 1 && host.health() == Health::kProbation &&
               host.first_health() == Health::kProbation && !host.gives(kCapHud) && !host.gives(kCapFirstPerson),
           "reset drops HUD and first-person back to probation");
    EXPECT(host.gives(kCapDirectCamera), "direct camera stays available across swapchain reset");
    EXPECT(aside.update(host.gives(kCapHud), true) == fw::ui_layer::Aside::Change::kLeave && !aside.on && aside.left == 1,
           "generic HUD discovery resumes immediately on HUD loss");

    // 4. Capability return within the same session after re-confirming.
    PartialCapAdapter::next_fp_draw = true;
    for (int i = 0; i < Health::kConfirmFrames; ++i) {
        host.on_event(draw);
        host.on_event(pres);
        host.take_outputs();
    }
    EXPECT(host.gives(kCapHud) && host.gives(kCapFirstPerson) && host.gives(kCapDirectCamera),
           "HUD and first-person return within the same session");
    EXPECT(aside.update(host.gives(kCapHud), true) == fw::ui_layer::Aside::Change::kEnter && aside.on && aside.entered == 2,
           "generic HUD stands aside again after HUD trust returns");

    // 5. Permanent HUD loss by contradictions restores generic HUD permanently while camera & weapon remain independent.
    PartialCapAdapter::next_hud = Verdict::kContradicted;
    for (int i = 0; i < Health::kContradictLimit; ++i) {
        host.on_event(draw);
        host.on_event(pres);
        host.take_outputs();
    }
    EXPECT(host.health() == Health::kDetached && !host.gives(kCapHud), "HUD detached after contradictions");
    EXPECT(aside.update(host.gives(kCapHud), true) == fw::ui_layer::Aside::Change::kLeave && !aside.on && aside.left == 2,
           "generic HUD resumes when adapter HUD detaches");
    EXPECT(host.gives(kCapDirectCamera) && host.gives(kCapFirstPerson),
           "direct camera and first-person survive HUD detachment");

    // Generic HUD learning remains usable after adapter HUD loss.
    fw::hudlearn::Rules rules;
    constexpr std::uint32_t kRecoveredHud = 0x2002u;
    for (int i = 0; i < 40; ++i) rules.add(generic_hud_frame(kRecoveredHud, 0.10, 0.96, 0.40));
    EXPECT(rules.pick() == kRecoveredHud, "generic HUD learning picks a candidate after adapter HUD detachment");

    // Subsequent reset keeps HUD detached while first-person can still re-qualify.
    PartialCapAdapter::next_hud = Verdict::kConfirmed;
    host.reset();
    for (int i = 0; i < Health::kConfirmFrames; ++i) {
        host.on_event(draw);
        host.on_event(pres);
        host.take_outputs();
    }
    EXPECT(host.health() == Health::kDetached && !host.gives(kCapHud) && !aside.on,
           "detached HUD stays detached after reset");
    EXPECT(host.gives(kCapFirstPerson) && host.gives(kCapDirectCamera),
           "first-person re-qualifies and direct camera stays active after reset");
    host.shutdown();
}

// (E048) S.T.A.L.K.E.R. 2's first-person mark: the setting's words, an exact mark's judgement, and the gap in the distances.
PlaneMeasure distances(std::initializer_list<std::array<float, 3>> parts, float world = 0, float carried = 0) {  // {from cm, to cm, pixels}
    PlaneMeasure m;
    m.pixels = 1720 * 720;
    for (const auto& p : parts) {
        const int a = std::min(47, int(std::log2(p[0]) * 6)), b = std::min(47, int(std::log2(p[1]) * 6));
        for (int i = a; i <= b; ++i) {
            auto& bin = m.bins[i];
            bin.pixels += std::uint32_t(p[2] / float(b - a + 1));
            bin.world = std::uint32_t(float(bin.pixels) * world);
            bin.carried = std::uint32_t(float(bin.pixels) * carried);
        }
    }
    return m;
}
void test_stalker2_first_person() {
    using namespace fw::adapters::toolkit;
    const auto parse_signal = [](const char* text, PlaneSignal& out) { return parse_plane_signal(text, out, 7); };
    PlaneSignal s;
    EXPECT(parse_signal("stencil:0xC0:0x40:-1", s) && s.source == PlaneSignal::kStencil && s.mask == 0xC0 && s.value == 0x40 && s.jitter_sign == -1, "a stencil value");
    EXPECT(parse_signal("target3.a:3:2", s) && s.source == PlaneSignal::kTarget && s.target == 3 && s.channel == 3 && s.min_targets == 7 && s.jitter_sign == 0, "a target's bits");
    EXPECT(parse_signal("target3.a:3:2:0:1", s) && s.frames_late == 1 && parse_signal("target3.a:3:2:1:0", s) && s.frames_late == 0 && s.jitter_sign == 1, "...the camera a frame late");
    const PlaneSignal before = s;
    for (const char* bad : {"", "stencil", "stencil:0x40", "stencil:0:0", "stencil:0x40:0x80", "stencil:x:1", "stencil:1:1:2", "stencil:1:1:1:1", "target1.r:1:1:1:2", "target1.r:1:1:1:1:1", "target9.r:1:1", "target1.x:1:1", "target1:1:1", "depth:1"})
        EXPECT(!parse_signal(bad, s) && s.target == before.target, "refused: '%s'", bad);
    stalker2_set_signal("");
    EXPECT(FirstPersonPlane(stalker2_hands()).capability() == kCapFirstPerson && FirstPersonPlane(stalker2_hands()).plane(s) && s.source == PlaneSignal::kTarget && s.target == 2 && s.channel == 3 && s.mask == 0x40 &&
               s.value == 0x40 && s.frames_late == 1 && s.jitter_sign == 1 && s.margin == 1 && s.depth_too && s.use_marks && s.near_distance == 64 && s.else_near == 0, "the game's own mark, depth to stand in, nothing by depth yet");
    stalker2_set_signal("depth");
    EXPECT(FirstPersonPlane(stalker2_hands()).plane(s) && s.source == PlaneSignal::kDepth && s.near_distance == 0 && !s.depth_too, "by depth alone when asked, and nothing marked yet");
    stalker2_set_signal("stencil:0xC0:0x40");
    FirstPersonPlane exact{stalker2_hands()};
    EXPECT(exact.plane(s) && s.source == PlaneSignal::kStencil && s.near_distance > 64, "the exact mark replaces it");
    stalker2_set_signal("");
    EXPECT(stalker2_matches({L"D:\\x\\Stalker2-Win64-Shipping.exe"}) && !stalker2_matches({L"re9.exe"}) && !stalker2_matches({L"AnomalyDX11AVX.exe"}), "its executable only");

    // An exact mark.
    PlaneMeasure good{921600, 54000, 54000, 54100, 0.022f, 0.04f, 54000, 53800, 100, 100, 50, {}};
    float lo = 0, hi = 0;
    EXPECT(!exact.depth(lo, hi), "nothing before the first measurement");
    EXPECT(exact.measured(good) == Verdict::kConfirmed && exact.depth(lo, hi) && lo < 0.022f && hi > 0.04f, "hands: whole, near, carried by the camera");
    auto with = [&](auto change) { PlaneMeasure m = good; change(m); return m; };
    EXPECT(exact.measured(with([](PlaneMeasure& m) { m.marked_tested = m.marked_carried = m.marked_world = 0; })) == Verdict::kNotSeen && exact.depth(lo, hi), "at rest: shown, proves nothing");
    EXPECT(exact.measured(with([](PlaneMeasure& m) { m.marked_world = 50000; m.marked_carried = 1000; })) == Verdict::kContradicted && !exact.depth(lo, hi), "moving as the scenery");
    EXPECT(exact.measured(with([](PlaneMeasure& m) { m.rest_tested = m.rest_carried = 9000; })) == Verdict::kContradicted && !exact.depth(lo, hi), "part of the weapon not marked");
    EXPECT(exact.measured(with([](PlaneMeasure& m) { m.marked = m.marked_near = 20; })) == Verdict::kNotSeen && !exact.depth(lo, hi), "no hands");

    // The game's mark with depth to stand in (E052).
    {
        const auto near_wall = distances({{3.5f, 25, 87000}, {27, 250, 900000}});
        const auto shot = [](PlaneMeasure m, std::uint32_t marked, std::uint32_t carried, std::uint32_t world, std::uint32_t rest) {
            m.marked = m.marked_near = m.near_all = marked;
            m.marked_tested = carried + world; m.marked_carried = carried; m.marked_world = world;
            m.rest_tested = m.rest_carried = rest;
            return m;
        };
        FirstPersonPlane both{stalker2_hands()};
        EXPECT(!both.depth(lo, hi), "nothing before the first measurement");
        EXPECT(both.measured(shot(near_wall, 87000, 87000, 0, 0)) == Verdict::kConfirmed && both.depth(lo, hi) && both.plane(s) && s.use_marks && s.else_near == 0,
               "up against a wall: the marks hold; by depth there would be nothing");
        EXPECT(both.measured(shot(near_wall, 87000, 0, 0, 0)) == Verdict::kNotSeen && both.depth(lo, hi), "at rest: used, proves nothing");
        EXPECT(both.measured(shot(distances({{198, 250, 400000}}), 0, 0, 0, 0)) == Verdict::kNotSeen && both.depth(lo, hi), "no hands: ready for the frame that has them");
        for (int i = 0; i < 3; ++i) both.measured(shot(near_wall, 87000, 0, 87000, 0));
        EXPECT(both.plane(s) && s.use_marks && s.source == PlaneSignal::kTarget, "a weapon lagging behind the turn for a few frames: nothing lost");
        for (int i = 0; i < 6; ++i) EXPECT(both.measured(shot(near_wall, 87000, 0, 87000, 0)) == Verdict::kNotSeen, "never held against the whole");
        EXPECT(both.plane(s) && !s.use_marks && s.source == PlaneSignal::kTarget, "going on: not covered by them");
        for (int i = 0; i < 9; ++i) both.measured(shot(near_wall, 87000, 87000, 0, 0));
        EXPECT(both.plane(s) && s.use_marks, "...until they stand with the camera again");
        for (int i = 0; i < 60; ++i) both.measured(shot(near_wall, 87000, 80000, 0, 40000));
        EXPECT(both.plane(s) && s.use_marks, "something else near stands with the camera (legs?): the marks still hold");
        const auto open = distances({{3.5f, 16, 87000}, {198, 250, 600000}});
        for (int i = 0; i < 4; ++i) both.measured(shot(open, 87000, 0, 0, 0));
        EXPECT(both.plane(s) && s.source == PlaneSignal::kTarget && s.near_distance == 64 && s.else_near > 16 && s.else_gap > s.else_near && s.else_most > 87000, "depth is kept ready behind them");
        for (int i = 0; i < 40; ++i) EXPECT(both.measured(shot(open, 30000, 28000, 0, 57000)) != Verdict::kContradicted, "never held against the whole");
        EXPECT(both.plane(s) && s.source == PlaneSignal::kDepth && !s.depth_too && s.near_distance > 16 && both.depth(lo, hi), "most of the hands not marked, frame after frame: by depth from now on, without a break");
        both.reset();
        EXPECT(both.plane(s) && s.source == PlaneSignal::kDepth && s.near_distance == 0, "...for the run");
        FirstPersonPlane others{stalker2_hands()};  // (someone across the room marked as well: the cover pass leaves such frames empty)
        for (int i = 0; i < 40; ++i) {
            PlaneMeasure m = shot(open, 87000, 0, 0, 0);
            m.marked += 20000;
            others.measured(m);
        }
        EXPECT(others.plane(s) && s.source == PlaneSignal::kDepth && s.near_distance > 16 && others.depth(lo, hi), "marks far off, frame after frame: by depth");
    }

    // By depth.
    const auto hip = distances({{3.5f, 16, 87000}, {198, 250, 600000}}), aimed = distances({{3.5f, 25.7f, 87000}, {236, 250, 400000}});
    for (const auto* m : {&hip, &aimed}) {
        const DepthGap g = find_depth_gap(*m);
        EXPECT(g.limit > g.weapon_far && g.guard > g.limit && g.guard < g.scenery && g.marked > 85000, "as captured: weapon to %.1f, marked to %.1f, empty to %.1f, scenery %.1f", g.weapon_far, g.limit, g.guard, g.scenery);
    }
    EXPECT(find_depth_gap(distances({{3.5f, 25, 87000}, {60, 250, 900000}})).limit > 25, "a wall at 60 cm");
    EXPECT(find_depth_gap(distances({{3.5f, 25, 87000}, {30, 250, 900000}})).limit == 0, "a wall at 30 cm: no clear gap, no mask");
    const auto rifle = distances({{3.5f, 45, 120000}, {150, 250, 900000}}), turned = distances({{3.5f, 45, 120000}, {150, 250, 0}}, 0, 0.95f);
    EXPECT(find_depth_gap(rifle).limit == 0 && carried_reach(rifle) == 0, "a longer weapon, at rest: could as well be a table");
    EXPECT(find_depth_gap(rifle, carried_reach(turned)).limit > 45, "...once a turn has shown it: whole");
    EXPECT(find_depth_gap(distances({{3.5f, 25, 87000}, {33, 50, 200000}, {200, 250, 400000}})).limit == 0, "a post close behind the weapon: nothing, though there is a gap behind it");
    const DepthGap post = find_depth_gap(distances({{3.5f, 25, 87000}, {42, 50, 200000}, {200, 250, 400000}}));
    EXPECT(post.limit > 25 && post.limit < 40, "a post further off: marked only up to it (%.1f)", post.limit);
    EXPECT(carried_reach(distances({{3.5f, 45, 120000}}, 0.95f)) == 0, "a turn that carries nothing shows no reach");
    EXPECT(find_depth_gap(distances({{3.5f, 100, 120000}, {180, 250, 900000}}), 36).limit == 0, "longer than any known: no mask rather than half of it");
    EXPECT(find_depth_gap(distances({{3.5f, 6, 40000}, {12, 25, 40000}, {60, 250, 900000}})).limit > 25, "hands and weapon apart: the wider gap is the scenery's");
    EXPECT(find_depth_gap(distances({{40, 60, 90000}, {200, 250, 400000}})).limit == 0, "no weapon, a crate in front: nothing");
    EXPECT(find_depth_gap(distances({{198, 250, 400000}})).limit == 0, "no weapon: nothing");
    EXPECT(find_depth_gap(distances({{4, 20, 900000}})).limit == 0, "the picture full of it: nothing");
    EXPECT(find_depth_gap(distances({{3.5f, 25, 87000}, {198, 250, 400000}}, 0.9f)).limit == 0, "near things moving as the scenery: nothing");
    EXPECT(find_depth_gap(PlaneMeasure{}).limit == 0, "nothing measured: nothing");
    FirstPersonPlane first{PlaneSignal{PlaneSignal::kDepth}};
    for (int i = 0; i < 3; ++i) EXPECT(first.measured(hip) == Verdict::kNotSeen && !first.depth(lo, hi), "at rest: proves nothing; not yet used");
    first.measured(hip);
    EXPECT(first.depth(lo, hi) && first.plane(s) && s.near_distance > 16 && s.gap > s.near_distance && s.gap < 198, "four clear ones: used");
    EXPECT(first.measured(distances({{3.5f, 25, 87000}, {198, 250, 400000}}, 0, 0.95f)) == Verdict::kConfirmed, "carried by the turning camera: that counts for it");
    EXPECT(first.measured(distances({{3.5f, 25, 87000}, {27, 250, 900000}}, 0, 0.95f)) == Verdict::kNotSeen && !first.depth(lo, hi) && first.plane(s) && s.near_distance == 0, "up against a wall: off at once, not held against it");
    first.measured(hip);
    EXPECT(!first.depth(lo, hi), "...and not back on one frame");
    for (int i = 0; i < 3; ++i) first.measured(hip);
    EXPECT(first.depth(lo, hi), "...but on four");
    first.reset();
    EXPECT(!first.depth(lo, hi) && first.plane(s) && s.near_distance == 0, "a new session starts with nothing");
}

// (E063) What the core does differently for one game is its adapter's traits: by the game alone, all off for any other.
void test_traits() {
    std::vector<AdapterDescriptor> table = {{"xray", "X-Ray", xray_matches, xray_create}, {"stalker2", "S.T.A.L.K.E.R. 2", stalker2_matches, stalker2_create}, {"other", "Other", matches_other, create_fake}};
    table[1].traits = kStalker2Traits;
    table[2].traits.keeps_extra_devices = true;
    const auto of = [&](const wchar_t* exe) { return game_traits(table, GameInfo{exe}); };
    const auto none = [](const GameTraits& t) { return !t.keeps_extra_devices; };
    const GameTraits s2 = of(L"D:\\x\\Stalker2-Win64-Shipping.exe");
    EXPECT(s2.keeps_extra_devices, "S.T.A.L.K.E.R. 2: extra devices kept");
    EXPECT(none(of(L"D:\\Anomaly\\bin\\AnomalyDX11AVX.exe")) && none(of(L"game.exe")) && none(of(L"")), "Anomaly and any other game: none");
    EXPECT(of(L"other.exe").keeps_extra_devices, "a trait goes with its own adapter's game");
    EXPECT(none(game_traits({}, GameInfo{L"Stalker2-Win64-Shipping.exe"})), "no adapters: none");
    // Adapter=off (or another one forced) takes the adapter away, not what the game needs of the core.
    CountingRegistrar reg;
    HostCore host;
    host.init(table, GameInfo{L"Stalker2-Win64-Shipping.exe"}, settings({{"Adapter", "off"}}), reg);
    EXPECT(!host.active() && of(L"Stalker2-Win64-Shipping.exe").keeps_extra_devices, "Adapter=off: no adapter, the traits as they were");
    host.init(table, GameInfo{L"game.exe"}, settings({{"Adapter", "stalker2"}}), reg);
    EXPECT(host.active() && none(of(L"game.exe")), "an adapter forced on another game does not bring them");
    host.shutdown();
}

int main() {
    test_stalker2_first_person();
    test_traits();
    test_view_layout();
    test_camera_update();
    test_forecast_report();
    test_camera_migration();
    test_rtti();
    test_view_math();
    test_selection();
    test_registration();
    test_health();
    test_switches();
    test_direct_camera_capability();
    test_output_gate();
    test_xray();
    test_xray_draw_filter();
    test_adapter_free_startup();
    test_partial_capabilities_independent();
    test_capability_loss_and_return_session();
    if (failures) std::printf("%d failure(s)\n", failures);
    else std::printf("adapter host: all passed\n");
    return failures ? 1 : 0;
}
