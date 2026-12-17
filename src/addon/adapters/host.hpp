#pragma once
// The game adapters' host inside the game (adapter.hpp, host_logic.hpp): picks the game's adapter when the add-on loads
// and, only if there is one, registers the ReShade events it needs and passes them on as plain values.
#include "addon/adapters/adapter.hpp"
#include "addon/adapters/host_logic.hpp"
#include <functional>

namespace fw::adapters::host {

// Where kCapHud's outputs go: (picture, kind, context) as Producer::on_hud_before_d3d11 takes them (HudBefore's values).
// Called on the game's thread, outside the host's lock, only while the adapter is trusted and the capability on.
using HudSink = std::function<void(std::uint64_t picture, std::uint32_t kind, std::uint64_t context)>;

// kCapFirstPerson (Direct3D 11): whether the viewmodel mask is wanted now (the panel's box), and where the frame's coverage goes
// at its present - (texture: ID3D11Texture2D* R8, context: the immediate one, the first-person depth range) as
// Producer::on_viewmodel_d3d11 takes them. The adapter's first-person draws are drawn again for it (viewmodel_cover.hpp).
using ViewmodelWanted = std::function<bool()>;
using ViewmodelSink = std::function<void(std::uint64_t texture, std::uint64_t context, float lo, float hi)>;

// kCapInputFeed: whether the predicted camera is wanted now (the panel's box). The first time it is, the adapter's hook on the
// game's mouse reads is installed; each present tells input_feed whether it may feed (the capability given).
using FeedWanted = std::function<bool()>;

void init(HudSink hud_sink, ViewmodelWanted viewmodel_wanted = nullptr, ViewmodelSink viewmodel_sink = nullptr, FeedWanted feed_wanted = nullptr);
void shutdown();
// A capability to be used now (offered, switched on, the adapter trusted).
bool gives(Capability cap);
// The adapter gives the HUD (kCapHud, trusted) and `resource` is one of the swap chain's back buffers: what it says about
// that back buffer's HUD comes before ui_layer's own fourth pattern there (addon.cpp).
bool claims_back_buffer_hud(std::uint64_t resource);

struct Status {
    const char* name = nullptr;  // nullptr: no adapter for this game
    Health::State health = Health::kProbation, first_health = Health::kProbation;
    std::uint32_t offered = 0, enabled = 0;
    const char* view_error = nullptr;  // why the engine's camera is not hooked (kCapViewTurn)
};
Status status();

}  // namespace fw::adapters::host
