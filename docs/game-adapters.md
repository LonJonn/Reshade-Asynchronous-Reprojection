# Game adapters

LARR finds what it needs by itself and checks it before using it. An adapter is for what cannot be found that
way in one engine. It only **classifies** what the game does (this draw is the weapon, the HUD starts here); the
generic code does every copy, replay and warp. Without a matching adapter, none of its ReShade events are registered,
so it costs other games nothing.

## The layers

Each layer knows only those above it. A second Unreal 5 game should need a new last row, not a copy of the third.

| Layer | Knows of | Where |
|---|---|---|
| Core | no game and no engine | `src/addon`, `src/presenter`, `src/shared` |
| Toolkit | no engine: rules and an observer that an adapter puts to use | `adapters/toolkit` |
| Engine | one engine, given a description of the game's build | `adapters/unreal5/unreal5_*`, `adapters/xray/xray_*`, `adapters/creation/creation*` |
| Game | the exe's name, class names, byte signatures, marks, settings' names | `adapters/unreal5/stalker2*`, `adapters/creation/fallout4*`; for Anomaly in `adapters/xray` |

The core never asks for a game's executable. The adapter table in `host.cpp` is the only place that names games to it. What the core
does differently for one game is in that adapter's **traits** (`GameTraits`), all off for any other game:

| Trait | Effect | On for |
|---|---|---|
| `keeps_extra_devices` | graphics devices the game makes beside its own are kept alive | S.T.A.L.K.E.R. 2 |

Traits go by the game alone. `Adapter=off` does not take them away, and an adapter forced on another game does not bring them.

