#pragma once
// The development keys of ReShade.ini's [FrameWarp], each with the environment variable it reaches the presenter by. One table,
// read by the add-on (launch_presenter) and by dev/seq_replay, so a replay runs with what the game runs with: the replays were
// written by hand and fell behind the game's keys more than once, and a day of results went with them.
namespace fw {

struct DevKey {
    const char* ini;      // the key
    const char* env;      // its variable
    const wchar_t* wenv;  // ...for SetEnvironmentVariableW
    char highest;         // the values it takes: '1' to this digit, passed on as they are; anything else leaves the variable unset
    bool passes_zero;     // ...'0' passed on too, not left unset (a key whose variable tells on from off by its value)
};

inline constexpr DevKey kDevKeys[] = {
    {"FeedGridKey", "FW_FEED_KEY", L"FW_FEED_KEY", '1', false},
    {"CameraUse", "FW_CAMERA_USE", L"FW_CAMERA_USE", '1', true},
    {"CameraDump", "FW_CAMERA_DUMP", L"FW_CAMERA_DUMP", '2', false},  // (2: object matrices too, every frame searched - see camera_search.cpp g_dump)
    // (2026-11-29, dev/PLAN_hdr_hudless.md step 1: the Streamline HUD-less picture in R11G11B10_FLOAT taken - Cyberpunk with HDR on;
    // on by default since 2026-11-29 (Cyberpunk HDR + FG: the HUD held) - HudlessFloat=0 refuses it as before. Add-on side,
    // streamline_hooks.cpp tag_kind)
    {"HudlessFloat", "FW_HUDLESS_FLOAT", L"FW_HUDLESS_FLOAT", '1', true},
    // (2026-11-29, dev/PLAN_hdr_hudless.md: an 8-bit UI layer from the game's tags on an HDR picture left out, the HUD layer taken
    // from the HUD-less picture beside it instead - RE Requiem, DLSS FG + HDR, its menu laid far too bright. Presenter:
    // Renderer::set_ui_tag_hdr_skip. On by default since 2026-11-29 (Requiem fixed in game) - UiTagHdr=0 lays it as stored, as before)
    {"UiTagHdr", "FW_UI_TAG_HDR", L"FW_UI_TAG_HDR", '1', true},
    // (2026-11-29, dev/PLAN_vram_retry.md: reprojection off and on again while the video memory guard holds something back brings
    // everything back at once and checks again - still short: back in one step. Presenter: MemoryGuard::retry, panel hint in
    // addon.cpp. On by default since 2026-11-29 - VramRetryOnToggle=0: the guard's own timer only, as before)
    {"VramRetryOnToggle", "FW_VRAM_RETRY", L"FW_VRAM_RETRY", '1', true},
    // (2026-11-29, dev/PLAN_hdr_hudless.md "The latch": a final picture drawn whole - no picture copied in - then copied onto the
    // back buffer ends a first-pattern frame (Cyberpunk after its frame generation was on). Add-on: ui_layer.cpp target(). On by
    // default since 2026-11-29 - FinalUnarmedEnd=0 turns it off)
    {"FinalUnarmedEnd", "FW_FINAL_UNARMED", L"FW_FINAL_UNARMED", '1', true},
    // (2026-11-25, dev/PLAN_exact_camera_motion.md step 1: with XPAR's own motion estimate and the game's camera found, the scenery's
    // motion from that camera and depth - the estimate kept where it is 2 render px or more off it. On by default since 2026-11-25 (fine in
    // EDF6): CameraScenery=0 turns it off)
    {"CameraScenery", "FW_CAMERA_SCENERY", L"FW_CAMERA_SCENERY", '1', true},
    // (2026-11-25: the game's HUD layer checked by the scenery's motion where there is no upscaler output - Renderer::set_layer_check_motion)
    {"LayerCheckMotion", "FW_LAYER_MOTION", L"FW_LAYER_MOTION", '1', false},
    // (2026-11-25: the fourth HUD pattern on Direct3D 11 - the HUD drawn straight onto the back buffer after the picture, a HUD-less copy
    // before it; ui_layer.cpp, dev/PLAN_d3d11_fourth_pattern.md. On by default since 2026-11-25 (Metro: its HUD 3.7 -> 0.1 ms):
    // D3D11BackBufferHud=0 turns it off)
    {"D3D11BackBufferHud", "FW_D3D11_BB_HUD", L"FW_D3D11_BB_HUD", '1', true},
    // (2026-11-25: every refresh handed to the XPAR test game's scorer - BenchDoor in main.cpp, src/shared/test_bench.hpp, dev/testgame)
    {"TestBench", "FW_TESTBENCH", L"FW_TESTBENCH", '1', false},
    // E033, the NVIDIA warp's UI layer (single-digit flags only: survives launch_through_explorer with no arbitrary strings).
    {"NvidiaHybridUiPremul", "FW_NVIDIA_HYBRID_UI_PREMUL", L"FW_NVIDIA_HYBRID_UI_PREMUL", '1', true},
};

// The variable's value for a key's first character (0: not set).
inline char dev_key_value(const DevKey& k, char c) {
    if (c == '0' && k.passes_zero) return '0';
    return c >= '1' && c <= k.highest ? c : 0;
}

}  // namespace fw
