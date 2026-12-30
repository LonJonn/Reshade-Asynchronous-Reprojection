// HUD learning's add-on side (src/addon/hud/hud_learn.cpp, compiled here whole) on a made-up game: which draws the HUD is taken before, frame
// by frame, over what a game does to it. Shaders that change from frame to frame, a HUD that is hidden, a loading screen, the ReShade menu, a
// resize and a device made anew. The learned point has to go on giving the HUD - and a frame it cannot tell about must not be called one
// without a HUD, which would let the HUD turn with the scenery. No GPU: ReShade's callbacks are called by the test, as the game would cause them.
#include "addon/hud/hud_learn.cpp"
#include "support/fake_reshade_device.hpp"

#include <memory>

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

namespace {
namespace hl = fw::hud_learn;
using Textures = std::unordered_map<std::uint64_t, resource_desc>;

struct FakeDevice final : fw_test::FakeReShadeDevice {
    device_api which = device_api::d3d11;
    Textures textures;
    device_api get_api() const override { return which; }
    resource_desc get_resource_desc(resource r) const override {
        const auto it = textures.find(r.handle);
        return it == textures.end() ? resource_desc{} : it->second;
    }
    resource get_resource_from_view(resource_view v) const override { return {v.handle}; }  // (a view is named as its texture)
};
struct FakeSwapchain final : swapchain {
    device* dev = nullptr;
    std::vector<std::uint64_t> buffers;
    std::uint32_t current = 0;
    uint64_t get_native() const override { return 0; }
    void get_private_data(const uint8_t[16], uint64_t* data) const override { if (data) *data = 0; }
    void set_private_data(const uint8_t[16], const uint64_t) override {}
    device* get_device() override { return dev; }
    void* get_hwnd() const override { return nullptr; }
    resource get_back_buffer(uint32_t index) override { return {buffers[index]}; }
    uint32_t get_back_buffer_count() const override { return std::uint32_t(buffers.size()); }
    uint32_t get_current_back_buffer_index() const override { return current; }
    bool check_color_space_support(color_space) const override { return true; }
    color_space get_color_space() const override { return color_space::unknown; }
};

// The game's pixel shaders, by the code they are made of.
enum Shader : std::uint32_t { kScene, kCopy, kBar, kDigits, kIcons, kText, kShaders };
const std::uint32_t kCode[kShaders] = {0x5ce7e, 0xc0b1, 0xba5, 0xd1617, 0x1c075, 0x7e87};
std::uint32_t fingerprint(Shader s) {
    shader_desc d;
    d.code = &kCode[s]; d.code_size = sizeof(kCode[s]);
    return fw::shader_hash(d);
}

struct Count { int frames = 0, used = 0, none = 0, ends = 0, missed_last = 0, bad = 0; };  // (missed_last: the last frame the HUD was not taken on)

struct Game {
    static inline std::uint64_t next = 0x1000;  // (no handle twice)
    std::unique_ptr<FakeDevice> dev;
    fw_test::FakeCommandList list;
    FakeSwapchain chain;
    std::uint64_t pictures[2] = {}, other = 0;      // (drawn into by turns; one only its frame generation shows)
    std::unordered_map<std::uint64_t, std::uint32_t> states;
    pipeline overwrites[kShaders]{}, blends[kShaders]{}, no_blend{}, alpha{};
    std::uint32_t w = 0, h = 0, relearn = 0;
    int frame = 0;
    bool d3d12;
    Count now;
    int used_now = 0;

    Game(bool twelve, std::uint32_t relearned) : relearn(relearned), d3d12(twelve) {
        make_device();
        make_textures(1920, 1080);
        hl::g_probe = [this](std::uint64_t picture, bool d3d11, std::uint32_t state, std::uint64_t, std::uint32_t, bool end, bool use) { probe(picture, d3d11, state, end, use); };
        hl::g_none = [this] { ++now.none; };
        present(true);  // (whatever an earlier game left is forgotten when it goes on)
    }
    ~Game() { hl::g_probe = nullptr; hl::g_none = nullptr; }

