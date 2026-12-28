// Which frame is taken in next (presenter/app/frame_slots.hpp): after a pause, and when the game's frame numbers start over.
#include "presenter/app/frame_slots.hpp"
#include <cstdio>

static int failures = 0;
#define EXPECT(cond, msg) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } } while (0)

using namespace fw;

namespace {
double seconds(std::int64_t ticks) { return double(ticks) / 1000.0; }

// The shared slots, and what LoopState keeps of the last frame taken in. Times in ms; a frame's fence value is its place in the order published.
struct Game {
    SlotMeta slots[kSlots]{};
    std::uint64_t fence = 0, done = 0, frame = 0;
    double came = 0;

    void publish(int slot, std::uint64_t id, std::int64_t constants, std::int64_t sim_start = 0, bool complete = true) {
        auto& m = slots[slot];
        m.frame_id = id; m.qpc_constants = constants; m.qpc_sim_start = sim_start;
        m.camera.valid = 1;
        m.fence_value = ++fence;
        m.state = kReady;
        if (complete) done = fence;
    }
    presenter::FrameSlots view() { return {slots, done, seconds}; }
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
    Game g;
    g.publish(0, 10, 1000); g.publish(1, 11, 1010); g.publish(2, 12, 1020, 0, false);
    EXPECT(g.newest() == 1, "the newest whose copies are complete");
    g.take(1);
    EXPECT(g.newest() == -1 && g.frame == 11, "the one skipped is not a new count");
    g.done = g.fence;
    EXPECT(g.newest() == 2, "the next, once complete");
}

void test_pause() {
    Game g;
    g.publish(0, 90, 1000); g.take(0);
    for (int i = 0; i < kSlots; ++i) g.publish(i, 97 + i, 2000 + i * 10);
    g.pause(100, 2035);
    EXPECT(g.newest() == -1 && g.frame == 100, "nothing from before the pause's end is taken, the frame before the latest neither");
    EXPECT(g.in_state(kFree) == kSlots, "the unread frames are given back");
    g.publish(0, 101, 2040);
    EXPECT(g.newest() == 0 && g.frame == 100, "the first frame after it is, and not as a new count");
}

void test_pause_ends_before_the_copies() {
    Game g;
    g.publish(0, 90, 1000); g.take(0);
    g.publish(0, 99, 2000, 0, false); g.publish(1, 100, 2010, 1995, false);
    g.slots[2].state = kReading; g.slots[3].state = kWriting;
    g.pause(100, 2015);
    EXPECT(g.in_state(kReady) == 2 && g.slots[2].state == kReading && g.slots[3].state == kWriting, "only complete, unread frames are given back");
    g.done = g.fence;
    EXPECT(g.newest() == -1 && g.frame == 100, "complete after the pause, they are still from before it");
}

void test_new_count() {
    Game g;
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
    Game g;
    g.publish(0, 4990, 1000); g.take(0);
    for (int i = 0; i < kSlots; ++i) g.publish(i, 4997 + i, 2000 + i * 10);
    g.pause(5000, 2040);
    EXPECT(g.in_state(kFree) == kSlots, "a new count finds slots");
    // (the pause goes on)
    Game longer = g;
    longer.publish(0, 1, 2100); longer.publish(1, 2, 2110);
    longer.pause(2, 2120);
    longer.publish(0, 3, 2130);
    EXPECT(longer.newest() == 0 && longer.frame == 2, "followed in the pause");
    // (the pause ends just then)
    g.publish(0, 1, 2050);
    EXPECT(g.newest() == 0 && g.frame == 0, "followed after the pause");
}
}  // namespace

int main() {
    test_play();
    test_pause();
    test_pause_ends_before_the_copies();
    test_new_count();
    test_new_count_in_a_pause();
    if (!failures) std::printf("frame slots tests passed\n");
    return failures ? 1 : 0;
}
