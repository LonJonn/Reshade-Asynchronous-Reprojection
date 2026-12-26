#include "addon/adapters/unreal5/game_probe.hpp"
#include "addon/support/inline_hook.hpp"
#include <cstring>
#include <windows.h>

namespace fw {
namespace {
// ForceTagStreamlineBuffers in SandFall-Win64-Shipping.exe (current Steam build), found by disassembling it.
constexpr std::uint32_t kRva = 0x495D1F0;
constexpr std::uint8_t kExpect[8] = {0x48, 0x83, 0xEC, 0x28, 0x8B, 0x0D, 0xDE, 0x0B};
InlineHook g_hook;
bool force_tags() { return true; }
}  // namespace

void force_streamline_tags() {
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!wcsstr(exe, L"SandFall-Win64-Shipping.exe") || g_hook.installed()) return;
    std::uint8_t* target = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr)) + kRva;
    if (std::memcmp(target, kExpect, sizeof(kExpect)) != 0) return;  // different build
    g_hook.install(target, reinterpret_cast<void*>(&force_tags));
}

}  // namespace fw