    void probe(std::uint64_t picture, bool d3d11, std::uint32_t state, bool end, bool use) {
        const auto t = dev->textures.find(picture);
        const bool there = t != dev->textures.end() && t->second.texture.width == w && t->second.texture.height == h;
        // (a copy's transition from a state the texture is not in hangs the GPU)
        const bool known = !d3d12 || (state & 0x7FFFFFFFu) == states[picture];
        if (!there || !known || d3d11 == d3d12) {
            if (!now.bad++) std::printf("  copied: texture %llx, there %d, state %x, really %x\n", static_cast<unsigned long long>(picture), int(there), state, states[picture]);
        }
        used_now += use;
        now.ends += end;
    }
    pipeline make(const std::uint32_t* code, int blended) {  // (blended: -1 not part of it)
        shader_desc ps;
        ps.code = code; ps.code_size = sizeof(*code);
        blend_desc blend;
        blend.blend_enable[0] = blended == 1;
        blend.source_color_blend_factor[0] = blend_factor::source_alpha;
        blend.dest_color_blend_factor[0] = blend_factor::one_minus_source_alpha;
        pipeline_subobject parts[2];
        std::uint32_t n = 0;
        if (code) parts[n++] = {pipeline_subobject_type::pixel_shader, 1, &ps};
        if (blended >= 0) parts[n++] = {pipeline_subobject_type::blend_state, 1, &blend};
        const pipeline p{++next};
        hl::on_init_pipeline(dev.get(), pipeline_layout{}, n, parts, p);
        return p;
    }
    void make_device() {
        dev = std::make_unique<FakeDevice>();
        dev->which = d3d12 ? device_api::d3d12 : device_api::d3d11;
        list.dev = dev.get();
        list.native = ++next;
        chain.dev = dev.get();
        // (Direct3D 12: shader and blending in one; Direct3D 11: apart)
        for (int s = 0; s < kShaders; ++s) { overwrites[s] = make(&kCode[s], d3d12 ? 0 : -1); if (d3d12) blends[s] = make(&kCode[s], 1); }
        if (!d3d12) { no_blend = make(nullptr, 0); alpha = make(nullptr, 1); }
    }
    std::uint64_t texture() {
        resource_desc d{};
        d.type = resource_type::texture_2d;
        d.texture.width = w; d.texture.height = h; d.texture.samples = 1;
        dev->textures[++next] = d;
        states[next] = std::uint32_t(resource_usage::render_target);
        return next;
    }
    void make_textures(std::uint32_t width, std::uint32_t height) {
        w = width; h = height;
        for (auto& p : pictures) p = texture();
        other = texture();
        chain.buffers.clear();
        for (int i = 0; i < (d3d12 ? 3 : 1); ++i) chain.buffers.push_back(texture());
        chain.current = 0;
    }
    void destroy_textures() {
        const Textures gone = dev->textures;
        for (const auto& t : gone) { hl::on_destroy_resource(dev.get(), resource{t.first}); dev->textures.erase(t.first); }
    }
    void resize(std::uint32_t width, std::uint32_t height) { destroy_textures(); make_textures(width, height); }
    void device_anew() {
        destroy_textures();
        for (int s = 0; s < kShaders; ++s) { hl::on_destroy_pipeline(dev.get(), overwrites[s]); if (d3d12) hl::on_destroy_pipeline(dev.get(), blends[s]); }
        if (!d3d12) { hl::on_destroy_pipeline(dev.get(), no_blend); hl::on_destroy_pipeline(dev.get(), alpha); }
        make_device();
        make_textures(w, h);
    }

