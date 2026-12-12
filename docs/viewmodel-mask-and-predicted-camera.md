# Viewmodel mask and predicted camera

Two features of this fork, both built for first-person games, both off by default. Each needs something only a
[game adapter](game-adapters.md) can tell. So far there is one adapter, X-Ray (S.T.A.L.K.E.R. Anomaly 1.5.3 with
Screen Space Shaders, Direct3D 11, DLSS), and both features have been checked in game only there.

| | Viewmodel mask | Predicted camera |
|---|---|---|
| Problem it solves | A rim of old background round the weapon on a quick turn | The warp has to cover a lot: uncovered screen edges, a displaced picture |
| How | Keeps the weapon by its exact outline | Makes the game render closer to the camera that will be shown |
| Panel | Warp > "Exact weapon/hands outline", under "Keep still" | Camera motion > "Predicted camera" |
| `[FrameWarp]` keys | `ViewmodelMask` | `PredictCamera`, `PredictStrength`, `PredictHorizon` |
| Needs from the adapter | `kCapFirstPerson` | `kCapInputFeed` |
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

## The predicted camera

A game frame is shown some time after the game read the mouse for it. Normally the warp covers that whole gap. Here
the game is fed the movement the mouse is expected to make during the gap, so the frame is rendered near where it
will be shown, and the warp covers only the prediction's error.

1. **The prediction:** the raw mouse's speed over the last 16 ms × the horizon × the strength. Nothing is smoothed or
   capped on purpose: a smoothed version turned more evenly by the numbers and looked choppier.
2. **At each of the game's mouse reads** ([input_feed.cpp](../src/addon/input_feed.cpp),
   [input_feed.hpp](../src/shared/input_feed.hpp)): the add-on changes the read so that the total the game is ahead by
   matches the prediction. When the mouse stops, the next reads give it back.
3. **In the presenter** ([pose.hpp](../src/presenter/pose.hpp)): what was fed goes into the camera model's mouse
   history, so the model still learns the true gain, and is taken out of every camera shown. What you see follows
   your mouse, not the game's lead.
4. **The horizon (auto):** the median, over about 2 s, of how far past its frame's input cutoff the shown camera is.
   It follows the latency mode. A mode that shows a camera between past frames has nothing to predict.

Nothing is fed while the camera does not follow the mouse (menus), before the mouse gain is learned, or while the
presenter is silent; what was fed is given back. While the ReShade menu is open the reads are left untouched. Pitch is
not fed beyond 75° up or down.

**The trade:** the game's own camera really is ahead of your hand while you turn, so anything the game does with it
(aim, hit tests) leads by the prediction until you stop.

**Single-player only.** It changes the input the game reads. An anti-cheat can reasonably treat that as cheating.

## How they interact

They are independent switches with separate data paths, and either works without the other.

- The predicted camera makes the warp smaller, so there is less background to uncover round the weapon and at the
  screen's edges.
- The viewmodel mask cleans up the weapon's edge for whatever warp is left, including movement (walking, strafing),
  which the predicted camera does not touch.
- The predicted camera does nothing to the weapon itself: it is locked to the camera either way.
- Both rely on the camera model and on the adapter being trusted (see [game adapters](game-adapters.md)).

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
