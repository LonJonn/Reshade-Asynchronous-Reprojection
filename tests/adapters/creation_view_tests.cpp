// Creation Engine live view hooks (addon/adapters/creation/creation_view.cpp with fallout4_build.hpp):
// runs the real hooks on a made-up Creation Engine game (NiCamera in memory, 4 updates/frame, 1-frame mouse lag,
// GetRawInputData IAT slot, frame_points::kReShadePresent, input_feed) and tests hook lifecycle, exact mouse timing,
// play state, predictive view turn & restoration, and fail-closed error paths.
// With a recorded camera_probe.csv as argument: checks ExactGain, AimTime, and PlayCheck on the real session.
#include "addon/adapters/creation/creation_view.cpp"
#include "addon/adapters/creation/fallout4_build.hpp"
#include "presenter/camera/camera_update.hpp"
#include "support/fallout4_constants.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

using namespace fw;
using namespace fw::adapters;
namespace cv = fw::adapters::creation_view;

namespace {

constexpr const creation::Description& kBuild = kFallout4Build;

struct FakeCamera {
    alignas(16) std::uint8_t mem[0x200]{};
    void* vtable = nullptr;
    double yaw_right = 0, pitch_up = 0;
    float near_p = 15.0f;
    float half_w = 1.127f, half_h = 0.471f;
    bool corrupt_rotate = false;
    float at[3] = {500.0f, -300.0f, 128.0f};

    void write_state() {
        std::memset(mem, 0, sizeof(mem));
        std::memcpy(mem, &vtable, sizeof(vtable));
        const float base[12] = {1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0};
        float rot[12];
        creation::turn_rotate(base, rot, yaw_right, pitch_up);
        if (corrupt_rotate) rot[0] = std::nanf("");
        std::memcpy(mem + kBuild.rotate_offset, rot, sizeof(rot));
        std::memcpy(mem + kBuild.translate_offset, at, sizeof(at));
        const float frustum[6] = {-half_w, half_w, half_h, -half_h, near_p, 353840.0f};
        std::memcpy(mem + kBuild.frustum_offset, frustum, sizeof(frustum));
    }
    const float* rotate() const { return reinterpret_cast<const float*>(mem + kBuild.rotate_offset); }
};

struct MockGame {
    void* vtable[64]{};
    void* iat_slot = nullptr;
    FakeCamera world, fp_cam, worker_cam;
    std::unique_ptr<Shared> shared = std::make_unique<Shared>();

    std::atomic<int> update_calls{0}, rebuild_calls{0}, raw_calls{0};
    std::atomic<int> worker_update_calls{0};
    bool crash_in_rebuild = false;
    bool listens = true;
    bool show_world = true;
    bool scoped = false;  // (the hands put away: the world camera updated twice, not four times)
    double yaw_gain = 0.001979, pitch_gain = -0.001113;
    long pending_dx = 0, pending_dy = 0;
    long raw_return_dx = 0, raw_return_dy = 0;
    float last_rebuilt_rotate[12]{};
    float frame_rebuilt_rotates[4][12]{};
    int frame_rebuilt_count = 0;
    std::uint64_t frame = 0;

    static MockGame* current;

