#pragma once
// The game adapters' host inside the game (adapter.hpp, host_logic.hpp): picks the game's adapter when the add-on loads
// and, only if there is one, registers the ReShade events it needs and passes them on as plain values.
#include "addon/adapters/adapter.hpp"
#include "addon/adapters/host_logic.hpp"
#include "shared/foreground_mouse.hpp"
#include <functional>

namespace fw { struct FrameTap; }

namespace fw::adapters::host {

// Where kCapHud's outputs go: (picture, kind, context) as Producer::on_hud_before_d3d11 takes them (HudBefore's values).
// Called on the game's thread, outside the host's lock, only while the adapter is trusted and the capability on.
using HudSink = std::function<void(std::uint64_t picture, std::uint32_t kind, std::uint64_t context)>;

// kCapFirstPerson (Direct3D 11): whether the viewmodel mask is wanted now (reprojection on - automatic since E020, no box), and
// where the frame's coverage goes
// at its present - (texture: ID3D11Texture2D* R8, context: the immediate one, the first-person depth range) as
// Producer::on_viewmodel_d3d11 takes them. The adapter's first-person draws are drawn again for it (viewmodel_cover.hpp).
using ViewmodelWanted = std::function<bool()>;
using ViewmodelSink = std::function<void(std::uint64_t texture, std::uint64_t context, float lo, float hi)>;

// kCapInputFeed: whether the predictive view is wanted now (the panel's box). The first time it is, the adapter's hook observing
// the game's mouse reads is installed; each present tells input_feed whether it may turn the view (the capability given).
// Off from the start: no hook is installed.
using FeedWanted = std::function<bool()>;

// The same on Direct3D 12, from a plane the game writes instead of draws (plane_source.hpp): for Producer::set_frame_tap once init is
// done. nullptr: the game's adapter knows no such plane.
FrameTap* viewmodel_tap();

void init(HudSink hud_sink, ViewmodelWanted viewmodel_wanted = nullptr, ViewmodelSink viewmodel_sink = nullptr, FeedWanted feed_wanted = nullptr);
void shutdown();
// A capability to be used now (offered, switched on, the adapter trusted).
bool gives(Capability cap);
// The viewmodel mask can come for this game (automatic, E020): kCapFirstPerson offered and switched on, first-person detection not
// given up for the run and the adapter not faulted - true while it is still being checked too (the presenter then says so).
bool viewmodel_available();
// The adapter gives the HUD (kCapHud, trusted) and `resource` is one of the swap chain's back buffers: what it says about
// that back buffer's HUD comes before ui_layer's own fourth pattern there (addon.cpp).
bool claims_back_buffer_hud(std::uint64_t resource);
// (E030) The generic HUD paths a trusted adapter's HUD makes redundant now (kCapHud given): ui_layer's own Direct3D 11
// discovery (ui_layer_aside.hpp) and HUD learning (paused as while the game gives its HUD). Asked once a present; logs when it changes.
bool hud_aside();

// What the core does differently for this game (adapter.hpp). Any time, before init too.
GameTraits game_traits();

struct Status {
    const char* name = nullptr;  // nullptr: no adapter in use
    const char* match = nullptr;       // the adapter made for this game, in use or switched off; nullptr: there is none
    const char* short_name = nullptr;  // ...its game, short
    Health::State health = Health::kProbation, first_health = Health::kProbation;
    std::uint32_t offered = 0, enabled = 0, started = 0;  // (started: those switched on when the game started - the others need a restart)
    const char* view_error = nullptr;  // why the engine's camera is not hooked (kCapViewTurn)
    // kCapForegroundMouse: the observer's channel while it runs (its state, and the presenter's choice of source), else nullptr and why
    const fgmouse::Channel* fg_mouse = nullptr;
    const char* fg_mouse_error = nullptr;
    const char* direct_error = nullptr;  // kCapDirectCamera: why the engine's camera is not hooked (nullptr: hooked)
};
Status status();
// E096: what [FrameWarp] Adapter and Adapter<Name> switch off, as Settings::adapter_off; and that taken up, once a present (true: changed).
std::uint32_t switched_off();
bool set_off(std::uint32_t off);
// The adapter's switches in [FrameWarp] (Adapter, Adapter<Name>) back to their defaults.
void reset_switches();

}  // namespace fw::adapters::host
