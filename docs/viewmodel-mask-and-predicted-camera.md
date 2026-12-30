# Viewmodel mask and predictive view

Two features for first-person games. Each needs hints that only a [game adapter](game-adapters.md) can give.

| | Viewmodel mask | Predictive view |
|---|---|---|
| Problem it solves | A rim of old background round the weapon on a quick turn | The warp has to cover a lot: uncovered screen edges, a displaced picture |
| How | Passes the weapon's exact R8 coverage to NVIDIA Latewarp as `NoWarpMask` | Makes the game render closer to the camera that will be shown |
| Default | On wherever the adapter supports it | Off |
| Panel | *Adapter* tab: *Exact weapon outline* under *What the adapter provides* | *Feel* tab: *Turn the view ahead of the game*, then *Strength*, *Look ahead* and *Exact mouse timing* |
| `[LARR]` keys | `AdapterFirstPerson` | `CameraUpdate`, `PredictStrength`, `PredictHorizon`, `ExactFrameTime` (kept on an update) |
| Needs from the adapter | `kCapFirstPerson` | `kCapInputFeed` (observing the reads) and `kCapViewTurn` |

Either works without the other. A good forecast leaves less background to uncover; the mask cleans the weapon's edge for whatever warp is left,
walking included, which the predictive view does not touch.

## The viewmodel mask

The hands and weapon move with the camera, so the warp must leave them where they are while the world moves behind them. Found from the
game's depth, the weapon's edge is only as exact as the rendered resolution, and an upscaler mixes background into its outer pixels.

1. **In the game, Direct3D 11:** every draw the adapter calls first-person is drawn once more into an 8x multisampled coverage target at the
   screen's size ([viewmodel_cover.cpp](../src/addon/viewmodel/viewmodel_cover.cpp)). Only draws at the back buffer's size can be taken. Direct3D 12: below.
2. **With the frame:** that coverage (`Tex::kViewmodel`) and the depth range the models are drawn in (`SlotMeta::fp_depth`) go to the presenter.
3. **In the presenter** ([nvidia_hybrid.hpp](../src/presenter/latewarp/nvidia_hybrid.hpp)): with trusted HUD layers (`HybridMaskMode::kExactViewmodel`) the coverage
   is Latewarp's `NoWarpMask` and no generic mask is built. `fp_depth` also gives the motion analysis its first-person slice.

No adapter, one on probation, a menu, or no weapon out: the frame goes the ordinary way. So does one whose coverage would be
incomplete (more than 256 first-person draws, bound stream output). *Adapter details* says why the mask is not in use, and what the replay costs.
The weapon's own sway and animation step at the game's frame rate. Vulkan has neither way yet.

### The scenery behind the hands

*Remember the scenery behind the weapon* (`FillBehindWeapon`: 0 off, else automatic, the default) starts in any game whose frames bring all of this for
30 frames in a row (`shared/fill_rule.hpp`): the exact mask, the HUD-less picture, the HUD as a layer (taken from the two pictures or the game's
own), depth, the game's own camera confirmed by its motion, no generated frames, and video memory to spare. The panel and the log say what is
missing. On Direct3D 11 two more pixels round the mask are not remembered: an upscaler smears the hands' colour that far.

### Direct3D 12: a plane the game writes, or distance

A command list's bound state cannot be read back, so the draws cannot safely be recorded again. Instead `viewmodel_cover12` turns something
each rendered pixel already has into the coverage. `adapters/plane_source.hpp` measures it on each frame against the depth and motion, and hands
nothing over until 30 turning frames confirm that it stands with the camera. An adapter names one of three sources (`PlaneSignal`):

- **The stencil, or some bits of a G-buffer target.** One value marks the models, exact per rendered pixel.
- **Distance** (`kDepth`): whatever lies nearer than an empty gap in the frame's distances. **Not exact**: it knows how far a thing is, not what it is.

S.T.A.L.K.E.R. 2 marks its hands and weapon itself: bit 0x40 in the alpha of the base pass's third target. `host.cpp` copies that target as the
base pass ends; later in the frame the engine writes it again and the mark is mostly gone. Only marks within 64 cm are covered. If they move
with the scenery, or leave out more than they mark, for several frames, they are given up for the run.

Distance stands in for a frame without a copy, and once the marks are given up. It gives no mask when the gap is under 1.41 times the distance
(against a wall, tall grass), when the weapon reaches past 28.5 cm and no turn has yet shown that it stands with the camera, or when near
pixels move with the scenery. The choice rests on numbers two or three frames old, so each frame also checks itself on the GPU.

