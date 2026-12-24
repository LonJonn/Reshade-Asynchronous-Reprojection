#pragma once
// S.T.A.L.K.E.R. 2's build of Unreal Engine 5.5.4 (Stalker2-Win64-Shipping.exe), for unreal5_engine.hpp and unreal5_view.cpp: all they need to
// know of this game. A game update that moves any of it is noticed as the engine is looked for: nothing is hooked, and the log says what.
#include "addon/adapters/unreal5_engine.hpp"

namespace fw::adapters {

inline constexpr unreal5::Description kStalker2Build = {
    "S.T.A.L.K.E.R. 2",
    "Stalker2Probe",
    L"stalker2",  // (stalker2_view.csv, stalker2_cameras.csv, stalker2_components.txt: Research/automation reads them)
    "UGSCLocalPlayer",
    {
        {"the constructor of UGSCLocalPlayer",
         "56 48 83 EC 20 48 89 CE E8 ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? 48 89 06 48 8D 05 ?? ?? ?? ?? 48 89 46 28 31 C0 48 89 86 D0 02 00 00 89 86 "
         "D8 02 00 00 0F 57 C0"},
        {"ULocalPlayer::CalcSceneView",
         "41 57 41 56 41 55 41 54 56 57 55 53 B8 78 16 00 00 E8 ?? ?? ?? ?? 48 29 C4 44 0F 29 8C 24 60 16 00 00 44 0F 29 84 24 50 16 00 00 0F 29 BC "
         "24 40 16 00 00 0F 29 B4 24 30 16 00 00 4C 89 4C 24 30 4C 89 44 24 28 49 89 D4 49 89 CE 4C 8B 84 24 E0 16 00 00 4C 8B 8C 24 E8 16 00 00"},
        {"ULocalPlayer::CalcSceneViewInitOptions",
         "41 57 41 56 41 54 56 57 55 53 48 83 EC 20 48 83 79 30 00 0F 84 ?? ?? ?? ?? 48 89 CF 66 0F 57 C0 66 0F 2E 81 90 00 00 00 0F 83 ?? ?? ?? ?? "
         "4C 89 C3 31 C0 4D 85 C0 0F 84 ?? ?? ?? ?? 66 0F 2E 87 98 00 00 00"},
        {"ULocalPlayer::GetProjectionData",
         "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC E8 0E 00 00 66 44 0F 29 BC 24 D0 0E 00 00 66 44 0F 29 B4 24 C0 0E 00 00 66 44 0F 29 AC 24 B0 "
         "0E 00 00 66 44 0F 29 A4 24 A0 0E 00 00 66 44 0F 29 9C 24 90 0E 00 00 66 44 0F 29 94 24 80 0E 00 00 66 44 0F 29 8C 24 70 0E 00 00 66 44 0F "
         "29 84 24 60 0E 00 00 66 0F 29 BC 24 50 0E 00 00 66 0F 29 B4 24 40 0E 00 00 44 89 4C 24 7C 4C 89 44 24 38 48 8B 05 ?? ?? ?? ?? 48 31 E0 48 "
         "89 84 24 38 0E 00 00 48 85 D2 0F 84 ?? ?? ?? ?? 49 89 CC 48 83 79 30 00"},
        {"UActorComponent::DoDeferredRenderUpdates_Concurrent",
         "56 57 53 48 83 EC 60 48 89 CE 48 8B 05 ?? ?? ?? ?? 48 31 E0 48 89 44 24 58 8A 81 90 00 00 00 A8 01 0F 84 ?? ?? ?? ?? 84 C0 0F 88 ?? ?? "
         "?? ?? 8A 86 91 00 00 00 A8 01 0F 84 ?? ?? ?? ?? 48 8B 0E 48 8B 81 68 03 00 00 48 8D 15 ?? ?? ?? ?? 48 39 D0"},
        {"UPrimitiveComponent::SendRenderTransform_Concurrent",
         "56 57 53 48 83 EC 60 48 89 CE 48 8B 05 ?? ?? ?? ?? 48 31 E0 48 89 44 24 58 48 8B 01 48 8B 80 78 05 00 00 48 8D 0D ?? ?? ?? ?? 48 39 C8 "
         "0F 85 ?? ?? ?? ?? F6 86 91 01 00 00 20 0F 85 ?? ?? ?? ?? 48 8B 86 A0 00 00 00 48 85 C0 0F 84 ?? ?? ?? ?? 0F B6 80 3A 01 00 00 83 F8 01 "
         "0F 85 ?? ?? ?? ?? 80 BE 91 01 00 00 00 0F 88 ?? ?? ?? ?? 4C 8D 86 D0 01 00 00 48 8B 06 48 8D 7C 24 20 48 89 F1 48 89 FA FF 90 60 05 00 "
         "00 48 8B 47 30 48 89 86 28 01 00 00 0F 10 07 0F 10 4F 10 0F 10 57 20 0F 11 96 18 01 00 00 0F 11 8E 08 01 00 00 0F 11 86 F8 00 00 00 8A "
         "86 91 01 00 00 C0 E8 07 8A 8E 92 01 00 00 80 E1 FE 08 C1 88 8E 92 01 00 00"},
        {"FScene::UpdatePrimitiveTransform",
         "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC 48 06 00 00 66 44 0F 29 BC 24 30 06 00 00 66 44 0F 29 B4 24 20 06 00 00 66 44 0F 29 AC 24 10 "
         "06 00 00 66 44 0F 29 A4 24 00 06 00 00 66 44 0F 29 9C 24 F0 05 00 00 66 44 0F 29 94 24 E0 05 00 00 66 44 0F 29 8C 24 D0 05 00 00 66 44 0F "
         "29 84 24 C0 05 00 00 66 0F 29 BC 24 B0 05 00 00 66 0F 29 B4 24 A0 05 00 00 49 89 D6 48 89 CB 48 8B 05 ?? ?? ?? ?? 48 31 E0 48 89 84 24 98 "
         "05 00 00 48 83 BA F0 02 00 00 00"},
    },
    16, 74, 0x11d,                      // table_at, updates_send_at, send_scene_call_at
    0x2f0 / 8, 0x2f8 / 8, 0x378 / 8,    // slot_init_options, slot_calc_scene_view, slot_projection_data
    0x368 / 8,                          // slot_send_transform
    0x90,                               // render_state
    0x1d0,                              // component_pose
    0xf8, 0x192,                        // bounds, bounds_once
    0x2f0,                              // scene_proxy
    250, 100,                           // body_within, held_within
};

}  // namespace fw::adapters