    static void mock_update(void* self, void*) {
        current->update_calls.fetch_add(1, std::memory_order_relaxed);
        if (self == current->worker_cam.mem) {
            current->worker_update_calls.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (self == current->world.mem) current->world.write_state();
        else if (self == current->fp_cam.mem) current->fp_cam.write_state();
    }
    static void mock_rebuild(void* self) {
        if (current->crash_in_rebuild) RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
        current->rebuild_calls.fetch_add(1, std::memory_order_relaxed);
        if (self == current->world.mem) {
            std::memcpy(current->last_rebuilt_rotate, current->world.rotate(), sizeof(current->last_rebuilt_rotate));
            if (current->frame_rebuilt_count < 4)
                std::memcpy(current->frame_rebuilt_rotates[current->frame_rebuilt_count++], current->world.rotate(), sizeof(float) * 12);
        }
    }
    static UINT WINAPI mock_raw(HRAWINPUT, UINT cmd, LPVOID data, PUINT size, UINT) {
        current->raw_calls.fetch_add(1, std::memory_order_relaxed);
        if (cmd != RID_INPUT || !data || !size || *size < sizeof(RAWINPUT)) return UINT(-1);
        auto* r = static_cast<RAWINPUT*>(data);
        std::memset(r, 0, sizeof(*r));
        r->header.dwType = RIM_TYPEMOUSE;
        r->data.mouse.lLastX = current->raw_return_dx;
        r->data.mouse.lLastY = current->raw_return_dy;
        return sizeof(RAWINPUT);
    }

    MockGame() {
        current = this;
        world.vtable = vtable;
        fp_cam.vtable = vtable;
        worker_cam.vtable = vtable;
        fp_cam.near_p = 1.0f;
        worker_cam.near_p = 1.0f;
        world.write_state();
        fp_cam.write_state();
        worker_cam.write_state();
        vtable[kBuild.slot_update_world_data] = reinterpret_cast<void*>(&mock_update);
        iat_slot = reinterpret_cast<void*>(&mock_raw);

        // Inject fake tables into creation_view (bypassing PE lookup on the test exe).
        cv::g_desc = &kBuild;
        cv::g_found = true;
        cv::g_find_error = nullptr;
        cv::g_vtable = vtable;
        cv::g_raw_slot = &iat_slot;
        cv::g_rebuild = &mock_rebuild;
        cv::g_update_in = false;
        cv::g_raw_in = false;
        cv::g_game_thread.store(0);
        cv::g_faulted.store(false);

        Shared& s = *shared;
        s.qpc_frequency = cv::qpc_frequency();
        s.settings.enabled = 1;
        s.settings.predict_camera = kCameraPredict;
        s.settings.predict_strength = 1.0f;
        s.settings.auto_prediction = 5;
        s.feed.ok = 1;
        s.feed.pitch_ok = 1;
        s.feed.horizon_ms = 30.0f;
        s.feed.ahead_ms = 30.0f;
        s.game_play = kPlayUnknown;
        input_feed::set_shared(&s);
        input_feed::set_allowed(true);
        input_feed::set_view_allowed(true);
    }
    ~MockGame() {
        cv::remove_view_turn();
        input_feed::set_shared(nullptr);
        current = nullptr;
    }

    // Simulates one Fallout 4 frame: applies previous frame's mouse counts, updates NiCamera 4x,
    // pumps GetRawInputData with (dx, dy) for the next frame, publishes mouse to PredictFeed::raw,
    // and presents via frame_points::kReShadePresent + input_feed::capture.
    CameraUpdate step(long dx, long dy, bool push_presenter_raw = true) {
        const std::int64_t freq = cv::qpc_frequency();
        const std::int64_t t = qpc_now();
        PredictFeed& f = shared->feed;
        f.published_qpc = t;
        if (push_presenter_raw && (dx || dy)) {
            for (int i = 0; i < 2; ++i) {
                f.raw[f.raw_count % PredictFeed::kRing] = {t - (1 - i) * freq / 500, int32_t(dx / 2), int32_t(dy / 2)};
                f.raw_count = f.raw_count + 1;
            }
            if (dx % 2 || dy % 2) {
                f.raw[f.raw_count % PredictFeed::kRing] = {t, int32_t(dx - (dx / 2) * 2), int32_t(dy - (dy / 2) * 2)};
                f.raw_count = f.raw_count + 1;
            }
        }

        // Engine applies previous frame's mouse counts to this frame's camera.
        if (listens) {
            world.yaw_right = creation::wrap_radians(world.yaw_right + double(pending_dx) * yaw_gain);
            world.pitch_up = std::clamp(world.pitch_up + double(pending_dy) * pitch_gain, -1.4, 1.4);
        }
        pending_dx = dx;
        pending_dy = dy;

        frame_rebuilt_count = 0;
        const auto call_update = [&](void* cam) {
            reinterpret_cast<cv::UpdateFn>(vtable[kBuild.slot_update_world_data])(cam, nullptr);
        };

        if (show_world) {
            call_update(world.mem);
            if (!scoped) call_update(fp_cam.mem);
        }
        // Pump GetRawInputData (observe-only check: returned RAWINPUT must match mock_raw verbatim).
        if (dx || dy) {
            raw_return_dx = dx;
            raw_return_dy = dy;
            RAWINPUT ri{};
            UINT sz = sizeof(ri);
            const UINT got = reinterpret_cast<cv::RawFn>(iat_slot)(nullptr, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER));
            EXPECT(got == sizeof(RAWINPUT) && ri.data.mouse.lLastX == dx && ri.data.mouse.lLastY == dy,
                   "GetRawInputData passed through unchanged");
        }
        if (show_world) {
            for (int i = 0; i < (scoped ? 1 : 3); ++i) call_update(world.mem);
        }

        // Present: host fires kReShadePresent, then producer calls input_feed::capture.
        ++frame;
        frame_points::at(frame_points::kReShadePresent, static_cast<std::uint32_t>(frame));
        return input_feed::capture(frame, *shared);
    }
};
MockGame* MockGame::current = nullptr;

// Third-party hook chaining check.
void* g_other_next = nullptr;
int g_other_depth = 0;
void other_tool_update(void* self, void* data) {
    if (++g_other_depth < 10) reinterpret_cast<cv::UpdateFn>(g_other_next)(self, data);
    --g_other_depth;
}

void test_unknown_exe_refused() {
    // Before injecting mock tables, running on this test executable (not Fallout 4) must fail closed.
    cv::g_found = false;
    cv::g_desc = nullptr;
    const char* err = cv::install_input_feed(kBuild);
    EXPECT(err != nullptr, "unknown exe refused by install_input_feed");
    EXPECT(frame_points::g_observer.load() == nullptr, "no frame_points observer left behind");
}

void arm_turned_state(MockGame& g, const float orig[12], const float turned[12], bool write_camera = true) {
    std::memcpy(cv::g_saved_rotate, orig, sizeof(float) * 12);
    std::memcpy(cv::g_turned_rotate, turned, sizeof(float) * 12);
    cv::g_turned_camera = g.world.mem;
    cv::g_turned = true;
    if (write_camera) std::memcpy(g.world.mem + kBuild.rotate_offset, turned, sizeof(float) * 12);
}

void test_hook_lifecycle() {
    MockGame g;
    auto hooked = [&] {
        return g.vtable[kBuild.slot_update_world_data] == reinterpret_cast<void*>(&cv::hook_update) &&
               g.iat_slot == reinterpret_cast<void*>(&cv::hook_raw) &&
               frame_points::g_observer.load() == &cv::on_point;
    };
    auto original = [&] {
        return g.vtable[kBuild.slot_update_world_data] == reinterpret_cast<void*>(&MockGame::mock_update) &&
               g.iat_slot == reinterpret_cast<void*>(&MockGame::mock_raw) &&
               frame_points::g_observer.load() == nullptr;
    };

    // Repeated install/remove cycles (ReShade reload).
    for (int round = 0; round < 3; ++round) {
        EXPECT(cv::install_view_turn(kBuild) == nullptr && hooked(), "round %d: hooked", round);
        cv::remove_view_turn();
        EXPECT(original(), "round %d: original restored", round);
    }

    // Mid-frame remove on game thread restores turned camera immediately.
    EXPECT(cv::install_view_turn(kBuild) == nullptr && hooked(), "hooked for mid-frame test");
    g.step(1, 0);  // latches g_game_thread from GetRawInputData
    float orig[12], turned[12];
    std::memcpy(orig, g.world.rotate(), sizeof(orig));
    creation::turn_rotate(orig, turned, 0.1, 0.0);
    arm_turned_state(g, orig, turned);
    cv::remove_view_turn();
    EXPECT(!cv::g_turned && original() && std::memcmp(g.world.rotate(), orig, sizeof(orig)) == 0,
           "mid-frame remove restores unturned camera and unhooks");

    // Cross-thread remove defers until game thread's Present, then restores and unhooks.
    EXPECT(cv::install_view_turn(kBuild) == nullptr && hooked(), "hooked for cross-thread test");
    g.step(1, 0);
    std::memcpy(orig, g.world.rotate(), sizeof(orig));
    creation::turn_rotate(orig, turned, 0.1, 0.0);
    arm_turned_state(g, orig, turned);
    std::thread([] { cv::remove_view_turn(); }).join();
    EXPECT(hooked() && !cv::g_turn_on.load() && !cv::g_feed_on.load(), "cross-thread remove waits for game thread");
    // A secondary Present thread (e.g. Fallout 4 loading screen) must NOT touch state or unhook.
    std::thread([] { frame_points::at(frame_points::kReShadePresent, 998); }).join();
    EXPECT(hooked() && cv::g_turned, "non-main Present thread ignored");
    frame_points::at(frame_points::kReShadePresent, 999);
    EXPECT(original() && !cv::g_turned && std::memcmp(g.world.rotate(), orig, sizeof(orig)) == 0,
           "game thread Present restores camera and unhooks");

    // Cross-thread remove cancelled by reload before Present.
    EXPECT(cv::install_view_turn(kBuild) == nullptr && hooked(), "re-hooked");
    g.step(1, 0);
    std::thread([] { cv::remove_view_turn(); }).join();
    EXPECT(cv::install_view_turn(kBuild) == nullptr, "reloaded before deferred leave");
    frame_points::at(frame_points::kReShadePresent, 1000);
    EXPECT(hooked() && cv::g_turn_on.load(), "stays hooked after reload");

    // Third-party hook chained after ours is preserved, never double-hooked.
    void*& entry = g.vtable[kBuild.slot_update_world_data];
    g_other_next = entry;
    entry = reinterpret_cast<void*>(&other_tool_update);
    cv::remove_view_turn();
    EXPECT(entry == reinterpret_cast<void*>(&other_tool_update), "third-party hook preserved on remove");
    EXPECT(cv::install_view_turn(kBuild) == nullptr && entry == reinterpret_cast<void*>(&other_tool_update),
           "re-installed under third-party hook without double-hooking");
    cv::remove_view_turn();
    g.update_calls.store(0);
    reinterpret_cast<cv::UpdateFn>(entry)(g.world.mem, nullptr);
    EXPECT(g.update_calls.load() == 1, "engine update called exactly once (%d)", g.update_calls.load());
    entry = reinterpret_cast<void*>(&MockGame::mock_update);
}

// Review point 1: two threads calling the hooked NiCamera::UpdateWorldData concurrently, plus removal during it.
void test_concurrent_threads_and_removal() {
    MockGame g;
    EXPECT(cv::install_view_turn(kBuild) == nullptr, "installed");
    const DWORD main_tid = GetCurrentThreadId();
    // Latch main thread via one real mouse frame.
    g.step(10, 2);
    EXPECT(cv::g_game_thread.load() == main_tid, "main thread latched from GetRawInputData");

    std::atomic<bool> stop{false};
    std::atomic<int> worker_iters{0};
    std::thread worker([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            // Read the vtable entry as the game does (switching between hook_update and mock_update during remove/reinstall).
            auto fn = reinterpret_cast<cv::UpdateFn>(
                reinterpret_cast<std::atomic<void*>*>(&g.vtable[kBuild.slot_update_world_data])->load(std::memory_order_acquire));
            fn(g.worker_cam.mem, nullptr);
            worker_iters.fetch_add(1, std::memory_order_relaxed);
        }
    });
    // Wait until the worker thread is actively running through the hooked vtable before stepping frames and unhooking.
    while (worker_iters.load(std::memory_order_relaxed) < 100) std::this_thread::yield();

