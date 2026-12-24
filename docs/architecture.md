# Architecture

Reviewed against the working tree on 2026-12-23. This describes the current source; it is not a claim that every path has been validated in game. Settings and implementation details are defined by the linked source files. Release snapshots describe their own versions.

## Processes and frame transport

FrameWarp runs a ReShade add-on (`FrameWarp.addon64`) in the game and renders through a separate presenter process (`FrameWarpPresenter.exe`). The presenter uses D3D12 on the game's adapter and draws into a DirectComposition overlay.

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

The shared contract is [protocol.hpp](../src/shared/protocol.hpp) (`kVersion = 118`). Four slots move through `Free -> Writing -> Ready -> Reading -> Free`. Texture generations distinguish recreated resources; frame metadata and fences associate captures with GPU completion.

D3D12 resources use shared handles. The D3D11 transport opens compatible D3D12 textures and shared fences on the game's adapter. Vulkan uses the interop implementation in [vk_transport.cpp](../src/addon/vk_transport.cpp). The overlay can appear on a display driven by another adapter through Windows composition, with extra copy cost.

## Data acquisition

| Source | Current role |
|---|---|
| [streamline_hooks.cpp](../src/addon/streamline_hooks.cpp) | Camera constants, tagged depth/motion/HUD resources and PCL/Reflex markers where the game supplies them. |
| [ngx_hooks.cpp](../src/addon/ngx_hooks.cpp) | DLSS inputs/output and frame-generation detection (generated images are not captured), including games without Streamline camera data. |
| [ffx_hooks.cpp](../src/addon/ffx_hooks.cpp) | Supported FSR upscaler interfaces and frame-generation detection (generated images are not captured). |
| [reshade_feed.cpp](../src/addon/reshade_feed.cpp), [depth_choice.cpp](../src/addon/depth_choice.cpp), [XPAR.addonfx](../shaders/XPAR.addonfx) | Depth selection, orientation and frame feed when no hooked upscaler supplies the needed data. |
| [mv_probe.cpp](../src/addon/mv_probe.cpp), [motion_search.hpp](../src/presenter/motion_search.hpp) | Find and validate game motion-vector targets on D3D11/D3D12. Vulkan target searching is disabled (`kVulkanSearch = false`); Vulkan upscaler-provided vectors are a separate path. |
| [camera_search.cpp](../src/addon/camera_search.cpp), [camera_search.hpp](../src/presenter/camera_search.hpp) | Collect candidate matrices and check their predicted motion against observed motion on D3D11, D3D12 and Vulkan. |
| [direct_camera.cpp](../src/addon/direct_camera.cpp) | Capture the game engine's own camera when an adapter offers `kCapDirectCamera`, verified against motion before use. |
| [ui_layer.cpp](../src/addon/ui_layer.cpp), [hud_learn.cpp](../src/addon/hud_learn.cpp) | Capture a HUD layer or a picture before HUD drawing (including the D3D11 direct-back-buffer pattern, `D3D11BackBufferHud`), and learn suitable drawing points when direct patterns do not suffice. |

Game camera data and found camera matrices are checked against motion evidence. A valid found camera is followed directly; otherwise [camera_estimator.hpp](../src/presenter/camera_estimator.hpp) estimates camera motion from usable vectors or picture-derived flow. Camera search can account for constants supplied a frame ahead.

Partial motion-vector targets containing full motion only on drawn objects are supported. Remaining pixels initially use estimated flow; a validated camera can supply camera-plus-depth motion through `Renderer::fill_from_camera`.

With no usable scene depth, only camera rotation can be reprojected. Data source changes reset relevant learned state; depth selection and search can take time after loading or changing settings.

## Intake and refresh scheduling

[main.cpp](../src/presenter/main.cpp) coordinates the shown frame, camera model, Latewarp session state, and display clock. [renderer.cpp](../src/presenter/renderer.cpp) implements GPU ingestion, analysis, mask building, and presentation on a single queue.

The display clock uses the active display mode and DXGI statistics. Automatic present lead adjusts when rendering starts to meet refreshes. Neither queue priority nor a fixed amount of GPU work guarantees a particular refresh rate under all game loads.

The D3D11/D3D12 frame cap in [frame_cap.cpp](../src/addon/frame_cap.cpp) normally paces the game to reduce queueing. It stands aside for Reflex and frame generation. With DLSS frame generation the queue is not on the GPU but in the game: its presents wait for frame generation's pacing and frames start up to two early behind them, so [frame_hold.hpp](../src/addon/frame_hold.hpp) (same setting) holds the game's thread at `slReflexSleep`, before it reads its input, until the last frame's camera went to the upscaler - what the game does by itself without frame generation. When GPU-bound, it instead limits queue depth by waiting for the preceding game frame's fence, with a bounded wait; `QueueLimit=0` disables that fallback. The add-on filters present callbacks to those associated with a ReShade game frame.

## Warp and image handling

Defaults come from `default_settings` in [producer.cpp](../src/addon/producer.cpp) and runtime setup in [main.cpp](../src/presenter/main.cpp). Saved per-game settings and developer overrides can change them.

