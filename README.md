# LARR

**LonJonn's Asynchronous Reprojection ReShade**

Built on [FrameWarp (XPAR)](https://github.com/xPoiler/Reshade-Asynchronous-Reprojection) by **xPoiler**: see [Credits](#credits).

**Asynchronous camera reprojection for PC games.** LARR shows camera motion at your display's
refresh rate, whatever frame rate the game renders at.

On every display refresh, LARR takes the game's newest frame and re-projects it to where the
camera is *now* using **NVIDIA Latewarp** (NVIDIA Reflex 2 Frame Warp, version **310.7**, required;
an **NVIDIA RTX** GPU is required). It is the only warp engine. If Latewarp cannot initialize, fails
verification, or fails to evaluate, the presenter hides its overlay so the game's own picture shows
unwarped, and the LARR panel says why.

LARR is **game-agnostic first**. It runs as a ReShade add-on and reads what it needs from the
game's upscaler, or, in games without one, from ReShade and the picture itself. Optional
[game adapters](docs/game-adapters.md) can add engine-specific hints (HUD start, exact first-person
viewmodel mask, predictive view, foreground raw mouse, direct engine camera) without affecting other
games:

* **DLSS**: camera, depth and HUD data from the game's NVIDIA Streamline integration, or depth and
  motion vectors from DLSS called directly without Streamline (DirectX 12, DirectX 11 and Vulkan).
* **AMD FSR**: depth and motion vectors from supported FidelityFX / FSR DLLs (FSR 2, 3.0, 3.1, and 4
  through the same interface).
* **No DLSS or FSR** (DirectX 12, DirectX 11 and Vulkan): depth from ReShade's depth buffer (picked
  automatically via `LARR.addonfx`), the game's own motion vectors found among its render targets
  (DirectX 12 and 11), or motion estimated from the picture itself. Without a usable depth buffer,
  only camera turns are reprojected.

**HDR** (HDR10 and scRGB) is supported, including switching HDR on or off in the game's menus.

**Frame generation**: while the game's own frame generation (DLSS, FSR or XeSS) is on, LARR
pauses and shows the game's own picture. Turn the game's frame generation off to use LARR.

**Your ReShade preset stays on**: LARR draws the game's ReShade effects on its own picture every
refresh and switches the game's effects off meanwhile.

**HUD and character/weapon handling**: where the game supplies trusted HUD layers (or an adapter
supplies them), Latewarp receives them directly; with an adapter's exact viewmodel mask, Latewarp
holds the first-person weapon by its exact outline. Otherwise LARR builds a generic no-warp mask
from HUD detection/learning, follow-share motion analysis, and character/reticle rules.

When the game does not hand its camera over, LARR searches the game's constant buffers for camera
matrices (DirectX 12, DirectX 11 and Vulkan), checks them against motion, or estimates camera motion
from motion vectors or the picture. It draws the warped result in a click-through DirectComposition
overlay above the game.

**IMPORTANT: Disable global frame limiters, including background frame limiters (check NVIDIA Control Panel) or the reprojection won't work.**

## Requirements

* **NVIDIA RTX GPU** supporting NVIDIA Reflex 2 Frame Warp (Latewarp) on DirectX 12.
* **NVIDIA Latewarp (`nvngx_latewarp.dll`), version 310.7** (required). It is NVIDIA's file and is
  **not included**, downloaded, or bundled; you must supply it.
  * Pinned SHA-256 (`src/presenter/latewarp/nvidia_hybrid.hpp`):
    `4CD075C1602458F731480DB39C8C84965FB15C36E77C5ECC3304A6C199A893D2`.
  * Version **310.2** is **rejected** by both the presenter and the installer.
  * Lookup order (`choose_latewarp()` in `src/presenter/latewarp/nvidia_hybrid.hpp`):
    1. `FW_LATEWARP_DIR` (if set, it alone is checked; note that an Explorer-launched presenter does
       not inherit `FW_LATEWARP_DIR`).
    2. `nvngx_latewarp.dll` beside `LARRPresenter.exe` (only if version and SHA-256 verify as
       310.7; another version there is passed over).
    3. `Data\dependencies\latewarp\310.7\nvngx_latewarp.dll` in up to 6 parent folders above the
       presenter.
* A DirectX 12, DirectX 11 (Windows 10 1703 or later), or Vulkan game. Without DLSS or FSR, ReShade
  must be able to access the game's depth buffer.