    // Warm up and run turned frames while the second thread hammers the hooked UpdateWorldData.
    int turned = 0;
    for (int i = 0; i < 20; ++i) {
        const CameraUpdate u = g.step(20, 4);
        EXPECT(cv::g_game_thread.load() == main_tid, "g_game_thread never flips to worker thread");
        if (view_mode(u.active)) ++turned;
        // Mid-storm remove and reinstall while the second thread is actively inside/calling the hook.
        if (i == 10 || i == 15) {
            const int before = worker_iters.load(std::memory_order_relaxed);
            cv::remove_view_turn();
            EXPECT(g.vtable[kBuild.slot_update_world_data] == reinterpret_cast<void*>(&MockGame::mock_update),
                   "unhooked cleanly while worker thread runs");
            EXPECT(!cv::g_turned, "camera restored on remove");
            while (worker_iters.load(std::memory_order_relaxed) < before + 50) std::this_thread::yield();
            EXPECT(cv::install_view_turn(kBuild) == nullptr, "reinstalled cleanly while worker thread runs");
            const int after = worker_iters.load(std::memory_order_relaxed);
            while (worker_iters.load(std::memory_order_relaxed) < after + 50) std::this_thread::yield();
        }
    }
    cv::remove_view_turn();
    stop.store(true, std::memory_order_release);
    worker.join();
    EXPECT(turned >= 4, "predictive view worked cleanly alongside second thread (%d)", turned);
    EXPECT(worker_iters.load() > 100 && g.worker_update_calls.load() == worker_iters.load(),
           "every worker thread call passed straight through to original (%d / %d)",
           g.worker_update_calls.load(), worker_iters.load());
    EXPECT(g.vtable[kBuild.slot_update_world_data] == reinterpret_cast<void*>(&MockGame::mock_update),
           "original vtable restored after concurrent removal");
}