To look for such a mark in another game or version: [Game adapters](game-adapters.md#1-look-at-a-frame). `AdapterFirstPersonSignal` in `[LARR]` names
another signal, `depth` for distance.

## Predictive view

`CameraUpdate` is 2 for on, 0 for off; anything else in an old file is taken as off. What the game reads is not changed by it (only the trial *Turn the view ahead through the mouse* does that, see below): the hook notes each
mouse read and passes it on. Missing, stale or overflowed reads skip the frame.

The view is turned by the unread counts plus a forecast: speed times the remaining horizon times strength. `PredictHorizon` is in milliseconds, 0 for
the presenter's median. The speed comes from the reports' own times. Reports older than 12 ms and reversals give no forecast; it eases when the
mouse slows, and fades when the next report is overdue. The unread counts are never reduced by strength. A frame without a forecast still
renders them (`late` in the panel's counters and recordings).

Each adapter turns the camera at its engine's own place and puts it back ([the three](game-adapters.md#the-three-adapters)). In X-Ray the original and rendered
orientations are saved with one frame token, and a dry frame must show one unique token between Begin and End before turns are allowed. The world
and HUD transforms, the saved camera and the inverse matrices are checked first; a missing or ambiguous match leaves the camera alone, and
`ReShade.log` says which check failed. [camera_update.hpp](../src/presenter/camera/camera_update.hpp) recovers the game's pose from the relative rotation, learns from
that, and warps from the image's rendered pose.

To see that it works: tick it, close the menu, turn, and reopen the menu. *Adapter details* counts the frames with a forecast and with only the unread
input. In recordings, join `sources.csv` and `outputs.csv` by `run_id` and source `frame` to `shown_frame`, and read `requested`, `active` and `reason`
(`FeedReason` in [protocol.hpp](../src/shared/protocol.hpp)). Turns are radians. The `overscan_*` columns are always 0; the `fed_*` ones are 0 but for
the mouse lead below: the counts lent when that image's mouse was read (sources.csv), and radians (outputs.csv).

**Single-player only.** It hooks the game's input reads and changes the camera in memory for the render. An anti-cheat can take either for cheating.

## The mouse lead (trial, off by default)

`MouseLead=1` (E140): the same turn without an adapter, made by the game itself. At the game's own mouse reads
([mouse_lead.cpp](../src/addon/camera/mouse_lead.cpp)) it is lent forecast movement, in whole counts. The books are one number an axis: what the game was
given beyond the hand. Each read moves it to the newest forecast, so nothing adds up, and it returns to 0 when the mouse stops.

- **Reads it can use:** raw input (message by message or buffered) and DirectInput 8. Not the pointer's position nor window messages, two ways at
  once, or a device that tells positions: refused, with the reason in the panel. Nothing is sent to Windows or another program.
- **Nothing is lent** while a mouse button is held and 250 ms after (the read that brings the button takes everything back before it), in menus, out
  of the foreground, while the camera does not follow the mouse, before the turn per count is learned, beside an adapter's own view turn (that one
  wins), without a live presenter, or with an anti-cheat in the process.
- **How far:** as the shown camera runs ahead, `MouseLeadMs` at most, and 5 degrees. At 0 (the default) it is learned
  ([lead_strength.hpp](../src/presenter/input/lead_strength.hpp)): every 8 ms the forecast for twelve distances is kept and later held against the hand's
  own movement. The strength is where (what the picture is still short of the camera shown)² + 9 × (how far the aim was off the hand)² is least, over the
  last minute of turning. The 9 comes from one player's choice in one session (13 ms, after trying 20 to 27). 13 ms until 500 looks are in; kept in
  the profile's `.lead.txt`.
- **Off:** no hook is put in until it is first switched on in a session; switched off again, reads pass as they are.
- The presenter gets the lent counts of each read through a mapping of its own ([mouse_lead.hpp](../src/shared/mouse_lead.hpp)) and takes them out of
  the aim, as with a view an adapter turned (camera mode `mouse`).
- **Known limit:** a zoom or a shot by a key while turning finds something lent. A zoom then leaves an error in the aim for good.

## Tests

`latewarp_hybrid_tests` (mask routing), `d3d11_tests` (coverage replay), `viewmodel_cover12_tests` (the Direct3D 12 plane), `fill_behind_tests`,
`adapter_tests` (rules, trust, `CameraUpdate` values), `pose_tests` (speed, easing, glide), `stalker2_turn_tests` and `creation_view_tests` (the view turn on
made-up games).
