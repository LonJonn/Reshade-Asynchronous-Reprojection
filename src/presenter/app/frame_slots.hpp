#pragma once
// Which published frame is taken in next, and what a pause does with those nobody took. No Direct3D: the tests run it as it is.
#include "shared/protocol.hpp"

namespace fw::presenter {

struct FrameSlots {
    SlotMeta (&slots)[kSlots];
    std::uint64_t game_done;           // the game's fence: copies up to here are complete
    double (*seconds)(std::int64_t);   // ticks to seconds

    // Newest frame whose GPU work is already complete (-1: none). frame: the last one taken in, came: when it came.
    // Frame numbers that come from the game (Streamline, FSR) can start over, e.g. when it returns to
    // its main menu and recreates the upscaler: a frame rendered after the current one but numbered
    // lower. Follow the game's new count (otherwise the view stays frozen until something resets it): frame is 0 then.
    int newest(std::uint64_t& frame, double came) {
        int found = -1;
        for (int i = 0; i < kSlots; ++i)
            if (complete(i) && slots[i].camera.valid && slots[i].frame_id > frame && newer(i, found)) found = i;
        if (found >= 0 || !frame) return found;
        for (int i = 0; i < kSlots; ++i)
            if (complete(i) && slots[i].camera.valid && slots[i].frame_id < frame && stamp(i) > came && newer(i, found)) found = i;
        if (found >= 0) {
            give_back(came);  // (left over from the old count: numbered higher, they would pass for newer than the new count's)
            frame = 0;
        }
        return found;
    }

    // Paused: every frame up to now is passed over, for good. They must not be taken for a new count when the pause ends (the frame before
    // the latest is numbered lower and came after the last one taken in), and they are given back: the add-on writes over an
    // unread frame only with a higher number, so a count that starts over in the pause would find no slot at all.
    void pass_over(std::uint64_t latest, double now, std::uint64_t& frame, double& came) {
        frame = latest;
        came = now;  // (also for a frame whose copies are not complete yet: it stays in its slot)
        give_back(now);
    }

private:
    bool complete(int i) const { return slots[i].state == kReady && slots[i].fence_value <= game_done; }
    bool newer(int i, int than) const { return than < 0 || slots[i].frame_id > slots[than].frame_id; }
    double stamp(int i) const { return seconds(slots[i].qpc_sim_start ? slots[i].qpc_sim_start : slots[i].qpc_constants); }
    void give_back(double until) {
        for (int i = 0; i < kSlots; ++i)
            if (complete(i) && stamp(i) <= until) InterlockedCompareExchange(&slots[i].state, kFree, kReady);
    }
};

}  // namespace fw::presenter
