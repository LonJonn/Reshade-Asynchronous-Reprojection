#pragma once
// The development keys of ReShade.ini's [FrameWarp], each with the environment variable it reaches the presenter by. One table,
// read by the add-on (launch_presenter), so a tool that replays recordings can run with what the game runs with.
namespace fw {

struct DevKey {
    const char* ini;      // the key
    const char* env;      // its variable
    const wchar_t* wenv;  // ...for SetEnvironmentVariableW
    char highest;         // the values it takes: '1' to this digit, passed on as they are; anything else leaves the variable unset
    bool passes_zero;     // ...'0' passed on too, not left unset (a key whose variable tells on from off by its value)
};

inline constexpr DevKey kDevKeys[] = {
    {"CameraUse", "FW_CAMERA_USE", L"FW_CAMERA_USE", '1', true},
    // (2026-11-29, an 8-bit UI layer from the game's tags on an HDR picture left out, the HUD layer taken
    // from the HUD-less picture beside it instead - RE Requiem, DLSS FG + HDR, its menu laid far too bright. Presenter:
    // Renderer::set_ui_tag_hdr_skip. On by default since 2026-11-29 (Requiem fixed in game) - UiTagHdr=0 lays it as stored, as before)
    {"UiTagHdr", "FW_UI_TAG_HDR", L"FW_UI_TAG_HDR", '1', true},
    // (2026-11-29, reprojection off and on again while the video memory guard holds something back brings
    // everything back at once and checks again - still short: back in one step. Presenter: MemoryGuard::retry, panel hint in
    // panel.cpp. On by default since 2026-11-29 - VramRetryOnToggle=0: the guard's own timer only, as before)
    {"VramRetryOnToggle", "FW_VRAM_RETRY", L"FW_VRAM_RETRY", '1', true},
    // (2026-11-25, with XPAR's own motion estimate and the game's camera found, the scenery's
    // motion from that camera and depth - the estimate kept where it is 2 render px or more off it. On by default since 2026-11-25 (fine in
    // EDF6): CameraScenery=0 turns it off)
    {"CameraScenery", "FW_CAMERA_SCENERY", L"FW_CAMERA_SCENERY", '1', true},
    // (2026-11-25: every refresh handed to the XPAR test game's scorer - BenchDoor in main.cpp, src/shared/test_bench.hpp)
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
