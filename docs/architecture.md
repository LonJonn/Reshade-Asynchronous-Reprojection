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

Defaults come from `default_settings` in [producer.cpp](../src/addon/transport/producer.cpp) and runtime setup in [main.cpp](../src/presenter/app/main.cpp). Which of them are saved, under which key and on which page is one table, [settings_store.hpp](../src/addon/panel/settings_store.hpp), with the rules
for what an update keeps, renames and drops. A setting is shown only if it is a matter of taste or costs something the player can notice; what LARR
can decide is no setting at all. The pages are in [panel.cpp](../src/addon/panel/panel.cpp), the Lab page (`Lab=1` in `[LARR]`) in
[lab.cpp](../src/addon/panel/lab.cpp).

| Setting/path | Current default |
|---|---|
| Warp engine | NVIDIA Latewarp 310.7 (only warp; NVIDIA RTX GPU required). |
| Scenery behind the weapon | Automatic: remembered from earlier frames where [fill_rule.hpp](../src/shared/fill_rule.hpp) finds all it needs ([fill_behind.hpp](../src/presenter/render/fill_behind.hpp)). Also with the hands found by their layer of depth and a camera LARR found, without an adapter. The memory's light is changed every game frame by what the scenery round the hands did. Trial on the *Lab* page (`infill_weapon`): as before E148 (one correction where it comes out), or Latewarp alone. |
| The screen's edges in a turn | Always: after Latewarp the picture is stretched over the strip the game's frame does not reach, where Latewarp repeats the frame ([edge_fill.hpp](../src/presenter/render/edge_fill.hpp)). The HUD and hands stay where they are; a HUD that LARR does not have apart from the picture is stretched with it. Trial on the *Lab* page (`infill_edges`): off. |
| Marks on things in the world | On (`carry_marks = 1`): dots, prompts and names in the HUD layer that move with the scenery are laid on it, with the game's camera, the adapter's, or one the search found and this frame's motion proves ([world_marks.hpp](../src/presenter/render/world_marks.hpp)). Not in a menu over the whole screen. |
| Fallbacks said | Always: a part asked for in play and missing for half a second is in the log with its reason and length ([dropout.hpp](../src/shared/dropout.hpp)). A new part gets its own `Dropout`. |
| Things that move by themselves | Off (`carry_objects = 0`, trial): moved on between game frames by the game's vector less the camera's motion (a camera as for marks), in the picture and depth Latewarp is given ([object_motion.hpp](../src/presenter/render/object_motion.hpp)). Latewarp itself ignores its motion vectors, and shows the backbuffer unwarped where the view shifts a pixel by less than about 0.4 px. |
| Menus and loading screens | Shown unwarped where the adapter says the player is not in play, or [play_judge.hpp](../src/presenter/detect/play_judge.hpp) finds that the camera ignores the mouse. |
| Follow share | On; input-driven and other camera motion are distinguished (feeds the generic no-warp mask). |
| Camera latency | *Balanced* (`auto_prediction = 6`, [balanced_time.hpp](../src/presenter/camera/balanced_time.hpp)): as new as it can be without uncovering what the game has not drawn. *Fastest* (5): the camera of this moment. |
| Movement between game frames | Glides over the whole game frame (`PoseModel::shown_movement`). Turns are always reprojected. |
| Present lead | Automatic ([present_lead.hpp](../src/presenter/pacing/present_lead.hpp)). |
| ReShade effects on output | On (`reshade_on_output = 1`); takes effect when the presenter starts. |
| Detailed diagnostics | Off unless enabled or forced by `DiagnosticsOn=1`. |

### NVIDIA Latewarp 310.7 verification and fallback

[nvidia_hybrid.hpp](../src/presenter/latewarp/nvidia_hybrid.hpp) selects and verifies `nvngx_latewarp.dll` in `choose_latewarp()`:
1. `FW_LATEWARP_DIR` (if set, it alone is checked).
2. `nvngx_latewarp.dll` beside `LARRPresenter.exe` (only if version >= 310.7 and SHA-256 matches `kLatewarp310_7Sha256`; another version there is passed over).
3. Bounded ancestor search (`find_permanent_latewarp_310_7_dir`, up to 6 parent folders) for `Data/dependencies/latewarp/310.7/nvngx_latewarp.dll`.

