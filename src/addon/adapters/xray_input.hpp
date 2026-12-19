#pragma once
// The X-Ray adapter's kCapInputFeed: the game's DirectInput 8 mouse reads observed for the predictive view (xray_view.cpp,
// addon/input_feed.hpp). The buffered read entry of IDirectInputDevice8 (A and W: GetDeviceData) is patched in its tables,
// which every device of that kind shares - so it does not matter when the game made its mouse. Only reads of a mouse with
// relative axes are noted (GetCapabilities and its axis mode, at each read), and every read is passed on unchanged: what the
// game reads is never modified (the legacy mouse input that added counts to it, and its GetDeviceState hook, were retired in
// E020). The add-on is pinned in the process (AddonInit), so the patched entry never points at code that is gone.
// Game-specific (the adapter rule): which API carries the game's camera input is the engine's.
#include <cstdint>

namespace fw::adapters::xray_input {

// Patches the tables once (later calls do nothing). nullptr: installed, else why not.
const char* install();

// Read and peek the same buffered relative device. A peek never consumes input.
struct Reads {
    long dx = 0, dy = 0, unread_x = 0, unread_y = 0;
    std::int64_t qpc = 0;
    bool invalid = false, peeked = false;
};
Reads take_reads(bool peek);

}  // namespace fw::adapters::xray_input
