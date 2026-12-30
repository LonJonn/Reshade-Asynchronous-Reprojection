# Architecture

How the current source works. Settings and details are defined by the linked files.

## Processes and frame transport

LARR runs a ReShade add-on (`LARR.addon64`) in the game and renders through a separate presenter process (`LARRPresenter.exe`). The presenter uses D3D12 on the game's adapter and draws into a DirectComposition overlay.

```text
Game / ReShade add-on
  camera, depth, motion, HUD, viewmodel coverage and frame capture
                 |
       shared textures + fence
       shared frame metadata
                 |
Presenter (single D3D12 queue)
  ingest -> motion/camera analysis -> HUD / generic mask (when needed)
         -> predicted camera -> NVIDIA Latewarp 310.7 -> composition overlay
```

The shared contract is [protocol.hpp](../src/shared/protocol.hpp) (`kVersion`, raised with every change of layout). Four slots move through `Free -> Writing -> Ready -> Reading -> Free`. Texture generations distinguish recreated resources; frame metadata and fences associate captures with GPU completion.

D3D12 resources use shared handles. The D3D11 transport opens compatible D3D12 textures and shared fences on the game's adapter. Vulkan uses the interop implementation in [vk_transport.cpp](../src/addon/transport/vk_transport.cpp). The overlay can appear on a display driven by another adapter through Windows composition, with extra copy cost.

## Where the code is

| Folder | What is in it |
|---|---|
| `src/addon` | Runs in the game. `upscalers` (Streamline, DLSS, FSR), `feed` (games without them), `camera`, `hud`, `viewmodel` (hands and weapon), `transport` (to the presenter), `pacing`, `effects`, `panel`, `diagnostics`, `support`, `adapters` (one folder an engine, its games in it) |
| `src/presenter` | The separate process. `app` (the loop, taking frames in, logs), `render`, `latewarp`, `camera`, `detect` (bars, HUD, motion, whether in play), `input`, `pacing` |
| `src/shared` | What both sides agree on. Neither includes the other's files |
| `tests` | Laid out as `src`; `pipeline` both sides together, `support` what tests share, `harness` programs run by hand |
| `tools` | The installer and the package; `testing`, `analysis` |

## Data acquisition

| Source | Current role |
|---|---|
| [streamline_hooks.cpp](../src/addon/upscalers/streamline_hooks.cpp) | Camera constants, tagged depth/motion/HUD resources and PCL/Reflex markers where the game supplies them. |
| [ngx_hooks.cpp](../src/addon/upscalers/ngx_hooks.cpp) | DLSS inputs/output and frame-generation detection (generated images are not captured), including games without Streamline camera data. |
| [ffx_hooks.cpp](../src/addon/upscalers/ffx_hooks.cpp) | Supported FSR upscaler interfaces and frame-generation detection (generated images are not captured). |
| [reshade_feed.cpp](../src/addon/feed/reshade_feed.cpp), [depth_choice.cpp](../src/addon/feed/depth_choice.cpp), [LARR.addonfx](../shaders/LARR.addonfx) | Depth selection, orientation and frame feed when no hooked upscaler supplies the needed data. |
| [mv_probe.cpp](../src/addon/feed/mv_probe.cpp), [motion_search.hpp](../src/presenter/detect/motion_search.hpp) | Find and validate game motion-vector targets on D3D11/D3D12. Vulkan targets are not searched; Vulkan upscaler-provided vectors are a separate path. |
| [camera_search.cpp](../src/addon/camera/camera_search.cpp), [camera_search.hpp](../src/presenter/camera/camera_search.hpp) | Collect candidate matrices and check their predicted motion against observed motion on D3D11, D3D12 and Vulkan. |
| [direct_camera.cpp](../src/addon/camera/direct_camera.cpp) | Capture the game engine's own camera when an adapter offers `kCapDirectCamera`, verified against motion before use. |
| [mouse_lead.cpp](../src/addon/camera/mouse_lead.cpp) | Trial, off by default: lend the game forecast mouse movement at its own reads and take it back (E140). |
| [ui_layer.cpp](../src/addon/hud/ui_layer.cpp), [hud_learn.cpp](../src/addon/hud/hud_learn.cpp) | Capture a HUD layer or a picture before HUD drawing (including the D3D11 direct-back-buffer pattern, `D3D11BackBufferHud`), and learn suitable drawing points when direct patterns do not suffice. On Direct3D 11 everything drawn onto the back buffer after the finished picture (an unblended draw of six vertices or fewer) is the HUD. With a depth buffer bound that holds only where the scene's depth, the part of it the upscaler is given, is smaller than the back buffer: nothing drawn at the full size is then the scene's ([fourth_pattern.hpp](../src/addon/hud/fourth_pattern.hpp), `AfterPicture`, also used by the X-Ray adapter). |