// Review point 2: restore_now must never write into freed/reused or engine-overwritten memory.
void test_lifetime_guards() {
    MockGame g;
    EXPECT(cv::install_view_turn(kBuild) == nullptr, "installed");
    g.step(1, 0);

    float orig[12], turned[12];
    std::memcpy(orig, g.world.rotate(), sizeof(orig));
    creation::turn_rotate(orig, turned, 0.12, 0.0);

    // Case A: object freed/reused (vtable pointer at +0 is no longer NiCamera's vtable).
    {
        void* other_vtable = &g.iat_slot;
        std::memcpy(g.world.mem, &other_vtable, sizeof(other_vtable));
        arm_turned_state(g, orig, turned);
        const int before = g.rebuild_calls.load();
        cv::guarded_restore(true);
        EXPECT(!cv::g_turned && g.rebuild_calls.load() == before, "changed vtable: rebuild not called");
        EXPECT(std::memcmp(g.world.rotate(), turned, sizeof(turned)) == 0, "changed vtable: memory not written");
        g.world.write_state();  // restore valid vtable
    }

    // Case B: NiCamera still valid, but engine already overwrote rotate with a fresh unturned matrix.
    {
        float fresh[12];
        creation::turn_rotate(orig, fresh, -0.25, 0.05);
        std::memcpy(g.world.mem + kBuild.rotate_offset, fresh, sizeof(fresh));
        arm_turned_state(g, orig, turned, false);
        const int before = g.rebuild_calls.load();
        cv::guarded_restore(true);
        EXPECT(!cv::g_turned && g.rebuild_calls.load() == before, "engine-overwritten rotate: rebuild not called");
        EXPECT(std::memcmp(g.world.rotate(), fresh, sizeof(fresh)) == 0, "engine-overwritten rotate: not clobbered");
    }

    // Case C: intact turned NiCamera (vtable matches and rotate matches g_turned_rotate) -> restored & rebuilt.
    {
        arm_turned_state(g, orig, turned);
        const int before = g.rebuild_calls.load();
        cv::guarded_restore(true);
        EXPECT(!cv::g_turned && g.rebuild_calls.load() == before + 1, "intact turned camera: rebuilt");
        EXPECT(std::memcmp(g.world.rotate(), orig, sizeof(orig)) == 0, "intact turned camera: original rotate restored");
    }
}

