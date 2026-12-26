// X-Ray's camera hooks over ReShade unloading and loading the add-on: the module stays, so what it remembers must not stand in for hooks
// that are out. The real hooks on made-up function tables (the adapter's own .cpp, compiled in).
#include "addon/adapters/xray/xray_view.cpp"
#include <cstring>
#include <thread>

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

namespace xv = fw::adapters::xray_view;
namespace {
void* g_device_functions[xv::kDeviceFunctions]{};
void* g_hud_functions[xv::kHudFunctions]{};
int g_begins = 0, g_depth = 0;
void begin(void*) { ++g_begins; }
void end(void*) {}
void render_ui(void*) {}
void cache_xform(void*, xv::Matrix&, xv::Matrix&) {}
void* g_other_next = nullptr;
void other_tool(void* self) {
    if (++g_depth < 10) reinterpret_cast<xv::VoidFn>(g_other_next)(self);
    --g_depth;
}
bool hooked() {
    return g_device_functions[xv::kSlotBegin] == reinterpret_cast<void*>(&xv::hook_begin) && g_device_functions[xv::kSlotEnd] == reinterpret_cast<void*>(&xv::hook_end) &&
           g_device_functions[xv::kSlotCacheXform] == reinterpret_cast<void*>(&xv::hook_cache_xform) && g_hud_functions[xv::kSlotRenderUI] == reinterpret_cast<void*>(&xv::hook_render_ui);
}
bool game_s_own() {
    return g_device_functions[xv::kSlotBegin] == reinterpret_cast<void*>(&begin) && g_device_functions[xv::kSlotEnd] == reinterpret_cast<void*>(&end) &&
           g_device_functions[xv::kSlotCacheXform] == reinterpret_cast<void*>(&cache_xform) && g_hud_functions[xv::kSlotRenderUI] == reinterpret_cast<void*>(&render_ui);
}
// One turned frame: Begin has turned the engine's camera (as try_turn does), the hooks are taken out before End.
alignas(16) std::uint8_t g_camera[8192];
xv::Matrix filled(float v) { xv::Matrix m{}; for (auto& row : m.m) for (float& x : row) x = v; return m; }
void turn() {
    xv::g_device = g_camera + 512;
    xv::g_layout.view_saved = 1024; xv::g_layout.inverse_view = 2560;
    const int places[] = {0, xv::kFull, xv::g_layout.inverse_view, xv::g_layout.inverse_full()};
    for (int i = 0; i < 4; ++i) xv::at(places[i]) = filled(float(i + 1));
    xv::g_view = xv::at(places[0]); xv::g_full = xv::at(places[1]); xv::g_inverse_view = xv::at(places[2]); xv::g_inverse_full = xv::at(places[3]);
    for (int i = 0; i < 4; ++i) xv::at(places[i]) = filled(-1);
    xv::g_turned = true;
}
bool engine_s_camera() {
    const int places[] = {0, xv::kFull, xv::g_layout.inverse_view, xv::g_layout.inverse_full()};
    for (int i = 0; i < 4; ++i) { const xv::Matrix want = filled(float(i + 1)); if (std::memcmp(&xv::at(places[i]), &want, sizeof want)) return false; }
    return true;
}
void test_mid_frame() {
    int self = 0;
    auto call = [&](int slot) { reinterpret_cast<xv::VoidFn>(g_device_functions[slot])(&self); };
    EXPECT(xv::install_camera() == nullptr && hooked(), "hooked for a frame");
    call(xv::kSlotBegin);
    turn();
    xv::remove();
    EXPECT(engine_s_camera() && !xv::g_turned && game_s_own(), "removed between Begin and End: the engine's camera back, the hooks out");
    call(xv::kSlotEnd);
    EXPECT(engine_s_camera(), "and so after End");
    // By another thread: the frame's own thread puts the camera back and takes the hooks out, at its End.
    EXPECT(xv::install_camera() == nullptr, "in again");
    call(xv::kSlotBegin);
    turn();
    std::thread(xv::remove).join();
    EXPECT(hooked() && !xv::g_turn_on && !xv::g_camera_on, "left in for the frame's rest, doing nothing more");
    call(xv::kSlotEnd);
    EXPECT(engine_s_camera() && !xv::g_turned && game_s_own(), "at End: the engine's camera back, the hooks out");
    // ...unless the add-on is loaded again before that.
    EXPECT(xv::install_camera() == nullptr, "in again");
    call(xv::kSlotBegin);
    std::thread(xv::remove).join();
    EXPECT(xv::install_camera() == nullptr, "loaded again before the frame's end");
    call(xv::kSlotEnd);
    EXPECT(hooked() && xv::g_camera_on, "and staying in");
    xv::remove();
    EXPECT(game_s_own(), "out");
}
// A pause menu, no frame reaching the presenter: nothing is turned, and that the game ignores the mouse is told all the same (E114).
void test_menu_told() {
    static fw::Shared shared{};
    fw::input_feed::set_shared(&shared);
    fw::input_feed::set_allowed(true);
    std::memset(g_camera, 0, sizeof g_camera);
    xv::g_device = g_camera + 512;
    xv::g_layout.view_saved = 1024; xv::g_layout.inverse_view = 2560;
    for (int i = 0; i < 4; ++i) xv::at(0).m[i][i] = xv::at(xv::kProjection).m[i][i] = 1;
    xv::g_have_aim = false;
    std::uint8_t before[sizeof g_camera];
    std::memcpy(before, g_camera, sizeof before);
    auto frame = [&](long dx) {
        fw::CameraUpdate u{};
        u.reason = fw::kViewUnpaired;
        fw::adapters::xray_input::Reads reads{};
        reads.qpc = fw::qpc_now(); reads.dx = dx; reads.peeked = true;
        xv::try_turn(nullptr, u, reads);
        EXPECT(!u.active && !xv::g_turned, "nothing turned");
    };
    for (int i = 0; i < 3; ++i) frame(0);
    EXPECT(shared.game_play == fw::kPlayUnknown, "the mouse at rest tells nothing (%ld)", shared.game_play);
    for (int i = 0; i < 3; ++i) frame(5);
    EXPECT(shared.game_play == fw::kPlayNot, "a menu told (%ld)", shared.game_play);
    for (int i = 0; i < 700; ++i) frame(0);
    EXPECT(shared.game_play == fw::kPlayNot, "and still, the mouse at rest again (%ld)", shared.game_play);
    EXPECT(!std::memcmp(before, g_camera, sizeof before), "the engine's camera untouched");
    // Closed: the game turns with the mouse again.
    xv::Matrix& view = xv::at(0);
    const float s = std::sin(0.012f), c = std::cos(0.012f);
    view.m[0][0] = c; view.m[0][2] = s; view.m[2][0] = -s; view.m[2][2] = c;
    frame(5);
    EXPECT(shared.game_play == fw::kPlayUnknown, "closed (%ld)", shared.game_play);
    fw::input_feed::set_allowed(false);
    fw::input_feed::set_shared(nullptr);
    xv::g_have_aim = false; xv::g_device = nullptr; xv::g_layout = {};
}
}  // namespace