The loaded module is verified again after NGX initialization and first evaluation (`verify_latewarp_module`, `is_shadowed_by_adjacent_dll`).

[latewarp_state.hpp](../src/presenter/latewarp/latewarp_state.hpp) manages failure fallback:
* **`unavailable`** (missing or wrong DLL, version 310.2, SHA-256 mismatch, unsupported GPU, init failure, or rejected module): the presenter hides its overlay so the game's own picture shows unwarped, logs the reason, and publishes it to `PresenterStatus::message` (`latewarp = 1`).
* **`failed`** (3 consecutive evaluation failures): the overlay hides and retries after 1, 2, 5, 10, then every 30 s, or immediately on resize or toggling reprojection off and on.

### HUD and mask routing

`decide_nvidia_hybrid()` in [nvidia_hybrid.hpp](../src/presenter/latewarp/nvidia_hybrid.hpp) chooses what mask Latewarp receives on each frame:
* **`kExactViewmodel`**: trusted HUD layers plus the game adapter's exact R8 viewmodel coverage (`kPVmCover`) as `NoWarpMask`. The generic mask build is skipped.
* **`kTrustedHudOnly`**: trusted HUD layers with no viewmodel coverage this frame -> null `NoWarpMask`. The generic mask build is skipped. In a game without an adapter the weapon is then found by its layer of depth (below), until then warped with the scenery. `HandsByMotion=1` builds the generic mask for the weapon alone instead (`kFallbackStandardMask`).
* **`kFallbackStandardMask`**: no trusted HUD layers -> builds the generic no-warp mask (`Renderer::build_no_warp_mask`) from HUD detection/learning, follow-share motion analysis, character rules, and sight-window search (`hold_reticles`).

**The HUD looked for in the picture** (`hud_classify` in [shaders.hpp](../src/presenter/render/shaders.hpp)): a pixel that stays the same while the camera turns is HUD where scenery would have changed. With detail along the turn that shows in the pixel itself. A flat one (E149: the inside of a letter, a bar) counts only where the picture differs both where its scenery would have come from and where it would have gone to, and nothing nearer is at either place: scenery through a gun's sights looks the same way. What the motion vectors call attached to the camera or moving is no HUD, but only the game's own vectors: LARR's are measured on the picture and find every HUD standing still. With those the picture decides, past the weapon's range (64 times the near plane), and nothing is added where the camera's moving or its orbit could hold a character in place.
* **`kStandard`**: no mask.

