# Viewmodel mask and predicted camera

Two features of this fork, both built for first-person games. Each needs something only a
[game adapter](game-adapters.md) can tell. So far there is one adapter, X-Ray (S.T.A.L.K.E.R. Anomaly 1.5.3 with
Screen Space Shaders, Direct3D 11, DLSS), and the protocol 108 camera changes still need in-game validation.

| | Viewmodel mask | Predictive view |
|---|---|---|
| Problem it solves | A rim of old background round the weapon on a quick turn | The warp has to cover a lot: uncovered screen edges, a displaced picture |
| How | Keeps the weapon by its exact outline | Makes the game render closer to the camera that will be shown |
| Default | Built in wherever the adapter supports it, with no setting | Off |
| Panel | None. Debug > "Weapon outline view" shows it | Camera motion > "Predictive view", then strength and horizon |
| `[FrameWarp]` keys | None. An old `ViewmodelMask` is ignored | `CameraUpdate`, `PredictStrength`, `PredictHorizon` |
| Needs from the adapter | `kCapFirstPerson` | `kCapInputFeed` (observing the reads) and `kCapViewTurn` |
| Debug details | Debug section: outline view, draw counts, GPU time | Debug section: last turn and forecast |

E020 simplified both. The mask is no longer a choice, and the old `ViewmodelMask=0` no longer turns it off. The
camera update keeps a single choice, Predictive view. Late view and legacy mouse input are gone. The speed always comes
from report times, and active overscan is always used before forecasting.

## The viewmodel mask

The first-person hands and weapon move with the camera, so the warp must leave them where they are while the world
moves behind them. Found from the game's depth, the weapon's edge is only as exact as the rendered resolution, and
the upscaler's soft edge mixes background into its outer pixels. Those pixels then stay put with stale background in
them.

1. **In the game:** every draw the adapter calls first-person is drawn once more into an 8x multisampled coverage
   target at the screen's size ([viewmodel_cover.cpp](../src/addon/viewmodel_cover.cpp)). The result says how much of
   each pixel the weapon covers.
2. **With the frame:** that coverage and the depth range the first-person models are drawn in go to the presenter.
3. **In the warp** ([renderer.cpp](../src/presenter/renderer.cpp)):
   - **cut:** the warp field does not pull across the outline;
   - **hold:** a wholly covered pixel is the game frame's own pixel;
   - **split:** an edge pixel is taken apart into weapon and background, and the background part is replaced by the
     warped world;
   - **character mask:** the same depth slice replaces "Keep still"'s estimate of the weapon from motion, so every
     pass that reads the mask gets the exact shape.

It needs XPAR's own engine and the continuous warp, and works with the forward splat and with overscan. The add-on
turns it on while the adapter offers `kCapFirstPerson` (switched on, first-person detection not given up and the adapter
not faulted). The replay runs only while reprojection is on with XPAR's own engine. In every other case it falls back
gracefully: no adapter, the NVIDIA Latewarp engine, `AdapterFirstPerson=0`, an adapter still being checked, a menu or
no weapon out. A frame whose coverage would be incomplete hands nothing over either, for example more than 256
first-person draws or bound stream output. Such frames warp as they would without the mask. Debug shows why the mask
is not in use.

Being on by default costs GPU time in the game for each first-person draw replayed (see Debug, and the timing below).
DLSS and Screen Space Shaders are unchanged: Anomaly with SSS draws the hands after DLSS at the screen's size, which is
what the replay takes.

The weapon is held as the game's frame has it. Its own sway and animation therefore step at the game's frame rate.

GPU timing includes each replay and the resolve. A full 256-draw frame
uses 257 timestamp pairs. Incomplete and disjoint samples are excluded.

## Predictive view

`CameraUpdate` stores the panel's single choice. Its value does not reset on an update, and neither do
`PredictStrength` and `PredictHorizon`.

