#pragma once
// The foreground mouse (kCapForegroundMouse, E022): the game's own raw mouse input, observed as the game's input thread retrieves it, for the
// presenter's pose and the predictive feed between game frames (shared/foreground_mouse.hpp). It knows nothing of any engine: whatever takes
// its mouse from raw input registered in the game's process will do - Unreal by itself, X-Ray through DirectInput 8 (on DirectInput's own
// window and thread, or the game's).
//
// SWITCHED ON BY AN ADAPTER ONLY, never by the core for a game it does not know: it hooks a message thread inside the game's process, which
// an anti-cheat may take for an attack. An adapter vouches for its game (single-player, no anti-cheat).
//
// The registration is found as it is now (GetRegisteredRawInputDevices,
// the mouse usage), and the thread its WM_INPUT reaches - the registration's window's, else the game's focus window's - gets a
// thread-specific WH_GETMESSAGE hook in this process: no global hook, nothing in another process. The hook only looks at a
// WM_INPUT as it is removed from the queue (PM_REMOVE; a peek is never counted, so nothing twice), reads it with GetRawInputData
// (which neither consumes nor changes it) and passes it on untouched (CallNextHookEx). Nothing is registered, re-registered or
// changed: the game and the presenter's own background registration see exactly what they saw before.
//
// Only RIM_INPUT (the game has the focus) relative motion is written; RIM_INPUTSINK (the game behind other windows) and absolute
// reports are counted and left out. A maintenance thread of its own (every kMaintainMs, not the game's frames) follows the
// registration: DirectInput, for one, drops and makes it again when it loses and regains the device (focus, menus), possibly on another
// thread; a new thread is hooked (a new epoch), and a thread that ended takes its hook with it. Where the game has no raw mouse
// registration, or reads it another way (GetRawInputBuffer - the hook then sees nothing), the presenter notices the silence and
// keeps its background source (presenter/input/mouse_arbiter.hpp).
//
// Lifetime: the channel's mapping and signal are made once and never released while the process lives; the add-on is pinned
// (AddonInit), so the hook procedure never points at code that has gone. remove() unhooks on the maintenance thread and ends it.
#include "shared/foreground_mouse.hpp"
#include "shared/game_input.hpp"

namespace fw::adapters::mouse_capture { struct Evidence; }

namespace fw::adapters::mouse_observer {

constexpr unsigned kMaintainMs = 100;

// Makes the channel and starts following the game's raw mouse registration (once; later calls do nothing).
// nullptr: started, else why not. evidence: the adapter can show whether its engine holds the mouse (mouse_capture.hpp; kept, not copied).
const char* install();
const char* install(const mouse_capture::Evidence& evidence);
// Unhooks and stops following (the add-on going). The channel stays mapped.
void remove();

// The channel (nullptr before install): the observer's half and the presenter's decision, for the panel.
const fgmouse::Channel* channel();

// E030: whether the engine holds the mouse (toolkit/mouse_capture.hpp), judged on the maintenance thread at every pass and published
// for the presenter's mouse gate (shared/game_input.hpp); nullptr before install. The adapter's switch turns the claim off (the Windows
// cursor alone decides again, and the engine's reads are not hooked for it); the foreground, registration and Windows cursor evidence is
// still published and logged.
const gameinput::State* capture_state();

// Development and tests only: also write RIM_INPUTSINK reports (a test window registered with RIDEV_INPUTSINK, which is not the
// foreground) - never set in the game.
void set_accept_background_for_tests(bool accept);

// The mouse lead (E140, addon/camera/mouse_lead.hpp): told of each WM_INPUT as the game's thread takes it, before the game reads it. true: a
// message of its own, no movement of the hand's - not observed. reading: this thread is in the observer's own read, not the game's.
void set_listener(bool (*listener)(const MSG& message));
bool reading();

}  // namespace fw::adapters::mouse_observer
