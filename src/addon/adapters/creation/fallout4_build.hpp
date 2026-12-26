#pragma once
// Fallout 4's build of Creation Engine (Fallout4.exe 1.11.240.0), for creation_engine.hpp and creation_view.cpp:
// all they need to know of this game. A game update that moves NiCamera's vtable, UpdateWorldData, or the camera
// offsets embedded in rebuild's instructions is caught by find_engine: nothing is hooked, and the log says why.
#include "addon/adapters/creation/creation_engine.hpp"

namespace fw::adapters {

inline constexpr creation::Description kFallout4Build = {
    "Fallout 4",
    ".?AVNiCamera@@",
    58,     // NiCamera vtable length
    0x34,   // NiCamera::UpdateWorldData
    // push rbx; sub rsp, 20h; mov rbx, rcx; call <NiAVObject::UpdateWorldData>;
    // mov rcx, rbx; add rsp, 20h; pop rbx; jmp <NiCamera::UpdateWorldToCam>
    "40 53 48 83 EC 20 48 8B D9 E8 ?? ?? ?? ?? 48 8B CB 48 83 C4 20 5B E9 ?? ?? ?? ??",
    23,     // tail-jump rel32 offset inside UpdateWorldData
    {
        // First 144 bytes of rebuild (RVA 0x16d25d0 in 1.11.240): verifies translate +0xA0..+0xA8 and rotate rows +0x90, +0x80, +0x70/+0x74.
        {0x00,
         "48 8B C4 48 81 EC C8 00 00 00 F3 0F 10 99 A0 00 00 00 F3 0F 10 91 A4 00 00 00 0F 28 C3 "
         "F3 0F 10 A1 A8 00 00 00 F3 0F 10 A9 90 00 00 00 0F 28 CC F3 0F 59 C5 0F 29 70 E8 "
         "F3 0F 10 B1 94 00 00 00 0F 29 78 D8 F3 0F 10 B9 98 00 00 00 44 0F 29 40 C8 "
         "F3 44 0F 10 81 80 00 00 00 44 0F 29 48 B8 F3 44 0F 10 89 84 00 00 00 F3 0F 59 CF "
         "44 0F 29 50 A8 F3 44 0F 10 91 88 00 00 00 44 0F 29 58 98 F3 44 0F 10 59 74 "
         "44 0F 29 60 88 F3 44 0F 10 61 70"},
        // Frustum left read at +0x14d inside rebuild: movss xmm13, [rcx+0x160].
        {0x14d, "F3 44 0F 10 A9 60 01 00 00"},
    },
    0x70,   // world rotate (NiMatrix3: three 16-byte rows)
    0xA0,   // world translate (float[3])
    0x160,  // view frustum (left, right, top, bottom, near, far)
    5.0f,   // world camera near plane >= 5 (first-person camera is 1)
    3,      // world camera updates >= 3 times per frame
    "USER32.dll",
    "GetRawInputData",
    // (E099, constants probes of 26 December 2026)
    {752, 0, 4, 8, 12, 16, 37, 31},
};

}  // namespace fw::adapters
