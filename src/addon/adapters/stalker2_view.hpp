#pragma once
// The S.T.A.L.K.E.R. 2 adapter's live side.
//
// The mouse (install_mouse): X-Ray's observer (xray_mouse.hpp), which knows nothing of the engine: Unreal takes its mouse from raw
// input too. Without X-Ray's DirectInput evidence.
//
// The engine probe (start; E048): reads, and never changes, what the predictive view would need. Only while detailed diagnostics are
// on, and not with [FrameWarp] Stalker2Probe=0: otherwise nothing of the engine is looked for or hooked. It finds the engine by name
// (stalker2_engine.hpp), then puts two pass-through functions into UGSCLocalPlayer's function table: CalcSceneView, called on the game's
// thread once for each image, after gameplay has moved the camera, and GetProjectionData inside it, whose result is the view rendered.
// Recorded per image in FrameWarp\logs\stalker2_view.csv, with the player's aim, the camera, the mouse counts taken so far and where the
// hands and weapon are; each Streamline camera, and the view it is, in stalker2_cameras.csv; the player's components by name in
// stalker2_components.txt; a summary in ReShade.log ("S.T.A.L.K.E.R. 2 probe").
//
// GetProjectionData inside CalcSceneView is also where a view turn belongs: gameplay's own calls of it (is a point on the screen?) come
// from elsewhere and would never see the turn, and nothing would have to be restored. Not built: see docs/game-adapters.md.

namespace fw::adapters::stalker2_view {

const char* install_mouse();       // nullptr: started, else why not (AdapterDescriptor::install_foreground_mouse)
const char* install_input_feed();  // always why there is no predictive view (AdapterDescriptor::install_input_feed)
void start();
void stop();

}  // namespace fw::adapters::stalker2_view