Game camera data and found camera matrices are checked against motion evidence. A valid found camera is followed directly; otherwise [camera_estimator.hpp](../src/presenter/camera/camera_estimator.hpp) estimates camera motion from usable vectors or picture-derived flow. Camera search can account for constants supplied a frame ahead.

Partial motion-vector targets containing full motion only on drawn objects are supported. Remaining pixels initially use estimated flow; a validated camera can supply camera-plus-depth motion through `Renderer::fill_from_camera`.

With no usable scene depth, only camera rotation can be reprojected. Data source changes reset relevant learned state; depth selection and search can take time after loading or changing settings.

## Intake and refresh scheduling

[main.cpp](../src/presenter/app/main.cpp) coordinates the shown frame, camera model, Latewarp session state, and display clock. [renderer.cpp](../src/presenter/render/renderer.cpp) implements GPU ingestion, analysis, mask building, and presentation on a single queue.

The display clock uses the active display mode and DXGI statistics. Automatic present lead adjusts when rendering starts to meet refreshes. Neither queue priority nor a fixed amount of GPU work guarantees a particular refresh rate under all game loads.

The D3D11/D3D12 frame cap in [frame_cap.cpp](../src/addon/pacing/frame_cap.cpp) keeps a GPU-bound game from queueing frames: after each present it waits for the preceding game frame's fence, with a bounded wait, and then as much longer (`QueueTrim`) as still leaves the next frame ready 2 ms before the GPU gets to it. It does nothing while the game's NVIDIA Reflex is on or the CPU is the limit. The add-on filters present callbacks to those associated with a ReShade game frame.

## Warp and image handling

Defaults come from `default_settings` in [producer.cpp](../src/addon/transport/producer.cpp) and runtime setup in [main.cpp](../src/presenter/app/main.cpp). Saved per-game settings and developer overrides can change them.

