#pragma once
// An Unreal 5 adapter's live side: the probe, the exact view and mouse, the predictive view. The game comes as a Description
// (unreal5_engine.hpp), given once by start. Written for and proven in S.T.A.L.K.E.R. 2 alone.
//
// The mouse: the toolkit's observer (toolkit/mouse_observer.hpp), for Unreal takes its mouse from raw input.
//
// The engine, found by name (unreal5_engine.hpp) once the game shows frames, and only if the probe or the predictive view wants it:
// two functions go into the function table of the game's ULocalPlayer class - CalcSceneView, called on the game's thread once for each image, after gameplay
// has moved the camera, and GetProjectionData inside it, whose result is the view rendered.
//
// The predictive view (install_view_turn; E048; rules in toolkit/; off until switched on in the panel). Inside CalcSceneView only,
// GetProjectionData's rotation is turned by the counts the game has not taken yet, the pitch its camera has not taken over from the aim
// yet, and the usual forecast (input_feed.hpp). CalcSceneView's own location and rotation, which the caller gets, come from elsewhere and
// stay as they are, as do the aim, the camera and what gameplay asks GetProjectionData. The hands and weapon hang on the camera, so they
// turn too: for the renderer only - each one's place in the world is turned, sent by the engine's own function, and put back before the
// hook returns. Nothing is turned until Streamline's camera has confirmed the engine's view, the last images were told apart, and the
// renderer was seen to hold the hands where the engine had them; if it then holds them unturned, it is off for the run. A fault too.
//
// The probe (start; diagnostics on, and not switched off by the game's own ini key): reads only. Per image <files>_view.csv, each Streamline camera
// in <files>_cameras.csv, the player's components by name in <files>_components.txt, a summary in ReShade.log every 10 s
// ("<game> probe").
#include "addon/adapters/unreal5/unreal5_engine.hpp"

namespace fw::adapters::unreal5_view {

const char* install_input_feed();
const char* install_view_turn();  // nullptr: wanted from now on
void remove_view_turn();
void start(const unreal5::Description& game);  // (kept, not copied)
void stop();

}  // namespace fw::adapters::unreal5_view
