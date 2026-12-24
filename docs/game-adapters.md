# Game adapters

FrameWarp finds what it needs by itself and checks it before using it. An adapter is for what cannot be found that
way in one engine. It only **classifies** what the game does (this draw is the weapon, the HUD starts here); the
generic code does every copy, replay and warp. Without a matching adapter, none of its ReShade events are registered,
so it costs other games nothing.

| File ([src/addon/adapters](../src/addon/adapters)) | What it is |
|---|---|
| `adapter.hpp` | The interface: `GameAdapter`, `AdapterDescriptor`, `AdapterEvent` (plain values, no ReShade types), `Capability` |
| `host_logic.hpp` | Which adapter the game gets, whether it is trusted, which capabilities are on (no ReShade; unit-tested) |
| `host.cpp` | The adapter table, the ReShade events turned into `AdapterEvent`, the hand-over to the producer |
| `xray.cpp` | The X-Ray adapter: the worked example |
| `stalker2.cpp`, `stalker2_engine.hpp`, `stalker2_view.cpp`, `stalker2_turn.hpp` | The S.T.A.L.K.E.R. 2 adapter: what it offers, finding the engine by name, the mouse, the probe and the view turn |
| `xray_input.cpp` | Its mouse hook (DirectInput 8) |
| `xray_view.cpp`, `xray_view_math.hpp`, `rtti.hpp` | Its view turn: hooks on engine virtual functions |

## Capabilities

| Capability | The adapter tells | Used for | State |
|---|---|---|---|
| `kCapHud` | where the game starts drawing its HUD | the HUD-less picture | Direct3D 11 |
| `kCapFirstPerson` | which draws are the hands and weapon, and their depth range | [the viewmodel mask](viewmodel-mask-and-predicted-camera.md) | Direct3D 11 |
| `kCapInputFeed` | where the game reads the mouse (observed, never changed) | [the predictive view](viewmodel-mask-and-predicted-camera.md) | any API |
| `kCapViewTurn` | how to turn only the rendered camera (with the mouse reads) | the predictive view without moving the game's aim | X-Ray, S.T.A.L.K.E.R. 2 (unproven in play) |
| `kCapForegroundMouse` | the game's own raw mouse input, observed as it arrives (never changed) | every mouse report for the pose and the predictive feed while the game is in the foreground (E022) | X-Ray |
| `kCapDirectCamera` | the engine's own verified world view and projection matrices | follow the game's camera directly without camera search or fitting (E030) | X-Ray |
| `kCapSceneBehind`, `kCapOverlays` | the G-buffer behind the hands, screen-fixed overlays | nothing yet | reserved |

Each can be switched off in `[FrameWarp]`: `AdapterHud=0`, `AdapterFirstPerson=0`, `AdapterInputFeed=0`, `AdapterViewTurn=0`,
`AdapterForegroundMouse=0`, `AdapterDirectCamera=0`. The panel's *Adapter* tab has the same switches; all are read when the game starts.
`Adapter=off` disables adapters; `Adapter=<id>` forces one on a game it does not match.

### What a trusted adapter spares the game's render thread (E030)

- **Draw filter.** After each bind and viewport the host asks `draws_matter(context)`. Draws on a context where the
  adapter has no use for them are stopped before any lock or event. X-Ray uses only a back buffer bound (the HUD) or
  the near viewport (first person). Pipeline binds keep only handles; blend states are looked up for draws passed on.
  `needs_target_details() == false` spares every target description at binds. `AdapterFastEvents=0` passes every draw
  with every detail. The default (`true`, every draw) keeps other adapters unchanged.
- **Generic HUD paths.** While the adapter gives the HUD (`kCapHud`, trusted), ui_layer's own Direct3D 11 discovery
  stands aside (`ui_layer_aside.hpp`) and HUD learning is paused. On probation after a resize, after being let go
  or when switched off, discovery resumes from a fresh start. `HudDiscoveryAside=0` and `HudLearnAside=0` keep
  either running.

With diagnostics on, the log notes each change of what stands aside, and every 600 presents the draws per frame
and how many reached the adapter.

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

## S.T.A.L.K.E.R. 2

`stalker2` matches `Stalker2-Win64-Shipping.exe` (Unreal 5.5.4, Direct3D 12). Its camera and HUD-less picture come from
Streamline and are not offered again. An adapter that offers nothing told from draws gets no draw events
(`needs_draw_events`), so the game's recording threads pay nothing.

- **Foreground mouse:** X-Ray's observer, without the DirectInput evidence. Unreal may take its reports once a frame. The
  presenter then keeps the background source (section 4b).
