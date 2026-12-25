# Viewmodel mask and predicted camera

Two features built for first-person games. Each needs hints that only an optional
[game adapter](game-adapters.md) can provide. The source tree has two: X-Ray
(`src/addon/adapters/xray.cpp`, the worked example) and S.T.A.L.K.E.R. 2 (`stalker2.cpp`).

| | Viewmodel mask | Predictive view |
|---|---|---|
| Problem it solves | A rim of old background round the weapon on a quick turn | The warp has to cover a lot: uncovered screen edges, a displaced picture |
| How | Passes the weapon's exact R8 coverage to NVIDIA Latewarp as `NoWarpMask` | Makes the game render closer to the camera that will be shown |
| Default | On wherever the adapter supports it | Off |
| Panel (*Adapter* tab) | *Exact weapon outline* (applies after a restart) | *Turn the view ahead of the game*, then *Strength*, *Look ahead* and *Exact mouse timing* |
| `[FrameWarp]` keys | `AdapterFirstPerson`. An old `ViewmodelMask` is ignored | `CameraUpdate`, `PredictStrength`, `PredictHorizon`, `ExactFrameTime` |
| Needs from the adapter | `kCapFirstPerson` | `kCapInputFeed` (observing the reads) and `kCapViewTurn` |
| *Adapter details* in that tab | Draw or plane counts, GPU time, presenter warps | Last turn and forecast |

## The viewmodel mask

The first-person hands and weapon move with the camera, so the warp must leave them where they are
while the world moves behind them. Found from the game's depth, the weapon's edge is only as exact
as the rendered resolution, and an upscaler's soft edge mixes background into its outer pixels.

