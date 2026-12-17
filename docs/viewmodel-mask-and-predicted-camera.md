# Viewmodel mask and predicted camera

Two features of this fork, both built for first-person games, both off by default. Each needs something only a
[game adapter](game-adapters.md) can tell. So far there is one adapter, X-Ray (S.T.A.L.K.E.R. Anomaly 1.5.3 with
Screen Space Shaders, Direct3D 11, DLSS), and the protocol 108 camera changes still need in-game validation.

| | Viewmodel mask | Predicted camera |
|---|---|---|
| Problem it solves | A rim of old background round the weapon on a quick turn | The warp has to cover a lot: uncovered screen edges, a displaced picture |
| How | Keeps the weapon by its exact outline | Makes the game render closer to the camera that will be shown |
| Panel | Warp > "Exact weapon/hands outline", under "Keep still" | Camera motion > "Camera update" |
| `[FrameWarp]` keys | `ViewmodelMask` | `CameraUpdate`, `PredictStrength`, `PredictHorizon` |
| Needs from the adapter | `kCapFirstPerson` | `kCapInputFeed` and, for a view update, `kCapViewTurn` |
| Debug details | Debug section: outline views, draw counts, GPU time | Debug section: reads, fed, missed |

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

It needs XPAR's own engine and the continuous warp, and works with the forward splat and with overscan. A frame whose
coverage would be incomplete (more than 256 first-person draws, or stream output bound) hands nothing over, and the
warp runs as without the mask.

The weapon is held as the game's frame has it. Its own sway and animation therefore step at the game's frame rate.

GPU timing includes each replay and the resolve. A full 256-draw frame
uses 257 timestamp pairs. Incomplete and disjoint samples are excluded.

## Camera update

Protocol 108 requires matching add-on and presenter builds. The new
`CameraUpdate` key defaults to 0. Old `PredictCamera` and `PredictViewOnly`
values cannot enable a mode.

| Value | Panel | What changes |
|---|---|---|
| 0 | Off | Ordinary XPAR camera |
| 1 | Late view | Render uses measured, unread relative mouse counts |
| 2 | Predictive view | Adds an estimate for the remaining time to display |
| 3 | Legacy mouse input | Changes game input explicitly and repays its balance on subsequent reads |

X-Ray peeks at the buffered mouse once per render. Missing, stale or
overflowed reads skip the update. The two view modes leave input alone,
including when hooks, layout discovery or sensitivity learning fail.
Switching away from legacy repays any outstanding input before turning.

Prediction adds speed times the remaining horizon times strength.
`PredictHorizon` uses milliseconds, with zero selecting the presenter's
median horizon. `PredictReportTimes` selects report intervals or the
fixed 16 ms window. Reports older than 12 ms and axis reversals suppress
forecasting. Predictive view also eases the forecast on each axis when the
mouse slows or stops, with no setting. It compares the last two spans of
about 8 ms of reports. The forecast is unchanged at 85% or more of the
earlier speed and gone at half. It also fades when the next report is
overdue, from 3 ms or 1.25 report intervals, and is gone by two intervals
or 12 ms. Steady or faster motion, rests and spans with too few counts keep
the full forecast. Late view and legacy input are unchanged. Optional `PredictUseMargin` subtracts the angular width of
active overscan from the forecast. Neither strength nor the margin
reduces measured input.

The adapter saves the original and rendered orientations with one frame
token. A dry frame must show one unique producer token between Begin and
End before turns are allowed. Missing or ambiguous tokens restart that
check. It restores the camera before UI rendering and retains the rendered
transform for motion history. [The presenter](../src/presenter/camera_update.hpp)
uses their relative rotation to recover the game pose even in an estimated
world coordinate system. It learns from that pose and warps from the image's
rendered pose. Only legacy changes enter the fed-count ring.

For Anomaly, the adapter checks the world and HUD transforms, the saved
camera and the inverse matrices before allowing a turn. X-Ray can store
the projection inverse using its affine 4×3 calculation. The full world
transform still needs a matching 4×4 inverse. A missing or ambiguous
match leaves the camera untouched. ReShade.log reports the failing check
and whether validation stopped for the session.

To verify activation, select a view mode, close the menu, turn the camera
and reopen the menu. The counters show how many source frames used each
kind of turn since selection. A predictive request can produce a late turn
when there is no forecast. A ready input feed alone does not confirm a turn.

Enable detailed diagnostics for paired trials. Join `sources.csv` and
`outputs.csv` by `run_id` and source `frame` to output `shown_frame`.
The latest ingested frame can differ from the shown frame. Read `requested`,
`active` and `reason` (FeedReason in [protocol.hpp](../src/shared/protocol.hpp))
on each row. Turns are radians. Source rows include read, render and latest
raw report QPC ticks, unread and forecast counts, timing choice and the
overscan fraction used. Outputs also identify the warp engine, applied
overscan and latency mode (-1 when no warp ran). A requested mode with no applied turn is inactive.
Repeated unpaired frames require checking hook ordering before assessing
quality. A run ID is the producer session, distinct from an offline test ID.

**Single-player only.** It changes the input the game reads, or the game's memory. An anti-cheat can reasonably treat
either as cheating.

## How they interact

They are independent switches with separate data paths, and either works without the other.

- A good prediction can make the warp smaller, so there is less background to uncover round the weapon and at the
  screen's edges.
- The viewmodel mask cleans up the weapon's edge for whatever warp is left, including movement (walking, strafing),
  which the predicted camera does not touch.
- The predicted camera does nothing to the weapon itself: it is locked to the camera either way.
- The host evaluates the two capabilities independently (see [game adapters](game-adapters.md)).

**The camera glide** ([pose.hpp](../src/presenter/pose.hpp), `PoseModel::glide`) came with the predicted camera but
applies to **every game, with both features off**. Past the newest game frame, the camera's own motion now comes from
input already given, not from the last frame's speed carried on, which overshot quick pans and pulled back. The fit
also tries smoothing times of 5, 10 and 20 ms.

## Making them work in all games

What is already game-independent: the whole presenter side (warp, character mask, camera model, horizon), the
coverage replay (Direct3D 11), and the feed's decision at a read. What is game-specific is *finding out*: which draws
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

### Predicted camera

1. **Input hooks as generic modules.** DirectInput 8, Raw Input (`GetRawInputData` / `GetRawInputBuffer`), XInput for
   sticks. These are Windows APIs, not engine internals: only the DirectInput hook exists, inside the X-Ray adapter.
2. **Decide eligibility automatically.** The feed is safe when the game reads the mouse once a frame and applies it
   at once. A hook can count the reads per frame, and the camera model already fits the game's smoothing. A game that
   smooths its camera would spread the fed counts over later frames; it should stay off there.
3. **Keep it opt-in** even then, because of the anti-cheat risk.

## Tests

`pipeline_tests` (cut, hold, split, forward splat, overscan), `d3d11_tests` (the coverage replay), `adapter_tests`
(the X-Ray rules and trust) and `pose_tests` (the feed against a simulated game, and the glide).
