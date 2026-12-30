// Which frame is taken in next (presenter/app/frame_slots.hpp): from the start, after a pause, when the game's frame numbers start over and
// when its device is made anew.
#include "presenter/app/frame_slots.hpp"
#include <cstdio>
#include <memory>

static int failures = 0;
#define EXPECT(cond, msg) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } } while (0)

using namespace fw;

namespace {
double seconds(std::int64_t ticks) { return double(ticks) / 1000.0; }

// The shared slots, and what LoopState keeps of the last frame taken in. Times in ms; a frame's fence value is its place in the order published.
struct Game {
    SlotMeta slots[kSlots]{};
    std::uint64_t fence = 0, done = 0, frame = 0, paused_through = 0;
    double came = 0;

    void publish(int slot, std::uint64_t id, std::int64_t constants, std::int64_t sim_start = 0, bool complete = true) {
        auto& m = slots[slot];
        m.frame_id = id; m.qpc_constants = constants; m.qpc_sim_start = sim_start;
        m.camera.valid = 1;
        m.fence_value = ++fence;
        m.state = kReady;
        if (complete) done = fence;
    }
    presenter::FrameSlots view() { return {slots, done, seconds, paused_through}; }
    int newest() { return view().newest(frame, came); }
    void pause(std::uint64_t latest, std::int64_t now) { view().pass_over(latest, seconds(now), frame, came); }
    // (take_in_start and take_in_finish; the slot is given back once converted)
    void take(int slot) {
        auto& m = slots[slot];
        frame = m.frame_id;
        came = seconds(m.qpc_sim_start ? m.qpc_sim_start : m.qpc_constants);
        m.state = kFree;
    }
    int in_state(LONG state) const { int n = 0; for (const auto& m : slots) n += m.state == state; return n; }
};

void test_play() {
    auto storage = std::make_unique<Game>();
    Game& g = *storage;
    g.publish(0, 10, 1000); g.publish(1, 11, 1010); g.publish(2, 12, 1020, 0, false);
    EXPECT(g.newest() == 1, "the newest whose copies are complete");
    g.take(1);
    EXPECT(g.newest() == -1 && g.frame == 11, "the one skipped is not a new count");
    g.done = g.fence;
    EXPECT(g.newest() == 2, "the next, once complete");
}

void test_pause() {
    auto storage = std::make_unique<Game>();
    Game& g = *storage;
    g.publish(0, 90, 1000); g.take(0);
    for (int i = 0; i < kSlots; ++i) g.publish(i, 97 + i, 2000 + i * 10);
    g.pause(100, 2035);
    EXPECT(g.newest() == -1 && g.frame == 100, "nothing from before the pause's end is taken, the frame before the latest neither");
    EXPECT(g.in_state(kFree) == kSlots, "the unread frames are given back");
    g.publish(0, 101, 2040);
    EXPECT(g.newest() == 0 && g.frame == 100, "the first frame after it is, and not as a new count");
}

void test_pause_ends_before_the_copies() {
    auto storage = std::make_unique<Game>();
    Game& g = *storage;
    g.publish(0, 90, 1000); g.take(0);
    g.publish(0, 99, 2000, 0, false); g.publish(1, 100, 2010, 1995, false);
    g.slots[2].state = kReading; g.slots[3].state = kWriting;
    g.pause(100, 2015);
    EXPECT(g.in_state(kReady) == 2 && g.slots[2].state == kReading && g.slots[3].state == kWriting, "only complete, unread frames are given back");
    g.done = g.fence;
    EXPECT(g.newest() == -1 && g.frame == 100, "complete after the pause, they are still from before it");
    EXPECT(g.in_state(kFree) == 2, "copies that finished late leave room for a counter restart");
}

void test_restart_with_copies_in_flight() {
    auto storage = std::make_unique<Game>();
    Game& g = *storage;
    g.publish(0, 5000, 2000, 0, false);
    g.publish(1, 1, 2010, 0, false);
    g.pause(1, 2015);
    g.done = g.fence;
    EXPECT(g.newest() == -1, "the old high number must not win after a restart during the pause");
    g.publish(2, 2, 2020);
    EXPECT(g.newest() == 2, "the first fresh frame wins over both late copies");
}

void test_new_count() {
    auto storage = std::make_unique<Game>();
    Game& g = *storage;
    g.publish(0, 4999, 1000); g.publish(1, 5000, 1010); g.take(1);
    g.publish(1, 1, 1500);
    EXPECT(g.newest() == 1 && g.frame == 0, "a lower number that came later is a new count");
    EXPECT(g.newest() == 1, "...found again if it was not taken in at once, not the old count's");
    g.take(1);
    EXPECT(g.newest() == -1, "the old count's unread frame is not newer than the new count's");
    g.publish(1, 2, 1510);
    EXPECT(g.newest() == 1, "the new count goes on");
}

void test_new_count_in_a_pause() {
    auto storage = std::make_unique<Game>();
    Game& g = *storage;
    g.publish(0, 4990, 1000); g.take(0);
    for (int i = 0; i < kSlots; ++i) g.publish(i, 4997 + i, 2000 + i * 10);
    g.pause(5000, 2040);
    EXPECT(g.in_state(kFree) == kSlots, "a new count finds slots");
    // (the pause goes on)
    auto copy = std::make_unique<Game>(g);
    Game& longer = *copy;
    longer.publish(0, 1, 2100); longer.publish(1, 2, 2110);
    longer.pause(2, 2120);
    longer.publish(0, 3, 2130);
    EXPECT(longer.newest() == 0 && longer.frame == 2, "followed in the pause");
    // (the pause ends just then)
    g.publish(0, 1, 2050);
    EXPECT(g.newest() == 0 && g.frame == 0, "followed after the pause");
}

void test_presenter_starts_in_mid_game() {
    auto storage = std::make_unique<Game>();
    Game& g = *storage;
    EXPECT(g.newest() == -1, "no frame yet");
    // (the game has been running for long: every slot full, the last copy still on the GPU)
    g.publish(2, 70001, 900000); g.publish(3, 70002, 900010); g.publish(0, 70003, 900020); g.publish(1, 70004, 900030, 0, false);
    EXPECT(g.newest() == 0 && g.frame == 0, "the newest whose copies are complete");
    g.take(0);
    EXPECT(g.newest() == -1 && g.frame == 70003, "never back to the ones before it");
    g.done = g.fence;
    EXPECT(g.newest() == 1, "then the next");
}

// (Producer::attach on another device: slots free, a new fence that counts from 1. LoopState then starts from frame 0, with no pause kept)
void test_device_made_anew() {
    auto storage = std::make_unique<Game>();
    Game& g = *storage;
    for (int i = 0; i < kSlots; ++i) g.publish(i, 8000 + i, 5000 + i * 10, 0, false);
    g.pause(8003, 5040);
    EXPECT(g.paused_through == 4 && g.newest() == -1, "the old device's copies never finished");
    for (auto& m : g.slots) { m.state = kFree; m.frame_id = 0; }
    g.fence = g.done = 0;
    g.frame = g.paused_through = 0;  // (came stays: a time, not a count)
    EXPECT(g.newest() == -1, "nothing of the old device's");
    g.publish(0, 1, 6000);
    EXPECT(g.newest() == 0, "the first frame of the new device, whatever its number and its fence");
    g.take(0);
    g.publish(1, 2, 6010);
    EXPECT(g.newest() == 1 && g.frame == 1, "and on");
}
}  // namespace

int main() {
    test_presenter_starts_in_mid_game();
    test_device_made_anew();
    test_play();
    test_pause();
    test_pause_ends_before_the_copies();
    test_restart_with_copies_in_flight();
    test_new_count();
    test_new_count_in_a_pause();
    if (!failures) std::printf("frame slots tests passed\n");
    return failures ? 1 : 0;
}
