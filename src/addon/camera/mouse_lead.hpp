#pragma once
// E140, a trial, off by default: the game is handed its mouse movement a little early, inside its own reads (shared/mouse_lead.hpp says what
// for, and keeps the books). It is the one place in LARR that changes what a game reads.
//
// Which reads: raw input message by message (WM_INPUT, GetRawInputData), raw input buffered (GetRawInputBuffer), DirectInput 8's mouse
// (GetDeviceData, GetDeviceState). Not: the pointer's position (GetCursorPos) and window messages (WM_MOUSEMOVE). Those are absolute or read
// by many at once, so what was handed over cannot be counted. A game that uses them, or two of the ways above at once, is refused and the panel
// says so.
//
// Nothing outside this process: no SendInput, the pointer never moves. A game that reads message by message reads nothing while the mouse
// rests, so what is still lent then is taken back through a WM_INPUT message of our own, posted to the game's own window, which only the
// changed GetRawInputData here can answer.
//
// Off, no hook is in place: they are put in the first time the trial is switched on in a session. Switched off again, what is lent is taken
// back and from then on every read passes as it is.
//
// Single-player only. An anti-cheat can take this for cheating, rightly: with a known one loaded in the process it stays off for the session,
// and nothing here hides from one.
#include "shared/mouse_lead.hpp"

namespace fw::mouse_lead {

// The channel (made at the first call; nullptr: it could not be made).
mouselead::Channel* channel();
void set(bool on, float strength);

struct Present {
    const Shared* shared = nullptr;
    bool adapter_turns = false;  // the adapter turns the view itself: that one wins
    bool adapter_mouse = false;  // the adapter watches the game's raw mouse itself (mouse_observer)
};
// Once a present of the game: puts the hooks in when the trial is on, and keeps up with what the game uses.
void present(const Present& p);
// The add-on going: nothing is lent any more, what is lent is taken back at the reads still to come.
void shutdown();

// Tests and the test game ([LARR] TestBench=1): the game need not be in front, and the real mouse's buttons are not asked for.
void set_bench(bool on);

}  // namespace fw::mouse_lead
