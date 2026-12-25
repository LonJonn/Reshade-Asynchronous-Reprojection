#pragma once
// Prevent GPU queueing ("Latency-aware frame cap" internally; on by default): while the GPU is the limit, holds the game back right
// after its present until the GPU is done with the frame before, and then as long as the next frame would only wait for the GPU
// (QueueTrim), so it reads its input as late as possible (the idea of NVIDIA Reflex, for games without it) at the same frame rate.
// [FrameWarp] QueueTrim=0: the way before E087, a rate a little below the GPU's (FrameCapController), which cost 3 to 8 % of it.

#include <reshade.hpp>
#include <cstdint>

namespace fw {

struct FrameCapStatus {
    bool active = false;      // capping now (on, frames measured, no Reflex)
    bool reflex = false;      // the game's NVIDIA Reflex low-latency mode is on (the cap stands aside)
    bool gpu_bound = false;   // the GPU is the limit: one frame queued at most
    float cap_fps = 0;        // the rate held (0: none, always so unless QueueTrim=0)
    float game_fps = 0;       // the game's presents per second
    float present_to_done_ms = 0;  // the GPU finishes a frame this long after its present (median)
    float start_to_done_ms = 0;    // ...and this long after the frame started (released by the cap)
    float wait_ms = 0;        // held back per frame (mean)
    float queued_pct = 0;     // frames that waited in the GPU's queue (the GPU still on the one before at their present)
};

// After every present of the game's swapchain (ReShade's finish_present). enabled: the option (and reprojection on);
// Never capped while the game's own NVIDIA Reflex is on (it does the same).
void frame_cap_after_present(reshade::api::command_queue* queue, bool enabled);
FrameCapStatus frame_cap_status();
// Present ceiling (always on, after every present of the game's swapchain): a game presenting faster than twice the
// refresh rate of the monitor its window is on - an uncapped menu, splash or loading screen, well over a thousand
// presents a second - is held to that rate. FrameWarp's work per present at such rates broke DOOM Eternal on a single
// NVIDIA card (its next texture view refused: out of device memory); frames that fast never reach the screen anyway.
void present_ceiling(void* window);  // (the HWND)
// The game's presents so far, and whether the GPU has done everything submitted up to present n (its fence, signalled after
// every present): for readbacks of work recorded during a frame - done once that frame's present is (n = the count when
// recorded + 1). Without the fence (Vulkan, or not set up): true.
std::uint64_t frame_cap_presents();
bool frame_cap_gpu_done(std::uint64_t present);
void frame_cap_shutdown();

}  // namespace fw