- **First person:** `Stalker2Adapter` takes an optional classifier (a `GameAdapter`) and passes on only its
  `kCapFirstPerson`. It goes in at `stalker2_create`.
- **Predictive view:** the view and the hands turned together, below. Off until switched on in the panel. Not yet proven in play.

**The probe (E048).** While detailed diagnostics are on, `stalker2_view.cpp` observes `ULocalPlayer::CalcSceneView` and the
`GetProjectionData` inside it, on the game's thread, through `UGSCLocalPlayer`'s function table. It changes nothing in the
engine but those two table entries. `Stalker2Probe=0` in `[FrameWarp]` switches the recording off. The predictive view uses the same two
entries, with or without diagnostics. Offsets are looked up by class and property name in the exe's own tables. Any mismatch ends the probe with
its reason in `ReShade.log` ("S.T.A.L.K.E.R. 2 probe"). The engine's view goes through the same trust rule as an adapter
(`Health`), against Streamline's camera on turning frames only. `stalker2_engine_tests <exe>` runs the
finding on the game's exe without starting it.

**The view turn (E048).** The rotation `GetProjectionData` returns is turned, only inside `CalcSceneView`. Culling, shadows and
Streamline's constants derive from it. The location and rotation `CalcSceneView` hands its caller come from the view point and stay
as they were, so aiming never sees the turn.

- **Hands and weapon.** They are ordinary meshes that follow the camera, so a turn of the view alone would leave them behind. After
  the view is made, still on the game's thread, the adapter writes the turned place of each part, calls the engine's own
  `SendRenderTransform_Concurrent`, and puts the places back before it returns. When turning stops they are sent once more, unturned.
  A part with a send function of its own (a light, an effect) is left alone and stays with the true aim.
- **Proof before use.** Nothing turns until Streamline's camera has confirmed the engine's view, the images are told apart, and the
  renderer has been seen to hold the hands where they were sent. If it stops following, the turn is off for the run.
- **Gain.** The game does not smooth the mouse. The aim's change over the counts taken in the same view is the exact gain; two
  measurements must agree. Counts that move nothing mean a menu: no turn. The camera's pitch is the aim's one view late, and
  that known part is added to the forecast.
- **Which image is which.** Streamline's constants come about two views late. `Pairing` keeps the views in flight and tells each image's
  by its turned camera and its frame number (`input_feed::bind_image`). An image that may be a turned view and is not surely one
  is not handed over, as an image without a camera.
- **When not.** Another view target than the player's pawn, a camera away from the aim, a cut, a scope moving, no first-person body, or a
  part about to be made again: that view is not turned. The log and the panel give the reason.

**Exact mouse timing (E056).** Turned or not, each image is told when the mouse was last read into its aim (`CameraUpdate::aim_qpc`),
the turn per count, and how far its camera's pitch lags the aim. The presenter times the image by that read instead of when it
came (`EngineClock`). `ExactFrameTime=0` in `[FrameWarp]`, or the checkbox under the predictive view, goes back. Not yet tried in play.

`stalker2_turn_tests` runs the real hooks on a made-up game. With a recorded `stalker2_view.csv` as argument it also checks the gain on it.

## Whether the player is in play

In a menu, a loading screen or a fixed-camera cutscene the picture must not be turned with the mouse. Two sources say so:

- **The adapter**, where its engine tells: `input_feed::set_game_play` with `kPlayOn` or `kPlayNot`. Its word always stands.
- **The presenter itself** otherwise (`kPlayUnknown`, E065, `presenter/play_judge.hpp`): the mouse went at least 40 counts sideways and the
  camera has neither turned nor moved 0.15 s and 4 images later. The first image whose camera turns or moves ends it.
  `HoldMenus=0` in `[FrameWarp]` switches it off.

What only an adapter can tell: a hidden world whose camera **does follow the mouse** behind an opaque menu (S.T.A.L.K.E.R. 2's main menu and
first loading screen). To the camera and the mouse that is play. Nor does the presenter tell a menu over a world that goes on moving, or a
cutscene whose camera moves. An adapter for a game with such screens should set the state.

## Writing one for another game

### 1. Look at a frame

Turn on "Record detailed diagnostics" (Debug section) and press Ctrl+Shift+D in game.
`FrameWarp\logs\ui_probe_<n>.txt` lists the frame's draws in order: render targets and sizes, viewport depth ranges,
depth test and write, pixel shader hashes, copies, clears and where the upscaler ran. Take captures with and without
a weapon out, with the upscaler on and off, and in a menu. From them, find:

