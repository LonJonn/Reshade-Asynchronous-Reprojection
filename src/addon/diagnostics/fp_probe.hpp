#pragma once
// The first-person probe (diagnostics, Direct3D 12): one press of Ctrl+Shift+D writes what tells which of the game's own data marks the
// hands and the weapon, all of ONE frame, to FrameWarp\captures\fp_probe_<n>.fwp (fp_capture.hpp; read by tools/analysis/hands_mark_search.py and fp_probe_report.py):
//   - the stencil plane wherever its state is known: at the game's own whole copies of the depth, when it stops being written, and as the
//     game hands it to the upscaler; the depth, the motion vectors, the camera and the final picture of the same frame to judge it by;
//   - every target of the G-buffer passes (the widest the game has, or five targets and more), each time the game is done writing it (up to twice);
//   - each draw into a depth buffer with a stencil: pipeline (shaders, stencil and depth state, targets), stencil reference, root
//     signature, root constants, root buffers (their first bytes, where the CPU can read them), indirect arguments, pixels let through.
// Bounded: one block of 288 MB of SYSTEM memory for a few frames, no video memory; written on a thread of its own.
// It reads only: copies and pixel counts, recorded onto the game's own lists. Any Direct3D 12 game whose depth and motion reach the producer.
// Nothing is registered unless [FrameWarp] HandsMarkProbe=1 is set when the game starts (init's `on`) - other games and players pay nothing.
#include <string>
namespace reshade::api { struct command_queue; struct swapchain; }
namespace fw {
class Producer;
struct FrameTap;
namespace fp_probe {
void init(bool on, Producer* producer);
void shutdown();
void on_present(reshade::api::command_queue* queue, bool keys_on);  // every present of the game's swap chain
std::wstring folder();  // FrameWarp\captures beside the game, made if it is not there
void press();  // trigger a capture programmatically, as Ctrl+Shift+D does
}  // namespace fp_probe
}  // namespace fw
