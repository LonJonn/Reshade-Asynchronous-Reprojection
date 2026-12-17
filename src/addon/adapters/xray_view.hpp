#pragma once
// The X-Ray adapter's kCapViewTurn: the predicted camera as a turn of the rendered view only. The game's mouse, camera and
// aim are left alone, so shots go where they did without prediction.
//
// Hooks are on virtual functions of the engine, found by their class names (rtti.hpp):
// - the render device's Begin (the frame's rendering starts, after the frame limiter's wait): the camera matrices of Device
//   are turned - view, full transform, their inverses - and the copies kept for the next frame's motion vectors. The first
//   person models' matrices (mViewHud, made just before from the unturned view) stay, so the weapon stays where it is;
// - the HUD manager's RenderUI, and the device's End: the unturned matrices are put back, so the crosshair and markers are
//   placed as the game aims, and game logic sees the camera it made;
// - the device's SetCacheXform: only to learn where Device's matrices are.
// Publish both rotations only after committing the full transform. Unknown
// layouts leave the view and the input stream unchanged.
namespace fw::adapters::xray_view {

// Patches the tables once (later calls do nothing). nullptr: installed, else why not.
const char* install();
// The tables as they were (the add-on going: the patched entries must not point at code that is gone).
void remove();

}  // namespace fw::adapters::xray_view