| Setting/path | Current default |
|---|---|
| Warp engine | NVIDIA Latewarp 310.7 (only warp; NVIDIA RTX GPU required). |
| Follow share | On; input-driven and other camera motion are distinguished (feeds the generic no-warp mask). |
| Camera latency | Balanced mode (clean edges) (`auto_prediction = 6`). |
| Movement interpolation | No limit (`movement_frames = kMovementNoLimit`). Turns are always reprojected; the limit is the most refreshes after a game frame over which the shown position glides to that frame's (`PoseModel::movement_window`), 0 being movement at the game's frame rate. |
| Present lead | Automatic; 6 ms is the manual setting's initial value. |
| ReShade effects on output | On (`reshade_on_output = 1`); takes effect when the presenter starts. |
| Detailed diagnostics | Off unless enabled or forced by `DiagnosticsOn=1`. |

### NVIDIA Latewarp 310.7 verification and fallback

[nvidia_hybrid.hpp](../src/presenter/nvidia_hybrid.hpp) selects and verifies `nvngx_latewarp.dll` in `choose_latewarp()`:
1. `FW_LATEWARP_DIR` (if set, it alone is checked).
2. `nvngx_latewarp.dll` beside `FrameWarpPresenter.exe` (only if version >= 310.7 and SHA-256 matches `kLatewarp310_7Sha256`; another version there is passed over).
3. Bounded ancestor search (`find_permanent_latewarp_310_7_dir`, up to 6 parent folders) for `Data/dependencies/latewarp/310.7/nvngx_latewarp.dll`.

The loaded module is verified again after NGX initialization and first evaluation (`verify_latewarp_module`, `is_shadowed_by_adjacent_dll`).

[latewarp_state.hpp](../src/presenter/latewarp_state.hpp) manages failure fallback:
* **`unavailable`** (missing or wrong DLL, version 310.2, SHA-256 mismatch, unsupported GPU, init failure, or rejected module): the presenter hides its overlay so the game's own picture shows unwarped, logs the reason, and publishes it to `PresenterStatus::message` (`latewarp = 1`).
* **`failed`** (3 consecutive evaluation failures): the overlay hides and retries after 1, 2, 5, 10, then every 30 s, or immediately on resize or toggling reprojection off and on.

### HUD and mask routing

`decide_nvidia_hybrid()` in [nvidia_hybrid.hpp](../src/presenter/nvidia_hybrid.hpp) chooses what mask Latewarp receives on each frame:
* **`kExactViewmodel`**: trusted HUD layers plus the game adapter's exact R8 viewmodel coverage (`kPVmCover`) as `NoWarpMask`. The generic mask build is skipped.
* **`kTrustedHudOnly`**: trusted HUD layers with no viewmodel coverage this frame -> null `NoWarpMask`. The generic mask build is skipped.
* **`kFallbackStandardMask`**: no trusted HUD layers -> builds the generic no-warp mask (`Renderer::build_no_warp_mask`) from HUD detection/learning, follow-share motion analysis, character rules, and sight-window search (`hold_reticles`).
* **`kStandard`**: no mask.

While the game's own frame generation is detected (`presents_total`, `frames_total`, `generation_calls`), the presenter shows the pictures it makes too, where they come with the frames (`Settings::show_generated`, `LoopState::poll_generated`); otherwise it steps aside, hides its overlay, and lets the game's own output show. A new frame's generated picture lies between the last frame and this one, so it is shown first, for that share of the time between frames, and then the frame itself (3x and 4x: each picture in turn, made ready as its turn comes, `LoopState::step_generated`); all are warped to the newest input, the generated one from the camera that share of the way between the two (`camera_between`). [generated_picture.cpp](../src/presenter/generated_picture.cpp) makes what the warp needs of it from the frame's own depth, motion, hands' outline and HUD layer, and `FillBehind` fills in the scenery behind the hands *aside*: from what is remembered, remembering nothing. A frame that does not follow the last one, a cut, an estimated camera, or a game without its own HUD layer: the frame alone. The add-on takes the frames at the DLSS frame generation evaluation: the frame's own picture and up to three that were made go straight into the slot whose camera step matches `DLSSG.ClipToPrevClip`, and the first present after the GPU has passed a marker behind the copies hands the slot over (frame generation's list runs on a queue and at a time of its own: the present after the evaluation can overtake it). The present marker cannot be used alone here, it runs a frame ahead of the pictures. A menu another tool draws on what the game presents comes after that point and is not in these pictures: [overlay_watch.cpp](../src/addon/overlay_watch.cpp) compares 24 rows of every presented picture with the ones handed over, and while over 2% of the screen is in none of them (`Shared::drawn_over`), or the ReShade menu is open, the presenter hides its window (not judged while the game draws ReShade effects itself). `TakeGenerated=0` turns this off. With detailed diagnostics on, Ctrl+Shift+D or F10 records these frames while FrameWarp steps aside: one press, a sound, six captures 4.5 s apart from 3 s on, a sound at the end; a second press stops it.

## Camera prediction and diagnostics

[pose.hpp](../src/presenter/pose.hpp) learns the camera response to mouse/controller input and predicts the display camera. [camera_motion.hpp](../src/shared/camera_motion.hpp) handles matrix-derived motion, and [frame_clock.hpp](../src/presenter/frame_clock.hpp) regularizes frame timing when simulation timestamps are unavailable.

Routine diagnostics and log-only measurements are opt-in. Log rotation occurs when diagnostics first open in a run; crash and add-on initialization-failure reports are exceptions.

## Game adapters and the features that need them

FrameWarp is game-agnostic first. What cannot be found generically in one engine comes from an optional [game adapter](game-adapters.md). Two features rely on one: the [viewmodel mask (built in where supported) and the predictive view (optional)](viewmodel-mask-and-predicted-camera.md).