1. **In the game** (Direct3D 11; for Direct3D 12 see [below](#direct3d-12-a-plane-the-game-writes-or-distance-e044-e048)): every draw the adapter calls first-person is drawn once more into an 8x
   multisampled coverage target at the screen's size ([viewmodel_cover.cpp](../src/addon/viewmodel_cover.cpp)).
   The resolved R8 texture says how much of each pixel the weapon covers.
2. **With the frame:** that coverage (`Tex::kViewmodel`) and the depth range the first-person models
   are drawn in (`SlotMeta::fp_depth`) go to the presenter.
3. **In the presenter** ([renderer.hpp](../src/presenter/renderer.hpp),
   [nvidia_hybrid.hpp](../src/presenter/nvidia_hybrid.hpp)):
   - **Latewarp `NoWarpMask`:** when trusted HUD layers are present and the frame has exact coverage
     (`HybridMaskMode::kExactViewmodel`), `Renderer::viewmodel_cover_mask` (`kPVmCover`) is passed
     directly to NVIDIA Latewarp as its `NoWarpMask`, and the generic mask build is skipped.
   - **Character source:** `fp_depth` also supplies the first-person depth slice for motion analysis
     (`character_source == 2`).

The add-on turns the replay on while reprojection is enabled and the adapter offers `kCapFirstPerson`
(enabled, first-person detection not detached, and adapter not faulted). In every other case it falls
back gracefully: no adapter, `AdapterFirstPerson=0`, an adapter still on probation, a menu, or no
weapon out (in which case trusted HUD frames use `HybridMaskMode::kTrustedHudOnly` with a null mask,
or `kFallbackStandardMask` when no trusted HUD layers are present). A frame whose coverage would be
incomplete hands nothing over either (for example more than 256 first-person draws or bound stream
output). *Adapter details* shows why the mask is not in use.

On Direct3D 11 each first-person draw replayed costs GPU time in the game (shown in *Adapter details*).
GPU timing includes each replay and the resolve; a full 256-draw frame uses 257 timestamp pairs,
excluding incomplete and disjoint samples.

The weapon is held as the game's frame has it; its own sway and animation step at the game's frame
rate.

### The scenery behind the hands (E049, E064)

*Remember the scenery behind the weapon* (`FillBehindWeapon`: 0 off, else automatic, the default) is used in any game whose
frames bring all of this for 30 frames in a row (`shared/fill_rule.hpp`): the exact mask, the HUD-less picture, the HUD as a
layer (taken from the two pictures or the game's own), depth, the game's own camera confirmed by its motion, no generated
frames, and video memory to spare. The panel and the log say what is missing. The memory guard's first step switches it off.
On Direct3D 11 the mask ends at the hands' own edge, so two more pixels round it are not remembered: an upscaler smears the
hands' colour that far.

### Direct3D 12: a plane the game writes, or distance (E044, E048)

On Direct3D 12 the draws cannot safely be recorded again: a command list's bound state cannot be read back. Instead
`viewmodel_cover12` turns something each rendered pixel already has into the coverage. `adapters/plane_source.hpp` measures it on
each frame against the depth and motion, and hands nothing over until 30 turning frames confirm that it stands with the camera.
An adapter names one of three sources (`PlaneSignal`):

- **Its stencil, or some bits of a G-buffer target.** One value of it marks the models. This is exact per rendered pixel.
  On test frames the edge lies 0.23 output pixels off on average with the jitter's sign known.
- **Distance** (`kDepth`). Whatever lies nearer than an empty gap in the frame's distances is marked. This is **not exact**: it knows
  how far a thing is, not what it is. The edge follows the rendered resolution, so antialiased pixels do not get their true share.

S.T.A.L.K.E.R. 2 marks its hands and weapon itself (E052, `adapters/stalker2.cpp`, judged by `adapters/toolkit/first_person.cpp`): bit 0x40 in the alpha of the base
pass's third target. `host.cpp` copies that target as the base pass ends, when it becomes readable; later in the frame the engine
writes it again and the mark is mostly gone. Only marks within 64 cm are covered, and each frame checks on the GPU that nearly all of
its marks are that near. If the marks move with the scenery, or leave out more than they mark, for several frames, they are given up.
What sets the bit in the engine is not known; the evidence is six probe files of one session.

Distance stands in for a frame without a copy, and for the rest of the run once the marks are given up. By distance there is no
mask, and the frame goes the ordinary way, when:

- the gap is under 1.41 times the distance: up against a wall, or tall grass around the weapon;
- the weapon reaches past 28.5 cm (the captures: 16 at the hip, 26 aimed) and no turn has shown yet that it stands with the camera;
- near pixels move with the scenery, or something past the gap stands with the camera too;
- four measurements in a row have not yet found the gap.

The choice is made from numbers two or three frames old, so each frame also checks itself on the GPU: something in the gap, or a third
more marked than before, and that frame's coverage comes out empty.

To look for such a mark again (another version of the game, or another game), use the probe and `tools/hands_mark_search.py` as in
[Game adapters](game-adapters.md#1-look-at-a-frame). For the jitter's sign, also run
`tools/fp_probe_report.py --first-person-only <file>=hands|none ...` on the `FrameWarp\captures\fp_probe_<n>.fwp` files. It prints an
`AdapterFirstPersonSignal` line for `[FrameWarp]`, or says what is missing. The same words go into `kSignal`, one line, to make it
the default. The tool scores the last copy of each target in a file; an earlier one can hold a mark the last has lost.
`AdapterFirstPersonSignal=depth` goes back to distance, and `AdapterFirstPerson=0` (the panel's "Exact weapon outline")
turns the mask off.

## Predictive view

`CameraUpdate` stores whether it is on. Its value does not reset on an update, and neither do
`PredictStrength`, `PredictHorizon` and `ExactFrameTime`.

| Saved value | Meaning since E020 |
|---|---|
| 0 | Off: the ordinary camera. The add-on installs no hooks on the game's input or camera |
| 2 | Predictive view: the render uses the unread mouse counts plus a forecast up to the display time |
| 1 (old Late view), 3 (old legacy mouse input), anything else | Off. The add-on writes 0 back on loading |

The settings below it appear only while the box is ticked. Old `PredictUseMargin` and
`PredictReportTimes` keys are ignored, and old `PredictCamera` and `PredictViewOnly` values cannot
select a mode.

X-Ray peeks at the buffered mouse once per render. Missing, stale or overflowed reads skip the
update. What the game reads is never changed: the DirectInput hook only notes the buffered reads and
passes them on, including when hooks, layout discovery or sensitivity learning fail. Legacy mouse
input was retired with the `GetDeviceState` hook, the fed-count ring and the pose model's
compensation for fed counts.

Prediction adds speed times the remaining horizon times strength. `PredictHorizon` uses milliseconds,
with zero selecting the presenter's median horizon. Speed comes from the reports' own times (with a
fixed 16 ms fallback only if report times are out of order). Reports older than 12 ms and axis
reversals suppress forecasting. Predictive view also eases the forecast on each axis when the mouse
slows or stops by comparing the last two ~8 ms spans of reports, and fades when the next report is
overdue (from 3 ms or 1.25 report intervals, gone by two intervals or 12 ms). Measured unread input
is never reduced by strength.

A predictive frame without a forecast still renders the unread counts (`late` in the panel's counters
and recordings). This happens when nothing is left of the horizon, there is no recent report, or
strength is 0.

The adapter saves the original and rendered orientations with one frame token. A dry frame must show
one unique producer token between Begin and End before turns are allowed; missing or ambiguous tokens
restart that check. It restores the camera before UI rendering and retains the rendered transform for
motion history. [camera_update.hpp](../src/presenter/camera_update.hpp) uses their relative rotation
to recover the game pose even in an estimated world coordinate system, learns from that pose, and
warps from the image's rendered pose.

In the X-Ray adapter, the world and HUD transforms, saved camera, and inverse matrices are checked
before allowing a turn (supporting the affine 4×3 projection inverse alongside a full 4×4 world
inverse). A missing or ambiguous match leaves the camera untouched, and `ReShade.log` reports the
failing check.

To verify activation, tick *Turn the view ahead of the game*, close the menu, turn the camera and reopen
the menu. *Adapter details* shows how many source frames used a forecast and how many used only the unread input since
selection.

Enable detailed diagnostics for paired trials. Join `sources.csv` and `outputs.csv` by `run_id` and
source `frame` to output `shown_frame`. Read `requested`, `active` and `reason` (`FeedReason` in
[protocol.hpp](../src/shared/protocol.hpp)) on each row. Turns are radians. The `fed_x`, `fed_y`,
`fed_yaw`, `fed_pitch`, `overscan_shown`, `overscan_on`, and mouse `fed` columns stay for the
recordings' layout and are 0.

**Single-player only.** It hooks the game's input reads and changes the game's camera in memory for
the render. An anti-cheat can reasonably treat either as cheating.

## How they interact

They have separate data paths, and either works without the other.

- A good forecast reduces the warp angle, leaving less background to uncover round the weapon and at
  the screen's edges.
- The viewmodel mask cleans up the weapon's edge for whatever warp is left, including movement
  (walking, strafing), which the predictive view does not touch.
- The predictive view does nothing to the weapon itself: it is locked to the camera either way.
- The host evaluates the two capabilities independently (see [game adapters](game-adapters.md)).

**The camera glide** ([pose.hpp](../src/presenter/pose.hpp), `PoseModel::glide`) applies to every
game even with both features off: past the newest game frame, the camera's motion comes from input
already given rather than carrying the last frame's speed forward.

## Making them work in all games

What is already game-independent: the presenter side (Latewarp mask routing, camera model, horizon),
the Direct3D 11 coverage replay, the Direct3D 12 plane copy, and the forecast decision at render time. What is game-specific is
identifying which draws (or which value in a plane) are the weapon and where the game reads the mouse.
None of the ideas below has been built:

### Viewmodel mask

1. **Find first-person draws generically** (for example watching for a small `MaxDepth` viewport or a
   depth clear before weapon draws).
2. **Games without a full-resolution weapon draw** (replaying render-resolution weapon draws with a
   scaled viewport and un-jittering).
3. **Vulkan** (neither a replay nor a plane copy yet).

### Predictive view

1. **Generic observers of the game's mouse reads** (DirectInput 8, Raw Input). A view turn still needs the
   engine's camera (`kCapViewTurn`).
2. **Automatic eligibility checks** (counting mouse reads per frame and checking fitted camera
   smoothing), kept opt-in due to anti-cheat risk.

## Tests

`latewarp_hybrid_tests` (310.7 verification and `HybridMaskMode` routing), `latewarp_mask_tests`
(GPU verification of 310.7 `NoWarpMask` and trusted HUD semantics; run serially with
`--latewarp-dir`), `latewarp_state_tests` (unavailable/failed fallback and retry backoff),
`d3d11_tests` (coverage replay), `viewmodel_cover12_tests` (the Direct3D 12 plane),
`fill_behind_tests` (the scenery behind the hands), `adapter_tests` (X-Ray rules, trust, and `CameraUpdate` values),
`pose_tests` (report-time speed, easing/braking, glide), and `pipeline_tests`.
