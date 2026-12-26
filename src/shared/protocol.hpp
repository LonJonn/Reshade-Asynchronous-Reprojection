#pragma once
// Shared-memory contract between the in-game add-on (producer) and FrameWarpPresenter (consumer).
// Everything here is plain data: both sides are x64 MSVC builds of this same header.
#include <windows.h>
#include <cstdint>
#include <string>

namespace fw {

inline std::int64_t qpc_now() { LARGE_INTEGER v; QueryPerformanceCounter(&v); return v.QuadPart; }

constexpr std::uint32_t kMagic = 0x46574152;  // 'FWAR'
constexpr std::uint32_t kMovementNoLimit = 17;  // Settings::movement_frames: this and above, no limit
constexpr std::uint32_t kVersion = 127;  // 127: E100: SlotMeta::hudless_exact. 126: E096: Settings::adapter_off. 125: E094: seven settings nobody needs gone from Settings, PresenterStatus::objects_state. 124: 25 December 2026: Settings::capture_presses, steady_balanced, black_bars, carry_objects, hands_by_motion, PresenterStatus::picture_w and _h, less in HookStats, PresenterStatus, DirectStatus and Shared (123 was never installed). 122: E071, Settings::learned_frame_time. 118 to 121 were used by E070. 117: E065, Settings::hold_menus. 116: E064: PresenterStatus::fill_state, viewmodel_mask 2. 115: E062: Shared::game_play. 114: E049, Settings::fill_behind. 113: E056, CameraUpdate::aim_qpc. 112: E048, PredictFeed::ahead_ms. 111: E038, NVIDIA-only layout. 110 was used by E042/E043.
// (four: the presenter taking one in, one ready, and the add-on writing two - a game that starts its next frame before
// the last one is presented (its tags and constants come first: Cyberpunk, Enshrouded) has two being written. Three
// slots, 2026-10-28, dropped 43-55% of their frames before the presenter saw them - the reprojection fed at half the
// game's rate, uneven. Each is a 4K picture + HUD layer + depth, ~72 MB of video memory)
constexpr int kSlots = 4;

// Streamline buffer kinds we capture. Values are our own; tags are classified by BufferType + format.
// kScene: the upscaler's output (games without Streamline): the scene before post-processing and HUD.
// kHudProbe: HUD learning (hud_learn.hpp) - where the final picture differs from a copy of it taken at one candidate point
// of the frame (R8, 1 differs), for scoring only (SlotMeta::hud_candidate).
// kMotionProbe: the motion search (motion_search.hpp) - one of the game's render targets, tried as its motion vectors.
// kViewmodel: the first-person models' exact coverage at the picture's size (R8, in 1/8 steps: how much of each pixel they cover),
// from a game adapter's first-person draws drawn again (viewmodel_cover.hpp); with SlotMeta::fp_depth, for the viewmodel mask.
enum Tex : int { kBackbuffer = 0, kHudless, kUi, kDepth, kMotion, kScene, kHudProbe, kMotionProbe, kViewmodel, kTexCount };
inline const char* tex_name(int t) {
    static const char* n[] = {"backbuffer", "hudless", "ui", "depth", "motion", "scene", "hudprobe", "motionprobe", "viewmodel"};
    return t >= 0 && t < kTexCount ? n[t] : "?";
}

// Slot lifecycle: Free -> Writing (game) -> Ready (game signalled fence) -> Reading (presenter) -> Free.
enum SlotState : LONG { kFree = 0, kWriting = 1, kReady = 2, kReading = 3 };

struct TexInfo {
    std::uint32_t width, height, format;  // DXGI_FORMAT of the shared copy (== source format)
    std::uint32_t generation;             // bumps when the shared texture is recreated
    std::uint32_t ext_x, ext_y, ext_w, ext_h;  // valid region inside the texture
    std::uint32_t valid;                  // written for this slot's frame
    std::uint32_t pad;
};

// Camera for one rendered frame, taken verbatim from sl::Constants (row-major, row-vector, UE view space:
// x right, y up, z forward). Positions/directions are in game world space.
struct Camera {
    float view_to_clip[16];
    float clip_to_view[16];
    float clip_to_prev_clip[16];  // the game's own reprojection to the previous frame
    float pos[3], up[3], right[3], fwd[3];
    float near_plane, far_plane, fov, aspect;
    float jitter[2], mvec_scale[2];
    std::uint32_t depth_inverted, reset, valid, position_epoch;  // epoch changes when pos is discontinuous
    std::uint32_t estimated;  // 1: no camera from the game (DLSS without Streamline): the presenter estimates it
    std::uint32_t pad;
};

// The camera search: a matrix from the game's constant buffers, and where it lies (camera_search.hpp).
struct MatrixCandidate { std::uint32_t key; std::uint32_t flags; float m[16]; };  // (flags: 1 a world to clip by its shape, 2 ...in columns, 8 an entry of the direct camera's block - direct_camera.hpp, 16 the search was cut short)
constexpr std::uint32_t kMatrixCandidates = 2048;
constexpr std::uint32_t kSearchCutShort = 16;

// A view update is an attribute of one rendered image. Both rotations use the same
// adapter space. The position and projection are shared with the source camera.
// Requested (Settings::predict_camera): Off or Predict only - the panel's "Predictive view". Late is an active state only: a
// predictive frame with no forecast still renders the measured, unread counts. Value 3 was the legacy mouse input, retired in
// E020 together with Late as a selection; a saved 1, 3 or anything else unknown reads as Off (camera_selection).
enum CameraMode : std::uint32_t { kCameraOff, kCameraLate, kCameraPredict };
inline bool view_mode(std::uint32_t mode) { return mode == kCameraLate || mode == kCameraPredict; }
inline std::uint32_t camera_selection(double saved) { return saved == double(kCameraPredict) ? kCameraPredict : kCameraOff; }
inline const char* camera_mode_name(std::uint32_t mode) {
    switch (mode) {
        case kCameraLate: return "late";
        case kCameraPredict: return "predictive";
        default: return "off";
    }
}
struct ViewAxes { float right[3], up[3], fwd[3]; };
struct CameraUpdate {
    std::uint32_t requested, active;
    LONG reason;
    std::uint32_t report_times;
    std::int64_t read_qpc, render_qpc, report_qpc;
    float unread[2], forecast[2], applied[2];  // counts, counts and radians
    ViewAxes game, render;
    // Told by an engine whose view, aim and mouse the adapter reads, turned or not (S.T.A.L.K.E.R. 2; X-Ray all but pending_pitch); all 0 from any other:
    std::int64_t aim_qpc;    // when the mouse was last read into this view's aim
    // Signs are the presenter's (pose.hpp: yaw_between, elevation), in the axes of the camera it is given, not the engine's own angles.
    // Yaw grows from forward towards up x forward: to the right in left-handed axes (Unreal, X-Ray, any estimated camera), to the LEFT in
    // right-handed ones. Pitch grows upwards in both. Counts are the mouse's: right and down.
    float turn_per_count[2]; // radians the aim turns by per count (0: not known now): yaw above 0 in left-handed axes, below in right-handed; pitch below 0 (unless inverted)
    float pending_pitch;     // radians the aim is ahead of the view's own camera (above 0: the aim is higher)
};

struct SlotMeta {
    volatile LONG state;
    std::uint32_t hudless_exact;  // kHudless is this very frame copied right before its HUD, by a game adapter (E100): right however much the HUD covers
    std::uint64_t frame_id;     // Streamline frame token
    std::uint64_t fence_value;  // game-side shared fence value that completes this slot's copies
    std::int64_t qpc_sim_start;  // PCL simulation-start marker for frame_id (0 if unknown)
    std::int64_t qpc_constants;  // when slSetConstants arrived for frame_id
    std::int64_t qpc_present;    // when the game presented frame_id
    CameraUpdate update;
    Camera camera;
    TexInfo tex[kTexCount];
    std::uint32_t hud_candidate;  // HUD learning: the candidate kHudProbe was taken at (the fingerprint of the drawing that follows it)
    std::uint32_t hud_learned;    // ...kUi is the learned point's coverage (1), or empty: that point did not draw this frame (2)
    std::uint32_t motion_candidate;  // the motion search: the candidate kMotionProbe holds (0: none)
    std::uint32_t matrices;          // the camera search: this frame's candidates
    MatrixCandidate matrix[kMatrixCandidates];
    std::uint32_t motion_channels;   // ...kMotion's channels for x and y, each + 1 (x, y << 8; 0: as they are)
    // The viewmodel mask (with kViewmodel): the depth range, as the depth buffer stores it, the first-person models are drawn in
    // (a game adapter's - X-Ray squashes them into 0 .. 0.02). hi <= lo: none.
    float fp_depth[2];
};

// Settings are written by the add-on UI and read by the presenter.
struct Settings {
    std::uint32_t enabled;         // presenter shows warped frames
    std::uint32_t show_original;   // A/B: present latest game frame without warp
    std::uint32_t use_mouse;       // raw mouse drives rotation
    std::uint32_t use_ui_tags;     // pass HUD-less + UI to Latewarp (HUD stays still)
    std::uint32_t reset_calibration;  // incremented by UI
    std::uint32_t manual_gain;     // 1: use manual gains below instead of learned
    float manual_gain_x, manual_gain_y;  // radians per count
    float manual_delay_ms;
    std::uint32_t overlay_debug;   // presenter draws a debug indicator
    std::uint32_t auto_prediction; // the latency mode (latency_mode). 5: the camera as of now;
                                   // 6: the lowest latency that uncovers nothing the game has not rendered (now .. one game frame back); where the images come with
                                   // the view turned ahead, a steady time behind the mouse instead (camera_update.hpp, kSteadyShare - E075);
                                   // 7: XPAR adds no latency - the turn as of the present less the game's own latency (the XPAR row at 0)
    float present_lead_ms;         // render this long before the next vblank (0: right after the previous one)
    std::uint32_t gpu_priority;    // presenter GPU scheduling class: 0 realtime (default), 1 high, 2 normal
    std::uint32_t no_warp_mask;    // games without HUD layers: detect the HUD and keep it unwarped
    std::uint32_t show_mask;       // debug: tint the no-warp mask (magenta) and the HUD score still learning (green)
    std::uint32_t hold_reticles;   // option, on by default (saved per game): search sight windows for reticles to keep still in the mask
    std::uint32_t hud_from_scene;  // HUD detection, saved per game in ReShade.ini: 0 learned, 1 from the upscaler's output,
                                   // 2 (default) from the upscaler's output where the pixels do not follow the world (combined);
                                   // without an upscaler output the learned detection is used
    std::uint32_t keep_attached;   // keep what moves with the camera (third-person character, first-person weapon) unwarped, every game
    std::uint32_t record_diagnostics;  // opt-in: detailed CSV recordings in logs\ (saved per game in ReShade.ini)
    std::uint32_t turn_rule;           // default on: what stays nearly still on screen while the camera turns is held (orbit cameras; saved per game)
    std::uint32_t near_camera_rule;    // character/weapon detection: near-camera pixels moving against the camera count (default on, saved per game)
    std::uint32_t use_controller;      // the controller's right stick drives rotation too (option, on by default, saved per game)
    std::uint32_t present_lead_auto;   // default on: the present lead follows the measured warp time (present_lead_ms unused)
    std::uint32_t frame_cap;           // default on: prevent GPU queueing (hold the game just below its GPU rate) while its NVIDIA Reflex is off (add-on; saved per game)
    std::uint32_t game_hud_layers;     // default on: the HUD from the game's own HUD layer / a HUD-less copy of its final picture where the add-on
                                       // finds one (Direct3D 11, Direct3D 12 and Vulkan; ui_layer.hpp); off: HUD detection only (add-on; saved per game)
    std::uint32_t hold_characters;     // default on: what stays in place on screen over several frames while the camera moves is
                                       // held, and the character's limbs with it (Renderer::hold_characters; saved per game)
    std::uint32_t hud_learn;           // default on: learn where the game draws its HUD (hud_learn.hpp) and take the HUD from there
    std::uint32_t hud_relearn;         // incremented by the panel: learn again
    std::uint32_t follow_share;        // default on: the character/weapon by how much of the camera's turn each spot follows
                                       // (Renderer::follow_share) instead of held whole (hold_characters; saved per game)
    std::uint32_t share_from_input;    // default on: ...measured against the turn the input explains (what the warp applies), not
                                       // the game camera's whole turn (a car's steering, a gun's own animation; saved per game)
    std::uint32_t fps_counter;         // the presenter's frame counter in a corner of its picture - the game's frames and the
                                       // refreshes shown a second: 0 off, 1 top left, 2 top right (default), 3 bottom left, 4 bottom
                                       // right (saved per game; the Steam overlay's own counter is not drawn on the presenter)
    std::uint32_t reshade_on_output;   // default on: the game's ReShade effects drawn on XPAR's own picture, every refresh, instead of on the
                                       // game's (output_effects.hpp) - the picture shown then has them whichever way the frame was taken in
                                       // (back buffer or HUD-less picture). Read when the presenter starts (saved per game)
    float ui_scale;                    // the XPAR panel's text and controls, 1 (default) .. 4 times (add-on only; saved per game)
    std::uint32_t fps_counter_scale;   // the frame counter's size, 1 (default) .. 4 times (saved per game)
    std::uint32_t latency_counter;     // default off: two rows under the frame counter - FT, the game's frame time (ms, 1000 /
                                       // its frames a second; LAT, the whole latency, until 2026-11-18), and XPAR, what the warp
                                       // adds (+) or takes off (-) against the game's own latency (the camera's age on screen
                                       // minus the game's input to finished frame) - see main.cpp, LatencyRows (saved per game)
    std::uint32_t even_pacing;         // default on: while the controller's right stick turns the camera, the turn shown goes with the stick,
                                       // fitted to the game's camera over its last frames, not with when the game's frames came - even at any
                                       // frame rate, also where frames carry uneven game time (PoseSettings::input_paced; saved per game)
    std::uint32_t dev_features_off;    // development (fw_bench; never saved, 0 each launch):
                                       // categories of work switched off by what they do in the picture - DevFeature bits, applied over the
                                       // settings above by the presenter (main.cpp, apply_feature_test) and the add-on's HUD capture
    std::uint32_t movement_frames;     // default kMovementNoLimit: the most refreshes after a game frame over which walking and strafing are
                                       // interpolated; the camera's turns always are. 0: none - movement steps at the game's frame rate
                                       // (PoseSettings::movement_refreshes; saved per game)
    std::uint32_t viewmodel_mask;      // automatic (E020, not saved; the old ViewmodelMask key is ignored): set by the add-on at each present
                                       // to 1 while the game adapter offers its first-person draws (kCapFirstPerson, enabled, not detached);
                                       // 2 where the outline is those draws again (Direct3D 11): it ends at the hands' own edge.
                                       // The NVIDIA mask uses the adapter coverage (kViewmodel) and first-person depth range (fp_depth).
    std::uint32_t predict_camera;      // kCameraOff or kCameraPredict ("Predictive view"), saved as CameraUpdate (camera_selection). Never
                                       // changes what the game reads: only the rendered camera is turned.
    float predict_strength;            // 0..1.5, default 1: the share of the forecast applied (saved)
    float predict_horizon_ms;          // the forecast's horizon, ms; 0: auto, the presenter's (PredictFeed::horizon_ms) (saved)
    std::uint32_t exact_frame_time;    // images whose engine tells (CameraUpdate::aim_qpc): shown by its own mouse read, turn per count and
                                       // aim instead of what is learned (default on; saved; nothing to any other game)
    std::uint32_t fill_behind;         // 0 off, else automatic (default): the scenery behind the
                                       // first-person hands remembered from the frames before and given to Latewarp in place of a hole
                                       // (presenter/fill_behind.hpp). Only where the game's frames bring what it takes, proven first
                                       // (shared/fill_rule.hpp); without it the warp as before (saved per game)
    std::uint32_t hold_menus;          // default on: where no adapter tells whether the player is in play (Shared::game_play), the presenter
                                       // judges it from the camera and the mouse (presenter/play_judge.hpp) and shows menus and loading
                                       // screens as the game made them (saved per game)
    std::uint32_t learned_frame_time;  // default on (E071): a game no adapter tells when it read the mouse for an image: that moment and the
                                       // turn per count learned from its camera against the mouse, used once proven
                                       // (presenter/mouse_clock.hpp; saved per game)
    std::uint32_t capture_presses;     // counted up by the panel's timed captures (addon/capture_timer.hpp): each one is a Ctrl+Shift+D
    std::uint32_t black_bars;          // default on (E078): a picture between black bars found, and only it warped (presenter/black_bars.hpp;
                                       // saved per game)
    std::uint32_t carry_objects;       // default off (E077): people, vehicles and thrown things moved on at every refresh by the motion the
                                       // game's vectors give them (presenter/object_motion.hpp; saved per game)
    std::uint32_t hands_by_motion;     // default off (E082): with keep_attached, the weapon and hands found by their motion are held also in games that
                                       // hand over their HUD and have no adapter to tell them (viewmodel_mask 0): without it nothing is (saved per game)
    std::uint32_t adapter_off;         // the game adapter's capabilities switched off now (bits: addon/adapters/adapter.hpp Capability; all of
                                       // them: the whole adapter), E096: the panel's, from [FrameWarp] Adapter and Adapter<Name>
};
constexpr std::uint32_t kAdapterTiming = (1u << 4) | (1u << 5);  // (kCapInputFeed, kCapViewTurn: when the game read the mouse for an image)
// (Settings::dev_features_off: each bit one category, by what it does in the final picture)
enum DevFeature : std::uint32_t {
    kDevCarried = 1u,    // the weapon / character carried with the camera moves with it (follow share, attached, hold, sight reticles)
    kDevHud = 4u,        // the HUD kept still (game HUD layers, HUD detection and learning)
    // (a category since E030 - set: off) the engine's own camera handed with each frame (shared/direct_camera.hpp): proven, the camera
    // search skipped in the game and followed in the presenter without discovery or fitting; off: the search and the fit as before
    kDevDirectCamera = 8192u,
};
// The latency modes there are: 5 Newest, 6 Balanced (default), 7 Neutral; anything else, from an older ReShade.ini, is Balanced.
inline std::uint32_t latency_mode(std::uint32_t saved) { return saved >= 5 && saved <= 7 ? saved : 6; }
inline bool dev_off(const Settings& s, std::uint32_t bit) { return (s.dev_features_off & bit) != 0; }
// (the add-on's HUD capture - the game's HUD layers and HUD learning - as the feature test leaves it)
inline bool hud_layers_on(const Settings& s) { return s.game_hud_layers != 0 && !dev_off(s, kDevHud); }
inline bool hud_learn_on(const Settings& s) { return s.hud_learn != 0 && !dev_off(s, kDevHud); }

// Settings::carry_objects, PresenterStatus::objects_state: whether things that move by themselves are moved on, else why not.
enum ObjectsState : std::uint32_t { kObjectsOff, kObjectsOn, kObjectsGenerated, kObjectsMemory, kObjectsNoVectors, kObjectsNoCamera, kObjectsNoOutline, kObjectsMask };
inline const char* objects_text(std::uint32_t state) {
    switch (state) {
        case kObjectsGenerated: return "the game's frame generation is on";
        case kObjectsMemory: return "video memory is low";
        case kObjectsNoVectors: return "the game does not tell how its picture moves";
        case kObjectsNoCamera: return "the game's camera is not known exactly yet";
        case kObjectsNoOutline: return "the weapon's outline or the game's separate HUD is missing";
        case kObjectsMask: return "the mask view is on";
        default: return "waiting for the game's pictures";
    }
}

// Presenter status, displayed by the add-on UI.
struct PresenterStatus {
    CameraUpdate update;  // latest frame actually taken in
    volatile LONG pid;
    std::uint32_t hardware_scheduling;  // Windows hardware-accelerated GPU scheduling on the game's GPU: 0 unknown, 1 off, 2 on
    std::int64_t heartbeat_qpc;
    float output_fps, source_fps, warp_gpu_ms, source_age_ms;
    float gain_x, gain_y, delay_ms, fit_quality_x, fit_quality_y;
    std::uint32_t calibrated_x, calibrated_y;
    std::uint32_t frame_generation;  // 1: the game presents more images than it renders (frame generation): stepped aside
    float tau_x_ms, tau_y_ms, latency_ms;
    float frame_interval_ms, effective_prediction_ms;
    float display_hz;  // measured refresh rate of the display the overlay is on (0 = not measured yet)
    float mv_scale_x;  // fitted game motion vector -> uv scale (0: not fitted)
    float moving_fraction;         // share of pixels flagged as moving objects
    std::uint32_t latewarp;        // NVIDIA Latewarp: 0 starting, 1 unavailable (message says why), 2 ready
    // Video memory nearly full (within the last 10 s): Windows left the presenter less than a quarter more than
    // it uses, as when the game and XPAR together need more than the GPU has. MB: the adapter's total use (all
    // processes, -1 unknown) and its size.
    std::uint32_t vram_pressure;
    float vram_adapter_mb, vram_adapter_size_mb;
    // The presenter's video memory guard (memory_guard.hpp): 0 everything in use; close to its budget, let go of -
    // 1 the sight window search and the scenery behind the weapon, 3 steps aside and shows the game as it is.
    std::uint32_t memory_guard;
    // Output held below the refresh rate by something outside XPAR (fps, 0: not seen): for 3 s the presents
    // themselves were held back while XPAR had little to do - a frame rate cap of the graphics driver, such as
    // NVIDIA's "Background Application Max Frame Rate" (the presenter's window is never the focused one).
    std::uint32_t outside_cap_fps;
    // Controller (XInput): 1 connected and read; the learned camera turn rate at full right-stick deflection
    // (rad/s, 0: not learned yet) and the response curve (|s|^power) per axis.
    std::uint32_t controller;
    float stick_gain_x, stick_gain_y, stick_power_x, stick_power_y;
    // Latency breakdown (medians of the last 5 s, ms; 0: not measured): how far behind the moment of rendering the
    // displayed camera is (Auto latency's choice: game latency + a fraction of a frame), from the present to the
    // screen (the swapchain's frame statistics), and the age of the displayed camera when it reaches the screen
    // (the two together: what camera rotation costs, mouse included). Game latency: latency_ms.
    float lat_behind_ms, lat_display_ms, lat_age_ms;
    // The camera is estimated (no camera from the game) and explains its frames poorly lately: the camera model does
    // not learn from it meanwhile (share of the last 60 estimated frames unexplained, percent; 0: fine or not estimated).
    std::uint32_t estimate_unreliable_pct;
    // The present lead in use (automatic or the slider's), ms; presents not yet shown right after ours (median of
    // the last 5 s, ours included: 1 = nothing queued ahead of it; 0: not measured).
    float present_lead_ms;
    float presents_queued;
    // Where the HUD of the frames taken in comes from (the panel says it): 0 none (not kept still, or not known yet),
    // 1 the game's HUD layers (HUD-less picture + UI layer), 2 the game's HUD-less picture, 3 the game's own HUD layer
    // (found by the add-on), 4 the upscaler's output, 5 the upscaler's output + camera motion check, 6 learned, 7 the HUD point
    // learned (hud_learn.hpp).
    std::uint32_t hud_source;
    // The game's HUD layer (found by the add-on) checked: 0 not yet, 1 drawn over the finished picture - a HUD (a frame
    // without it shows none; the add-on stops copying the upscaler's output), 2 not a HUD (ignored, the HUD is detected).
    std::uint32_t layer_trust;
    char message[256];
    // HUD learning: the presenter's pick of the candidates scored so far (0: none yet), and the learned point that stopped
    // behaving like a HUD (0: none) - the add-on learns again.
    std::uint32_t hud_learn_pick, hud_learn_fail;
    // Character mask source: 0 estimated from motion, 2 first-person depth and adapter coverage.
    std::uint32_t character_source;
    // The game's ReShade effects on the presenter's picture (Settings::reshade_on_output, output_effects.hpp): 0 off (the setting off when
    // the presenter started), 1 not available (reshade_note says why), 2 ready - not drawing (no effects on in the game, its ReShade menu
    // open, the picture not shown, effects still loading), 3 drawing. The last time they were drawn (qpc; the add-on switches the game's
    // own effects off while it is recent) and their GPU time a refresh (ms, median of the last second; 0 not measured).
    std::uint32_t reshade_state;
    float reshade_gpu_ms;
    volatile LONG64 reshade_drawn_qpc;
    char reshade_note[160];
    // (development, TestBench: the XPAR test game asks HUD learning to start again - its HUD cycle switches how the HUD is drawn;
    // added to the panel's Relearn counter by the add-on)
    std::uint32_t bench_relearn;
    // The viewmodel mask (Settings::viewmodel_mask): 0 off, 1 in use, 2 asked for but not in use (viewmodel_note says why); the
    // refreshes while requested in the last 10 s and the warps that used the mask.
    std::uint32_t viewmodel_state;
    std::uint32_t viewmodel_refreshes, viewmodel_warped;
    char viewmodel_note[96];
    std::uint32_t fill_state;  // (Settings::fill_behind: FillRule::Why - 0 in use, else why not)
    std::uint32_t picture_w, picture_h;  // (black bars found: the size of the picture between them. 0: none)
    std::uint32_t objects_state;  // ObjectsState
};

struct HookStats {
    std::uint32_t constants_calls, tag_calls, tag_for_frame_calls, marker_calls;
    std::int32_t constants_base, tag_base;  // detected BaseStructure size (-1 unknown)
    std::uint32_t hooks_installed;          // bitmask
    std::uint32_t marker_counts[16];
    // One entry per Streamline BufferType value seen (first 32): format and size of the last tag.
    std::uint32_t tag_format[64], tag_width[64], tag_height[64], tag_count[64];
    std::uint32_t copies_failed, slots_dropped, frames_published, pad;  // pad = detected ResourceTag stride
    char message[256];
    // Broad Streamline activity diagnostics.
    std::uint32_t export_calls[16];      // per entry of kCountedExports (see streamline_hooks.cpp)
    std::int32_t feature_result[12];     // slIsFeatureLoaded result code per probed feature (-1 = not probed)
    std::uint32_t feature_loaded[12];
    std::int32_t pcl_lookup_result, reflex_lookup_result;
    // Prevent GPU queueing (frame_cap.hpp), for the presenter's log: 1 capping; the cap and the game's rate
    // (fps); the GPU done after the present / after the frame's start (medians, ms); held back per frame (ms).
    std::uint32_t cap_active, cap_reflex;  // (cap_reflex: the game's Reflex is on, the cap stands aside)
    std::uint32_t cap_gpu_bound;          // (the cap stands aside: the GPU is the limit, see frame_cap.hpp)
    float cap_fps, cap_game_fps, cap_present_to_done_ms, cap_start_to_done_ms, cap_wait_ms, cap_queued_pct;
    // The game's own HUD layer (ui_layer.hpp), for the panel: the last one found (size, DXGI format; 0: none), how many
    // frames it was taken on and how many of them reached a frame handed over; its coverage pass: 0 not built yet, 1
    // working, 2 failed.
    std::uint32_t ui_layer_w, ui_layer_h, ui_layer_format, ui_layer_taken, ui_layer_handed, ui_layer_pass;
    // ...and the HUD-less copies of its final picture (second pattern): taken, handed over with a frame.
    std::uint32_t hudless_copies, hudless_handed;
    std::uint32_t learn_candidates, learn_active, learn_probes;  // HUD learning: candidates known, the one being tried, copies taken
    std::uint32_t learn_locked, learn_used;  // ...the learned point in use (0: learning), frames it gave the HUD
};

// Game-side event log (lock-free ring) written by the add-on, dumped to CSV by the presenter.
enum EventKind : std::uint32_t { kEvConstants = 1, kEvTag = 2, kEvSimStart = 3, kEvPresentMarker = 4, kEvPresent = 5, kEvPublished = 6 };
struct TimelineEvent {
    std::int64_t qpc;
    std::uint32_t kind, tid;
    std::uint64_t frame, extra;
};
constexpr int kTimeline = 4096;

// NGX (DLSS without Streamline) diagnostics, written by the add-on's hooks in the driver's _nvngx.dll.
struct NgxStats {
    std::uint32_t hooks;  // bits: 0/1 D3D12 Create/EvaluateFeature, 2/3/4 Vulkan CreateFeature/CreateFeature1/EvaluateFeature, 5/6 D3D11 Create/EvaluateFeature
    std::uint32_t create_calls, dlss_creates, evaluate_calls, dlss_calls, unknown_handle_calls, resets;
    std::uint32_t feature_calls[16];  // EvaluateFeature calls per NGX feature id
    std::uint32_t create_flags;       // DLSS create flags (HDR, low-res MV, jittered MV, depth inverted, ...)
    std::uint32_t render_w, render_h, out_w, out_h;
    std::uint32_t depth_w, depth_h, depth_format, mv_w, mv_h, mv_format;
    std::uint32_t color_w, color_h, color_format, output_w, output_h, output_format;
    std::uint32_t subrect_w, subrect_h;
    float jitter[2], mv_scale[2];
    std::uint32_t dlss_feature;  // 1 Super Resolution, 13 Ray Reconstruction (0: none seen)
    std::uint32_t identified_by_inputs;  // DLSS handles recognised from their inputs (created before our hooks)
    std::uint32_t frames_published;  // frames published from DLSS calls (camera estimated by the presenter)
    std::uint32_t frames_joined;     // depth and motion vectors taken at the DLSS call for the game's own (Streamline) camera
    // Optional masks the game hands DLSS (diagnostics; bits: kNgxMask...), and the bias-current-colour mask's texture.
    std::uint32_t masks, bias_w, bias_h, bias_format;
};
enum NgxMask : std::uint32_t { kNgxMaskTransparency = 1, kNgxMaskParticles = 2, kNgxMaskAnimatedTexture = 4, kNgxMaskBiasCurrentColor = 8,
                               kNgxMaskTransparencyLayer = 16, kNgxMaskTransparencyOpacity = 32, kNgxMaskTransparencyMvecs = 64,
                               kNgxMaskDisocclusion = 128, kNgxMaskResponsivity = 256 };

// AMD FidelityFX (FSR 3.1 / FSR 4) upscaler calls, for diagnostics and games without Streamline.
struct FsrStats {
    std::uint32_t hooks;  // bits: 2*i create, 2*i+1 dispatch for amd_fidelityfx_dx12 / _loader_dx12 / _upscaler_dx12; 6/7: FSR 3.0 SDK create/dispatch; 8/9: FSR 2 create/dispatch; 10: FSR 3.0 frame generation points (diagnostics, ffx_hooks.cpp kFgEntries)
    std::uint32_t upscale_creates, upscale_dispatches, resets, create_flags;
    std::uint32_t render_w, render_h, out_w, out_h, depth_format, mv_format, depth_state, output_state;
    float jitter[2], mv_scale[2];
    float near_plane, far_plane, fov;  // as FSR is told them (fov: vertical, radians)
    std::uint32_t frames_published, outputs_copied;
    // Optional masks the game hands FSR (diagnostics): bit 0 reactive, bit 1 transparency & composition; their sizes.
    std::uint32_t masks, reactive_w, reactive_h, composition_w, composition_h;
};

// The predicted camera (Settings::predict_camera; shared/input_feed.hpp), the presenter's record: each raw mouse event as it takes
// it (raw ring), how far ahead to forecast (horizon_ms, from its pacing), and whether to (ok, with reason when not; pitch_ok) -
// published every refresh (published_qpc).
struct MouseEvent { std::int64_t qpc; std::int32_t dx, dy; };
enum FeedReason : LONG {
    kFeedOn = 0, kFeedOff, kFeedNoPresenter, kFeedNotFollowing, kFeedMenu, kFeedNothing, kFeedNotTrusted,
    kViewUnavailable, kViewLayout, kViewNoRead, kViewPeek, kViewLearning, kViewStationary,
    kViewInvalid, kViewUnpaired, kViewStale, kViewDraining, kViewNoForecast,
    kViewLayoutFailed, kViewFault,
    kViewNotPlayer, kViewHands,  // (E048)
};
inline const char* feed_reason_text(LONG r) {
    switch (r) {
        case kFeedOn: return "applied";
        case kViewUnavailable: return "view hook unavailable";
        case kViewLayout: return "camera layout unverified";
        case kViewLayoutFailed: return "camera layout check failed for this session";
        case kViewFault: return "camera adapter faulted for this session";
        case kViewNotPlayer: return "not the player's own steady view (a menu, a cutscene, a scope moving, a cut)";
        case kViewHands: return "the hands and weapon cannot turn with the view now";
        case kViewNoRead: return "no buffered mouse read";
        case kViewPeek: return "unread input unavailable";
        case kViewLearning: return "learning sensitivity";
        case kViewStationary: return "no turn";
        case kViewInvalid: return "invalid camera transform";
        case kViewUnpaired: return "no matching render scope";
        case kViewStale: return "mouse read too old";
        case kViewDraining: return "returning previous mouse lead";
        case kViewNoForecast: return "late input only";
        case kFeedOff: return "off";
        case kFeedNoPresenter: return "the presenter is not publishing (not running, or reprojection off)";
        case kFeedNotFollowing: return "the camera does not follow the mouse (a menu, or the mouse model still learning)";
        case kFeedMenu: return "ReShade menu open";
        case kFeedNothing: return "nothing to feed (a latency mode that shows a camera between past frames)";
        case kFeedNotTrusted: return "the game adapter is still being checked, or cannot feed this game";
        default: return "?";
    }
}
// The presenter's input gate can be ready even when the adapter has
// rejected the layout or the frame required no turn.
inline const char* feed_status_text(LONG reason) {
    return reason == kFeedOn ? "ready" : feed_reason_text(reason);
}
struct PredictFeed {
    static constexpr int kRing = 1024;  // (an 8 kHz mouse: 128 ms - the feed reads back 16 ms)
    volatile LONG64 raw_count;
    MouseEvent raw[kRing];
    float horizon_ms;
    float ahead_ms;  // how far the camera shown runs ahead of its own image's camera: the horizon of a view read from the engine
    volatile LONG ok, pitch_ok, reason;
    volatile LONG64 published_qpc;
};

// E030: the engine's own camera handed with each frame (shared/direct_camera.hpp). The presenter's verdict, which the add-on goes by (it
// skips the camera search only while the camera is proven), why the last frame had none on each side (direct_camera::Reason), and counts
// since start: the add-on's per present, the presenter's per frame taken in with an estimated camera.
enum DirectVerdict : LONG { kDirectChecking = 0, kDirectProven = 1, kDirectRejected = 2 };
struct DirectStatus {
    volatile LONG verdict;           // presenter: DirectVerdict
    volatile LONG addon_reason;      // add-on: at the last present
    volatile LONG presenter_reason;  // presenter: at the last frame taken in
    volatile LONG pad;
    // add-on: frames the engine rendered with a camera captured, presents that sent one, presents whose frame skipped the camera search,
    // presents that sent none (by why)
    volatile LONG64 captured, sent, search_skipped, addon_fallback;
    volatile LONG64 addon_by_reason[24];
    // presenter: frames followed by the direct camera, frames it was checked against the measured motion and agreed, disagreed, frames
    // that went the generic way, cuts followed as one
    volatile LONG64 used, verified, disagreed, presenter_fallback, cuts;
};

struct Shared {
    std::uint32_t magic, version;
    std::uint32_t producer_pid, pad0;
    std::uint64_t session;  // unique per producer instance; part of every object name
    LUID adapter;
    std::uint64_t game_hwnd;
    std::uint32_t backbuffer_format, color_space;  // DXGI_FORMAT / DXGI_COLOR_SPACE_TYPE
    std::uint32_t backbuffer_width, backbuffer_height;
    volatile LONG64 latest_ready_frame;
    std::int64_t qpc_frequency;
    SlotMeta slots[kSlots];
    Settings settings;
    PresenterStatus presenter;
    HookStats hooks;
    NgxStats ngx;
    FsrStats fsr;
    volatile LONG presents_without_frame;  // consecutive game presents with no captured frame (menus, loading)
    volatile LONG overlay_open;            // the ReShade menu is open (the game gets no mouse; its frame is shown as it is)
    // The game's own camera checked against its motion vectors (camera_check.hpp), written by the presenter
    // and remembered per game by the add-on: 0 used (nothing against it so far), 1 unusable - the add-on
    // publishes frames from the upscaler's call with a camera the presenter estimates, 2 the estimate was no
    // better - the game's camera stays.
    volatile LONG game_camera_check;
    // Totals since start: images the game presented and frames it rendered (distinct frames with camera
    // data). Frame generation presents two or more images per rendered frame.
    volatile LONG presents_total, frames_total;
    // ...and calls the game made to its frame generation (DLSS FG evaluations, FSR frame generation
    // dispatches): frame generation is on even where ReShade sees only the rendered frames' presents.
    volatile LONG generation_calls;
    // 1: the game runs on Vulkan (the add-on, at its present) - the measured orbit pivot is never used there (main.cpp measured_orbit).
    volatile LONG game_vulkan;
    // The motion search's result, written by the presenter (motion_search.hpp): the add-on then hands that target over as the motion.
    volatile LONG motion_found;
    std::uint32_t motion_candidate, motion_channel_x, motion_channel_y;
    float motion_scale_x, motion_scale_y;
    // ...a target that holds vectors only for what moves on its own (motion_partial 1): the raw value of its channels x, y where nothing was drawn.
    std::uint32_t motion_partial;
    float motion_clear_x, motion_clear_y;
    // The add-on's turn: the target found is gone (a change of resolution): +1, and the presenter starts over. The presenter's turn: candidates ruled out, a bit each.
    volatile LONG motion_restarts;
    std::uint64_t motion_ruled_out[4];
    volatile LONG camera_share;  // (percent of the last frames the camera found was used on: the status line)
    volatile LONG camera_held[8];  // (the camera search's places that win, by key: the add-on reads them every frame, whatever its budget; 0: none)
    volatile LONG camera_held_state;  // (on the last frame that moved and was judged, the places held: 1 predicted it, 2 did not - the add-on searches whole frames again; 0 not known)
    // The game's ReShade, for the presenter's own (output_effects.hpp), written by the add-on: 1 its effects are on and at least one of the
    // user's techniques is enabled; the preset as the game has it now, written to FrameWarp\ReShadePreset.ini - +1 each time it is written.
    volatile LONG reshade_fx_active;
    volatile LONG reshade_preset_serial;
    PredictFeed feed;  // (the predicted camera - see PredictFeed)
    volatile LONG64 timeline_count;
    TimelineEvent timeline[kTimeline];
    DirectStatus direct;  // (E030: the direct camera - see DirectStatus)
    // E062: whether the player's own view is on the screen, from a game adapter whose engine tells (GamePlay). Not: a main menu over a hidden
    // world whose camera still follows the mouse, a loading screen, a menu, a cutscene - the frame is shown as it is, nothing turned.
    volatile LONG game_play;
};
// The game's own window, of all a process can present to. unknown: the answer while none is followed yet.
inline bool game_window(const Shared* s, const void* hwnd, bool unknown = false) {
    return s && s->game_hwnd ? s->game_hwnd == reinterpret_cast<std::uint64_t>(hwnd) : unknown;
}
// Whether picture_w, picture_h hold now: a presenter that has ended leaves its last ones.
inline bool between_bars(const Shared& s) { return s.presenter.pid && s.settings.black_bars && s.presenter.picture_w; }
// A whole picture of the game: the back buffer's size or, with black bars, that of the picture between them.
inline bool picture_sized(const Shared& s, std::uint64_t w, std::uint64_t h) {
    return (w == s.backbuffer_width && h == s.backbuffer_height) || (between_bars(s) && w == s.presenter.picture_w && h == s.presenter.picture_h);
}
enum GamePlay : LONG { kPlayUnknown = 0, kPlayOn = 1, kPlayNot = 2 };

inline void push_event(Shared* s, EventKind kind, std::uint64_t frame, std::uint64_t extra = 0) {
    if (!s) return;
    const LONG64 index = InterlockedIncrement64(&s->timeline_count) - 1;
    auto& e = s->timeline[index % kTimeline];
    e.qpc = qpc_now(); e.kind = kind; e.tid = GetCurrentThreadId(); e.frame = frame; e.extra = extra;
}

inline std::wstring map_name(DWORD pid) { return L"Local\\FrameWarp_" + std::to_wstring(pid); }
inline std::wstring object_name(DWORD pid, std::uint64_t session, const wchar_t* what, int slot = -1, int tex = -1,
                                std::uint32_t generation = 0) {
    std::wstring s = L"Local\\FrameWarp_" + std::to_wstring(pid) + L"_" + std::to_wstring(session) + L"_" + what;
    if (slot >= 0) s += L"_s" + std::to_wstring(slot);
    if (tex >= 0) s += L"_t" + std::to_wstring(tex) + L"_g" + std::to_wstring(generation);
    return s;
}


}  // namespace fw