void test_timing_turn_and_restore() {
    MockGame g;
    EXPECT(cv::install_input_feed(kBuild) == nullptr && cv::install_view_turn(kBuild) == nullptr, "installed");

    // Frame 1..2: discover world camera & pair input_feed; still frames must NOT fabricate aim_qpc before first mouse read.
    CameraUpdate u = g.step(0, 0);
    EXPECT(u.aim_qpc == 0, "no aim_qpc before first mouse read");
    u = g.step(0, 0);
    EXPECT(u.aim_qpc == 0, "still no aim_qpc before first mouse read");

    // Warm up turning: ExactGain learns in 2 moving frames (with 1-frame mouse lag).
    int turned_frames = 0;
    for (int i = 0; i < 12; ++i) {
        const float fp_before[12] = {g.fp_cam.rotate()[0], g.fp_cam.rotate()[1], g.fp_cam.rotate()[2], g.fp_cam.rotate()[3],
                                     g.fp_cam.rotate()[4], g.fp_cam.rotate()[5], g.fp_cam.rotate()[6], g.fp_cam.rotate()[7],
                                     g.fp_cam.rotate()[8], g.fp_cam.rotate()[9], g.fp_cam.rotate()[10], g.fp_cam.rotate()[11]};
        u = g.step(20, 6);
        // After Present (step returned), world NiCamera MUST be restored to its exact unturned state!
        EXPECT(std::fabs(creation::wrap_radians(creation::yaw_right_of(g.world.rotate()) - g.world.yaw_right)) < 1e-5,
               "frame %d: world camera restored after Present", i);
        EXPECT(std::fabs(creation::pitch_of(g.world.rotate()) - g.world.pitch_up) < 1e-5,
               "frame %d: world camera pitch restored after Present", i);
        // First-person camera must NEVER be turned.
        EXPECT(std::memcmp(fp_before, g.fp_cam.rotate(), sizeof(fp_before)) == 0, "fp_cam untouched");

        if (view_mode(u.active)) {
            ++turned_frames;
            // All 4 updates during the frame got the same turned rotation!
            EXPECT(g.frame_rebuilt_count >= 4, "turned across all updates (%d)", g.frame_rebuilt_count);
            for (int k = 1; k < 4; ++k) {
                EXPECT(std::memcmp(g.frame_rebuilt_rotates[0], g.frame_rebuilt_rotates[k], sizeof(float) * 12) == 0,
                       "update %d matched update 0", k);
            }
        }
    }
    EXPECT(turned_frames >= 6, "predictive view active on turning frames (%d)", turned_frames);
    EXPECT(u.aim_qpc > 0, "exact aim_qpc published");
    EXPECT(std::fabs(u.turn_per_count[0] - float(g.yaw_gain)) < 1e-5f, "exact yaw gain %.6f", u.turn_per_count[0]);
    EXPECT(std::fabs(u.turn_per_count[1] - float(g.pitch_gain)) < 1e-5f, "exact pitch gain %.6f", u.turn_per_count[1]);
    EXPECT(g.shared->game_play == kPlayOn, "PlayCheck reports kPlayOn");

    // Still frame after mouse has moved: AimTime still produces monotonic aim_qpc.
    const std::int64_t prev_aim = u.aim_qpc;
    g.step(0, 0);
    const CameraUpdate u_still = g.step(0, 0);
    EXPECT(u_still.aim_qpc >= prev_aim && u_still.aim_qpc > 0, "AimTime keeps monotonic aim_qpc on still frames");

    // ADS / zoom gain shift (half sensitivity): ExactGain adapts within 2 moving frames.
    g.yaw_gain = 0.000922;
    g.pitch_gain = -0.000737;
    g.world.half_w = 1.02f;  // FOV change frame
    g.step(20, 10);
    g.step(20, 10);
    g.step(20, 10);
    const CameraUpdate u_ads = g.step(20, 10);
    EXPECT(std::fabs(u_ads.turn_per_count[0] - 0.000922f) < 1e-5f, "ADS yaw gain adapted (%.6f)", u_ads.turn_per_count[0]);
    EXPECT(std::fabs(u_ads.turn_per_count[1] - (-0.000737f)) < 1e-5f, "ADS pitch gain adapted (%.6f)", u_ads.turn_per_count[1]);

    // Sprinting: half the turn per count while the view widens over many frames - known before, so right at the first.
    for (int round = 0; round < 2; ++round) {
        for (const bool sprint : {true, false}) {
            g.yaw_gain = sprint ? 0.00099 : 0.001979;
            g.pitch_gain = -0.001113;
            for (int i = 0; i < 6; ++i) {
                g.world.half_w += sprint ? 0.03f : -0.03f;
                u = g.step(20, 10);
                if (round && i >= 1) EXPECT(std::fabs(u.turn_per_count[0] - float(g.yaw_gain)) < 1e-5f, "sprint %d, frame %d: gain %.6f", int(sprint), i, u.turn_per_count[0]);
            }
        }
    }

    // Pause menu / Pip-Boy (mouse moves, camera ignores it): PlayCheck reports kPlayNot and turning stops.
    g.listens = false;
    bool saw_not_play = false;
    for (int i = 0; i < 20; ++i) {
        Sleep(12);
        const CameraUpdate um = g.step(10, 0);
        if (g.shared->game_play == kPlayNot) {
            saw_not_play = true;
            EXPECT(!view_mode(um.active), "no view turn while in menu");
        }
    }
    EXPECT(saw_not_play, "PlayCheck detected menu (kPlayNot)");

    // Loading screen (no world camera): resets game_play to kPlayUnknown, turns nothing.
    g.show_world = false;
    g.step(0, 0);
    g.step(0, 0);
    EXPECT(g.shared->game_play == kPlayUnknown, "no world camera resets play state to kPlayUnknown");
}

void test_level3_read_only_and_failures() {
    // View turn not installed, or installed with the predictive view off (kCameraOff): Level 3 still supplies timing/gain/play.
    for (const bool installed : {false, true}) {
        MockGame g;
        EXPECT(cv::install_input_feed(kBuild) == nullptr, "Level 3 installed");
        if (installed) {
            EXPECT(cv::install_view_turn(kBuild) == nullptr, "Level 4 installed");
            g.shared->settings.predict_camera = kCameraOff;
        }
        CameraUpdate u{};
        for (int i = 0; i < 8; ++i) u = g.step(20, 6);
        EXPECT(g.rebuild_calls.load() == 0 && !view_mode(u.active), "no NiCamera writes when view turn is off (%d)", int(installed));
        EXPECT(u.aim_qpc > 0 && std::fabs(u.turn_per_count[0] - float(g.yaw_gain)) < 1e-5f && g.shared->game_play == kPlayOn,
               "Level 3 still supplies exact aim_qpc, turn_per_count and play state");
    }

    // Corrupted NiCamera matrix: adapter steps aside cleanly without turning or crashing.
    {
        MockGame g;
        EXPECT(cv::install_view_turn(kBuild) == nullptr, "installed");
        for (int i = 0; i < 6; ++i) g.step(20, 6);
        g.world.corrupt_rotate = true;
        const int before = g.rebuild_calls.load();
        const CameraUpdate u = g.step(20, 6);
        EXPECT(!view_mode(u.active) && g.rebuild_calls.load() == before, "corrupted camera rejected without rebuild");
    }

    // SEH fault inside rebuild: caught, camera rolled back, view hooks disabled for rest of run.
    {
        MockGame g;
        EXPECT(cv::install_view_turn(kBuild) == nullptr, "installed");
        for (int i = 0; i < 6; ++i) g.step(20, 6);
        g.crash_in_rebuild = true;
        const CameraUpdate u = g.step(20, 6);
        EXPECT(cv::g_faulted.load() && !cv::g_turn_on.load() && !cv::g_feed_on.load(), "SEH fault disables view hooks");
        EXPECT(input_feed::stats().view_status == kViewFault, "view_status set to kViewFault");
        EXPECT(g.shared->game_play == kPlayUnknown, "game_play reset to kPlayUnknown on fault");
        EXPECT(!view_mode(u.active), "faulted frame not reported active");
        // Subsequent frames run unhindered without crashing.
        g.crash_in_rebuild = false;
        const int before = g.rebuild_calls.load();
        g.step(20, 6);
        EXPECT(g.rebuild_calls.load() == before, "stays disabled after fault");
    }
}