- **First person:** what sets the weapon's draws apart. X-Ray: viewport 0's `MaxDepth` is 0.02.
- **HUD:** the first draw of the HUD, and on which target.
- **Order:** whether a full-resolution weapon draw exists. The viewmodel mask only takes draws at the back buffer's
  size.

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

- Add `{"<id>", "<name for the panel>", my_matches, my_create}` (and `short_name`, the panel's tab) to `table()` in `host.cpp`.
- Add the `.cpp` to the add-on's and `adapter_tests`' sources in `CMakeLists.txt`.

### 4. Mouse reads and view turn (optional)

Only for a single-player game that reads the mouse **once a frame and applies it at once**, with no smoothing.

Write an `install` function (the descriptor's `install_input_feed`; return `nullptr` on success, else why not) that
hooks the game's mouse read to **observe** it: pass every read on unchanged, and note what the game read and when
while `fw::input_feed::observe_reads()` says a turn can use it. The view turn (`install_view_turn`, `kCapViewTurn`)
then asks `fw::input_feed::view_target` once per rendered image for the turn: the counts the game has not read yet
plus the forecast. It turns only the rendered camera and restores it before the UI. Hook only the mouse, and only
relative movement. See `xray_input.cpp` and `xray_view.cpp`.

Never change what the game reads. FrameWarp used to add counts to the game's mouse reads ("legacy mouse input"). E020
retired that path.

### 4b. Foreground mouse (optional)

Windows merges raw mouse input for a background receiver - the presenter's own registration - into coarser reports, while
the foreground game gets every report. An adapter whose game takes its mouse from raw input
in its own process can offer `kCapForegroundMouse` (descriptor: `install_foreground_mouse`, `remove_foreground_mouse`). The
X-Ray one (`xray_mouse.cpp`) finds the game's raw mouse registration (`GetRegisteredRawInputDevices`) and puts a
thread-specific `WH_GETMESSAGE` hook on the thread its `WM_INPUT` reaches - in the game's process only, no global hook. It
counts a `WM_INPUT` only as it is removed (`PM_REMOVE`), reads it with `GetRawInputData`, passes it on untouched, and
writes foreground (`RIM_INPUT`) relative motion to its channel (`shared/foreground_mouse.hpp`). It never registers,
re-registers or consumes anything. A maintenance thread follows the registration every 100 ms, because DirectInput drops
and remakes it on focus and menus.

The presenter decides which source to use (`presenter/mouse_arbiter.hpp`), and only it writes the pose's mouse and
`PredictFeed::raw`. It takes the foreground source only at a rest, and only once that source's time-weighted interval
beats the background's. That also catches a game that retrieves its input only once a frame. It gives the source up
mid-movement when the game loses the focus, the observer re-hooks or goes silent, the reader overflows or reports arrive
stale. Neither repeated nor stale counts reach the pose. Every other game, and every failure, keeps the background source.

Once proven, the foreground source stays in use across rests, slow sparse movement and short hitches (E023). Only its
delivery counts after that: the gap before reports that arrive together, never a gap with no movement in it. A
game that keeps reading its input once a frame, for half a second of movement, loses the source at the next rest. A
short background report the foreground has not matched within 12 ms is recovered once, at its own time. The
foreground stays in use, with no back-off. If the foreground reports the same counts later, they are not passed on
again. Only three unmatched background reports in a row, rests included, count as a silent observer. That forces the
background source and starts the back-off. Background counts still owed when a movement ends are absorbed when
they arrive.

The panel (*Advanced > Camera model and input*) shows the source in use, both rates and why the foreground one is not in use. The presenter
log notes each change of source with its reason, each recovery (counts, delay, later matches) and each slow judgement. `tests/mouse_arbiter_tests.cpp` covers the rules; `tests/foreground_mouse_tests.cpp` runs the real
observer on a real registration. Set FW_TEST_MOUSE_MOVES=1 to include injected relative moves that briefly move the cursor.

### 5. Test

- `tests/adapter_tests.cpp`: feed synthetic events; check what is classified, and when trust is given and lost.
- In game: the Debug section shows the adapter's name, state, capabilities, and weapon outline draw/warp counters. Turn
  the camera for a minute before judging the predictive view, so the mouse gain is learned.

## What belongs in an adapter

Put there only what is true of one engine or game: which draws, which shader, which depth range, which input API
call. If a rule could hold for any game, try it in the generic module instead, and keep the adapter to hints for it.
A threshold tuned on one game counts as specific to it.