| Saved value | Meaning since E020 |
|---|---|
| 0 | Off: the ordinary XPAR camera. The add-on installs no hooks on the game's input or camera |
| 2 | Predictive view: the render uses the unread mouse counts plus a forecast up to the display time |
| 1 (old Late view), 3 (old legacy mouse input), anything else | Off. The add-on writes 0 back on loading |

Strength and horizon appear only while the box is ticked. Old `PredictUseMargin` and `PredictReportTimes` keys are
ignored, and old `PredictCamera` and `PredictViewOnly` values cannot select a mode.

X-Ray peeks at the buffered mouse once per render. Missing, stale or overflowed reads skip the update. What the game
reads is never changed: the DirectInput hook only notes the buffered reads and passes them on, including when hooks,
layout discovery or sensitivity learning fail. Legacy mouse input changed the game's reads and repaid its balance
later. It was retired with the `GetDeviceState` hook, the fed-count ring and the pose model's compensation for fed
counts.

Prediction adds speed times the remaining horizon times strength. `PredictHorizon` uses milliseconds, with zero
selecting the presenter's median horizon. The speed always comes from the reports' own times. The fixed 16 ms window
is used only when report times are out of order, which has not been seen. In the E008 replay, report times reduced
mean forecast error from 9.85 to 9.59 counts. Reports older than 12 ms and axis reversals suppress forecasting.
Predictive view also eases the forecast on each axis when the mouse slows or stops. It compares the last two spans
of about 8 ms of reports. The forecast is unchanged at 85% or more of the earlier speed and gone at half. It also
fades when the next report is overdue, from 3 ms or 1.25 report intervals, and is gone by two intervals or 12 ms.
Steady or faster motion, rests and spans with too few counts keep the full forecast. Neither strength nor any margin
reduces measured input.

A predictive frame without a forecast still renders the unread counts. This is the internal late fallback, shown as
`late` in the panel's counters and the recordings. It happens with nothing left of the horizon, no recent report,
strength 0 or a forecast inside the overscan margin.

**Overscan before forecasting** is automatic. While the presenter is showing an overscan crop
(`overscan_state` 1: own engine, continuous warp, not the low-resolution path), the forecast is cut by the margin's
angle. The game has already rendered a turn within the margin, and the warp shows it as rendered. Applying only the
forecast beyond the margin leaves less lead to overshoot at a stop. Caveats:

- The margin is used only while overscan is in use. When it is merely requested (state 2), the frame is shown whole
  or overscan is 0%, the full forecast applies.
- Margin used for the forecast is no longer slack for an under-predicted turn. A turn faster than forecast reaches the
  rendered edge sooner than it would with the full forecast and the same overscan.
- The margin's size comes from the user's overscan setting. If the game's field of view was not raised to match, the
  crop is still real rendered pixels but the shown view is zoomed in.
- This has not yet been measured live. The E008 replay used no overscan reduction.

The adapter saves the original and rendered orientations with one frame
token. A dry frame must show one unique producer token between Begin and
End before turns are allowed. Missing or ambiguous tokens restart that
check. It restores the camera before UI rendering and retains the rendered
transform for motion history. [The presenter](../src/presenter/camera_update.hpp)
uses their relative rotation to recover the game pose even in an estimated
world coordinate system. It learns from that pose and warps from the image's
rendered pose.

For Anomaly, the adapter checks the world and HUD transforms, the saved
camera and the inverse matrices before allowing a turn. X-Ray can store
the projection inverse using its affine 4×3 calculation. The full world
transform still needs a matching 4×4 inverse. A missing or ambiguous
match leaves the camera untouched. ReShade.log reports the failing check
and whether validation stopped for the session.

To verify activation, tick Predictive view, close the menu, turn the camera
and reopen the menu. The counters show how many source frames used a forecast
and how many used only the unread input since selection. A ready input path
alone does not confirm a turn.