* Windows with **Hardware-accelerated GPU scheduling** turned on (Settings > System > Display >
  Graphics, then restart). Without it, output may not reach the refresh rate; the LARR panel warns
  if it is off.
* [ReShade](https://reshade.me) 6.x **with full add-on support**, installed for the game.
* The [Microsoft Visual C++ Redistributable 2015–2022 (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe).
* Free video memory alongside the game; the LARR panel warns when video memory is nearly full.

## Install

1. Download or build a release package (`LARR-<version>.zip`) and extract it.
2. Supply NVIDIA Latewarp **310.7** (`nvngx_latewarp.dll`): put it next to `install.bat`, pass
   `-Latewarp <path>` to `install.ps1`, or set `FW_LATEWARP_DIR`. A game that has it already, from
   LARR or FrameWarp, needs nothing. The installer verifies version 310.7
   and the pinned SHA-256 before copying any files and rejects 310.2 with an error.
3. Close the game and double-click `install.bat`. It lists your Steam games that have ReShade; type
   the number of the game and press Enter. For a non-Steam game, choose **P** and type its folder.
   To update every older LARR found in your Steam libraries and previously installed folders,
   choose **A** (recorded in `%LOCALAPPDATA%\LARR\installs.txt`).
   The installer copies `LARR.addon64` next to the game's ReShade, `LARRPresenter.exe` and
   the verified `nvngx_latewarp.dll` into `LARR\`, and `LARR.addonfx` into the game's ReShade
   shader folder. For Unreal Engine games, it also adds `r.Streamline.ForceTagging=1` to `Engine.ini`,
   keeping a `.larr-backup` copy.
   **Vulkan games**: install ReShade for Vulkan (system-wide layer) so `ReShade.ini` sits next to the
   game executable; the installer finds the game by that file.
4. **Unreal Engine games with DLSS**: add these launch options (Steam > game > Properties > Launch
   Options):
   ```
   -slforcetagging -slviewextension
   ```

An update keeps your settings. Only a setting that no longer exists, or a value of one, goes back to the default.

An installed FrameWarp (LARR's name up to 2.5.0) is replaced. Its logs and what it learned stay; of its
settings the predictive view and the counter size do.

To uninstall, double-click `uninstall.bat` and choose the game. It reverts everything recorded in
`LARR\install.json`.

Advanced: `install.bat` and `uninstall.bat` accept a game name or folder directly, and `install.ps1`
accepts `-Game`, `-GameDir`, `-Latewarp <dll-or-dir>`, `-EngineIni <path>`, `-NoCvar`, `-Uninstall`,
`-Force`, `-UpdateAll`, and `-SteamPath <folder>`.

## Use

1. Run the game in **borderless** mode, with the game's frame generation turned off. For a game that
   only runs in exclusive fullscreen, tick **Force a borderless window** (*Fix a problem*) and restart the game.
2. Open the ReShade overlay (Home key) and go to **Add-ons > LARR**. The presenter starts
   automatically with the game. Until Latewarp is ready, the header shows `Starting NVIDIA warp...`. If it
   cannot be used, the header shows `Paused`, with the reason in orange below it.

The menu has two pages: **Settings**, for what is a matter of taste or costs something you can notice, and **Fix a problem**, for when something looks
wrong. LARR decides the rest by itself and says what came of it under **Status**. Settings are remembered per game in `ReShade.ini` (`[LARR]`),
except **LARR** and **Show original**, which start as on and off with every game.

**Settings**

| Setting | What it does |
|---|---|
| **LARR** | On or off. |
| **Show original** | Shows the game's own frames, to compare. |
| **Response** | **Fastest**: the least delay; in quick turns the picture is stretched a little at the screen's edges. **Balanced** (default): fast, with clean screen edges in quick turns. |
| **Object smoothing** | Off by default. People, vehicles and other moving things move at your screen's rate, not the game's. After a sudden stop or turn one can be shown a little too far, for one game frame. The menu says why when it is not in use. |
| **Predict my turns** | Off by default. The game draws where you are about to look, so less has to be filled in. With support for the game (below) **your aim is not changed**. In other games it works through the mouse: **single-player only, your real aim runs a few degrees ahead while you turn.** LARR never changes from the first way to the second by itself. See [docs/viewmodel-mask-and-predicted-camera.md](docs/viewmodel-mask-and-predicted-camera.md). |
| ***Game* support** | Shown for games LARR knows ([game adapters](docs/game-adapters.md)), on by default. Off: LARR finds the camera, weapon and HUD by itself, as in any other game. |
| **On-screen counter** | **Off**, **FPS** (default) or **FPS and latency**, its corner and its size. **GAME**: the game's frames a second. **OUT**: how often LARR shows a new picture. **FT**: the time the game takes for a frame. **LARR**: what LARR adds (`+`) or takes off (`-`) against the game's own delay, in ms. Counters drawn into the game (such as the Steam overlay's) sit under LARR's picture. |
| **Status** | How LARR has the camera, the HUD, the weapon and moving objects right now. |

**Fix a problem**

| Problem | What to do |
|---|---|
| **The HUD moves or smears** | **Try another way** goes through four ways of telling the HUD from the scenery; the last press comes back to automatic. **Learn again** forgets where the game draws its HUD. |
| **The weapon or character smears** | The same for the weapon, the hands or the character. It says which way automatic uses in this game. |
| **Turning feels wrong** | **Learn again** forgets how your mouse and controller turn the view in this game. |
| **Force a borderless window** | For a game that only runs in fullscreen. Needs a game restart. |
| **ReShade effects on LARR's picture** | On by default. Draws the game's ReShade preset on LARR's picture at every refresh and switches the game's effects off meanwhile. Effects that use depth get none. Applies from LARR's next start. |
| **Prevent GPU queueing** | On by default (DirectX 12 and 11). While the GPU is the limit, each game frame starts just late enough that it hardly waits for the GPU: less delay at the same frame rate. Stands aside while the game's NVIDIA Reflex is on. |
| **Record a problem** | Saves details in the game's `LARR\logs` folder. It also switches on **Ctrl+Shift+M** (mark), **Ctrl+Shift+D** (capture frames) and **Ctrl+Shift+F8** (record a sequence). |
| **Reset everything** | Every setting for this game back to its default. What LARR has learned stays. |

**Lab** is a third page for testing, shown with `Lab=1` under `[LARR]`: trials (*Pin markers to
objects*, and the new and old infill to compare), captures without the keys, the debug strip and the mask, a switch for each part of the game adapter, the detection rules, and readouts.
What is set there counts only while `Lab=1` is there.

Old `ReShade.ini` keys of removed settings are ignored harmlessly.

## Known limitations

* Requires an NVIDIA RTX GPU and NVIDIA Latewarp **310.7**. Without them, no warp runs and the game
  is shown unwarped.
* The game's own frame generation pauses LARR; turn it off in the game to reproject.
* Large frame-rate swings degrade prediction because the camera model assumes a steady cadence.
* Overlays drawn into the game (such as the Steam overlay and its FPS counter) are covered while
  LARR's overlay is active; use LARR's **Frame counter** instead.
* VRR (G-SYNC, FreeSync): LARR's DirectComposition overlay is composited by Windows and paced to
  the display's refresh rate.
* Where the game provides no camera and camera search does not find one, camera motion is estimated
  from motion vectors or the picture, which is less exact.
* Without DLSS or FSR, motion-vector target search runs on DirectX 12 and 11 only (disabled on
  Vulkan); otherwise motion is estimated from the picture. Without a usable depth buffer, only camera
  turns are reprojected. DirectX 9, DirectX 10 and OpenGL are not supported.
* The game-specific hooks for Expedition 33 (`src/addon/adapters/unreal5/game_probe.cpp`) and the game adapters check
  what they expect and stay off where it does not match, so a game update can switch them off.

## Troubleshooting

**Panel says "NVIDIA Latewarp is not available: the game's own picture is shown"**: check the reason
after it (also in `presenter.log` with detailed diagnostics on). Common causes are a missing
`nvngx_latewarp.dll`, version 310.2 (which is rejected), a SHA-256 mismatch, an unsupported GPU, or a
presenter-adjacent wrong DLL shadowing 310.7. If Latewarp stops working after 3 failed evaluations in a row, the overlay hides and retries
automatically (after 1, 2, 5, 10, then 30 seconds, or immediately on resize or toggling reprojection
off and on).

**Panel says frame generation is on and LARR is paused**: turn off the game's frame generation in its
graphics settings; LARR resumes automatically.

**Panel warns that video memory is nearly full**: lower the game's texture quality or resolution (for
HDR, prefer HDR10/PQ over scRGB if available). When video memory runs short, the memory guard first
releases the sight window search and the remembered scenery behind the weapon, then pauses LARR
until there is room; turning **Enabled** off and on retries immediately.

**Output stuck at a low frame rate**: check **Background Application Max Frame Rate** in NVIDIA
Control Panel (Manage 3D settings). Because LARR's overlay window is never focused, the driver
treats it as a background application. Turn the cap off globally or for `LARRPresenter.exe` and
the game.

**Presenter launch and watchdog**: LARR asks Windows Explorer to start `LARRPresenter.exe`
so overlays such as Steam's do not hook it; if that fails or the game runs as administrator, the game
starts it directly. If the presenter stalls or loses the device, it exits so the game continues
unwarped.

**ReShade menu crash**: if a game crashes when opening the ReShade menu, disable ReShade's **Generic
Depth** add-on (`DisabledAddons=Generic Depth` under `[ADDON]` in `ReShade.ini`). Games with DLSS or
FSR do not need Generic Depth.

**Diagnostics**: tick **Record a problem** (*Fix a problem*) before reproducing an issue. Routine logs write
to `LARR\logs\` next to the presenter (previous run rotated to `logs\previous\`), or
`%LOCALAPPDATA%\LARR\<game-folder>\` if the install folder is read-only. Press **Ctrl+Shift+M**
to mark a moment, then include current/previous logs and `ReShade.log`. Developer installs can force
diagnostics with `DiagnosticsOn=1` under `[LARR]`.

## Building from source

Requirements: Visual Studio 2022 or later (C++ x64 workload), the Windows SDK, CMake 3.24 or later,
and the NVIDIA NGX SDK from NVIDIA's DLSS repository.

```
git clone --depth 1 https://github.com/NVIDIA/DLSS third_party/DLSS
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

**The whole of it, without playing:** `python -I tools/testing/test_game.py` runs a made-up game for 15 s in Direct3D 12 and again in 11 (`--api d3d11`: only that), in a temporary
folder, under the real ReShade with the add-on, the presenter and Latewarp, turned by a scripted mouse (yours is not touched).
It then says pass or fail with numbers: refreshes missed, game frames lost, the shown turn against the script, the shown pictures
against the scene drawn exactly, GPU time, and whether everything left cleanly. `--case plain resize reload bars generic killed` picks
what is tried, `--build <folder>` another build, `--reshade` and `--latewarp` where the two DLLs are; `--keep <new folder>` keeps
the recordings. It runs on a virtual display (the [Virtual Display Driver](https://github.com/VirtualDrivers/Virtual-Display-Driver), set up
beforehand), joined to the desktop for the run; `tools/testing/virtual_display.py on` and `off` keep it there over several runs. `--display main` takes the
monitor instead, and only there are missed refreshes judged. Nothing else may use the GPU, so it is not one of the ctest tests.

To run LARR, supply a verified `nvngx_latewarp.dll` (version 310.7) via `third_party\latewarp\`
(or `-DLATEWARP_DLL=<path>`), `FW_LATEWARP_DIR`, or the installer. `tools\package.ps1` builds, tests,
and writes the release zip to `dist\` without bundling `nvngx_latewarp.dll`. See
[docs/architecture.md](docs/architecture.md) for how the add-on and presenter work.

## Credits

* **xPoiler** made [FrameWarp (XPAR)](https://github.com/xPoiler/Reshade-Asynchronous-Reprojection), which LARR is built on: the add-on and the presenter,
  the transport between them, and the hooks and searches for camera, depth, motion and HUD. LARR takes over from its version 2.5.0 and
  goes its own way. xPoiler's commits are kept in this repository's history. You can support xPoiler at https://ko-fi.com/xpoiler.
* **ReShade** is by Patrick Mours (crosire). What else LARR uses: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## License

LARR is licensed under the GNU General Public License v3.0; see [LICENSE](LICENSE). Third-party
components keep their own licenses; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

NVIDIA, RTX, DLSS and Reflex are trademarks of NVIDIA Corporation. AMD, FidelityFX and FSR are
trademarks of Advanced Micro Devices, Inc. LARR is an independent project and is not affiliated
with or endorsed by NVIDIA, AMD, the ReShade project, or any game developer.