// kCapDirectCamera: each present has the camera its picture was rendered from, turned or not; none without a world, a cut on a jump.
void test_direct_camera() {
    namespace dc = fw::direct_camera;
    MockGame g;
    EXPECT(cv::install_view_turn(kBuild) == nullptr && cv::install_camera(kBuild) == nullptr, "installed");
    dc::set_allowed(true);
    MatrixCandidate block[kMatrixCandidates];
    const auto take = [&](dc::Frame& f) {
        const std::uint32_t n = dc::take(block, kMatrixCandidates, nullptr, false, nullptr, nullptr);
        return n == dc::kEntries && dc::decode(block, n, f);
    };
    dc::Frame f;
    int turned = 0;
    g.scoped = true;
    for (int i = 0; i < 5; ++i) { g.step(20, 6); EXPECT(!take(f), "two updates a frame: not enough to find it by"); }
    g.scoped = false;
    for (int i = 0; i < 20; ++i) {
        const CameraUpdate u = g.step(20, 6);
        const bool sent = take(f);
        if (i < 2) continue;
        EXPECT(sent, "frame %d: sent", i);
        dc::Motion m;
        if (i > 2) EXPECT(dc::motion(f, m) == dc::kOk, "frame %d: followed (%s)", i, dc::reason_text(dc::motion(f, m)));
        turned += (f.flags & dc::kTurned) != 0;
        EXPECT(((f.flags & dc::kTurned) != 0) == view_mode(u.active), "frame %d: turned as told", i);
        const double yaw = std::atan2(f.game_view.m[4 * 1 + 2], f.game_view.m[2]);
        EXPECT(std::fabs(creation::wrap_radians(yaw - g.world.yaw_right)) < 1e-4, "frame %d: the game's own heading (%.4f, %.4f)", i, yaw, g.world.yaw_right);
    }
    EXPECT(turned > 5, "turned frames among them (%d)", turned);
    // (E101: into a scope - the hands put away, two updates a frame, the mouse a tenth as strong - and out again)
    for (const bool scoped : {true, false}) {
        g.scoped = scoped;
        g.world.half_w *= scoped ? 1.0f / 6.0f : 6.0f;
        g.yaw_gain *= scoped ? 0.1 : 10.0;
        g.pitch_gain *= scoped ? 0.1 : 10.0;
        turned = 0;
        for (int i = 0; i < 20; ++i) {
            const CameraUpdate u = g.step(20, 6);
            EXPECT(take(f) && !(f.flags & dc::kCut) && (f.flags & dc::kHasPrevious), "scope %d, frame %d: sent, no cut", scoped, i);
            EXPECT(std::fabs(creation::wrap_radians(std::atan2(f.game_view.m[4 * 1 + 2], f.game_view.m[2]) - g.world.yaw_right)) < 1e-4, "scope %d, frame %d: the game's own heading", scoped, i);
            EXPECT(g.shared->game_play == kPlayOn, "scope %d, frame %d: in play", scoped, i);
            turned += view_mode(u.active);
        }
        EXPECT(turned > 15, "scope %d: the view turned (%d of 20)", scoped, turned);
    }
    EXPECT(!take(f), "a present with no new frame: none");
    g.world.at[0] += 4000;
    g.step(0, 0);
    EXPECT(take(f) && (f.flags & dc::kCut), "a door: a cut");
    g.show_world = false;
    g.step(0, 0);
    EXPECT(!take(f), "no world: none");
    g.show_world = true;
    g.step(0, 0);
    EXPECT(take(f) && !(f.flags & dc::kHasPrevious), "back: from the start");
    cv::remove_view_turn();
    g.step(0, 0);
    EXPECT(!take(f), "removed: none");
    dc::set_allowed(false);
}

