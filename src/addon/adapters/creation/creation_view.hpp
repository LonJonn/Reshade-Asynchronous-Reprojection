#pragma once
// The Creation Engine adapter's live side: kCapInputFeed (observing GetRawInputData, exact mouse timing and play state)
// kCapDirectCamera (the exact world camera handed over with each frame, read only)
// and kCapViewTurn (turning only the rendered world NiCamera and restoring it before Present returns).
//
// Hooks only two entries (via toolkit/table_hook.hpp):
// - NiCamera::UpdateWorldData in NiCamera's RTTI vtable;
// - USER32.dll!GetRawInputData in the game's import address table (observe only; every call passes on unchanged).
// Everything is verified by creation::find_engine before hooking, and every camera matrix is validated before writing.
// On any mismatch or SEH fault the adapter restores the camera and steps aside so the generic path runs.
#include "addon/adapters/creation/creation_engine.hpp"

namespace fw::adapters::creation_view {

// Installs the read-only hooks (mouse reads, camera observation, exact timing and play state). nullptr: installed, else why not.
const char* install_input_feed(const creation::Description& desc);
// Enables turning the rendered world NiCamera (installs the hooks first if needed).
const char* install_view_turn(const creation::Description& desc);
// Hands the world camera the picture is rendered from over with each frame (kCapDirectCamera, addon/camera/direct_camera.hpp).
const char* install_camera(const creation::Description& desc);
// The camera constants a draw reads, as the game finishes writing them (Description::constants, that many bytes): the hands' get the game's own view
// back (creation::turn_back_hands). wanted: a frame lately was turned. True: changed.
bool constants_wanted();
bool constants_written(float* values);
// Restores the camera if turned and removes the hooks (safe to call from another thread or across ReShade reloads).
void remove_view_turn();

}  // namespace fw::adapters::creation_view
