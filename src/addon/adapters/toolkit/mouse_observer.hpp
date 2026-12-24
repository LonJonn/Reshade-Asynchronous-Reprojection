#pragma once
// The X-Ray adapter's foreground mouse (kCapForegroundMouse, E022): the game's own raw mouse input, observed as the game's input
// thread retrieves it, for the presenter's pose and the predictive feed between game frames (shared/foreground_mouse.hpp).
//
// X-Ray reads its mouse through DirectInput 8, which on current Windows takes it from raw input registered in the game's process
// (on DirectInput's own window and thread, or the game's). That registration is found as it is now (GetRegisteredRawInputDevices,
// the mouse usage), and the thread its WM_INPUT reaches - the registration's window's, else the game's focus window's - gets a
// thread-specific WH_GETMESSAGE hook in this process: no global hook, nothing in another process. The hook only looks at a
// WM_INPUT as it is removed from the queue (PM_REMOVE; a peek is never counted, so nothing twice), reads it with GetRawInputData
// (which neither consumes nor changes it) and passes it on untouched (CallNextHookEx). Nothing is registered, re-registered or
// changed: the game, DirectInput and the presenter's own background registration see exactly what they saw before.
//
// Only RIM_INPUT (the game has the focus) relative motion is written; RIM_INPUTSINK (the game behind other windows) and absolute
// reports are counted and left out. A maintenance thread of its own (every kMaintainMs, not the game's frames) follows the
// registration: DirectInput drops and makes it again when it loses and regains the device (focus, menus), possibly on another
// thread; a new thread is hooked (a new epoch), and a thread that ended takes its hook with it. Where the game has no raw mouse
// registration, or reads it another way (GetRawInputBuffer - the hook then sees nothing), the presenter notices the silence and
// keeps its background source (presenter/mouse_arbiter.hpp).
//
// Lifetime: the channel's mapping and signal are made once and never released while the process lives; the add-on is pinned
// (AddonInit), so the hook procedure never points at code that has gone. remove() unhooks on the maintenance thread and ends it.
#include "shared/foreground_mouse.hpp"
#include "shared/game_input.hpp"

namespace fw::adapters::xray_mouse {

constexpr unsigned kMaintainMs = 100;

// Makes the channel and starts following the game's raw mouse registration (once; later calls do nothing).
// nullptr: started, else why not.
const char* install();
// Unhooks and stops following (the add-on going). The channel stays mapped.
void remove();

// The channel (nullptr before install): the observer's half and the presenter's decision, for the panel.
const fgmouse::Channel* channel();

// E030: whether the engine holds the mouse (toolkit/mouse_capture.hpp), judged on the maintenance thread at every pass and published
// for the presenter's mouse gate (shared/game_input.hpp); nullptr before install. [FrameWarp] XRayInputCapture=0 switches the claim
// off (the Windows cursor alone decides again, and the engine's reads are not hooked for it); the foreground, registration and
// Windows cursor evidence is still published and logged.
const gameinput::State* capture_state();

// Development and tests only: also write RIM_INPUTSINK reports (a test window registered with RIDEV_INPUTSINK, which is not the
// foreground) - never set in the game.
void set_accept_background_for_tests(bool accept);

}  // namespace fw::adapters::xray_mouse
