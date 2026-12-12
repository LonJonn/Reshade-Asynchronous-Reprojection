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

## Capabilities

| Capability | The adapter tells | Used for | State |
|---|---|---|---|
| `kCapHud` | where the game starts drawing its HUD | the HUD-less picture | Direct3D 11 |
| `kCapFirstPerson` | which draws are the hands and weapon, and their depth range | [the viewmodel mask](viewmodel-mask-and-predicted-camera.md) | Direct3D 11 |
| `kCapInputFeed` | where the game reads the mouse | [the predicted camera](viewmodel-mask-and-predicted-camera.md) | any API |
| `kCapSceneBehind`, `kCapOverlays` | the G-buffer behind the hands, screen-fixed overlays | nothing yet | reserved |

Each can be switched off in `[FrameWarp]`: `AdapterHud=0`, `AdapterFirstPerson=0`, `AdapterInputFeed=0`.
`Adapter=off` disables adapters; `Adapter=<id>` forces one on a game it does not match.

## Trust

An adapter starts on probation: nothing it says is used. Each frame it returns a verdict from `end_frame()`:

- `kConfirmed`: what it claims was seen and held. After 30 such frames it is trusted.
- `kContradicted`: seen and broken. 10 of the last 60 verdicts, and it is let go for the run.
- `kNotSeen`: menus, loading screens, no weapon out. Counts for nothing.

A new swap chain or resolution puts it back on probation. A fault inside an adapter is caught and lets it go; the
game and FrameWarp carry on.

Trust is for the adapter as a whole. X-Ray's verdicts come from its HUD rule, so its other capabilities ride on that.
**An adapter without a HUD rule must give verdicts from something else it can check**, such as first-person draws
appearing where they should, or it is never trusted.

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

### 4. Mouse feed (optional)

Only for a single-player game that reads the mouse **once a frame and applies it at once**, with no smoothing.

Write an `install` function (the descriptor's `install_input_feed`; return `nullptr` on success, else why not) that
hooks the game's mouse read. In the hook, after calling the original:

```cpp
int dx = 0, dy = 0;
fw::input_feed::change_at_read(dx, dy);   // what to add to this read
if (dx || dy) {
    // add it to what the game is about to read, then report what was really placed
    fw::input_feed::placed(dx, dy, placed_x, placed_y);   // always call it; call missed() too if it did not all fit
}
```

`placed` matters: the presenter takes out of the shown camera exactly what reached the game. Hook only the mouse,
and only relative movement. See `xray_input.cpp` for buffered and state reads.

### 5. Test

- `tests/adapter_tests.cpp`: feed synthetic events; check what is classified, and when trust is given and lost.
- In game: the Debug section shows the adapter's name, state and capabilities. Use the outline views for first
  person, and turn the camera for a minute before judging the predicted camera, so the mouse gain is learned.

## What belongs in an adapter

Put there only what is true of one engine or game: which draws, which shader, which depth range, which input API
call. If a rule could hold for any game, try it in the generic module instead, and keep the adapter to hints for it.
A threshold tuned on one game counts as specific to it.