int main() {
    test_menu_told();
    EXPECT(xv::install_camera() != nullptr, "no X-Ray engine in this program: refused");
    g_device_functions[xv::kSlotBegin] = reinterpret_cast<void*>(&begin);
    g_device_functions[xv::kSlotEnd] = reinterpret_cast<void*>(&end);
    g_device_functions[xv::kSlotCacheXform] = reinterpret_cast<void*>(&cache_xform);
    g_hud_functions[xv::kSlotRenderUI] = reinterpret_cast<void*>(&render_ui);
    xv::g_device_table = g_device_functions;
    xv::g_hud_table = g_hud_functions;
    xv::g_tables_result = nullptr;  // (as found)
    void*& entry = g_device_functions[xv::kSlotBegin];
    test_mid_frame();
    for (int round = 0; round < 3; ++round) {
        EXPECT(xv::install_camera() == nullptr && hooked(), "round %d: hooked", round);
        xv::remove();
        EXPECT(game_s_own(), "round %d: the engine's own functions put back", round);
        xv::g_turned = xv::g_have_aim = true;  // (taken out in the middle of a turned frame)
    }
    EXPECT(xv::install_camera() == nullptr && !xv::g_turned && !xv::g_have_aim, "nothing of the old frame is put back into the new one");
    // Another tool hooked after ours: left alone, and ours not put in twice.
    g_other_next = entry;
    entry = reinterpret_cast<void*>(&other_tool);
    xv::remove();
    EXPECT(entry == reinterpret_cast<void*>(&other_tool), "the other tool's hook left alone");
    EXPECT(xv::install_camera() == nullptr && entry == reinterpret_cast<void*>(&other_tool), "installed again under it");
    xv::remove();
    g_begins = 0;
    int self = 0;
    reinterpret_cast<xv::VoidFn>(entry)(&self);
    EXPECT(g_begins == 1, "the engine's function called once through both (%d)", g_begins);
    if (!failures) std::printf("xray_view_tests: all passed\n");
    return failures ? 1 : 0;
}