| Setting/path | Current default |
|---|---|
| Warp engine | NVIDIA Latewarp 310.7 (only warp; NVIDIA RTX GPU required). |
| Scenery behind the weapon | Automatic (`fill_behind = 1`): remembered from earlier frames where [fill_rule.hpp](../src/shared/fill_rule.hpp) finds all it needs ([fill_behind.hpp](../src/presenter/render/fill_behind.hpp)). Also with the hands found by their layer of depth and a camera LARR found, without an adapter. |
| Scenery at screen edges | Off (`edge_memory = 0`, trial). With automatic hand fill active, [FillBehind](../src/presenter/render/fill_behind.cpp) retains one more view. After Latewarp it draws scenery from two game frames ago only where the whole depth ray misses the current frame. Moving objects can reappear briefly. |
| Overscan | Off (`overscan_pct = 0`, trial, 0 to 10): the game draws a wider view, the final pass shows its middle ([overscan.hpp](../src/shared/overscan.hpp)). See below. |
| Marks on things in the world | On (`carry_marks = 1`): dots, prompts and names in the HUD layer that move with the scenery are laid on it, with the game's camera, the adapter's, or one the search found and this frame's motion proves ([world_marks.hpp](../src/presenter/render/world_marks.hpp)). |
| Fallbacks said | Always: a part asked for in play and missing for half a second is in the log with its reason and length ([dropout.hpp](../src/shared/dropout.hpp)). A new part gets its own `Dropout`. |
| Things that move by themselves | Off (`carry_objects = 0`, trial): moved on between game frames by the game's vector less the camera's motion (a camera as for marks), in the picture and depth Latewarp is given ([object_motion.hpp](../src/presenter/render/object_motion.hpp)). Latewarp itself ignores its motion vectors, and shows the backbuffer unwarped where the view shifts a pixel by less than about 0.4 px. |
| Menus and loading screens | Shown unwarped (`hold_menus = 1`) where the adapter says the player is not in play, or [play_judge.hpp](../src/presenter/detect/play_judge.hpp) finds that the camera ignores the mouse. |
| Follow share | On; input-driven and other camera motion are distinguished (feeds the generic no-warp mask). |
| Camera latency | Balanced mode (clean edges) (`auto_prediction = 6`). |
| Movement interpolation | No limit (`movement_frames = kMovementNoLimit`). Turns are always reprojected; the limit is the most refreshes after a game frame over which the shown position glides to that frame's (`PoseModel::movement_window`), 0 being movement at the game's frame rate. |
| Present lead | Automatic; 6 ms is the manual setting's initial value. |
| ReShade effects on output | On (`reshade_on_output = 1`); takes effect when the presenter starts. |
| Detailed diagnostics | Off unless enabled or forced by `DiagnosticsOn=1`. |

### Overscan

