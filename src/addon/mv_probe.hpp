// The motion search's side in the game: which of its render targets could hold its own motion vectors, for games that hand none to an upscaler.
#pragma once
#include <reshade.hpp>

namespace fw { class Producer; }

namespace fw::mv_probe {
void init();
void shutdown();
// (on by default; [FrameWarp] MotionSearch=0 turns it off) The motion search's side in the game, asked once a frame by the ReShade feed: every large render target of
// a format that can hold motion is tried in turn - `probe`, the presenter judges it (presenter/motion_search.hpp) - until `motion` is the
// one found, with nothing assumed about formats, channels or units. 0 both: nothing to hand over this frame.
// lost: the target found is gone or no longer drawn: the search has to start over.
struct MotionStep { reshade::api::resource motion{0}, probe{0}; std::uint32_t candidate = 0, id = 0; bool lost = false;
                   bool drawn = false;  // (Direct3D 11: the wanted target drawn into since its clear this frame, or this frame with no clear: a copy taken at a clear is old)
};
MotionStep motion_step(bool found, std::uint32_t found_candidate, std::uint32_t min_width, const std::uint64_t* ruled_out);
// The feed is off: nothing is noted or copied until the next motion_step.
void pause();
void set_producer(Producer* producer);
// Vulkan: images of this format and these uses must be made copyable when they are created, or they could not be tried.
bool wants_copyable(reshade::api::format format, reshade::api::resource_usage usage);
}