| File ([src/addon/adapters](../src/addon/adapters)) | What it is |
|---|---|
| `adapter.hpp` | The interface: `GameAdapter`, `AdapterDescriptor`, `GameTraits`, `AdapterEvent` (plain values, no ReShade types), `Capability` |
| `host_logic.hpp` | Which adapter and traits the game gets, whether the adapter is trusted, which capabilities are on (no ReShade; unit-tested) |
| `host.cpp` | The adapter table, the ReShade events turned into `AdapterEvent`, the hand-over to the producer |
| `plane_source.hpp` | The first-person mark on Direct3D 12: copying it, measuring it, asking the adapter to judge |
| `toolkit/rtti.hpp` | Finding a C++ class's function table by its name in the exe |
| **Toolkit** | |
| `toolkit/view.hpp` | A view, rotations, the turn of a view (the world's up axis is an argument: `Up::kY` or `Up::kZ`) |
| `toolkit/aim.hpp` | `ExactGain`, `ZoomGain`, `AimTime`, `Ledger`, the pending pitch and `axis_turn`: the mouse and the aim |
| `toolkit/bytes.hpp` | The exe as mapped, byte patterns written as text, strings by their contents |
| `toolkit/images.hpp` | `ViewCheck` (the engine's view against the camera received) and `Pairing` (which image shows which view) |
| `toolkit/scene_check.hpp` | `SceneCheck`: whether the renderer holds the hands where they were sent |
| `toolkit/play_check.hpp` | `PlayCheck`: whether the player is in play, with or without knowing of a body |
| `toolkit/first_person.*` | `FirstPersonPlane`: judges a mark, or a gap in depth, from the host's measurements (centimetres) |
| `toolkit/mouse_observer.*` | The foreground mouse observer, for any game with raw mouse input |
| `toolkit/table_hook.hpp` | Replacing one entry of a function table, and putting it back |
| `toolkit/mouse_capture.hpp` | Whether the engine holds the mouse, from `Evidence` the adapter may give |
| **Unreal 5** | |
| `unreal5/unreal5_engine.hpp` | `Description`, finding the engine by it, reading its view and its components' places |
| `unreal5/unreal5_view.*` | The live side: the probe, the exact view and mouse, the view turn |
| **S.T.A.L.K.E.R. 2** | |
| `unreal5/stalker2.*` | What it offers, the hands' mark with its evidence, its traits |
| `unreal5/stalker2_build.hpp` | The `Description` of its Unreal 5.5.4 build |
| **Creation Engine (Fallout 4)** | |
| `creation/creation.*` | HUD and hands from the draws |
| `creation/creation_engine.hpp`, `creation/creation_view.*` | Finding the engine; its camera, mouse and view turn |
| `creation/fallout4.*`, `creation/fallout4_build.hpp` | The game's part and the `Description` of 1.11.240 |
| **X-Ray (Anomaly)** | |
| `xray/xray.*` | The adapter: the worked example |
| `xray/xray_input.*` | Its mouse hook (DirectInput 8), and that as evidence for the mouse observer |
| `xray/xray_view.*`, `xray_view_math.hpp`, `xray_view_layout.hpp` | Its view turn: hooks on engine virtual functions |

## What needs an adapter, and why

| What | Why the core cannot find it by itself |
|---|---|
| Where the HUD starts (`kCapHud`) | The core looks for it (Streamline's HUD-less picture, `ui_layer`, HUD learning). An adapter is needed where the scene and the HUD share one target and only the order of the engine's own passes tells them apart. |
| The hands and weapon (`kCapFirstPerson`) | They are ordinary draws. What marks them, a depth range, a stencil value or a bit in a G-buffer target, is each engine's own choice. Distance alone takes a near wall for a hand. A trial without an adapter, `HandsByMotion=2`: the gap in depth behind them, proven by motion (`presenter/detect/near_layer.hpp`). |
| When the game reads the mouse (`kCapInputFeed`) | Only a hook at the engine's own read, or the engine's aim, shows which counts are already in an image. From outside, only the delay as a whole can be fitted. |
| The view turn (`kCapViewTurn`) | The camera must be turned after gameplay has used it and before culling and drawing. That is one function inside the engine. The hands hang on the camera and must be turned with it, so the engine's objects must be known too. |
| The exact aim, gain and pending pitch | They are in the engine's memory. The core can only fit the camera's motion to the mouse. |
| Whether the player is in play, behind an opaque menu | The core holds the picture by itself where the camera ignores the mouse (`presenter/detect/play_judge.hpp`). A hidden world whose camera does follow the mouse looks like play from outside: only the engine shows that the player has no body, or that the aim stands still. |
| The engine's own camera (`kCapDirectCamera`) | Mostly a saving. The core searches constant buffers for a camera, proves it against the motion vectors and follows it (Anomaly without its adapter: on all frames that moved, off by 0.00 of the motion). It takes some seconds of looking around first, some 0.4 ms of the presenter's time a game frame, and a frame it cannot prove is estimated. An adapter has it from the first frame and knows cuts. |
| The foreground mouse (`kCapForegroundMouse`) | The observer itself knows no engine. It hooks a message thread inside the game's process, though, which an anti-cheat may take for an attack. The core never does that to a game it does not know: an adapter vouches for a single-player game without one. |
| Who holds the mouse (`mouse_capture::Evidence`) | A visible Windows cursor does not always mean a menu (X-Ray never updates it for its own). Only the engine's reads show who gets the mouse. |
| The traits | Each was found necessary, or was measured, in one game only. |

What needs none: the camera where Streamline hands it over or the search finds it, and with it the scenery behind the hands, marks and moving
people and vehicles; the HUD-less picture where Streamline hands it over or, on Direct3D 11, the HUD is drawn onto the finished picture; depth, motion vectors, the picture's timing, the
fitted mouse gain, and the warp itself.

## Capabilities

| Capability | The adapter tells | Offered by |
|---|---|---|
| `kCapHud` | where the game starts drawing its HUD (Direct3D 11 only) | X-Ray, Fallout 4 |
| `kCapFirstPerson` | which draws are the hands and weapon, and their depth range; on Direct3D 12 the value that marks them (`PlaneSignal`) | all three |
| `kCapInputFeed` | where the game reads the mouse (observed, not changed) | all three |
| `kCapViewTurn` | how to turn only the rendered camera | all three |
| `kCapForegroundMouse` | the game's own raw mouse input, observed as it arrives | all three |
| `kCapDirectCamera` | the engine's own world view and projection, followed without camera search or fitting | X-Ray, Fallout 4 |

What the first two and the view turn are for: [viewmodel mask and predictive view](viewmodel-mask-and-predicted-camera.md).

Each can be switched off in `[LARR]`: `AdapterHud=0`, `AdapterFirstPerson=0`, `AdapterInputFeed=0`, `AdapterViewTurn=0`,
`AdapterForegroundMouse=0`, `AdapterDirectCamera=0`. The panel's *Adapter* tab has the same switches. They work while the game runs, except
that what was off at the start comes on after a restart.
`Adapter=off` disables adapters; `Adapter=<id>` forces one on a game it does not match.

### What a trusted adapter spares the game's render thread (E030)

- **Draw filter.** After each bind and viewport the host asks `draws_matter(context)`. Draws on a context where the
  adapter has no use for them are stopped before any lock or event. X-Ray uses only a back buffer bound (the HUD) or
  the near viewport (first person). `needs_target_details() == false` spares every target description at binds.
- **Generic HUD paths.** While the adapter gives the HUD (`kCapHud`, trusted), ui_layer's own Direct3D 11 discovery
  stands aside (`ui_layer_aside.hpp`) and HUD learning is paused. On probation after a resize, after being let go
  or when switched off, discovery resumes from a fresh start.

## Trust

The host checks HUD and first-person evidence separately. The HUD uses
`end_frame()`. First-person replay requires matching immediate draws and a
valid depth interval. Each rule qualifies after 30 confirmed frames and
detaches after 10 contradictions in its last 60 observations. Missing
evidence leaves the rule unchanged. A swap-chain reset restarts probation
for rules that have not detached.

The input hook checks for a relative mouse. The view hook also checks
the camera layout, buffered reads, fitted sensitivity and presenter state.
A failed view check cannot authorize changing input. A fault caught by
the host disables all adapter output for the run.

**An adapter's own HUD-less copy is believed as it is** (`SlotMeta::hudless_exact`). One the core finds is rejected when it differs from the
picture over more than half the screen, as another frame's; the black surround of a scope does that on a wide screen.

**How see-through the HUD is** can only be bounded from the two pictures. Where every HUD draw blends source alpha over one minus source alpha, alpha
included (`AdapterEvent::keeps_opacity`), the finished picture's alpha tells it: say `kOpacityKept` at the present. X-Ray does.
Check it against the true opacity first (two captured frames, scenery changed under a still HUD: 1 - frame's change / scenery's change), not by
whether an opacity fits: an alpha left at 1 always fits "solid". Fallout 4's panels are 10-50% solid with an alpha of 1, so it does not say it.

## What an adapter tells of the mouse

Each image is told when the mouse was last read into its aim (`CameraUpdate::aim_qpc`), the turn per count, and how far its camera's pitch lags
the aim, whether the view is turned or not. The presenter times the image by that read (`EngineClock`). `ExactFrameTime=0`, or the panel's
*Exact mouse timing*, goes back.

**The turn per count** is the aim's change over the counts taken in the same view; two measurements must agree (`ExactGain`). A zoom changes it
at once, and not in proportion to the magnification: Fallout 4's scope magnifies 6 times and turns 10 times less. `ZoomGain` remembers it by
the zoom at rest. X-Ray's is worked out from the field of view.

**Signs.** `turn_per_count` and `pending_pitch` are in the presenter's sense, not the engine's own angles. A wrong sign makes the picture turn
against the hand.

| | Above 0 means | So told |
|---|---|---|
| `turn_per_count[0]`, camera received in left-handed axes (Unreal, X-Ray, any estimated camera) | turning right | above 0 |
| `turn_per_count[0]`, camera received in right-handed axes (right = forward x up: Requiem's from Streamline) | turning left | below 0 |
| `turn_per_count[1]`, any axes | looking up; counts grow downwards | below 0, unless the player inverts it |
| `pending_pitch`, any axes | the aim is higher than the image's camera | either |

What counts is the camera the presenter **receives** (`sources.csv`), not the engine's. `signals.py` in Research's `automation` says which it is
from a recorded session.

**Without an adapter** the same is learned from the game's camera against the raw mouse counts (`MouseClock`), used once proven and dropped on
contradiction. `LearnedFrameTime=0` turns it off. The wait from read to image is learned in frames of the game, not in time; where the game marks
its simulation's start and the read is that mark, only the turn per count is learned. Not learned: an estimated camera, and under the game's
frame generation. `ZoomLaw` (E142) keeps the turn per count found at each field of view the picture rests at. Where all of them follow one rule (by the
angle, by its tangent, or the same at every zoom) it holds for any other zoom and while the view is on its way; otherwise each zoom's own is taken up
again when the view comes to rest there. Before anything is known, only a zoom of 1.5 times or more is guessed, by its angle.

## The three adapters

### S.T.A.L.K.E.R. 2 (Unreal 5.5.4, Direct3D 12)

Camera and HUD-less picture come from Streamline and are not offered again. Nothing is told from draws (`needs_draw_events`), so the game's
recording threads pay nothing.

- **Hooks:** `ULocalPlayer::CalcSceneView` and the `GetProjectionData` inside it, through `UGSCLocalPlayer`'s function table. Offsets are looked up by
  class and property name. A mismatch ends the probe with its reason in `ReShade.log`. `stalker2_engine_tests <exe>` runs the finding without the game.
- **The turn:** the rotation `GetProjectionData` returns, only inside `CalcSceneView`. Culling, shadows and Streamline's constants follow it. What
  `CalcSceneView` hands its caller stays as it was, so aiming never sees the turn.
- **Hands and weapon** are ordinary meshes in the world. After the view is made the adapter writes each part's turned place, calls the engine's
  `SendRenderTransform_Concurrent`, and puts the places back. Lights and effects have a send function of their own and stay with the true aim.
- **Proof before use:** Streamline's camera agrees with the engine's view, the images are told apart, and the renderer holds the hands where they
  were sent (`SceneCheck`). If it stops following, the turn is off for the run.
- **Which image is which:** Streamline's constants come about two views late. `Pairing` tells each image's view by its turned camera and frame number.
  An image that may be turned and is not surely one goes out as one without a camera.
- **Not turned:** another view target than the player's pawn, a camera away from the aim, a cut, a zoom on its way, no first-person body.
- `stalker2_turn_tests` runs the real hooks on a made-up game; with a recorded `stalker2_view.csv` it also checks the turn per count.

### Fallout 4 (Creation Engine 1.11.240, Direct3D 11)

- **Hooks:** `NiCamera::UpdateWorldData` in its function table, and `GetRawInputData` in the exe's import table.
- **The camera:** the world's is told from the first-person one by its near plane and by being updated three times a frame. In a scope it is updated
  twice, so once known it is kept while it is updated at all. Other threads update cameras too: only the one that reads the mouse counts.
- **The turn:** the camera is turned as it is updated and put back at Present, after checking that it is still a camera and holds what was written.
- **Hands and weapon** are posed for the unturned view but drawn through the turned one. Their own camera constants get the game's view back as they
  are written (`constants_written`).

### X-Ray (Anomaly, Direct3D 11)

The worked example. The mouse is read through DirectInput 8, the view turned at the engine's own render call, and the hands have matrices of their
own. How the turn is checked: [predictive view](viewmodel-mask-and-predicted-camera.md#predictive-view).

## Whether the player is in play

In a menu, a loading screen or a fixed-camera cutscene the picture must not be turned with the mouse. Two sources say so:

- **The adapter**, where its engine tells: `input_feed::set_game_play` with `kPlayOn` or `kPlayNot`. Its word always stands.
- **The presenter itself** otherwise (`kPlayUnknown`, E065, `presenter/detect/play_judge.hpp`): the mouse went at least 40 counts sideways and the
  camera has neither turned nor moved 0.15 s and 4 images later. The first image whose camera turns or moves ends it.
  `HoldMenus=0` in `[LARR]` switches it off.

What only an adapter can tell: a hidden world whose camera **does follow the mouse** behind an opaque menu (S.T.A.L.K.E.R. 2's main menu and
first loading screen). To the camera and the mouse that is play. Nor does the presenter tell a menu over a world that goes on moving, or a
cutscene whose camera moves. An adapter for a game with such screens should set the state.

## Writing one for another game

This is the code side. What to look for, in which order, and how to prove it is in Research, `research/adapter-guide.md`.

For another **Unreal 5** game, write a `Description` as in `stalker2_build.hpp`: the names, the functions' first bytes and the slots of
its build. Give it to `unreal5_view::start`, and register the same `unreal5_view` functions. Only 5.5.4 has been tried: where another
version lays out the view or the scene differently, the live checks keep the turn off. For **another engine**, start from the toolkit and
`xray.cpp`, or `creation*` for one without Streamline.

### 1. Look at a frame

Turn on "Record detailed diagnostics" (*Advanced > Recording*) and press Ctrl+Shift+D in game, or
use "Capture in 5 seconds" below it, which presses it for you while you play.
`LARR\logs\ui_probe_<n>.txt` lists the frame's draws in order: render targets and sizes, viewport depth ranges,
depth test and write, pixel shader hashes, copies, clears and where the upscaler ran. Take captures with and without
a weapon out, with the upscaler on and off, and in a menu. From them, find:

- **First person:** what sets the weapon's draws apart. X-Ray: viewport 0's `MaxDepth` is 0.02. Fallout 4: 0.01.
- **HUD:** the first draw of the HUD, and on which target.
- **Order:** whether a full-resolution weapon draw exists. The viewmodel mask only takes draws at the back buffer's
  size.

**The hands' mark, Direct3D 12 (E067).** Many engines write some value only on the hands and weapon. LARR does not look for it by
itself: a wrong mask is worse than none, and one game's evidence is no rule. A tool proposes it from captures.

1. In `[LARR]` of `ReShade.ini` set `HandsMarkProbe=1`, turn on "Record detailed diagnostics" and restart the game. The probe works in any
   Direct3D 12 game whose DLSS or FSR LARR sees. It only reads, but it listens to every draw: set it back to 0 afterwards. It
   has not been tried in a game with Direct3D 12's enhanced barriers; if the game crashes on the press, that is the first suspect.
2. Press Ctrl+Shift+D (or take timed captures) once per shot, always **while turning**, and in at least one in a fast turn:
   - each kind of weapon and tool, aimed and not, and a knife or bare hands (three shots at least);
   - one with nothing in the hands and no hands in view;
   - one with somebody walking in view, one beside a pickup or door, one looking down at your own legs.
3. Run `python tools/analysis/hands_mark_search.py LARR\captures\fp_probe_1.fwp LARR\captures\fp_probe_2.fwp ...` (needs numpy). It is not told what
   the shots show: it goes by which pixels stay put while the scenery moves.

Reading the result:

- **PROPOSED**: the value was on what the camera carries, and on nothing else, in every shot. `AdapterFirstPersonSignal=` is the signal as text;
  put it into the adapter's `PlaneSignal` (or `[LARR]`, if the adapter reads that setting). Without an adapter it does nothing.
  What the shots do not rule out is listed below it. Judge it with `FirstPersonPlane`, which drops a mark that fails in play.
- **no proposal**: with the reason. "Fits in two frames" asks for a faster turn. "Nothing the game writes ..." can mean that the game has no such
  mark, that a cockpit or your legs turned along without it, or that the probe did not catch the plane.

`tools/analysis/fp_probe_report.py` lists the draws of the same files and works out the jitter's sign, given what each shot shows.

### 2. Implement `GameAdapter`

Add `adapters/<engine>.hpp` and `.cpp`:

```cpp
class MyAdapter final : public GameAdapter {
public:
    std::uint32_t capabilities() const override { return kCapFirstPerson; }
    void on_event(const AdapterEvent& e, Output& out) override;   // track state; say what was seen
    Verdict end_frame() override;                                 // confirm, contradict or not seen
    void reset() override;                                        // forget everything learned about the frame
    bool first_person_draw(const AdapterEvent& e) const override; // the draw just passed to on_event
    bool first_person_depth(float& lo, float& hi) const override; // as the depth buffer stores it
};
bool my_matches(const GameInfo& game);          // cheap and static: the exe's name, files beside it
std::unique_ptr<GameAdapter> my_create();
```

Rules:

- Events come from the game's threads, one at a time (the host locks). Track state **per context**
  (`e.context`); Direct3D 11 deferred contexts are marked `e.deferred`, and their order is not the GPU's.
- Never make the host skip or change a game's draw.
- Forget resources on `kDestroyResource`: handles are reused.
- Keep to plain values, so a test can replay events into the adapter.

### 3. Register it

- In `host.cpp`, add a function like `stalker2()` that fills an `AdapterDescriptor`: id, name for the panel, `matches`, `create`,
  `short_name` (the panel's tab), and only the hooks and traits the game needs. Add it to `table()`.
- Add the `.cpp` to the add-on's and `adapter_tests`' sources in `CMakeLists.txt`.

### 4. Mouse reads and view turn (optional)

Only for a single-player game that reads the mouse **once a frame and applies it at once**, with no smoothing.

Write an `install` function (the descriptor's `install_input_feed`; return `nullptr` on success, else why not) that
hooks the game's mouse read to **observe** it: pass every read on unchanged, and note what the game read and when
while `fw::input_feed::observe_reads()` says a turn can use it. The view turn (`install_view_turn`, `kCapViewTurn`)
then asks `fw::input_feed::view_target` once per rendered image for the turn: the counts the game has not read yet
plus the forecast. It turns only the rendered camera and restores it before the UI. Hook only the mouse, and only
relative movement. See `xray_input.cpp` and `xray_view.cpp`.

Never change what the game reads.

### 4b. Foreground mouse (optional)

Windows merges raw mouse input for a background receiver, the presenter's own registration, into reports about 8 ms apart. The foreground game
gets every report. An adapter whose game takes raw input in its own process can offer `kCapForegroundMouse` (descriptor:
`install_foreground_mouse`, `remove_foreground_mouse`) with the toolkit's observer (`mouse_observer::install`). It puts a thread-specific
`WH_GETMESSAGE` hook on the thread the game's `WM_INPUT` reaches, reads each message as it is removed, and passes it on untouched. It never
registers or consumes anything, and follows the game's registration when that is remade.

The presenter picks the source (`presenter/input/mouse_arbiter.hpp`, whose comments and tests hold the rules). It takes the foreground source only at a rest and
only once it delivers sooner than the background's, so a game that pumps its input once a frame keeps the background source. It gives it
up when the game loses the focus, or the observer goes silent, re-hooks or lags. Neither repeated nor stale counts reach the pose.
*Advanced > Timing and input* and the presenter's log say which is in use and why. `tests/pipeline/foreground_mouse_tests.cpp` runs the observer on a real registration;
`FW_TEST_MOUSE_MOVES=1` adds injected moves that briefly move the cursor.

### 5. Test

- `tests/adapters/toolkit_tests.cpp`: the toolkit's rules, without an engine.
- `tests/adapters/adapter_tests.cpp`: feed synthetic events; check what is classified, and when trust is given and lost.
- In game: *Adapter details* in the panel's *Adapter* tab shows the adapter's name, state, capabilities, and weapon outline counters. Turn
  the camera for a minute before judging the predictive view, so the mouse gain is learned.

## What belongs in an adapter

Put there only what is true of one engine or game: which draws, which shader, which depth range, which input API
call. If a rule could hold for any game, try it in the generic module instead, and keep the adapter to hints for it. If it could hold for
any engine but needs something only an adapter knows, it belongs in the toolkit.
A threshold tuned on one game counts as specific to it.