Enable detailed diagnostics for paired trials. Join `sources.csv` and
`outputs.csv` by `run_id` and source `frame` to output `shown_frame`.
The latest ingested frame can differ from the shown frame. Read `requested`,
`active` and `reason` (FeedReason in [protocol.hpp](../src/shared/protocol.hpp))
on each row. Turns are radians. Source rows include read, render and latest
raw report QPC ticks, unread and forecast counts, timing choice (always 1, report times) and the
overscan fraction used. Outputs also identify the warp engine, applied
overscan and latency mode (-1 when no warp ran). A requested mode with no applied turn is inactive.
The `fed_x`, `fed_y`, `fed_yaw`, `fed_pitch` and mouse `fed` columns stay for the recordings' layout and are always 0.
Repeated unpaired frames require checking hook ordering before assessing
quality. A run ID is the producer session, distinct from an offline test ID.

**Single-player only.** It hooks the game's input reads and changes the game's camera in memory for the render. An
anti-cheat can reasonably treat either as cheating.

## How they interact

They have separate data paths, and either works without the other.

- A good forecast can make the warp smaller, so there is less background to uncover round the weapon and at the
  screen's edges.
- The viewmodel mask cleans up the weapon's edge for whatever warp is left, including movement (walking, strafing),
  which the predictive view does not touch.
- The predictive view does nothing to the weapon itself: it is locked to the camera either way.
- The host evaluates the two capabilities independently (see [game adapters](game-adapters.md)).

**The camera glide** ([pose.hpp](../src/presenter/pose.hpp), `PoseModel::glide`) came with the predicted camera but
applies to **every game, with both features off**. Past the newest game frame, the camera's own motion now comes from
input already given, not from the last frame's speed carried on, which overshot quick pans and pulled back. The fit
also tries smoothing times of 5, 10 and 20 ms.

## Making them work in all games

What is already game-independent: the whole presenter side (warp, character mask, camera model, horizon), the
coverage replay (Direct3D 11), and the forecast's decision at a render. What is game-specific is *finding out*: which draws
are the weapon, and where the game reads the mouse. None of the ideas below has been built or tried.

### Viewmodel mask

1. **Find first-person draws generically.** Some engines squash the weapon into the near end of the depth range with
   the viewport, as X-Ray does; a detector could watch for a small `MaxDepth` viewport on draws into the scene. Others
   clear depth and draw with a second camera (detectable from the clear), or only change the vertex shader's
   projection (no state to detect; this needs an adapter or a depth-histogram guess). Check each engine with a frame
   capture. The presenter could also find a separate near band in the depth alone, but that gives the rendered
   resolution's edge, not an exact outline.
2. **Games without a full-resolution weapon draw.** The replay only takes draws at the back buffer's size. Anomaly
   with Screen Space Shaders redraws the hands after DLSS; most games with an upscaler draw them once, at the
   rendered resolution. Replaying those with a scaled viewport would give an output-size outline, off by the
   upscaler's sub-pixel jitter unless that is taken out. This is the largest gap.
3. **Direct3D 12 and Vulkan** need their own replay: recorded command lists and pipeline states make it much more
   work than on Direct3D 11.

### Predictive view

1. **Input observers as generic modules.** DirectInput 8, Raw Input (`GetRawInputData` / `GetRawInputBuffer`), XInput
   for sticks. These are Windows APIs, not engine internals: only the DirectInput observer exists, inside the X-Ray
   adapter. A view turn still needs the engine's camera (`kCapViewTurn`).
2. **Decide eligibility automatically.** The view turn is sound when the game reads the mouse once a frame and applies
   it at once. A hook can count the reads per frame, and the camera model already fits the game's smoothing. It should
   stay off in a game that smooths its camera.
3. **Keep it opt-in** even then, because of the anti-cheat risk.

## Tests

`pipeline_tests` (cut, hold, split, forward splat, overscan), `d3d11_tests` (the coverage replay), `adapter_tests`
(the X-Ray rules and trust, the saved `CameraUpdate` values, automatic overscan before forecasting) and `pose_tests`
(the speed from report times and its fallback, the forecast's easing and braking, the glide).