// E099: the hands' camera constants as recorded in the game, turned: they get the game's own view back, whole; the scenery's are left alone.
void test_hands_constants() {
    namespace fc = fallout4_constants;
    const creation::CameraConstants& k = kBuild.constants;
    creation::ViewPair pairs[3];
    std::memcpy(&pairs[1], fc::kBefore, sizeof(pairs[1]));
    std::memcpy(&pairs[2], fc::kNow, sizeof(pairs[2]));
    pairs[0] = pairs[1];
    for (float& v : pairs[0].shown) v = -v;  // (a frame of long before)
    constexpr int kFloats = 188;
    EXPECT(k.bytes == sizeof(fc::kHands) && k.bytes == sizeof(fc::kWorld), "the size recorded");
    float c[kFloats];
    const auto near_axis = [&](int row, const float* axis) { return creation::axis_error(c + row * 4, axis); };
    // (clip = projection * view, and the inverses undo them: before and after)
    const auto whole = [&](const char* when) {
        double worst = 0;
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j) {
                double pv = 0, vi = 0, ci = 0;
                for (int m = 0; m < 4; ++m) {
                    pv += double(c[(k.projection + i) * 4 + m]) * c[(k.view + m) * 4 + j];
                    vi += double(c[(k.view + i) * 4 + m]) * c[(k.inverse_view + m) * 4 + j];
                    ci += double(c[(k.view_projection + i) * 4 + m]) * c[(k.inverse_view_projection + m) * 4 + j];
                }
                worst = std::max({worst, std::fabs(pv - c[(k.view_projection + i) * 4 + j]), std::fabs(vi - (i == j)), std::fabs(ci - (i == j))});
            }
        EXPECT(worst < 1e-3, "%s: the matrices belong together (%.6f)", when, worst);
    };
    std::memcpy(c, fc::kHands, sizeof(c));
    whole("recorded");
    EXPECT(near_axis(k.view + 2, pairs[2].shown) < 1e-4 && near_axis(k.view + 2, pairs[2].game) > 0.02, "recorded: drawn through the turned view");
    EXPECT(creation::turn_back_hands(c, k, pairs, 3, kBuild.world_near_min), "taken out");
    whole("after");
    for (int a = 0; a < 3; ++a) EXPECT(near_axis(k.view + a, pairs[2].game + (2 - a) * 4) < 1e-4, "axis %d is the game's", a);
    EXPECT(near_axis(k.unjittered + 3, pairs[2].game) < 1e-4 && near_axis(k.previous + 3, pairs[1].game) < 1e-4, "this frame's and the last one's for the motion");
    for (int i = 0; i < kFloats; ++i) {
        const int r = i / 4;
        const bool ours = r < 3 || (r >= 8 && r < 19) || (r >= 31 && r < 35) || (r >= 37 && r < 41);
        EXPECT(ours || c[i] == fc::kHands[i], "value %d is none of ours", i);
    }
    EXPECT(!creation::turn_back_hands(c, k, pairs, 3, kBuild.world_near_min), "not twice");
    std::memcpy(c, fc::kWorld, sizeof(c));
    EXPECT(!creation::turn_back_hands(c, k, pairs, 3, kBuild.world_near_min) && !std::memcmp(c, fc::kWorld, sizeof(c)), "the scenery's: as the game wrote them");
    std::memcpy(c, fc::kHands, sizeof(c));
    EXPECT(!creation::turn_back_hands(c, k, pairs, 2, kBuild.world_near_min) && !std::memcmp(c, fc::kHands, sizeof(c)), "a frame not known: as they were");
    pairs[2].shown[0] = std::nanf("");
    EXPECT(!creation::turn_back_hands(c, k, pairs, 3, kBuild.world_near_min) && !std::memcmp(c, fc::kHands, sizeof(c)), "not finite: as they were");
}

// ...and live: what the hooks note of each frame is what its constants are put right by, only while the view turns.
void test_hands_constants_live() {
    MockGame g;
    EXPECT(cv::install_view_turn(kBuild) == nullptr, "installed");
    const creation::CameraConstants& k = kBuild.constants;
    EXPECT(!cv::constants_wanted(), "not looked at while nothing turns");
    float before[12]{};
    bool have = false;
    int turned = 0;
    for (int i = 0; i < 40; ++i) {
        const long dx = i % 7 ? 20 + i % 5 * 6 : 0;
        g.step(dx, 6);
        // (the frame drawn: at its present the camera is the game's again, the picture's was the last one rebuilt before)
        const float* shown = g.frame_rebuilt_count > 1 ? g.frame_rebuilt_rotates[0] : g.world.rotate();
        float c[188]{};
        const auto axes = [&](int row, const float* r) { for (int a = 0; a < 3; ++a) std::memcpy(c + (row + a) * 4, r + (2 - a) * 4, 12); std::memcpy(c + (row + 3) * 4, r, 12); };
        axes(k.view_projection, shown); axes(k.unjittered, shown); axes(k.previous, have ? before : shown);
        for (int a = 0; a < 3; ++a) for (int j = 0; j < 3; ++j) c[(k.view + a) * 4 + j] = c[(k.inverse_view + j) * 4 + a] = shown[(2 - a) * 4 + j];
        c[(k.projection + 2) * 4 + 2] = 1; c[(k.projection + 2) * 4 + 3] = -1;
        const bool is_turned = std::memcmp(shown, g.world.rotate(), 48) != 0;
        if (is_turned && have && i > 3) {
            ++turned;
            EXPECT(cv::constants_wanted() && cv::constants_written(c), "frame %d: put right", i);
            EXPECT(creation::axis_error(c + (k.view + 2) * 4, g.world.rotate()) < 1e-4, "frame %d: the game's own view", i);
        }
        std::memcpy(before, shown, sizeof(before));
        have = true;
    }
    EXPECT(turned > 5, "turned frames among them (%d)", turned);
    g.shared->settings.predict_camera = kCameraOff;
    for (int i = 0; i < 6; ++i) g.step(20, 0);
    EXPECT(!cv::constants_wanted(), "the predictive view off: left alone again");
    cv::remove_view_turn();
    EXPECT(!cv::constants_wanted(), "removed");
}

