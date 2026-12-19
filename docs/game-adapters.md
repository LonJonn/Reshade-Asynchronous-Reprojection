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
| `xray_input.cpp` | Its mouse hook (DirectInput 8) |
| `xray_view.cpp`, `xray_view_math.hpp`, `rtti.hpp` | Its view turn: hooks on engine virtual functions |

## Capabilities

| Capability | The adapter tells | Used for | State |
|---|---|---|---|
| `kCapHud` | where the game starts drawing its HUD | the HUD-less picture | Direct3D 11 |
| `kCapFirstPerson` | which draws are the hands and weapon, and their depth range | [the viewmodel mask](viewmodel-mask-and-predicted-camera.md) | Direct3D 11 |
| `kCapInputFeed` | where the game reads the mouse (observed, never changed) | [the predictive view](viewmodel-mask-and-predicted-camera.md) | any API |
| `kCapViewTurn` | how to turn only the rendered camera (with the mouse reads) | the predictive view without moving the game's aim | X-Ray |
| `kCapSceneBehind`, `kCapOverlays` | the G-buffer behind the hands, screen-fixed overlays | nothing yet | reserved |

Each can be switched off in `[FrameWarp]`: `AdapterHud=0`, `AdapterFirstPerson=0`, `AdapterInputFeed=0`, `AdapterViewTurn=0`.
`Adapter=off` disables adapters; `Adapter=<id>` forces one on a game it does not match.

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

- Add `{"<id>", "<name for the panel>", my_matches, my_create}` to `table()` in `host.cpp`.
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

### 5. Test

- `tests/adapter_tests.cpp`: feed synthetic events; check what is classified, and when trust is given and lost.
- In game: the Debug section shows the adapter's name, state and capabilities. Use the outline views for first
  person, and turn the camera for a minute before judging the predictive view, so the mouse gain is learned.

## What belongs in an adapter

Put there only what is true of one engine or game: which draws, which shader, which depth range, which input API
call. If a rule could hold for any game, try it in the generic module instead, and keep the adapter to hints for it.
A threshold tuned on one game counts as specific to it.
