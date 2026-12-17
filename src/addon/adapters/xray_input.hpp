#pragma once
// The X-Ray adapter's kCapInputFeed: the predicted camera's mouse feed (addon/input_feed.hpp) placed in what X-Ray reads from
// its DirectInput 8 mouse. The two read entries of IDirectInputDevice8 (A and W: GetDeviceState, GetDeviceData) are patched
// in their tables, which every device of that kind shares - so it does not matter when the game made its mouse. Only reads
// of a mouse with relative axes are touched (GetCapabilities and its axis mode, at each read). The add-on is pinned in the
// process (AddonInit), so the patched entries never point at code that is gone; switched off, the hooks pass the reads on.
// - GetDeviceData (buffered, what X-Ray reads): the change is added to an X / Y record of the read, else one is appended when
//   the game's buffer has room, else that axis is missed this read (input_feed::missed; tried again at the next). A read the
//   device gave nothing to is fed by an appended record at most once in 2 ms (a game reading until empty would loop).
// - GetDeviceState: added to lX / lY.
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