**The weapon's layer of depth** (automatic where the game hands over its HUD, `hands_way()` in [protocol.hpp](../src/shared/protocol.hpp); elsewhere with `HandsByMotion=2` in `[LARR]`): in a game without an adapter's outline
[near_layer.hpp](../src/presenter/detect/near_layer.hpp) looks for an empty gap in depth behind the nearest things. What is before the gap counts as hands
and weapon once, in 10 frames with a moving camera, it stayed on the screen while the rest went with the camera. From then on it is held at rest too, as
`kPVmCover`, by the same route as an adapter's coverage (`kExactViewmodel`), and the generic mask is not built. The third frame that contradicts it with none
between that proves it, or a missing gap (a wall against the weapon), takes the mask away: the picture is then as without it. With nothing that near the
mask stays on, empty, so hands that come back are in it at once (a frame's depth is judged some frames later). A weapon lags behind as a turn
begins: a layer proven in turns that still looks as when last proven gets ten frames. What 60 frames of turning proved in full is kept in
`LARR\profiles\<game exe>.hands.txt` (version, bin, depth reversed) and held from the next start's first frame on; until a frame has proved it, the first that
contradicts it takes the mask away, and ten of them the file's value too (-1). The calibration's reset leaves it. Each loss is a line in the log with its counts. The scenery behind it is not remembered. Without the game's HUD layers
the layer only corrects the generic mask.

While the game's own frame generation is detected (`presents_total`, `frames_total`, `generation_calls`), the presenter steps aside, hides its overlay, and lets the game's own output show.

## Camera prediction and diagnostics

[pose.hpp](../src/presenter/camera/pose.hpp) learns the camera response to mouse/controller input and predicts the display camera. The camera's position is never predicted: it glides from the frame before the newest to the newest, as far behind the clock as the last 8 frames' delays ask for (`position_wait`). [camera_motion.hpp](../src/shared/camera_motion.hpp) handles matrix-derived motion, and [frame_clock.hpp](../src/presenter/pacing/frame_clock.hpp) regularizes frame timing when simulation timestamps are unavailable.

Which camera a refresh shows ([shown_camera.hpp](../src/presenter/camera/shown_camera.hpp)) and when an image's mouse was read ([frame_times.hpp](../src/presenter/input/frame_times.hpp)) are apart from the presenter's loop, so [made_up_games.cpp](../tests/presenter/made_up_games.cpp) can play games that do not exist through the same code. A fault only a real game showed becomes a property there (`struct Game`).

**LARR watches itself** ([self_check.hpp](../src/presenter/camera/self_check.hpp), E146). Beside its own camera every refresh also has [the plain one](../src/presenter/camera/plain_camera.hpp), which glides from the game's last image but one to its last and uses nothing learned, not even the images' times. Both are held against the measures of the made-up games. Where LARR's own breaks one in three of four stretches of turning or walking and the plain one, over the same refreshes, breaks it less than half as often, the plain one is shown, faded in over half a second. LARR's own goes on unseen and comes back after eight sound stretches, twice as many each further time. `WeaponCheck` does the like for hands found by their layer of depth: lost and found ten times in 30 s, they are held by their motion for two minutes, then four. The panel shows either (`PresenterStatus::self_check`), and [fault_record.hpp](../src/presenter/app/fault_record.hpp) writes the last 50 s to `logs/self_check/<time>`. It does not see a HUD that moves or a picture that is wrong but even.

**The picture watch** (E149, changes nothing shown) looks for those, at every image with detailed diagnostics and else now and then. The game's next image tells what LARR should have shown before it came. [picture_watch.cpp](../src/presenter/render/picture_watch.cpp) keeps a small copy of each image's brightness with what of it was held, turns it to the next image's camera as the warp does, and measures on tiles how far that is from the new image, and how far each other way would have been: all turned, all still, turned further, turned less. [picture_judge.hpp](../src/presenter/detect/picture_judge.hpp) calls a tile wrong only where another way was clearly nearer, so what no way explains (light, smoke, people) is no fault. Each tile keeps its own share of images, as what stays on the screen is wrong in the same place whatever passes under it. Three bad stretches of 40 turning images out of four make a line in the log (some 2 to 4 s of play), `picture_watch.csv` has every image, and [watch_files.hpp](../src/presenter/app/watch_files.hpp) saves the first image that shows it as `picture_watch_<n>_<fault>.bmp`: as shown, as the game had it, how far apart, at most 8 a run. It judges by LARR's own turn of the small copy, not by Latewarp's output, says nothing while the view stands still, and cannot tell someone the player keeps in view for seconds from a HUD.

**In regular play** the same watch only takes a look now and then ([light_check.hpp](../src/presenter/detect/light_check.hpp)): 160 turning images, the first time after a minute of play and then every five minutes. Between looks it has no textures and nothing on the GPU, and while the view stands still a look waits. A fault is looked at again after 45 s. Only one that two looks in a row name is told: the panel says what and where and asks for a recording (`PresenterStatus::self_check`, with the place in its upper bits), and `logs/self_check/<time>` gets the last 50 s and `picture.bmp`. Two sound looks in a row take the word back. Each look is a line in the log. In the test game `LightCheck=<seconds>` (with `TestBench=1`) shortens the times.

Routine diagnostics and log-only measurements are opt-in. Log rotation occurs when diagnostics first open in a run; crash and add-on initialization-failure reports are exceptions.

## Game adapters and the features that need them

What cannot be found generically in one engine comes from an optional [game adapter](game-adapters.md). The [viewmodel mask and the predictive view](viewmodel-mask-and-predicted-camera.md) both rely on one.
