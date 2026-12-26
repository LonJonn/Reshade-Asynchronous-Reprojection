#pragma once
// Game adapters: what FrameWarp can be told about one engine, as evidence for the paths that find things by themselves.
// An adapter only classifies what the game does (which draws are the first-person ones, where its 2D UI starts, which
// targets hold its G-buffer); everything it says goes into the existing entry points and is checked there like any other
// source (a HUD by layer_trust, a camera by game_camera_check, a character mask by character_source). The producer does
// every copy. Without an adapter for the game nothing here is registered with ReShade (host.cpp).
//
// Plain values only (no ReShade types): events recorded in a game can be replayed into an adapter in the tests.
#include <cstdint>
#include <memory>
#include <string>

namespace fw::adapters {

// What an adapter can tell. Each one is used only while the adapter is healthy (host_logic.hpp) and its switch is on
// ([FrameWarp] Adapter<Name>=0 turns one off).
enum Capability : std::uint32_t {
    kCapHud = 1u << 0,          // where the game starts drawing its 2D UI
    kCapFirstPerson = 1u << 1,  // which draws are the first-person hands / weapon
    kCapSceneBehind = 1u << 2,  // ...and the scene's G-buffer just before them (the world behind the hands)
    kCapOverlays = 1u << 3,     // screen-fixed overlays (a gas mask's cracks, a scope's mask)
    kCapInputFeed = 1u << 4,    // the game's mouse reads observed, never changed (addon/input_feed.hpp): what each frame read and
                                // what waits unread; offered only for a game that reads its mouse once a frame and applies it at
                                // once (no smoothing). (The name is the protocol's: it once fed counts in - retired in E020.)
    kCapViewTurn = 1u << 5,     // the rendered camera turned on its own: the predicted camera without moving the game's aim
                                // (needs kCapInputFeed's mouse reads)
    kCapForegroundMouse = 1u << 6,  // the game's own raw mouse input observed as it arrives, never changed, for the presenter's pose
                                    // and the predictive feed between game frames (shared/foreground_mouse.hpp, E022); the presenter
                                    // keeps its background source wherever this is off, unproven or failing
    kCapDirectCamera = 1u << 7,  // the engine's own verified world view and projection captured as each frame's rendering starts, sent with
                                 // that frame (shared/direct_camera.hpp, E030): proven by the presenter against the frame's motion, it stands
                                 // in for the camera search and the fit; whatever does not hold goes the generic way
    kCapabilityCount = 8,
};
inline const char* capability_name(int bit) {
    static const char* names[kCapabilityCount] = {"Hud", "FirstPerson", "SceneBehind", "Overlays", "InputFeed", "ViewTurn", "ForegroundMouse",
                                                  "DirectCamera"};
    return bit >= 0 && bit < kCapabilityCount ? names[bit] : "?";
}

struct GameInfo {
    std::wstring exe_path;  // the game's executable, full path
};

// One render target or depth-stencil as an event saw it (0 resource: none bound).
struct TargetInfo {
    std::uint64_t resource = 0;
    std::uint32_t width = 0, height = 0, format = 0, samples = 0;
    bool back_buffer = false;  // one of the swap chain's back buffers
};

// How the blend state bound for a draw treats render target 0.
enum class Blend : std::uint8_t {
    kNone,   // no blending: the draw overwrites
    kAlpha,  // ordinary alpha blending (source alpha or premultiplied, over one minus source alpha)
    kOther,  // any other blending (additive, ...)
};

enum class EventKind : std::uint8_t {
    kBindTargets,      // render targets + depth-stencil bound (targets, target_count, depth)
    kViewport,         // viewport 0 set (min_depth, max_depth)
    kDraw,             // a draw (vertices: vertex or index count)
    kPresent,          // the game presented a frame: the adapter gives its verdict for the frame (GameAdapter::end_frame)
    kDestroyResource,  // a resource went away (resource): forget it, its handle may come back for another one
};

struct AdapterEvent {
    EventKind kind = EventKind::kDraw;
    std::uint64_t context = 0;  // the command list / device context (native handle)
    bool deferred = false;      // Direct3D 11: recorded on a deferred context (reaches the GPU when the immediate one executes it)
    std::uint32_t target_count = 0;
    TargetInfo targets[8];
    TargetInfo depth;
    float min_depth = 0, max_depth = 1;
    // kDraw: the vertex (or index) count, and the state bound on its context for it.
    std::uint32_t vertices = 0;
    Blend blend = Blend::kNone;
    bool writes_colour = true;       // render target 0's write mask not empty (occlusion queries draw with it empty)
    std::uint64_t pixel_shader = 0;  // the pixel shader bound (its native handle: which one, not what it does)
    std::uint64_t resource = 0;
    std::uint64_t streamline_frame = 0;  // the Streamline frame token at the event (0: none)
};

// kCapFirstPerson on Direct3D 12 (viewmodel_cover12.hpp): a value the game writes for each rendered pixel that marks the first-person
// models - (plane & mask) == value - and what the host measured of it on one frame, for the adapter to judge.
struct PlaneSignal {
    enum Source : std::uint8_t { kNone, kStencil, kTarget, kDepth };
    Source source = kNone;              // the depth buffer's stencil plane as the game hands its depth on; or a G-buffer target's bits; or (kDepth, E048) none of
                                                            // the game's: what lies nearer than near_distance - see `gap`
    std::uint8_t target = 0, channel = 0, min_targets = 0;  // kTarget: which of the targets bound together (at least this many, with a
                                                            // depth buffer), and its channel
    std::int8_t jitter_sign = 0;        // a rendered pixel's place in the picture: its centre - sign * jitter (0: not known)
    std::uint8_t frames_late = 0;       // kTarget: the game's camera, and with it the frame's number, comes this many frames after the pass
    std::uint32_t mask = 0, value = 0;
    float near_distance = 0;            // the furthest a first-person model reaches, in the camera's units (kDepth, 0: not known now)
    float gap = 0;                      // kDepth: ...marked only in a frame with nothing between near_distance and this...
    float margin = 0;                   // rendered pixels the coverage reaches past the marks: how far the upscaler spreads their edge
    std::uint32_t most = 0;             // ...and no more than this many pixels nearer (a wall come close all at once)
    // (E052) kStencil or kTarget with kDepth to stand in: a frame with no whole copy of the plane goes by distance, with these three as
    // near_distance, gap and most above. The near pixels are then counted by distance in every frame, and only marks nearer than
    // near_distance are covered - while use_marks; which of the two a frame went by, PlaneMeasure::by_depth says.
    bool depth_too = false, use_marks = true;
    float else_near = 0, else_gap = 0;
    std::uint32_t else_most = 0;
};
struct PlaneMeasure {  // (viewmodel_cover12::Measured, but for the bins; "tested": where the camera's own motion is past 2 px)
    std::uint32_t pixels = 0, marked = 0, marked_near = 0, near_all = 0;
    float depth_min = 0, depth_max = 0;  // of the marked near ones, as the depth buffer holds it
    std::uint32_t marked_tested = 0, marked_carried = 0, marked_world = 0;  // marked: standing with the camera / moving as the scenery
    std::uint32_t rest_tested = 0, rest_carried = 0;                        // near, not marked: ...standing with the camera
    // kDepth, depth_too: the frame's near pixels by distance - bin i from 2^(i / 6) of the camera's units on, 48 of them, up to 256.
    struct Bin { std::uint32_t pixels = 0, carried = 0, world = 0; } bins[48] = {};
    bool by_depth = false;
};

// An adapter's verdict on one frame: whether what it claims was seen and held (confirmed), seen and broken
// (contradicted: e.g. its first-person draws no longer squashed into the near depth), or not seen at all - a menu,
// a loading screen or a holstered weapon is not a failure.
enum class Verdict : std::uint8_t { kNotSeen, kConfirmed, kContradicted };

// What an adapter hands on (to the producer's existing entry points, through the host: only while the adapter is trusted
// and the capability switched on - host_logic.hpp).
// kCapHud, Direct3D 11: the game's picture on a back buffer before its HUD (Producer::on_hud_before_d3d11's kinds; 0-2 and 4
// are ui_layer's own).
enum class HudBefore : std::uint32_t {
    kGivenUp = 3,        // the copy taken this frame is not HUD-less after all (the picture drawn again after it): drop it
    kCopyNow = 5,        // copy `picture` (a back buffer) now, before the draw about to happen: the frame's HUD-less picture
    kNoHudThisFrame = 6, // no HUD this frame: the back buffer itself, at the present, is the HUD-less picture
};
class Output {
public:
    virtual ~Output() = default;
    virtual void hud_before_d3d11(std::uint64_t context, std::uint64_t picture, HudBefore kind) = 0;
};

class GameAdapter {
public:
    virtual ~GameAdapter() = default;
    virtual std::uint32_t capabilities() const = 0;
    virtual void on_event(const AdapterEvent& event, Output& out) = 0;
    // At the game's present (after its kPresent event): this frame's verdict.
    virtual Verdict end_frame() = 0;
    // The device, its swap chain or the game's resolution changed: forget what was learned about the frame's layout.
    virtual void reset() {}
    // kCapFirstPerson: whether the draw just passed to on_event (a kDraw) is one of the first-person models' (hands, weapon)
    // drawn before this frame's HUD; and the depth range, as the depth buffer holds it, they are drawn into (false: none known).
    virtual bool first_person_draw(const AdapterEvent&) const { return false; }
    virtual bool first_person_depth(float& lo, float& hi) const { (void)lo; (void)hi; return false; }
    // kCapFirstPerson on Direct3D 12, instead of draws: the signal (false: none known - then nothing is copied), and one frame's
    // measurement, some frames after it: kConfirmed only where the frame could have shown it wrong. first_person_depth then says,
    // after each, whether the coverage may be handed over now, with the range.
    virtual bool first_person_plane(PlaneSignal&) const { return false; }
    virtual Verdict first_person_measured(const PlaneMeasure&) { return Verdict::kNotSeen; }
    virtual const char* first_person_note() const { return ""; }  // (for the log: what the last measurement showed)
    // (E030, the host's draw filter) Whether a kDraw on `context` could change anything the adapter says - its HUD steps, its
    // verdict, first_person_draw - given what it was told of that context so far. Asked after each kBindTargets and kViewport
    // of the context; false lets the host leave that context's draws out until the next one. Say false only where on_event
    // would leave the adapter as it is and first_person_draw would be false for any draw. Default: every draw goes in.
    virtual bool draws_matter(std::uint64_t context) const { (void)context; return true; }
    // (E030) Whether kBindTargets needs every target's size, format and samples, and targets 1-7. false: only
    // targets[0].resource and .back_buffer and depth.resource are filled (fewer device queries at each bind).
    virtual bool needs_target_details() const { return true; }
};

// What the core does differently for one game, whatever its adapter gives and whether or not that is switched on (Adapter=off too): looked up
// by the game alone (host_logic.hpp game_traits). All off for a game nobody has looked at.
struct GameTraits {
    bool keeps_extra_devices = false;  // the graphics devices the game makes beside its own are kept alive ([FrameWarp] KeepExtraDevices=0: not)
};

struct AdapterDescriptor {
    const char* id;    // the value of [FrameWarp] Adapter=<id>
    const char* name;  // for the panel and the log
    bool (*matches)(const GameInfo& game);  // a cheap static check (the exe's name, files next to it)
    std::unique_ptr<GameAdapter> (*create)();
    // kCapInputFeed: hooks the game's mouse reads to observe them (once; nullptr: installed, else why not). Kept out of the adapter
    // object, which takes plain values only: the host calls it in the game, the first time the predictive view is wanted.
    const char* (*install_input_feed)() = nullptr;
    // kCapViewTurn: hooks the engine's camera (likewise once, with the mouse reads); remove: before the add-on goes.
    const char* (*install_view_turn)() = nullptr;
    void (*remove_view_turn)() = nullptr;
    // kCapForegroundMouse: starts observing the game's raw mouse input (once; nullptr: started, else why not) - the host calls it in
    // the game at a present once the capability is given, whatever the predictive view; remove: when given up and before the add-on goes.
    const char* (*install_foreground_mouse)() = nullptr;
    void (*remove_foreground_mouse)() = nullptr;
    // kCapDirectCamera: hooks the engine's camera to capture it (once; nullptr: installed, else why not) - the host calls it in the game at
    // a present once the capability is given, whatever the predictive view; remove_view_turn takes those hooks out too (the same hooks).
    const char* (*install_direct_camera)() = nullptr;
    // kCapViewTurn, Direct3D 11: constant buffers of this size are shown to the adapter as the game finishes writing them, while it wants them (any
    // thread that writes): it may change them (true) - what is drawn from its own pose, not the turned camera's, is put right there.
    std::uint32_t constants_bytes = 0;
    bool (*constants_wanted)() = nullptr;
    bool (*constants_written)(float* values) = nullptr;
    const char* short_name = nullptr;  // the game, for the title of the panel's adapter tab
    // A development recording of the engine, reading only: called once at the start for the game's adapter; starts nothing unless its own ini
    // key and detailed diagnostics are on.
    void (*start_probe)() = nullptr;
    void (*stop_probe)() = nullptr;
    // kCapFirstPerson on Direct3D 12: takes [FrameWarp] AdapterFirstPersonSignal (empty: not set), before create.
    void (*set_first_person_signal)(const std::string& text) = nullptr;
    GameTraits traits;
};

}  // namespace fw::adapters
