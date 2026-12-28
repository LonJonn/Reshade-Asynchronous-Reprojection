#pragma once
// Which published frame is taken in next, and what a pause does with those nobody took. No Direct3D: the tests run it as it is.
#include "shared/protocol.hpp"

namespace fw::presenter {

struct FrameSlots {
    SlotMeta (&slots)[kSlots];
    std::uint64_t game_done;           // the game's fence: copies up to here are complete
    double (*seconds)(std::int64_t);   // ticks to seconds
    std::uint64_t& paused_through;     // last copy published during a pause, even if still on the GPU

    // Newest frame whose GPU work is already complete (-1: none). frame: the last one taken in, came: when it came.
    // Frame numbers that come from the game (Streamline, FSR) can start over, e.g. when it returns to
    // its main menu and recreates the upscaler: a frame rendered after the current one but numbered
    // lower. Follow the game's new count (otherwise the view stays frozen until something resets it): frame is 0 then.
    int newest(std::uint64_t& frame, double came) {
        if (paused_through) discard_paused();
        int found = -1;
        for (int i = 0; i < kSlots; ++i)
            if (complete(i) && slots[i].camera.valid && slots[i].frame_id > frame && newer(i, found)) found = i;
        if (found >= 0 || !frame) return found;
        for (int i = 0; i < kSlots; ++i)
            if (complete(i) && slots[i].camera.valid && slots[i].frame_id < frame && stamp(i) > came && newer(i, found)) found = i;
        if (found >= 0) {
            // Leftovers from the old count would pass for newer frames once the counter restarts.
            for (int i = 0; i < kSlots; ++i) {
                if (slots[i].state != kReady) continue;
                const auto fence = slots[i].fence_value;
                if (fence <= game_done && stamp(i) <= came) give_back(i, fence);
            }
            frame = 0;
        }
        return found;
    }

    // Paused: every frame up to now is passed over, for good. They must not be taken for a new count when the pause ends (the frame before
    // the latest is numbered lower and came after the last one taken in), and they are given back: the add-on writes over an
    // unread frame only with a higher number, so a count that starts over in the pause would find no slot at all.
    void pass_over(std::uint64_t latest, double now, std::uint64_t& frame, double& came) {
        frame = latest;
        came = now;
        // The game's frame IDs can go backwards during the pause. The copy fence increases for every publication.
        for (const auto& m : slots)
            if (m.state == kReady && m.fence_value > paused_through) paused_through = m.fence_value;
        discard_paused();
    }

private:
    bool complete(int i) const { return slots[i].state == kReady && slots[i].fence_value <= game_done; }
    bool newer(int i, int than) const { return than < 0 || slots[i].frame_id > slots[than].frame_id; }
    double stamp(int i) const { return seconds(slots[i].qpc_sim_start ? slots[i].qpc_sim_start : slots[i].qpc_constants); }
    void discard_paused() {
        for (int i = 0; i < kSlots; ++i) {
            if (slots[i].state != kReady) continue;
            const auto fence = slots[i].fence_value;
            if (fence <= game_done && fence <= paused_through) give_back(i, fence);
        }
        if (game_done >= paused_through) paused_through = 0;
    }
    void give_back(int i, std::uint64_t expected) {
        auto& m = slots[i];
        // A replacement stays ready. A device reset can also reclaim a slot while we hold it.
        if (InterlockedCompareExchange(&m.state, kReading, kReady) == kReady)
            InterlockedCompareExchange(&m.state, m.fence_value == expected ? kFree : kReady, kReading);
    }
};

}  // namespace fw::presenter