With `OverscanPercent=m` in use (the older key `Overscan` is a dropped trial's and not read), everything up to and with Latewarp and the fills works in the game's whole wide picture and its own projection. The final pass
(`ps_overscan`, [overscan_shader.hpp](../src/presenter/render/overscan_shader.hpp)) enlarges the middle by 1 + 2m/100 (Catmull-Rom, held to the four
neighbours) and lays the HUD on it at its own pixels. Latewarp composes the HUD itself, and shows its backbuffer where the shift is small, so it is given
the HUD-less picture as both and an empty layer. At 0% nothing of this runs.

`OverscanRule` decides once a game frame, so that every refresh of it has one zoom, warped or not:
* The HUD has to come apart (HUD-less picture and layer) for 10 frames in a row; then the scenery is always cropped and the HUD or menu laid on whole.
* A frame in play without the layer is cropped whole for up to half a second; after that it lets go and needs four times as many frames to begin again.
* A menu or loading screen without a layer, and ReShade effects drawn over the HUD (also while ReShade's menu is open), are shown whole and uncropped.
* While Latewarp is failing or video memory is short, the overlay stays and shows the frame cropped and unwarped. Frame generation, no Latewarp at all and
  reprojection off hide the overlay: the game's wide picture shows.

* A picture in scRGB (16-bit floats) is refused: the HUD's opacity, taken from the game's two pictures, comes out too low where the scenery is brighter than
  the HUD, and the scenery shows through (`overscan_tests --part 2` fails on it). HDR10 (10-bit) works.

Not cropped apart from the HUD: a HUD only found in the finished picture (a mask) has unknown scenery under it, so overscan is refused there. The latency
modes do not know of the margin.

### NVIDIA Latewarp 310.7 verification and fallback

[nvidia_hybrid.hpp](../src/presenter/latewarp/nvidia_hybrid.hpp) selects and verifies `nvngx_latewarp.dll` in `choose_latewarp()`:
1. `FW_LATEWARP_DIR` (if set, it alone is checked).
2. `nvngx_latewarp.dll` beside `LARRPresenter.exe` (only if version >= 310.7 and SHA-256 matches `kLatewarp310_7Sha256`; another version there is passed over).
3. Bounded ancestor search (`find_permanent_latewarp_310_7_dir`, up to 6 parent folders) for `Data/dependencies/latewarp/310.7/nvngx_latewarp.dll`.

The loaded module is verified again after NGX initialization and first evaluation (`verify_latewarp_module`, `is_shadowed_by_adjacent_dll`).

[latewarp_state.hpp](../src/presenter/latewarp/latewarp_state.hpp) manages failure fallback:
* **`unavailable`** (missing or wrong DLL, version 310.2, SHA-256 mismatch, unsupported GPU, init failure, or rejected module): the presenter hides its overlay so the game's own picture shows unwarped, logs the reason, and publishes it to `PresenterStatus::message` (`latewarp = 1`).
* **`failed`** (3 consecutive evaluation failures): the overlay hides (with overscan in use it stays, cropped) and retries after 1, 2, 5, 10, then every 30 s, or immediately on resize or toggling reprojection off and on.

### HUD and mask routing

`decide_nvidia_hybrid()` in [nvidia_hybrid.hpp](../src/presenter/latewarp/nvidia_hybrid.hpp) chooses what mask Latewarp receives on each frame:
* **`kExactViewmodel`**: trusted HUD layers plus the game adapter's exact R8 viewmodel coverage (`kPVmCover`) as `NoWarpMask`. The generic mask build is skipped.
* **`kTrustedHudOnly`**: trusted HUD layers with no viewmodel coverage this frame -> null `NoWarpMask`. The generic mask build is skipped. In a game without an adapter the weapon is then warped with the scenery, unless `HandsByMotion=1` (off by default) builds the generic mask for the weapon alone (`kFallbackStandardMask`), or `HandsByMotion=2` finds its layer of depth (below).
* **`kFallbackStandardMask`**: no trusted HUD layers -> builds the generic no-warp mask (`Renderer::build_no_warp_mask`) from HUD detection/learning, follow-share motion analysis, character rules, and sight-window search (`hold_reticles`).
* **`kStandard`**: no mask.

**The weapon's layer of depth** (`HandsByMotion=2` in `[LARR]`, a trial, off by default): in a game without an adapter's outline
[near_layer.hpp](../src/presenter/detect/near_layer.hpp) looks for an empty gap in depth behind the nearest things. What is before the gap counts as hands
and weapon once, in 10 frames with a moving camera, it stayed on the screen while the rest went with the camera. From then on it is held at rest too, as
`kPVmCover`, by the same route as an adapter's coverage (`kExactViewmodel`), and the generic mask is not built. The third frame that contradicts it with none
between that proves it, or a missing gap (a wall against the weapon), takes the mask away: the picture is then as without it. A weapon lags behind as a turn
begins: a layer proven in turns that still looks as when last proven gets ten frames. What 60 frames of turning proved in full is kept in
`LARR\profiles\<game exe>.hands.txt` (version, bin, depth reversed) and held from the next start's first frame on; until a frame has proved it, the first that
contradicts it takes the mask away, and ten of them the file's value too (-1). The calibration's reset leaves it. Each loss is a line in the log with its counts. The scenery behind it is not remembered. Without the game's HUD layers
the layer only corrects the generic mask.

While the game's own frame generation is detected (`presents_total`, `frames_total`, `generation_calls`), the presenter steps aside, hides its overlay, and lets the game's own output show.

## Camera prediction and diagnostics

[pose.hpp](../src/presenter/camera/pose.hpp) learns the camera response to mouse/controller input and predicts the display camera. [camera_motion.hpp](../src/shared/camera_motion.hpp) handles matrix-derived motion, and [frame_clock.hpp](../src/presenter/pacing/frame_clock.hpp) regularizes frame timing when simulation timestamps are unavailable.

Routine diagnostics and log-only measurements are opt-in. Log rotation occurs when diagnostics first open in a run; crash and add-on initialization-failure reports are exceptions.

## Game adapters and the features that need them

What cannot be found generically in one engine comes from an optional [game adapter](game-adapters.md). The [viewmodel mask and the predictive view](viewmodel-mask-and-predicted-camera.md) both rely on one.