int replay_probe_csv(const char* path) {
    std::ifstream in(path);
    if (!in) {
        std::printf("FAIL could not open %s\n", path);
        return 1;
    }
    std::string line;
    std::getline(in, line);  // header
    toolkit::ExactGain gx, gy;
    toolkit::PlayCheck play;
    toolkit::AimTime aim_time;
    std::int64_t prev_present = 0, last_present = 0;
    long prev_dx = 0, prev_dy = 0;
    std::int64_t prev_rl = 0;
    bool have = false, seen_read = false;
    double prev_yaw = 0, prev_pitch = 0, prev_fov = 0;
    int moving_x = 0, known_x = 0, moving_y = 0, known_y = 0, play_ok = 0, play_total = 0;
    std::vector<double> err_x;
    while (std::getline(in, line)) {
        std::vector<std::string> cols;
        std::stringstream ss(line);
        std::string tok;
        while (std::getline(ss, tok, ',')) cols.push_back(tok);
        if (cols.size() < 21) continue;
        const std::int64_t qpc = std::stoll(cols[0]);
        const double fms = std::stod(cols[1]);
        const std::int64_t start = last_present ? last_present : qpc - std::int64_t(fms * 10000.0);
        const int rc = std::stoi(cols[8]);
        const long dx = std::stol(cols[10]), dy = std::stol(cols[11]);
        const double rl_ms = std::stod(cols[13]);
        const int follows = std::stoi(cols[17]);
        float rot[9]{};
        {
            std::stringstream rs(cols[19]);
            for (float& v : rot) rs >> v;
        }
        double fov = 0;
        bool has_world = false;
        int best_calls = 0;
        for (std::size_t i = 20; i < cols.size(); ++i) {
            std::stringstream cs(cols[i]);
            std::string ptr;
            int tid = 0, calls = 0, under = 0;
            double cfirst = 0, clast = 0, cfov = 0, cnear = 0;
            cs >> ptr >> tid >> calls >> cfirst >> clast >> under >> cfov >> cnear;
            if (cnear >= 5.0 && calls >= 3 && calls > best_calls) {
                best_calls = calls;
                fov = cfov;
                has_world = true;
            }
        }
        if (has_world) {
            const float r12[12] = {rot[0], rot[1], rot[2], 0, rot[3], rot[4], rot[5], 0, rot[6], rot[7], rot[8], 0};
            const double yaw = creation::yaw_right_of(r12);
            const double pitch = creation::pitch_of(r12);
            if (have && std::fabs(fov - prev_fov) < 0.05 && std::fabs(prev_pitch) < 1.3 && std::fabs(pitch) < 1.3) {
                const double dyaw = creation::wrap_radians(yaw - prev_yaw);
                const double dpitch = pitch - prev_pitch;
                gx.add(prev_dx, dyaw);
                gy.add(prev_dy, dpitch);
                if (follows == 1 && std::labs(prev_dx) >= 2) {
                    ++moving_x;
                    if (gx.gain() != 0.0) {
                        ++known_x;
                        err_x.push_back(std::fabs(dyaw - prev_dx * gx.gain()) * 1000.0);
                    }
                }
                if (follows == 1 && std::labs(prev_dy) >= 2) {
                    ++moving_y;
                    if (gy.gain() != 0.0) ++known_y;
                }
            }
            const bool in_play = play.add(toolkit::PlayCheck::Body::kUnknown, yaw / toolkit::kDegree, prev_dx, qpc, 10000000);
            if (follows == 1) { ++play_total; play_ok += in_play ? 1 : 0; }
            if (prev_present && last_present > prev_present) {
                if (prev_rl > prev_present && prev_rl <= last_present) seen_read = true;
                if (seen_read) (void)aim_time.of(last_present, prev_present, prev_rl);
            }
            have = true;
            prev_yaw = yaw; prev_pitch = pitch; prev_fov = fov;
        }
        prev_present = last_present;
        last_present = qpc;
        prev_dx = dx; prev_dy = dy;
        prev_rl = rc > 0 ? start + std::int64_t(rl_ms * 10000.0) : 0;
    }
    std::sort(err_x.begin(), err_x.end());
    const double p50 = err_x.empty() ? 0 : err_x[err_x.size() / 2];
    const double p95 = err_x.empty() ? 0 : err_x[err_x.size() * 95 / 100];
    std::printf("camera_probe.csv replay: yaw known %d/%d (%.1f%%, err p50=%.4f p95=%.4f mrad), pitch known %d/%d (%.1f%%), play recall %d/%d\n",
                known_x, moving_x, 100.0 * known_x / std::max(1, moving_x), p50, p95,
                known_y, moving_y, 100.0 * known_y / std::max(1, moving_y), play_ok, play_total);
    EXPECT(known_x * 100 >= moving_x * 95 && p95 < 0.05, "ExactGain holds on recorded Fallout 4 session");
    EXPECT(play_ok == play_total && play_total > 1000, "PlayCheck 100%% recall on play frames");
    return failures ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    test_unknown_exe_refused();
    test_hook_lifecycle();
    test_concurrent_threads_and_removal();
    test_lifetime_guards();
    test_timing_turn_and_restore();
    test_level3_read_only_and_failures();
    test_direct_camera();
    test_hands_constants();
    test_hands_constants_live();
    if (argc > 1) failures += replay_probe_csv(argv[1]);
    if (!failures) std::printf("creation_view_tests: all passed\n");
    return failures ? 1 : 0;
}
