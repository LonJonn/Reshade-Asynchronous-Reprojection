#include "addon/adapters/unreal5/stalker2.hpp"
#include "addon/adapters/host_logic.hpp"
#include <mutex>

namespace fw::adapters {
namespace {
// WHAT MARKS THE HANDS AND THE WEAPON (E052, the six probe files of E048 session 2: rifle at the hip, aimed and in a fast turn, pistol, knife,
// empty hands). Bit 0x40 of the third target's alpha, where the base pass's targets become readable: on all 449,373 near pixels of the
// five with hands, and on none other of 7.4 million - a body on the ground two metres off among them. The camera, and the frame's number,
// come after the pass: one frame late. The same target is written again later, then with most of it gone: that copy (it goes to a compute
// pass) is what the first look at these files scored, and not what host.cpp takes.
constexpr std::uint8_t kGBufferTargets = 7;  // (the base pass binds 7 with the depth buffer, the decals before it 4 - E044 session 1, ui_probe_1)
constexpr PlaneSignal kHands = {PlaneSignal::kTarget, 2, 3, kGBufferTargets, 1, 1, 0x40, 0x40};

std::mutex g_mutex;
std::string g_setting;
}  // namespace

bool stalker2_matches(const GameInfo& game) { return exe_name(game.exe_path) == L"stalker2-win64-shipping.exe"; }

void stalker2_set_signal(const std::string& text) {
    std::lock_guard lock(g_mutex);
    g_setting = text;
}

PlaneSignal stalker2_hands() {
    std::lock_guard lock(g_mutex);
    PlaneSignal s;
    if (toolkit::parse_plane_signal(g_setting, s, kGBufferTargets)) return s;
    s = kHands;
    s.depth_too = true;
    return s;
}

std::unique_ptr<GameAdapter> stalker2_create() { return std::make_unique<Stalker2Adapter>(); }

}  // namespace fw::adapters
