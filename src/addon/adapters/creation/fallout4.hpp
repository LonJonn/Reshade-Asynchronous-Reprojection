#pragma once
// The Fallout 4 adapter (Fallout4.exe, Creation Engine, Direct3D 11). Plain values only (adapter.hpp).
// Measured on Fallout 4 1.11.240 (UI probes 2026-12-19, camera probes 2026-12-19..21):
// - kCapHud: Scaleform HUD alpha-blended onto the back buffer after the scene is copied in.
// - kCapFirstPerson: hands, weapon and Pip-Boy drawn in viewport depth [0, 0.01] into the G-buffer with depth bound.
// - kCapInputFeed, kCapViewTurn: GetRawInputData observed (1-frame lag, unsmoothed), world NiCamera turned and restored
//   at Present (creation_view.hpp, fallout4_build.hpp).
// - kCapDirectCamera: the world NiCamera's own rotation, place and frustum (E097: estimated, its pitch was 5-13 degrees off, and the
//   sprint's wider view was not seen).
// - kCapForegroundMouse: toolkit/mouse_observer.hpp (presenter arbiter keeps background if pumped once a frame).
#include "addon/adapters/creation/creation.hpp"

namespace fw::adapters {

inline constexpr CreationRenderDesc kFallout4Render = {
    0.0101f,  // first-person viewport MaxDepth (0.01, plus rounding)
};

bool fallout4_matches(const GameInfo& game);
std::unique_ptr<GameAdapter> fallout4_create();

}  // namespace fw::adapters
