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

After an update, per-game settings in `ReShade.ini` reset to defaults on first launch (except
*Record detailed diagnostics*, *Panel size*, frame counter size, and the predictive view with its
strength, look ahead and exact mouse timing; the learned camera model is kept).

An installed FrameWarp (LARR's name up to 2.5.0) is replaced. Its logs, what it learned and the settings any update keeps
stay.

To uninstall, double-click `uninstall.bat` and choose the game. It reverts everything recorded in
`LARR\install.json`.

Advanced: `install.bat` and `uninstall.bat` accept a game name or folder directly, and `install.ps1`
accepts `-Game`, `-GameDir`, `-Latewarp <dll-or-dir>`, `-EngineIni <path>`, `-NoCvar`, `-Uninstall`,
`-Force`, `-UpdateAll`, and `-SteamPath <folder>`.

## Use

1. Run the game in **borderless** mode, with the game's frame generation turned off. For a game that
   only runs in exclusive fullscreen, tick **Force borderless window** (Picture tab) and restart the game.
2. Open the ReShade overlay (Home key) and go to **Add-ons > LARR**. The presenter starts
   automatically with the game. Until Latewarp is ready, the header shows `Starting NVIDIA warp...`. If it
   cannot be used, the header shows `Paused`, with the reason in orange below it.

The panel has five tabs. Rest the mouse on an option to see its tooltip. Settings are remembered per game in
`ReShade.ini` (`[LARR]`), except **Enabled** and the comparison/debug switches (**Show original picture**,
**Debug strip**, **Show the mask**). **Reset all settings** in Overview restores the defaults,
the adapter's included.

**Overview**

| Setting | What it does |
|---|---|
| **Enabled** | Turns LARR on or off. |
| **Show original picture** | Shows the game's own frames without warping, for comparison. |
| **Frame counter** | On by default (top right). Shows **GAME** (game fps taken in) and **OUT** (refreshes shown per second). Pick the corner or turn it off, and pick its size (1x to 4x, kept over updates). Counters drawn into the game (such as the Steam overlay's) sit under LARR's overlay. |
| **Show latency** | Off by default. Adds **FT** (game frame time in ms) and **LARR** (ms added `+` or removed `-` relative to the game's own latency, median of the last second; blank while nothing is warped) under the frame counter. |
| **Panel size** | Scales the panel 1x to 4x (applied on slider release; kept over updates). |
| **Start presenter** | Shown when the presenter is not running; launches it again. |

**Feel**

| Setting | What it does |
|---|---|
| **Latency** | How far behind the newest game frame the displayed camera sits. **Newest**: always the latest input, with more artifacts at the screen edge. **Balanced** (default): the latest input whenever nothing unrendered is uncovered, falling back up to one game frame during fast turns; with the predictive view on, a steady, short time behind your input instead. **Neutral**: no latency added or removed. |
| **Prevent GPU queueing** | On by default (DirectX 12 and 11). While the GPU is the limit, starts each game frame just late enough that it hardly waits for the GPU: less delay at the same frame rate. Stands aside while the game's NVIDIA Reflex is on. |
| **Turn the view ahead of the game** | Predictive view, shown where the game adapter offers it. Off by default (kept over updates). Renders each game frame turned by unread mouse input plus a forecast; only the rendered view turns, not what the game reads. **Strength** and **Look ahead** tune the forecast; **Exact mouse timing** (on by default) uses the game's own mouse read and turn per count where the adapter tells them. See [docs/viewmodel-mask-and-predicted-camera.md](docs/viewmodel-mask-and-predicted-camera.md). |
| **Turn the view ahead through the mouse** | Trial, off by default, single-player only. Needs no adapter: the game is handed your mouse movement a little early, so your real aim runs a few degrees ahead of your hand while you turn. Less lag in **Balanced**; in **Newest** and **Neutral** it leaves less of the picture to be filled in. **Strength** 0 learns how far ahead to go. |
| **Mouse moves the view between frames** | On by default. Raw mouse input drives the reprojected camera between game frames. |
| **Controller moves the view between frames** | On by default. The XInput right stick drives camera rotation between game frames, with rate and response curve learned from the game's camera. |
| **Learn the mouse timing** | On by default. LARR learns from the camera and your mouse when the game reads the mouse and how far it turns. Off: each image is timed by when it comes. |
| **Smooth walking and strafing** | No limit by default. Camera turns are always reprojected; this caps how many refreshes after each game frame walking/strafing glides (0 = movement at the game's frame rate). |

**Picture**

| Setting | What it does |
|---|---|
| **Take the HUD from** | **Automatic (default)**: the game's own HUD layer or HUD-less picture where available, else the learned HUD point, else detected. Can also force one of them. **Find the HUD again** forgets what was learned. |
| **Keep still while turning** | On by default. The weapon and the character stay in place while the view turns. |
| **Find the hands and weapon without an adapter** | Trial, off by default. Finds them by the distance they are held at, in any game. |
| **Remember the scenery behind the weapon** | On by default; shown where the outline of the weapon is known. Fills what a turn uncovers beside the weapon with the scenery from earlier frames. The panel says why when it is not in use. |
| **Remember scenery at screen edges** | Trial, off by default. On a quick turn back, missing edges are filled from two game frames ago. |
| **Overscan** | Trial, off by default. You set a wider field of view in the game, LARR shows the middle of it, and a turn uncovers real scenery at the edge. Costs sharpness and frame rate. |
| **Move people and vehicles at every refresh** | Trial, off by default. What moves in the scene by itself is moved on between the game's frames by its own motion. The panel says why when it is not in use. |
| **Marks on things turn with the scenery** | On by default. Dots, prompts and names the game puts on things in the world stay on them while you turn. |
| **ReShade effects on LARR's picture** | On by default; takes effect when the presenter starts. Draws the game's ReShade preset on LARR's picture every refresh and disables the game's effects meanwhile. Depth-based effects get no depth on LARR's picture. |
| **Force borderless window** | Off by default; applies on restart. Forces a fullscreen borderless window for games that only run in exclusive fullscreen. |

**Adapter** (named after the game, such as *Adapter: Anomaly*) holds what the game adapter itself provides.
Without one for the game, the tab says so. See [docs/game-adapters.md](docs/game-adapters.md).

| Setting | What it does |
|---|---|
| **Use this adapter** | On by default. Off: LARR treats the game like any other. Switches at once, to compare in play: give it some seconds of looking around, as the HUD and the mouse timing are learned first. An adapter that was off when the game started comes on after a restart. |
| **What the adapter provides** | One switch for each thing the adapter gives (camera, mouse input, weapon outline, HUD), with whether it is in use now. They switch at once, except that one that was off when the game started comes on after a restart. |
| **Reset adapter settings** | The switches above back to their defaults. |

**Advanced** holds the rest, for testing and troubleshooting, in four sections.

*Recording*

| Setting | What it does |
|---|---|
| **Debug strip** | Draws a top-left indicator for every presented frame. |
| **Show the mask** | Tints the active no-warp mask (magenta = kept still; green = learned HUD still learning). |
| **Record detailed diagnostics** | Off by default. Enables routine logs, CSV recordings, and hotkeys: **Ctrl+Shift+M** (mark), **Ctrl+Shift+D** (capture frames), **Ctrl+Shift+F8** (record sequence). **Capture in 5 seconds** below it takes 1 to 10 captures, 3 seconds apart, without the keys. |

*Detection*: how the HUD, the weapon and the character are found where neither the game nor its adapter tells them

| Setting | What it does |
|---|---|
| **Keep the HUD still** | On by default. Off: a HUD that has to be detected turns with the picture. |
| **Find the HUD** | **Upscaler output + camera motion check (default)**, **From the upscaler output**, or **Learned from camera motion** (used when no upscaler output is available). |
| **Keep near-camera motion still** | On by default. Marks near-camera motion (such as animated hands/weapons) for character/weapon classification in the generic mask. |
| **Character/weapon by how much it follows the turn** | On by default. Uses per-region follow-share history to build the generic character/weapon mask. |
| **...measured against the turn from your input** | On by default. Separates input-driven turns from camera turns the game makes on its own. |
| **Keep still what the camera turns around (third-person)** | On by default. Identifies third-person characters that move little on screen during camera turns. |
| **Hold sight reticles** | On by default. Adds sight-window pixels enclosed by a held weapon to the generic mask. |

*Timing and input*

| Setting | What it does |
|---|---|
| **Automatic present lead** / **Present lead (ms)** | On by default (manual initial value 6 ms). Adjusts how early each refresh starts so it reaches the vblank with the freshest camera. |
| **Presenter GPU priority** | **Realtime (default)**, **High**, or **Normal**. |
| **Even pacing (controller)** | On by default. Paces right-stick rotation to stick input fitted against the game's camera rather than frame arrival times. |
| **Reset camera model** | Re-learns how the game's camera responds to mouse input. |
| **Manual mouse gain** | Off by default. Sets the turn per mouse count and the input delay by hand. |

*Upscaler readout*: what the game's FSR, DLSS or Streamline hands over. Only what the game uses is shown.

Settings unused by the current path are greyed out with tooltips explaining why.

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

**Diagnostics**: tick **Record detailed diagnostics** before reproducing an issue. Routine logs write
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