    void target(std::uint64_t t) { const resource_view v{t}; hl::on_bind(&list, 1, &v, resource_view{}); }
    void state(std::uint64_t t, resource_usage to) {
        const resource r{t};
        const resource_usage from = resource_usage(states[t]);
        states[t] = std::uint32_t(to);
        hl::on_barrier(&list, 1, &r, &from, &to);
    }
    void draw(Shader s, bool blended) {
        if (d3d12) hl::on_bind_pipeline(&list, pipeline_stage::all_graphics, blended ? blends[s] : overwrites[s]);
        else {
            hl::on_bind_pipeline(&list, pipeline_stage::pixel_shader, overwrites[s]);
            hl::on_bind_pipeline(&list, pipeline_stage::output_merger, blended ? alpha : no_blend);
        }
        hl::on_draw(&list, 3, 1, 0, 0);
    }
    void present(bool paused = false, std::uint32_t pick = 0) {
        hl::on_present(&chain, true, paused, pick, 0, relearn, true);
        chain.current = (chain.current + 1) % std::uint32_t(chain.buffers.size());
        ++now.frames;
        now.used += used_now == 1;
        if (used_now > 1) ++now.bad;
        if (!used_now) now.missed_last = now.frames;
        used_now = 0;
        ++frame;
    }
    // Direct3D 11: the picture drawn onto the back buffer, the HUD after it. Direct3D 12: the HUD into the picture, then that onto the back buffer.
    enum Way { kPlain, kGenerated, kInPass };  // (kGenerated: another picture reaches the screen; kInPass: all in render passes)
    void play(std::initializer_list<Shader> hud, Way way = kPlain, bool paused = false, std::uint32_t pick = 0) {
        const std::uint64_t bb = chain.buffers[chain.current], picture = way == kGenerated ? other : pictures[d3d12 ? frame % 2 : 0];
        const auto onto = [&](std::uint64_t t) {
            if (way != kInPass) { target(t); return; }
            render_pass_render_target_desc rt;
            rt.view = resource_view{t};
            hl::on_begin_pass(&list, 1, &rt, nullptr, render_pass_flags{});
        };
        const auto done = [&] { if (way == kInPass) hl::on_end_pass(&list); };
        if (d3d12) { hl::on_reset(&list); state(picture, resource_usage::render_target); state(bb, resource_usage::render_target); }
        onto(picture);
        draw(kScene, false);
        if (d3d12) for (const Shader s : hud) draw(s, true);
        done();
        if (d3d12) state(picture, resource_usage::shader_resource);
        onto(bb);
        draw(kCopy, false);
        if (!d3d12) for (const Shader s : hud) draw(s, true);
        done();
        if (d3d12) { state(bb, resource_usage::present); hl::on_execute(nullptr, &list); }
        present(paused, pick);
    }
    template <class Frame> Count run(int frames, Frame&& one) { now = {}; for (int i = 0; i < frames; ++i) one(i); return now; }
    // Until the point the presenter picks is in use: only once every candidate has been tried.
    template <class Frame> int learn(std::uint32_t point, Frame&& one) {
        int n = 0;
        while (n < 5000 && hl::status().locked != point) one(n++);
        now = {};
        return n;
    }
};

// A HUD drawn onto the back buffer by shaders whose order and number change from frame to frame (Metro): the place after the picture is the point.
void shaders_by_turns() {
    const std::uint32_t place = hl::kAfterPicture;
    Game g(false, 1);
    const auto hud = [&](int i, Game::Way way = Game::kPlain, bool paused = false) {
        switch (i % 4) {
            case 0: g.play({kBar, kDigits}, way, paused, place); break;
            case 1: g.play({kDigits, kText, kBar}, way, paused, place); break;
            case 2: g.play({kIcons}, way, paused, place); break;
            default: g.play({kText, kIcons}, way, paused, place); break;
        }
    };
    const int learned = g.learn(place, [&](int i) { hud(i); });
    EXPECT(hl::status().locked == place && learned > 60, "in use once every candidate was tried (%d frames)", learned);
    Count c = g.run(400, hud);
    EXPECT(c.used == 400 && !c.none && !c.bad, "every frame's HUD, whatever draws it: %d of %d, %d called empty", c.used, c.frames, c.none);
    // a cutscene without a HUD: that is told as such, every frame, and forgets nothing
    c = g.run(300, [&](int) { g.play({}, Game::kPlain, false, place); });
    EXPECT(!c.used && c.none == 300 && hl::status().locked == place, "no HUD drawn: %d taken, %d called empty", c.used, c.none);
    c = g.run(100, hud);
    EXPECT(c.used == 100 && !c.none, "back with its first frame: %d of %d", c.used, c.frames);
    // a loading screen that draws nothing: not a hidden HUD
    c = g.run(300, [&](int) { g.present(false, place); });
    EXPECT(!c.used && !c.none && hl::status().locked == place, "nothing drawn: %d taken, %d called empty", c.used, c.none);
    c = g.run(100, hud);
    EXPECT(c.used == 100 && !c.none, "the level's first frame: %d of %d, %d called empty", c.used, c.frames, c.none);
    // a long one
    g.run(2000, [&](int) { g.present(false, place); });
    c = g.run(100, hud);
    EXPECT(hl::status().locked == place && c.missed_last <= 1, "after 2000 presents of loading: missed until frame %d", c.missed_last);
    // the ReShade menu open: nothing copied, and soon back
    c = g.run(700, [&](int i) { hud(i, Game::kPlain, true); });
    EXPECT(c.used <= 1 && !c.none && !c.bad, "the menu open: %d taken, %d called empty", c.used, c.none);  // (the frame it opens on was drawn before)
    c = g.run(100, hud);
    EXPECT(hl::status().locked == place && c.missed_last <= 4 && !c.bad, "the menu closed: missed until frame %d", c.missed_last);
    // the window made larger, smaller, again and again: old textures never copied, the point kept
    const std::uint32_t sizes[][2] = {{2560, 1440}, {1280, 720}, {1281, 721}, {3440, 1440}};
    for (const auto& s : sizes) {
        g.resize(s[0], s[1]);
        c = g.run(50, hud);
        EXPECT(hl::status().locked == place && c.missed_last <= 2 && !c.none && !c.bad, "%ux%u: missed until frame %d, %d called empty, %d wrong copies", s[0], s[1], c.missed_last, c.none, c.bad);
    }
    g.device_anew();
    c = g.run(50, hud);
    EXPECT(hl::status().locked == place && c.missed_last <= 2 && !c.none && !c.bad, "another device: missed until frame %d, %d called empty, %d wrong copies", c.missed_last, c.none, c.bad);
}

// A HUD drawn into the finished picture, which is one of two textures by turns (Direct3D 12): the point is one shader's draw.
void pictures_by_turns() {
    const std::uint32_t bar = fingerprint(kBar);
    Game g(true, 2);
    const auto hud = [&](int i) { if (i % 2) g.play({kBar, kDigits}, Game::kPlain, false, bar); else g.play({kBar, kIcons, kText}, Game::kPlain, false, bar); };
    g.learn(bar, hud);
    EXPECT(hl::status().locked == bar, "learned");
    Count c = g.run(400, hud);
    EXPECT(c.used == 400 && c.ends == 400 && !c.none && !c.bad, "both pictures: %d taken, %d compared with the picture as it is shown, %d called empty, %d wrong copies", c.used, c.ends, c.none, c.bad);
    c = g.run(100, [&](int) { g.play({kIcons}, Game::kPlain, false, bar); });
    EXPECT(!c.used && c.none == 100, "the point's part hidden: %d taken, %d called empty", c.used, c.none);
    // another picture on the screen, which the point never draws into: nothing is known about its HUD
    c = g.run(100, [&](int) { g.play({}, Game::kGenerated, false, bar); });
    EXPECT(!c.used && !c.none && hl::status().locked == bar, "another way to the screen is no hidden HUD: %d taken, %d called empty", c.used, c.none);
    c = g.run(100, hud);
    EXPECT(c.used == 100 && !c.none, "back: %d of %d", c.used, c.frames);
    // inside render passes nothing may be copied
    c = g.run(50, [&](int) { g.play({kBar}, Game::kInPass, false, bar); });
    EXPECT(!c.used && !c.ends && !c.bad, "in render passes: %d taken, %d compared", c.used, c.ends);
    c = g.run(100, hud);
    EXPECT(c.used == 100 && !c.bad, "and outside them again: %d of %d", c.used, c.frames);
    g.resize(2560, 1440);
    c = g.run(100, hud);
    EXPECT(hl::status().locked == bar && c.missed_last <= 5 && !c.none && !c.bad, "resized: missed until frame %d, %d called empty, %d wrong copies", c.missed_last, c.none, c.bad);
    // the same shaders on another device: known by their code, not by their handles
    g.device_anew();
    c = g.run(100, hud);
    EXPECT(hl::status().locked == bar && c.missed_last <= 5 && !c.none && !c.bad, "another device: missed until frame %d, %d called empty, %d wrong copies", c.missed_last, c.none, c.bad);
}
}  // namespace

int main() {
    shaders_by_turns();
    pictures_by_turns();
    std::printf(failures ? "%d FAILED\n" : "HUD points: all passed\n", failures);
    return failures ? 1 : 0;
}
