// The settings panel (panel.hpp). Every setting is in one place: the ones players use in Overview, Feel and Picture, what needs the
// game's adapter in the adapter's own tab, the rest in Advanced.
#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>
#include "addon/panel.hpp"
#include "addon/adapters/host.hpp"
#include "addon/capture_timer.hpp"
#include "addon/direct_camera.hpp"
#include "addon/ffx_hooks.hpp"
#include "addon/frame_cap.hpp"
#include "addon/hud_learn.hpp"
#include "addon/input_feed.hpp"
#include "addon/ngx_hooks.hpp"
#include "addon/output_effects.hpp"
#include "addon/producer.hpp"
#include "addon/reshade_feed.hpp"
#include "addon/streamline_hooks.hpp"
#include "addon/viewmodel_cover.hpp"
#include "addon/viewmodel_cover12.hpp"
#include "shared/direct_camera.hpp"
#include "shared/fill_rule.hpp"
#include "shared/game_input.hpp"
#include "shared/input_feed.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>

namespace {

const ImVec4 kWarn(1.0f, 0.6f, 0.2f, 1.0f), kGood(0.5f, 0.84f, 0.58f, 1.0f);

const char* format_name(std::uint32_t f) {
    switch (f) {
        case 0: return "-";
        case DXGI_FORMAT_R32G8X24_TYPELESS: return "R32G8X24_TYPELESS";
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return "D32S8";
        case DXGI_FORMAT_R32_TYPELESS: return "R32_TYPELESS";
        case DXGI_FORMAT_D32_FLOAT: return "D32";
        case DXGI_FORMAT_R24G8_TYPELESS: return "R24G8_TYPELESS";
        case DXGI_FORMAT_R16G16_FLOAT: return "RG16F";
        case DXGI_FORMAT_R32G32_FLOAT: return "RG32F";
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return "RGBA16F";
        case DXGI_FORMAT_R10G10B10A2_UNORM: return "RGB10A2";
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: return "RGB10A2_TYPELESS";
        case DXGI_FORMAT_R8G8B8A8_UNORM: return "RGBA8";
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: return "RGBA8_TYPELESS";
        case DXGI_FORMAT_B8G8R8A8_UNORM: return "BGRA8";
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: return "BGRA8_TYPELESS";
        case DXGI_FORMAT_R11G11B10_FLOAT: return "R11G11B10F";
        default: return nullptr;
    }
}

// An option's explanation, shown while the mouse rests on it (keeps the panel compact).
void hint(const char* text) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) return;
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 36.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}
// ...and of a setting the current path does not read (why: the reason, shown under it; null: in use - the plain hint).
void hint(const char* text, const char* why) {
    if (!why) { hint(text); return; }
    const std::string both = std::string(text) + "\n\nNot in use now: " + why + ".";
    hint(both.c_str());
}

// A line of explanation under a setting, wrapped.
void note(const char* text) {
    ImGui::Indent(ImGui::GetFrameHeight());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s", text);
    ImGui::PopTextWrapPos();
    ImGui::Unindent(ImGui::GetFrameHeight());
}

std::string config(const char* key) {
    char value[64]{};
    size_t size = sizeof(value);
    if (!reshade::get_config_value(nullptr, "FrameWarp", key, value, &size)) return {};
    return value;
}

struct Panel {
    const fw::PanelHost& host;
    fw::Producer* const g_producer;
    fw::Shared& sh;
    fw::Settings& s;
    fw::HookStats& h;
    fw::PresenterStatus& p;
    const fw::adapters::host::Status adapter;
    const bool alive;

    explicit Panel(const fw::PanelHost& from)
        : host(from), g_producer(from.producer), sh(*from.producer->shared()), s(sh.settings), h(sh.hooks), p(sh.presenter),
          adapter(fw::adapters::host::status()), alive(from.presenter_running()) {}

    void draw();
    void header();
    void warnings();
    void overview();
    void feel();
    void picture();
    void adapter_tab();
    void adapter_details();
    void advanced();
    void warp_tuning();
    void attached_tuning();
    void hud_tuning();
    void camera_model();
    void frame_pacing();
    void debug_views();
    void feature_test();
    void upscaler_diagnostics();
};

void Panel::draw() {
    // The panel's size (Settings::ui_scale, 1 .. 4 times): its font drawn bigger - the controls, sized by the font, with it.
    // ReShade's own windows stay as they are.
    struct PanelScale {
        bool pushed = false;
        explicit PanelScale(float k) {
            if (!(k > 1.001f)) return;
            ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * std::min(k, 4.0f));
            pushed = true;
        }
        ~PanelScale() { if (pushed) ImGui::PopFont(); }
    } panel_scale(s.ui_scale);
    {
        // Pulled out of ReShade's bar, the panel stays a loose window in the next sessions; docked again, a tab
        // (dock_panel_by_default). What is remembered is how the panel is, once it has been that way for a few
        // draws in a row - not a change seen happening: a tab that is not the open one is not drawn at all, so a
        // tab pulled straight out of the bar is first seen here when it is already loose.
        static int saved = -1, seen = -1, streak = 0;
        if (saved < 0) {
            char choice[8] = "";
            size_t choice_size = sizeof(choice);
            saved = reshade::get_config_value(nullptr, "FrameWarp", "PanelDocked", choice, &choice_size) && choice[0] == '0' ? 0 : 1;
        }
        const int docked = ImGui::IsWindowDocked() ? 1 : 0;
        streak = docked == seen ? streak + 1 : 0;
        seen = docked;
        if (streak >= 10 && docked != saved) {
            reshade::set_config_value(nullptr, "FrameWarp", "PanelDocked", docked ? "1" : "0");
            saved = docked;
        }
    }
    // (long lines wrap at the panel's edge)
    struct Wrap {
        Wrap() { ImGui::PushTextWrapPos(0.0f); }
        ~Wrap() { ImGui::PopTextWrapPos(); }
    } wrap;
    header();
    warnings();
    if (!ImGui::BeginTabBar("###panel_tabs")) return;
    if (ImGui::BeginTabItem("Overview")) { overview(); ImGui::EndTabItem(); }
    if (ImGui::BeginTabItem("Feel")) { feel(); ImGui::EndTabItem(); }
    if (ImGui::BeginTabItem("Picture")) { picture(); ImGui::EndTabItem(); }
    char label[64] = "Adapter###adapter";  // (one id: the tab stays the open one whatever its title)
    if (adapter.short_name) std::snprintf(label, sizeof(label), "Adapter: %s###adapter", adapter.short_name);
    if (ImGui::BeginTabItem(label)) { adapter_tab(); ImGui::EndTabItem(); }
    if (ImGui::BeginTabItem("Advanced")) { advanced(); ImGui::EndTabItem(); }
    ImGui::EndTabBar();
}

void Panel::header() {
    ImGui::TextUnformatted("FrameWarp");
    ImGui::SameLine();
    ImGui::TextDisabled(FW_VERSION);
    hint("Based on XPAR (xPoiler's Asynchronous Reprojection).");
    ImGui::SameLine();
    const bool working = alive && s.enabled && !s.show_original && p.latewarp == 2 && p.memory_guard < 3 && p.frame_generation != 1;
    if (working) ImGui::TextColored(kGood, "Working");
    else if (!s.enabled) ImGui::TextDisabled("Off");
    else if (!alive) ImGui::TextColored(kWarn, "Not running");
    else if (p.latewarp == 0) ImGui::TextDisabled("Starting NVIDIA warp...");
    else if (p.latewarp == 1 || p.memory_guard >= 3 || p.frame_generation == 1) ImGui::TextColored(kWarn, "Paused");
    else ImGui::TextDisabled("Showing the original picture");
    if (alive && p.display_hz > 1.0f) {
        ImGui::SameLine();
        ImGui::TextDisabled("%.0f Hz | game %.0f FPS", p.display_hz, p.source_fps);
    }
    if (!alive && s.enabled && ImGui::Button("Start presenter")) host.start_presenter();
}

// What needs the player, over the tabs: seen whichever is open.
void Panel::warnings() {
    if (alive && p.latewarp == 1) {
        ImGui::PushStyleColor(ImGuiCol_Text, kWarn);
        ImGui::TextWrapped("%s", p.message);
        ImGui::PopStyleColor();
    }
    if (alive && p.hardware_scheduling == 1)
        ImGui::TextColored(kWarn,
                           "Hardware-accelerated GPU scheduling is OFF: output may not reach the refresh rate.\n"
                           "Turn it on in Windows Settings > System > Display > Graphics, then restart the PC.");
    if (alive && p.frame_generation == 1)
        ImGui::TextColored(kWarn,
                           "Frame generation is on in the game: FrameWarp is paused, the game is shown as it is.\n"
                           "Turn the game's frame generation off to use FrameWarp.");
    if (alive && p.memory_guard >= 3)
        ImGui::TextColored(kWarn,
                           "Not enough video memory for FrameWarp next to the game: FrameWarp is paused, the game is shown as it is.\n"
                           "It starts again by itself once there is room. Lower the game's texture quality to make room.");
    else if (alive && p.memory_guard)
        ImGui::TextColored(kWarn, "FrameWarp paused the sight window search and the scenery behind the weapon because video memory is low.");
    // (VramRetryOnToggle, on by default - reprojection off and on again retries at once - the presenter's
    // MemoryGuard::retry. The key reaches this process's environment at the presenter's launch - see launch_presenter)
    if (alive && p.memory_guard) {
        static int vram_retry = -1, vram_retry_frames = 0;
        if (vram_retry < 0 || ++vram_retry_frames % 300 == 0) {
            wchar_t v[4]{};
            vram_retry = GetEnvironmentVariableW(L"FW_VRAM_RETRY", v, 4) && v[0] == L'0' ? 0 : 1;
        }
        if (vram_retry) ImGui::TextDisabled("To try again now, turn Enabled (Overview) off and on.");
    }
    if (alive && p.vram_pressure && p.memory_guard < 3) {
        if (p.vram_adapter_mb > 0 && p.vram_adapter_size_mb > 0)
            ImGui::TextColored(kWarn, "Video memory is nearly full (%.1f of %.1f GB in use): the game and FrameWarp don't both fit,",
                               p.vram_adapter_mb / 1024.0f, p.vram_adapter_size_mb / 1024.0f);
        else
            ImGui::TextColored(kWarn, "Video memory is nearly full: the game and FrameWarp don't both fit,");
        ImGui::TextColored(kWarn, "which makes both stutter. Lower the game's texture quality or resolution, or turn off frame generation.");
    }
    if (alive && p.outside_cap_fps)
        ImGui::TextColored(kWarn,
                           "FrameWarp's output seems held up at %u fps by a frame rate limiter outside FrameWarp. On NVIDIA GPUs it is usually\n"
                           "\"Background Application Max Frame Rate\": FrameWarp's window is never the focused one, so it counts as a background\n"
                           "application. Turn it off in the NVIDIA Control Panel > Manage 3D settings (for all programs, or for\n"
                           "FrameWarpPresenter.exe and this game). Other frame rate limiters can do the same.", p.outside_cap_fps);
}

void Panel::overview() {
    ImGui::SeparatorText("FrameWarp");
    bool enabled = s.enabled != 0;
    if (ImGui::Checkbox("Enabled", &enabled)) s.enabled = enabled;
    bool original = s.show_original != 0;
    if (ImGui::Checkbox("Show original picture", &original)) s.show_original = original;
    note("Compare with and without FrameWarp.");

    ImGui::SeparatorText("On screen");
    {
        static const char* const kCorners[] = {"Off", "Top left", "Top right", "Bottom left", "Bottom right"};
        int corner = static_cast<int>(std::min<std::uint32_t>(s.fps_counter, 4u));
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
        if (ImGui::Combo("Frame counter", &corner, kCorners, 5)) s.fps_counter = static_cast<std::uint32_t>(corner);
        hint("GAME shows how many frames FrameWarp receives from the game each second. OUT shows how many refreshes FrameWarp displays "
             "each second. The counter pauses with FrameWarp when the game's frame generation is on. FrameWarp covers counters drawn "
             "in the game, including the Steam overlay. Remembered per game.");
        ImGui::BeginDisabled(s.fps_counter == 0);
        static const char* const kSizes[] = {"1x", "2x", "3x", "4x"};
        int size = static_cast<int>(std::clamp<std::uint32_t>(s.fps_counter_scale, 1u, 4u)) - 1;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4.0f);
        if (ImGui::Combo("Counter size", &size, kSizes, 4)) s.fps_counter_scale = static_cast<std::uint32_t>(size + 1);
        hint("How big the frame counter is drawn: 1x its usual size up to 4x. Kept over updates.");
        bool latency = s.latency_counter != 0;
        if (ImGui::Checkbox("Show latency", &latency)) s.latency_counter = latency;
        ImGui::EndDisabled();
        hint("Two more rows under the frame counter (ms, the medians of the last second):\n"
             "FT - the game's frame time: how long the game takes for one frame (1000 / GAME).\n"
             "XPAR - what FrameWarp adds (+) or takes off (-) against the game's own latency. Negative: the warp shows a newer "
             "camera than the game's frame has. Blank while nothing is warped or the display's timing is not measured.\n"
             "Off by default; remembered per game.");
        float ui = std::clamp(s.ui_scale, 1.0f, 4.0f);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
        // (applied when released: the panel growing under the mouse while dragging would move the slider away from it)
        static float dragging = 0.0f;
        if (ImGui::SliderFloat("Panel size", dragging > 0.0f ? &dragging : &ui, 1.0f, 4.0f, "%.2fx")) {
            if (dragging <= 0.0f) dragging = ui;
        }
        if (dragging > 0.0f && !ImGui::IsItemActive()) { s.ui_scale = std::clamp(dragging, 1.0f, 4.0f); dragging = 0.0f; }
        hint("This panel's text and controls, 1x up to 4x. Kept over updates.");
    }

    ImGui::SeparatorText("Status");
    if (!alive) ImGui::TextUnformatted("Presenter: not running");
    else if (p.latewarp == 2) ImGui::TextUnformatted("NVIDIA warp: ready");
    else ImGui::TextUnformatted(p.latewarp == 1 ? "NVIDIA warp: not available" : "NVIDIA warp: starting");
    if (!adapter.name) ImGui::TextUnformatted(adapter.match ? "Game adapter: switched off" : "Game adapter: none for this game");
    else ImGui::Text("Game adapter: %s, %s", adapter.name, fw::adapters::health_name(adapter.health));
    if (fw::reshade_feed_status()[0]) ImGui::TextWrapped("%s", fw::reshade_feed_status());
    // (the upscaler's path: where the camera comes from - the feed says it in its own status above)
    else if (alive && g_producer && g_producer->game_depth_seen() && sh.game_camera_check != 1) {
        if (g_producer->upscaler_camera_estimated()) {
            const LONG share = sh.camera_share;
            if (share > 0) ImGui::TextWrapped("Depth and motion vectors from the game's upscaler. Camera found in the game (used on %ld%% of frames).", share);
            else ImGui::TextWrapped("Depth and motion vectors from the game's upscaler. Camera estimated.");
        } else {
            ImGui::TextWrapped("Camera, depth and motion vectors handed over by the game.");
        }
    }
    if (sh.game_camera_check == 1)
        ImGui::TextDisabled("Camera: estimated from the motion vectors (the game's own camera data does not match them)");
    if (alive && p.estimate_unreliable_pct)
        ImGui::TextColored(kWarn, "Camera estimate unreliable lately (%u%% of frames unexplained): the camera model does not learn from it meanwhile",
                           p.estimate_unreliable_pct);
    if (alive) {
        ImGui::TextDisabled("Output %.1f fps | game %.1f fps | warp GPU %.2f ms | source age %.1f ms", p.output_fps, p.source_fps,
                            p.warp_gpu_ms, p.source_age_ms);
        if (p.latewarp != 1 && p.message[0]) ImGui::TextWrapped("%s", p.message);  // (1: shown over the tabs)
    }

    ImGui::Spacing();
    if (ImGui::Button("Reset all settings")) host.reset_all(s);
    hint("Every setting back to its default, for this game too (remembered), the game adapter's switches with them. \"Enabled\" and the "
         "learned camera model stay (Reset camera model is in Advanced).");
}

// The latency modes there are (Settings::auto_prediction); the first three are the ones to choose from in Feel.
struct LatencyMode { std::uint32_t value; const char* name; const char* what; };
constexpr LatencyMode kLatencyModes[] = {
    {5, "Newest", "Fastest response. More artifacts at the screen edge."},
    {6, "Balanced", "Fast response, cleaner edges in quick turns. The default."},
    {7, "Neutral", "No latency added or removed."},
    {3, "Auto (1/2 game frame, 1/4 without HUD layers, 1 without DLSS/FSR)", ""},
    {1, "1 game frame behind", ""},
    {2, "1/2 game frame behind", ""},
    {4, "1/4 game frame behind", ""},
    {0, "Manual", ""},
};

void Panel::feel() {
    ImGui::SeparatorText("Latency");
    static const char* const kDetails[] = {
        "Your mouse or stick input up to this moment, always. A fast turn uncovers more at the screen's edge and widens what the warp has "
        "to bend beside the character or weapon.",
        "Your input up to this moment whenever that shows nothing the game has not rendered, down to one game frame back during fast "
        "turns, so the screen's edges stay clean.",
        "The turn exactly as old as the game's own frames are when they are done, while turning and while the frame time swings. Fast turns "
        "uncover more at the screen's edge."};
    bool shown = false;
    for (int i = 0; i < 3; ++i) {
        const bool now = s.auto_prediction == kLatencyModes[i].value;
        shown |= now;
        if (ImGui::RadioButton(kLatencyModes[i].name, now)) s.auto_prediction = kLatencyModes[i].value;
        hint(kDetails[i]);
        note(kLatencyModes[i].what);
    }
    if (s.auto_prediction == 6 && s.predict_camera == fw::kCameraPredict) {
        bool steady = s.steady_balanced != 0;
        if (ImGui::Checkbox("Steadier Balanced", &steady)) s.steady_balanced = steady ? 1 : 0;
        hint("For games whose view FrameWarp turns ahead. On: the turn stays a steady, shorter time behind your mouse, so it is more even and "
             "passes its end less when you stop. A fast turn uncovers a little more at the screen's edge, less than in Neutral. Off: clean "
             "edges first. Remembered per game.");
    }
    if (!shown) note("Another latency mode is chosen in Advanced, under Warp tuning.");
    if (alive && p.lat_age_ms > 0.0f) ImGui::TextDisabled("Camera age on screen: %.1f ms", p.lat_age_ms);
    ImGui::Spacing();
    bool cap = s.frame_cap != 0;
    if (ImGui::Checkbox("Prevent GPU queueing", &cap)) s.frame_cap = cap;
    hint("Not a frame rate limit: while the GPU is the limit, each frame of the game starts just late enough that it hardly waits in "
         "the GPU's queue, so the game reads input later (what NVIDIA Reflex does) at the same frame rate. Stands aside by itself "
         "while the game's Reflex is on. Remembered per game.");
    if (cap) {
        const fw::FrameCapStatus st = fw::frame_cap_status();
        ImGui::Indent(ImGui::GetFrameHeight());
        if (st.reflex)
            ImGui::TextDisabled("Off: the game's Reflex is on");
        else if (st.gpu_bound)
            ImGui::TextDisabled("The GPU is the limit: one frame queued at most | game %.1f fps, GPU done %.1f ms after present, held %.1f ms",
                                st.game_fps, st.present_to_done_ms, st.wait_ms);
        else if (st.active && !st.cap_fps)
            ImGui::TextDisabled("Nothing queues | game %.1f fps, GPU done %.1f ms after present", st.game_fps, st.present_to_done_ms);
        else if (st.active && st.game_fps < 0.97f * st.cap_fps)  // (the cap rises while no queue forms: a game locked lower never reaches it)
            ImGui::TextDisabled("Cap %.1f fps, not reached: the game runs at %.1f | GPU done %.1f ms after present | held %.1f ms", st.cap_fps,
                                st.game_fps, st.present_to_done_ms, st.wait_ms);
        else if (st.active)
            ImGui::TextDisabled("Game held to %.1f fps, now %.1f | GPU done %.1f ms after present | held %.1f ms", st.cap_fps, st.game_fps,
                                st.present_to_done_ms, st.wait_ms);
        else
            ImGui::TextDisabled("Measuring; not for Vulkan yet");
        ImGui::Unindent(ImGui::GetFrameHeight());
    }

    ImGui::SeparatorText("Input");
    bool mouse = s.use_mouse != 0;
    if (ImGui::Checkbox("Mouse moves the view between frames", &mouse)) s.use_mouse = mouse;
    bool controller = s.use_controller != 0;
    if (ImGui::Checkbox("Controller moves the view between frames", &controller)) {
        s.use_controller = controller;
        reshade::set_config_value(nullptr, "FrameWarp", "Controller", controller ? "1" : "0");
    }
    {
        int movement = static_cast<int>(std::min<std::uint32_t>(s.movement_frames, fw::kMovementNoLimit));
        if (ImGui::SliderInt("Smooth walking and strafing", &movement, 0, static_cast<int>(fw::kMovementNoLimit),
                             movement >= static_cast<int>(fw::kMovementNoLimit) ? "no limit" : "%d"))
            s.movement_frames = static_cast<std::uint32_t>(movement);
        hint("The camera's turns (mouse, stick) are always reprojected between the game's frames. This limits walking and strafing: "
             "the most refreshes after each game frame over which the position glides to that frame's. Past them the position stays "
             "the game frame's, so less is warped by movement (less shimmer on foliage) but the movement steps. 0: movement at the "
             "game's own frame rate. No limit: it glides over the whole game frame. Remembered per game.");
    }
}

void Panel::picture() {
    ImGui::SeparatorText("HUD");
    {
        // Where the HUD is taken from, as one choice. It sets the three switches
        // listed under HUD detection in Advanced - KeepHudStill (use_ui_tags), GameHudLayers, HudLearn - each remembered per
        // game as before; a mix none of the choices makes shows as "Custom" and is left alone until one is picked.
        static const char* const kHudFrom[] = {"Automatic (default)", "The game's own HUD layer", "Learned HUD point", "Detected",
                                               "Custom (set in Advanced)"};
        struct HudFrom { bool tags, layers, learn; };
        static constexpr HudFrom kHudFromFlags[] = {{true, true, true}, {true, true, false}, {false, false, true}, {false, false, false}};
        int hud_from = 4;
        for (int i = 0; i < 4; ++i)
            if (kHudFromFlags[i].tags == (s.use_ui_tags != 0) && kHudFromFlags[i].layers == (s.game_hud_layers != 0) &&
                kHudFromFlags[i].learn == (s.hud_learn != 0))
                hud_from = i;
        if (ImGui::Combo("Take the HUD from", &hud_from, kHudFrom, hud_from == 4 ? 5 : 4) && hud_from < 4) {
            s.use_ui_tags = kHudFromFlags[hud_from].tags;
            s.game_hud_layers = kHudFromFlags[hud_from].layers;
            s.hud_learn = kHudFromFlags[hud_from].learn;
        }
        hint("Automatic: the game's own HUD layer or HUD-less picture where it has one, else the point where the game draws its "
             "HUD (learned), else the HUD is detected. The game's own HUD layer: only that, else detected - for a game where the "
             "learned point takes something that is not the HUD. Learned HUD point: only the learned point, else detected - for a "
             "game where the wrong layer is taken. Detected: always detected (\"Find the HUD\"). Remembered per game.");
        const bool hud_kept = s.no_warp_mask != 0;
        static const char* const kInUse[] = {"", "the game's HUD layers", "the game's picture without its HUD", "the game's own HUD layer",
                                             "the upscaler's output", "the upscaler's output, checked against the camera's motion",
                                             "learned from the camera's motion", "the learned HUD point"};
        if (!hud_kept) note("The HUD is not kept still (\"Keep still\" in Advanced).");
        else if (alive && p.hud_source > 0 && p.hud_source < 8) note((std::string("In use: ") + kInUse[p.hud_source] + ".").c_str());
        if (ImGui::Button("Find the HUD again")) {
            if (s.hud_learn) ++s.hud_relearn;
            else fw::hud_learn::forget_saved();
        }
        hint("Forgets where the game was found to draw its HUD and learns it again.");
    }

    ImGui::SeparatorText("Weapon and character");
    bool attached = s.keep_attached != 0;
    if (ImGui::Checkbox("Keep still while turning", &attached)) s.keep_attached = attached;
    hint("What moves with the camera (first-person weapon, third-person character) is not warped and moves at the game's frame rate.");
    if (attached) {
        const bool alone = !s.viewmodel_mask && p.hud_source == 1;  // (HUD layers and no adapter: see Settings::hands_by_motion)
        if (alone) {
            bool guess = s.hands_by_motion != 0;
            if (ImGui::Checkbox("Find the weapon by its motion", &guess)) s.hands_by_motion = guess;
            hint("This game hands over its HUD, and no adapter tells its weapon: on, the weapon is found by how it moves. Costs up to about 0.7 ms more "
                 "graphics time per game frame at 3440x1440. Off: the weapon turns with the scenery between the game's frames.");
        }
        if (alone && !s.hands_by_motion) note("Not in use in this game.");
        else if (!alive || p.mv_scale_x == 0.0f) note("Starts after a few seconds of turning the camera.");
        else note(p.character_source == 2 ? "In use: exact outline from the game adapter." : "In use: estimated from the motion.");
    }
    bool bars = s.black_bars != 0;
    if (ImGui::Checkbox("Find black bars", &bars)) s.black_bars = bars;
    hint("A game whose picture does not fill the screen: only the picture between the black bars is turned, by the right amount. "
         "Off: the whole screen is turned, bars and all.");
    if (bars && alive && p.picture_w) note(("In use: the picture is " + std::to_string(p.picture_w) + "x" + std::to_string(p.picture_h) + ".").c_str());
    if (s.viewmodel_mask) {
        bool fill = s.fill_behind != 0;
        if (ImGui::Checkbox("Remember the scenery behind the weapon", &fill)) s.fill_behind = fill;
        hint("Turning uncovers scenery beside the weapon. On: it is what was there in the frames before, wherever the game gives what that "
             "takes. Off: NVIDIA's warp repeats what is next to it.");
        if (fill && alive) note(p.fill_state == fw::FillRule::kOn ? "In use." : (std::string("Not in use now: ") + fw::FillRule::text(p.fill_state) + ".").c_str());
    }

    if (s.viewmodel_mask) {
        bool carry = s.carry_objects != 0;
        if (ImGui::Checkbox("Move people and vehicles at every refresh (trial)", &carry)) s.carry_objects = carry;
        hint("The view turns at the display's rate, but what moves in the scene by itself steps at the game's. On: it is moved on between the "
             "game's frames by its own motion. A sudden stop or turn shows a little past where it was for one game frame.");
    }

    ImGui::SeparatorText("Display");
    {
        bool on = s.reshade_on_output != 0;
        if (ImGui::Checkbox("ReShade effects on FrameWarp's picture", &on)) s.reshade_on_output = on;
        hint("The game's ReShade effects drawn on the picture FrameWarp shows, every refresh, and switched off in the game meanwhile. Without "
             "it they are missing whenever FrameWarp takes the game's picture before ReShade draws them: the game's picture without its "
             "HUD. Costs the effects' GPU time once a refresh instead of once a game frame. While the ReShade "
             "menu is open the game draws them as usual. Depth-based effects get no depth on FrameWarp's picture. Takes effect when the "
             "presenter starts. Remembered per game.");
        if (on && alive) {
            const char* note = p.reshade_note[0] ? p.reshade_note : "";
            switch (p.reshade_state) {
                case 0: ImGui::TextDisabled("  Applies from the presenter's next start."); break;
                case 1: ImGui::TextColored(kWarn, "  Not available: %s", note); break;
                case 2:
                    ImGui::TextDisabled("  Not drawing: %s", sh.reshade_fx_active ? "loading effects, or the picture not shown" : "no effect is on in the game");
                    break;
                default:
                    if (p.reshade_gpu_ms > 0.0f) ImGui::TextDisabled("  Drawn each refresh: %.2f ms of GPU time%s", p.reshade_gpu_ms,
                                                                   fw::output_effects::game_effects_off() ? "" : " (the game draws its own too: menu open)");
                    else ImGui::TextDisabled("  Drawn each refresh.");
            }
        }
    }
    {
        bool borderless = host.force_borderless();
        if (ImGui::Checkbox("Force borderless window", &borderless))
            reshade::set_config_value(nullptr, "FrameWarp", "ForceBorderless", borderless ? "1" : "0");
        note("For games that only run in exclusive fullscreen. Applies when the game is restarted.");
    }
}

// The adapter's parts with a switch of their own ([FrameWarp] Adapter<Name>), read when the game starts.
struct AdapterPart { fw::adapters::Capability cap; const char* name; const char* off; };
constexpr AdapterPart kAdapterParts[] = {
    {fw::adapters::kCapDirectCamera, "Camera from the engine", "Off: the camera is estimated."},
    {fw::adapters::kCapForegroundMouse, "Direct mouse input", "Off: Windows background input."},
    {fw::adapters::kCapFirstPerson, "Exact weapon outline", "Off: the outline is estimated from the motion."},
    {fw::adapters::kCapHud, "HUD separation", "Off: the HUD is found automatically, and the exact weapon outline may not be used either."},
};
std::string part_key(fw::adapters::Capability cap) {
    int bit = 0;
    while (bit < fw::adapters::kCapabilityCount - 1 && !(cap & (1u << bit))) ++bit;
    return std::string("Adapter") + fw::adapters::capability_name(bit);
}
bool part_on(fw::adapters::Capability cap) {
    const std::string v = config(part_key(cap).c_str());
    return v.empty() || v[0] != '0';
}

void Panel::adapter_tab() {
    const char* const name = adapter.name ? adapter.name : adapter.match;
    const auto learned_timing = [&] {
        bool learned = s.learned_frame_time != 0;
        if (ImGui::Checkbox("Learn the mouse timing", &learned)) s.learned_frame_time = learned ? 1 : 0;
        hint("On: from the camera and your mouse FrameWarp learns when the game reads the mouse and how far it turns, and uses it once it is sure "
             "(after some seconds of looking around, when the mouse rests). Less lag in Newest. Off: each image is timed by when it comes. "
             "Not used with the game's frame generation. Remembered per game.");
    };
    if (!name) {
        ImGui::SeparatorText("No adapter for this game");
        ImGui::TextWrapped("FrameWarp finds the camera, the weapon and the HUD by itself.");
        learned_timing();
        note("Predictive view needs an adapter, so it is not available here.");
        return;
    }
    // (the setting as it was when the game started: an adapter forced by its id is forced again when switched back on)
    static const std::string started_with = config("Adapter");
    ImGui::SeparatorText(name);
    bool use = config("Adapter") != "off";
    if (ImGui::Checkbox("Use this adapter", &use))
        reshade::set_config_value(nullptr, "FrameWarp", "Adapter",
                                  !use ? "off" : started_with.empty() || started_with == "off" ? "auto" : started_with.c_str());
    ImGui::Indent(ImGui::GetFrameHeight());
    if (use != (adapter.name != nullptr)) {
        ImGui::TextColored(kWarn, use ? "On after the game is restarted." : "Off after the game is restarted.");
    } else if (use) {
        using fw::adapters::Health;
        if (adapter.health == Health::kHealthy) ImGui::TextColored(kGood, "Working.");
        else if (adapter.health == Health::kDetached) ImGui::TextColored(kWarn, "Stopped for this session: the game did not match what the adapter expects.");
        else ImGui::TextDisabled("Checking the game (start playing).");
    }
    ImGui::Unindent(ImGui::GetFrameHeight());
    note("Off: FrameWarp treats this game like any other.");
    if (!adapter.name) { learned_timing(); return; }

    ImGui::BeginDisabled(!use);
    if (adapter.offered & fw::adapters::kCapInputFeed) {
        ImGui::SeparatorText("Predictive view");
        // (input_feed.hpp; its auto look ahead is what the latency mode in use shows)
        bool predictive = s.predict_camera == fw::kCameraPredict;
        if (ImGui::Checkbox("Turn the view ahead of the game", &predictive)) s.predict_camera = predictive ? fw::kCameraPredict : fw::kCameraOff;
        hint("The game renders each image turned by the mouse movement it has not read yet, plus a forecast of the movement until "
             "the image is shown, so the warp has less to cover. Only the rendered view turns: what the game reads and its aim are "
             "left alone. Remembered per game, "
             "also over updates.");
        if (predictive) {
            const auto f = fw::input_feed::stats();
            const char* error = f.install_error;
            if (!error) error = adapter.view_error;
            if (!error && f.view_status != fw::kFeedOn) error = fw::feed_reason_text(f.view_status);
            if (error) {
                ImGui::TextColored(kWarn, "  Predictive view inactive - %s", error);
            } else {
                note("The game draws where you are about to look. Your aim is not changed.");
                if (f.selection == s.predict_camera && !f.late_frames && !f.predicted_frames) note("Not used yet: close the menu and turn.");
            }
            ImGui::SliderFloat("Strength", &s.predict_strength, 0.0f, 1.5f, "%.2f");
            hint("The share of the forecast applied: 1 the whole of it, 0 none (the unread movement alone). Remembered per game.");
            char ahead[48] = "%.1f ms";
            if (!(s.predict_horizon_ms > 0.0f)) std::snprintf(ahead, sizeof(ahead), "Auto (%.1f ms)", fw::input_feed::stats().horizon_ms);
            ImGui::SliderFloat("Look ahead (0 = auto)", &s.predict_horizon_ms, 0.0f, 80.0f, ahead);
            hint("How far ahead to forecast, from the game's mouse read to the camera shown. Auto: how far past its frame's input "
                 "cutoff the camera shown is (the median of the last ~2 s) - what the latency mode in use really shows. Remembered "
                 "per game.");
            bool exact = s.exact_frame_time != 0;
            if (ImGui::Checkbox("Exact mouse timing", &exact)) s.exact_frame_time = exact ? 1 : 0;
            hint("On: each image is timed by the moment the game read the mouse for it, and turned by the game's own turn per count, at once "
                 "right after a zoom. Off: what is not known is learned from the images, as before. Remembered per game.");
        }
    }

    ImGui::SeparatorText("What the adapter provides");
    note("These switches apply after the game is restarted.");
    for (const auto& part : kAdapterParts) {
        if (!(adapter.offered & part.cap)) continue;
        bool on = part_on(part.cap);
        const bool running = (adapter.enabled & part.cap) != 0;
        if (ImGui::Checkbox(part.name, &on)) reshade::set_config_value(nullptr, "FrameWarp", part_key(part.cap).c_str(), on ? "1" : "0");
        std::string text;
        if (on != running) text = on ? "On after a restart." : "Off after a restart.";
        else if (!running) text = "Not in use.";
        else {
            // (in use now, or why not)
            const char* why = nullptr;
            char rate[48] = "In use.";
            if (!fw::adapters::host::gives(part.cap)) why = "the adapter is still being checked, or was stopped";
            else if (part.cap == fw::adapters::kCapDirectCamera) {
                if (adapter.direct_error) why = adapter.direct_error;
                else if (sh.direct.presenter_reason != fw::direct_camera::kOk)
                    why = fw::direct_camera::reason_text(static_cast<std::uint32_t>(sh.direct.presenter_reason));
            } else if (part.cap == fw::adapters::kCapForegroundMouse) {
                const fw::fgmouse::Channel* fg = adapter.fg_mouse;
                if (!fg) why = adapter.fg_mouse_error ? adapter.fg_mouse_error : "not started";
                else if (fg->active_source != fw::fgmouse::kSourceForeground) why = fw::fgmouse::fallback_text(fg->fallback);
                else std::snprintf(rate, sizeof(rate), "In use, %.0f Hz.", fg->fg_rate_hz);
            } else if (part.cap == fw::adapters::kCapFirstPerson && !(alive && p.viewmodel_state == 1)) {
                why = alive && p.viewmodel_state == 2 && p.viewmodel_note[0] ? p.viewmodel_note : "no weapon seen yet";
            }
            text = why ? std::string("Not in use now: ") + why + "." : rate;
        }
        if (running && part.cap == fw::adapters::kCapFirstPerson && fw::viewmodel_cover12::stats().by_depth)
            text += " In this game the outline goes by distance: not exact at its edges, and off while something else is as near as the weapon.";
        note((text + " " + part.off).c_str());
    }
    ImGui::EndDisabled();

    ImGui::Spacing();
    if (ImGui::Button("Reset adapter settings")) {
        fw::Settings d;
        fw::default_settings(d);
        s.predict_camera = d.predict_camera;
        s.predict_strength = d.predict_strength;
        s.predict_horizon_ms = d.predict_horizon_ms;
        s.exact_frame_time = d.exact_frame_time;
        fw::adapters::host::reset_switches();
    }
    hint("Predictive view, its strength and look ahead, and the switches above back to their defaults.");
    if (ImGui::TreeNode("Adapter details (for troubleshooting)")) { adapter_details(); ImGui::TreePop(); }
}

void Panel::adapter_details() {
    std::string caps;
    for (int bit = 0; bit < fw::adapters::kCapabilityCount; ++bit)
        if (adapter.offered & (1u << bit))
            caps += std::string(caps.empty() ? "" : ", ") + fw::adapters::capability_name(bit) + ((adapter.enabled & (1u << bit)) ? "" : " (off)");
    ImGui::Text("Game adapter %s (HUD %s, first person %s) %s", adapter.name, fw::adapters::health_name(adapter.health),
                fw::adapters::health_name(adapter.first_health), caps.c_str());
    // (the exact weapon/hands outline - automatic where the game adapter tells the first-person draws, Settings::viewmodel_mask -
    // its counters; the predictive view's turn)
    if (s.viewmodel_mask) {
        const auto c = fw::viewmodel_cover::stats();
        if (const auto c12 = fw::viewmodel_cover12::stats(); c12.taken || c12.covered)
            ImGui::TextDisabled("Weapon outline, game (Direct3D 12): %u planes at %ux%u, %u coverages at %ux%u, GPU %.3f ms%s%s", c12.taken, c12.plane_w, c12.plane_h,
                                c12.covered, c12.width, c12.height, c12.take_ms + c12.measure_ms + c12.cover_ms, *c12.reason ? " | " : "", c12.reason);
        else if (!c.in_use)
            ImGui::TextDisabled("Weapon outline not in use: %s", c.reason);
        else
            ImGui::TextDisabled("Weapon outline, game: %u draw%s again at %ux%u, %ux samples, GPU %.3f ms, p95 %.3f", c.draws,
                                c.draws == 1 ? "" : "s", c.width, c.height, c.samples, c.gpu_ms_med, c.gpu_ms_p95);
        if (p.viewmodel_state == 1)
            ImGui::TextDisabled("Weapon outline, presenter: the last 10 s, %u warps of %u refreshes", p.viewmodel_warped, p.viewmodel_refreshes);
        else if (alive && p.viewmodel_state == 2)
            ImGui::TextDisabled("Weapon outline, presenter: not in use: %s", p.viewmodel_note);
    }
    // (E030: the engine's own camera - what it is doing, and the counts of both sides)
    if ((adapter.offered & fw::adapters::kCapDirectCamera) && g_producer && g_producer->shared()) {
        const fw::DirectStatus& d = g_producer->shared()->direct;
        if (adapter.direct_error) ImGui::TextDisabled("Camera from the engine: not hooked: %s", adapter.direct_error);
        else ImGui::TextDisabled("%s", fw::direct_camera::status().c_str());
        ImGui::TextDisabled("  game: %lld captured, %lld sent, search skipped on %lld, none on %lld | presenter: followed %lld (cuts %lld), "
                            "agreed %lld, disagreed %lld, generic %lld (last: %s)", static_cast<long long>(d.captured), static_cast<long long>(d.sent),
                            static_cast<long long>(d.search_skipped), static_cast<long long>(d.addon_fallback), static_cast<long long>(d.used),
                            static_cast<long long>(d.cuts), static_cast<long long>(d.verified), static_cast<long long>(d.disagreed),
                            static_cast<long long>(d.presenter_fallback), fw::direct_camera::reason_text(static_cast<std::uint32_t>(d.presenter_reason)));
    }
    if (s.predict_camera == fw::kCameraPredict) {
        const auto f = fw::input_feed::stats();
        ImGui::TextDisabled("Predictive view: frames updated since selection - predictive %u, unread input only %u | last image %s (%s)",
                            f.predicted_frames, f.late_frames, fw::camera_mode_name(p.update.active), fw::feed_reason_text(p.update.reason));
        ImGui::TextDisabled("Predictive view: last turn %.3f / %.3f rad, forecast %.1f / %.1f counts", p.update.applied[0], p.update.applied[1],
                            p.update.forecast[0], p.update.forecast[1]);
    }
}

void Panel::advanced() {
    ImGui::TextDisabled("You should not need these. For testing and troubleshooting.");
    if (ImGui::CollapsingHeader("Warp tuning")) warp_tuning();
    if (ImGui::CollapsingHeader("Weapon and character detection")) attached_tuning();
    if (ImGui::CollapsingHeader("HUD detection")) hud_tuning();
    if (ImGui::CollapsingHeader("Camera model and input")) camera_model();
    if (ImGui::CollapsingHeader("Frame pacing and GPU priority")) frame_pacing();
    if (ImGui::CollapsingHeader("Debug views and recording")) debug_views();
    if (ImGui::CollapsingHeader("Feature test")) feature_test();
    upscaler_diagnostics();
}

void Panel::warp_tuning() {
    {
        const char* current = "?";
        for (const auto& m : kLatencyModes) if (m.value == s.auto_prediction) current = m.name;
        if (ImGui::BeginCombo("Latency mode (all)", current)) {
            for (const auto& m : kLatencyModes)
                if (ImGui::Selectable(m.name, m.value == s.auto_prediction)) s.auto_prediction = m.value;
            ImGui::EndCombo();
        }
        hint("How far behind the newest camera the view is shown. Feel has the three to choose from; the others show it a fixed part of the "
             "game's frame behind (smoothest), or as set by hand below.");
    }
    const bool auto_latency = s.auto_prediction != 0;
    if (auto_latency) ImGui::TextDisabled("Now %.1f ms (game frame %.1f ms)", p.effective_prediction_ms, p.frame_interval_ms);
    ImGui::BeginDisabled(auto_latency);
    ImGui::SliderFloat("Latency <-> smoothness (ms)", &s.prediction_ms, -40.0f, 30.0f, "%.0f");
    ImGui::EndDisabled();
    hint("Negative: smoother, adds that much delay | positive: predicts further ahead.", auto_latency ? "the latency mode is not Manual" : nullptr);
    {
        const char* const why = s.auto_prediction != 5 ? "only the latency mode Newest reads it" : nullptr;
        ImGui::BeginDisabled(why != nullptr);
        bool unlimited = s.edge_unlimited != 0;
        if (ImGui::Checkbox("No edge limit", &unlimited)) s.edge_unlimited = unlimited;
        hint("On (default): always your mouse or stick input up to this moment, however much a fast turn uncovers at the screen's edge. "
             "Off: held back as far as the limit below needs.", why);
        ImGui::BeginDisabled(unlimited);
        ImGui::SliderFloat("Extra uncovered edge (% of width)", &s.edge_limit_pct, 0.0f, 25.0f, "%.1f");
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        hint("How much more of the screen's edge a fast turn may uncover than with the latency mode Auto. 0: no more than Auto - the camera "
             "as of now whenever that adds no edge, held back during fast turns.", why);
    }
    ImGui::SliderFloat("Rotation extrapolation", &s.rotation_extrapolation, 0.0f, 1.0f);
    ImGui::SliderFloat("Max extrapolation (ms)", &s.max_horizon_ms, 0.0f, 200.0f, "%.0f");
    bool even = s.even_pacing != 0;
    {
    if (ImGui::Checkbox("Even pacing (controller)", &even)) s.even_pacing = even;
    hint("While the right stick turns the camera, the turn shown follows the stick, matched to the game's camera over its "
         "last frames, instead of when each game frame arrived: even at any frame rate, also in games whose frames carry "
         "uneven game time (fixed simulation steps). Off: the turn between game frames, as they came. The mouse is "
         "unaffected either way.");
    }
}

void Panel::attached_tuning() {
    const bool attached = s.keep_attached != 0;
    const bool sharing = attached && s.follow_share != 0;
    const char* const why_character = !attached ? "\"Keep still\" leaves out the character/weapon" : nullptr;
    const char* const why_shared = sharing ? "\"Character/weapon by how much it follows the turn\" is on - each spot moves by its share instead" : nullptr;
    auto first = [](std::initializer_list<const char*> whys) -> const char* {
        for (const char* w : whys) if (w) return w;
        return nullptr;
    };
    // What is kept unwarped: the HUD (detected in games without HUD layers) and what moves with the
    // camera (third-person character, first-person weapon).
    static const char* const kKeepStill[] = {"HUD + character/weapon (default)", "HUD only", "Character/weapon only", "Off"};
    int keep = s.no_warp_mask ? (s.keep_attached ? 0 : 1) : (s.keep_attached ? 2 : 3);
    {
        if (ImGui::Combo("Keep still", &keep, kKeepStill, 4)) {
            s.no_warp_mask = keep == 0 || keep == 1;
            s.keep_attached = keep == 0 || keep == 2;
        }
        hint("What moves with the camera (third-person character, first-person weapon) is not warped and moves at the game's "
             "frame rate; the HUD is detected in games without HUD layers.");
    }
    {
        // (both rules mark what the analysis finds attached to the camera - cs_analyze - which the share reads too: cs_share_up)
        bool near_rule = s.near_camera_rule != 0;
        {
            ImGui::BeginDisabled(why_character != nullptr);
            if (ImGui::Checkbox("Keep near-camera motion still (weapon animations, hands)", &near_rule)) {
                s.near_camera_rule = near_rule;
                reshade::set_config_value(nullptr, "FrameWarp", "NearCameraRule", near_rule ? "1" : "0");
            }
            ImGui::EndDisabled();
            hint("Turn off if the floor near the camera is kept still while strafing.", why_character);
        }
        bool share = s.follow_share != 0;
        {
            ImGui::BeginDisabled(why_character != nullptr);
            if (ImGui::Checkbox("Character/weapon by how much it follows the turn", &share)) s.follow_share = share;
            ImGui::EndDisabled();
            hint("Each spot is moved by the share of the camera's turn it has followed on screen lately (the character the camera "
                 "orbits or follows: none; the scenery: all of it; the ground around the character: part of it) instead of being "
                 "held or not. No edge for it to split along, and much lighter. Holding the whole character is "
                 "not used with it. Remembered per game.", why_character);
        }
        {
            const char* const why = first({why_character, !share ? "\"Character/weapon by how much it follows the turn\" is off" : nullptr});
            bool from_input = s.share_from_input != 0;
            ImGui::BeginDisabled(why != nullptr);
            if (ImGui::Checkbox("  ...measured against the turn from your input", &from_input)) s.share_from_input = from_input;
            ImGui::EndDisabled();
            hint("Measured against the part of the camera's turn your mouse or stick explains - what the warp applies - instead "
                 "of the camera's whole turn: a car's steering or a gun's own animation no longer counts. A spot whose motion "
                 "suddenly disagrees with what it has followed so far counts less. Remembered per game.", why);
        }
        bool orbited = s.turn_rule != 0;
        {
            ImGui::BeginDisabled(why_character != nullptr);
            if (ImGui::Checkbox("Keep still what the camera turns around (third-person)", &orbited)) {
                s.turn_rule = orbited;
                reshade::set_config_value(nullptr, "FrameWarp", "HoldOrbitedCharacter", orbited ? "1" : "0");
            }
            ImGui::EndDisabled();
            hint("For over-the-shoulder cameras that circle the character: what barely moves on screen while turning is held.", why_character);
        }
        bool whole = s.hold_characters != 0;
        {
            const char* const why = first({why_character, why_shared});
            ImGui::BeginDisabled(why != nullptr);
            if (ImGui::Checkbox("Hold the whole character", &whole)) s.hold_characters = whole;
            ImGui::EndDisabled();
            hint("A character the camera follows - running, its limbs swinging, the camera lagging a little - is held as one: "
                 "what stays in place on screen over several frames while the camera moves, and its moving parts touching it. "
                 "Grass, walls and floor it passes are not (they slide by). Objects followed by turning the camera are not held. "
                 "Remembered per game.", why);
        }
        bool reticles = s.hold_reticles != 0;
        {
            const char* const why = first({why_character,
                                           alive && p.memory_guard >= 1 ? "the sight window search is paused because video memory is low" : nullptr});
            ImGui::BeginDisabled(why != nullptr);
            if (ImGui::Checkbox("Hold sight reticles", &reticles)) s.hold_reticles = reticles;
            ImGui::EndDisabled();
            hint("If a red dot or holographic reticle skips while you turn, FrameWarp can search for the sight window and keep "
                 "the reticle still in the warp mask. Sights drawn with their own depth are already held. Remembered per game.", why);
        }
    }
}

void Panel::hud_tuning() {
    const bool hud_kept = s.no_warp_mask != 0;
    // (the game hands its HUD over - HUD-less picture + UI layer: the presenter builds no HUD mask, see hud_source)
    const bool hud_from_game = alive && p.hud_source == 1;
    const char* const why_hud = !hud_kept ? "\"Keep still\" leaves out the HUD"
                              : hud_from_game ? "the game hands its HUD over (HUD-less picture + UI layer) - nothing to find" : nullptr;
    bool ui = s.use_ui_tags != 0;
    if (ImGui::Checkbox("Keep HUD still (HUD-less + UI tags)", &ui)) s.use_ui_tags = ui;
    {
            static const char* const kHudFind[] = {"Learned from camera motion", "From the upscaler output (DLSS or FSR)",
                                                   "Upscaler output + camera motion check (default)"};
            int find = s.hud_from_scene > 2 ? 2 : int(s.hud_from_scene);
            {
                ImGui::BeginDisabled(why_hud != nullptr);
                if (ImGui::Combo("Find the HUD", &find, kHudFind, 3)) {
                    s.hud_from_scene = find;
                    static const char* const kValues[] = {"0", "1", "2"};
                    reshade::set_config_value(nullptr, "FrameWarp", "HudFromDlssOutput", kValues[find]);
                }
                ImGui::EndDisabled();
                hint(find == 0 ? "Learns what stays put while the camera moves; the only choice without an upscaler output."
                     : find == 1 ? "Sharper and instant, but in some games it may keep parts of the scenery still; check with the mask view."
                                 : "From the upscaler output, minus what is seen moving with the world when the camera turns; check with the mask view.",
                     why_hud);
            }
            // (the game's HUD layer and HUD learning are the add-on's: what they give is used with the HUD kept still or not -
            // the HUD-less picture is warped and the HUD laid over it - so never greyed)
            bool layers = s.game_hud_layers != 0;
            if (ImGui::Checkbox("Use the game's own HUD layer when found", &layers)) s.game_hud_layers = layers;
            
                hint("Where the game draws its HUD into a layer of its own, or onto its final picture after a step FrameWarp can catch, the HUD "
                     "is taken from there: exact, nothing to detect. Off: the HUD is always detected (as chosen above) - for a game "
                     "where the wrong layer is taken. Works with Direct3D 11, Direct3D 12 and Vulkan. Remembered per game.");
            bool learn = s.hud_learn != 0;
            if (ImGui::Checkbox("Learn where the game draws its HUD (where nothing above gives it)", &learn)) s.hud_learn = learn;
            if (s.hud_learn && g_producer && g_producer->shared()) {
                const auto& lh = g_producer->shared()->hooks;
                if (g_producer->game_gives_hud())  // (see hud_learn::on_present: nothing tried or copied meanwhile)
                    ImGui::TextDisabled("HUD learning: paused - the game gives its HUD itself%s", lh.learn_locked ? " (a learned point kept)" : "");
                else if (lh.learn_locked)
                    ImGui::TextDisabled("HUD learning: learned (%08x), the HUD taken from there on %u frames", lh.learn_locked, lh.learn_used);
                else
                    ImGui::TextDisabled("HUD learning: learning - %u candidates, trying %08x, %u copies taken", lh.learn_candidates, lh.learn_active,
                                        lh.learn_probes);
                ImGui::SameLine();
                if (ImGui::SmallButton("Relearn")) ++s.hud_relearn;
            } else if (fw::hud_learn::saved_point()) {
                // (learning off: nothing learned is in use, the saved point waits for learning to be on again - Relearn forgets it)
                ImGui::TextDisabled("HUD learning: off - a learned point is saved for when it is on");
                ImGui::SameLine();
                if (ImGui::SmallButton("Relearn")) fw::hud_learn::forget_saved();
                hint("Forgets the saved point: the HUD point is learned again once HUD learning is on.");
            }
            // Where the HUD comes from right now, and the game's own HUD layer if XPAR found one.
            if (hud_kept && g_producer && g_producer->shared()) {
                const auto& ps = g_producer->shared()->presenter;
                const auto& hs = g_producer->shared()->hooks;
                if (!s.game_hud_layers)
                    ImGui::TextDisabled("Game's HUD layer: not used (the HUD is detected)");
                // (a game may use both: Hi-Fi Rush has a layer in its splash screens, draws its HUD straight onto the
                // picture in game - each shown)
                if (s.game_hud_layers && hs.ui_layer_w && ps.layer_trust == 2)
                    ImGui::TextDisabled("Game's HUD layer: a layer was found, but it is not drawn over the finished picture - not a HUD: the HUD is detected");
                else if (s.game_hud_layers && hs.ui_layer_w)
                    ImGui::TextDisabled("Game's HUD layer: found (%ux%u, format %u), taken on %u frames, %u handed over%s%s", hs.ui_layer_w, hs.ui_layer_h,
                                        hs.ui_layer_format, hs.ui_layer_taken, hs.ui_layer_handed,
                                        ps.layer_trust == 1 ? " - checked: it is the HUD" : " - being checked",
                                        hs.ui_layer_pass == 2 ? " - its pass failed" : "");
                if (s.game_hud_layers && hs.hudless_copies)
                    ImGui::TextDisabled("Game's HUD drawn straight into its picture: HUD-less copies taken on %u frames, %u handed over%s",
                                        hs.hudless_copies, hs.hudless_handed, ps.hud_source == 2 ? " - in use" : "");
                if (!s.game_hud_layers || hs.ui_layer_w || hs.hudless_copies) {
                } else if (ps.hud_source == 1 || ps.hud_source == 2)
                    ImGui::TextDisabled("Game's HUD layer: not needed (the game hands its HUD over itself)");
                else
                    ImGui::TextDisabled("Game's HUD layer: not found (the HUD is detected)");
            }
        }
}

void Panel::camera_model() {
    ImGui::Text("Camera model  yaw: %s gain %.3g mrad/count, smoothing %.0f ms, quality %.2f",
                p.calibrated_x ? "fitted" : "learning", p.gain_x * 1000.0f, p.tau_x_ms, p.fit_quality_x);
    ImGui::Text("            pitch: %s gain %.3g mrad/count, smoothing %.0f ms, quality %.2f",
                p.calibrated_y ? "fitted" : "learning", p.gain_y * 1000.0f, p.tau_y_ms, p.fit_quality_y);
    ImGui::Text("Input delay %.0f ms | game latency %.1f ms", p.delay_ms, p.latency_ms);  // (no orbit pivot since 2.2)
    // (E022: which raw mouse source drives the pose and the predictive feed - the presenter's choice, shared/foreground_mouse.hpp)
    if (const fw::fgmouse::Channel* fg = adapter.fg_mouse) {
        const bool reading = fg->reader_alive && fw::qpc_now() - fg->reader_qpc < sh.qpc_frequency;
        if (!reading)
            ImGui::TextDisabled("Mouse source: background (the presenter is not reading the foreground channel)");
        else if (fg->active_source == fw::fgmouse::kSourceForeground)
            ImGui::Text("Mouse source: foreground, the game's raw input - %.0f Hz (wait %.2f ms) | background %.0f Hz (wait %.2f ms)",
                        fg->fg_rate_hz, fg->fg_wait_ms, fg->bg_rate_hz, fg->bg_wait_ms);
        else
            ImGui::Text("Mouse source: background %.0f Hz (wait %.2f ms) - foreground %s%s%s", fg->bg_rate_hz, fg->bg_wait_ms,
                        fw::fgmouse::fallback_text(fg->fallback), fg->fallback == fw::fgmouse::kFallbackObserver ? ": " : "",
                        fg->fallback == fw::fgmouse::kFallbackObserver ? fw::fgmouse::observer_state_text(fg->state) : "");
        if (reading && (fg->forced_switches || fg->discarded_counts))
            ImGui::TextDisabled("  switches %lld (forced %lld), counts held back %lld, caught up %lld, dropped %lld", fg->switches,
                                fg->forced_switches, fg->suppressed_counts, fg->caught_up_counts, fg->discarded_counts);
    } else if (adapter.offered & fw::adapters::kCapForegroundMouse) {
        ImGui::TextDisabled("Mouse source: background (foreground observer %s)", adapter.fg_mouse_error ? adapter.fg_mouse_error : "off");
    }
    // (E030: the game adapter's evidence that its engine holds the mouse, which the presenter's mouse gate takes in place of a
    // visible Windows cursor - shared/game_input.hpp)
    static fw::gameinput::Reader game_input;
    if (const fw::gameinput::State* gi = game_input.get(GetCurrentProcessId())) {
        const fw::gameinput::Verdict v = fw::gameinput::verdict(gi, fw::qpc_now(), sh.qpc_frequency);
        const char* const menu = sh.overlay_open ? " (this menu has the mouse while it is open)" : "";
        if (v.captured)
            ImGui::TextDisabled("Mouse owner: the game's engine - a visible Windows cursor does not stop the mouse%s", menu);
        else
            ImGui::TextDisabled("Mouse owner: the Windows cursor decides - %s%s", !v.fresh ? "not judged lately" : fw::gameinput::why_text(v.why), menu);
    }
    if (!p.controller)
        ImGui::TextDisabled("Controller: none connected (XInput)");
    else if (p.stick_gain_x == 0.0f && p.stick_gain_y == 0.0f)
        ImGui::Text("Controller: connected, learning how the right stick turns the camera");
    else
        ImGui::Text("Controller: yaw %.2f rad/s (curve %.0f), pitch %.2f rad/s (curve %.0f) at full stick%s", p.stick_gain_x, p.stick_power_x,
                    p.stick_gain_y, p.stick_power_y, s.use_controller ? "" : " (learned, not applied: option off)");
    if (ImGui::Button("Reset camera model")) ++s.reset_calibration;
    bool manual = s.manual_gain != 0;
    if (ImGui::Checkbox("Manual mouse gain", &manual)) s.manual_gain = manual;
    if (manual) {
        float gx = s.manual_gain_x * 1000.0f, gy = s.manual_gain_y * 1000.0f;
        if (ImGui::SliderFloat("Yaw mrad/count", &gx, -5.0f, 5.0f, "%.4f")) s.manual_gain_x = gx / 1000.0f;
        if (ImGui::SliderFloat("Pitch mrad/count", &gy, -5.0f, 5.0f, "%.4f")) s.manual_gain_y = gy / 1000.0f;
        ImGui::SliderFloat("Input delay (ms)", &s.manual_delay_ms, -20.0f, 60.0f, "%.1f");
    }
}

void Panel::frame_pacing() {
    {
        bool auto_lead = s.present_lead_auto != 0;
        if (ImGui::Checkbox("Automatic present lead", &auto_lead)) s.present_lead_auto = auto_lead;
        hint("Starts each picture as late as it is still finished in time for its refresh (measured), for the freshest camera.");
        if (auto_lead && alive && p.present_lead_ms > 0.0f) { ImGui::SameLine(); ImGui::TextDisabled("(now %.1f ms)", p.present_lead_ms); }
        if (auto_lead) ImGui::BeginDisabled();
        ImGui::SliderFloat("Present lead (ms)", &s.present_lead_ms, 0.0f, 7.0f, "%.1f");
        if (auto_lead) ImGui::EndDisabled();
        hint("Manual: counted from 2.5 ms after the refresh, so 4.0 starts a picture 1.5 ms before it; 0 = right after the previous one.");
    }
    if (p.lat_age_ms > 0.0f)
        ImGui::Text("Latency: camera shown %.1f ms behind | present to screen %.1f ms | camera age on screen %.1f ms | presents queued %.1f",
                    p.lat_behind_ms, p.lat_display_ms, p.lat_age_ms, p.presents_queued);
    static const char* const kPriorities[] = {"Realtime (default)", "High", "Normal"};
    int priority = s.gpu_priority <= 2 ? static_cast<int>(s.gpu_priority) : 0;
    if (ImGui::Combo("Presenter GPU priority", &priority, kPriorities, 3)) {
        s.gpu_priority = static_cast<std::uint32_t>(priority);
        reshade::set_config_value(nullptr, "FrameWarp", "GpuPriority", priority);
    }
}

void Panel::debug_views() {
    bool strip = s.overlay_debug != 0;
    if (ImGui::Checkbox("Debug strip (top-left, shows every presented frame)", &strip)) s.overlay_debug = strip;
    bool invert = s.invert_warp != 0;
    if (ImGui::Checkbox("Invert warp (debug)", &invert)) s.invert_warp = invert;
    if (s.no_warp_mask || s.keep_attached) {
        bool show = s.show_mask != 0;
        if (ImGui::Checkbox("Show the mask (debug: magenta = kept still; learned HUD: green = being learned)", &show)) s.show_mask = show;
    }
    bool record = s.record_diagnostics != 0;
    if (ImGui::Checkbox("Record detailed diagnostics (for troubleshooting)", &record)) {
        s.record_diagnostics = record;
        reshade::set_config_value(nullptr, "FrameWarp", "RecordDiagnostics", record ? "1" : "0");
    }
    hint("Frame-by-frame recordings in the FrameWarp\\logs folder; remembered for this game.");
    if (!record) return;
    static int count = 3;
    const double now = double(GetTickCount64()) / 1000.0;
    auto& timer = fw::g_capture_timer;
    if (timer.left > 0) {
        if (ImGui::Button("Stop the captures")) timer.stop();
        ImGui::SameLine();
        ImGui::Text("%d to go, the next in %.0f s", timer.left, std::max(0.0, std::ceil(timer.next - now)));
        return;
    }
    if (ImGui::Button("Capture in 5 seconds")) timer.start(now, count);
    hint("As Ctrl+Shift+D, without the keys: close this menu and turn. The picture stops for about a second at each capture.");
    ImGui::SetNextItemWidth(150);
    ImGui::SliderInt("captures, 3 seconds apart", &count, 1, 10);
}

// Development (Settings::dev_features_off): each category of work switched off by what it does in the picture, over the settings (which
// keep their values); never saved - all on at each launch. The presenter's log writes the GPU lines of the time before each change
// (detailed diagnostics on), then the new state.
void Panel::feature_test() {
    struct Category { std::uint32_t bit; const char* name; const char* what; };
    static const Category categories[] = {
        {fw::kDevCarried, "Weapon / character carried with the camera",
         "Off: the first-person weapon and a third-person character are warped as scenery (follow share, attached pixels, "
         "whole-character hold and sight reticles off)."},
        {fw::kDevHud, "HUD kept still",
         "Off: the HUD is warped with the picture (the game's HUD layers, HUD detection and learning off - in the add-on too)."},
        {fw::kDevDirectCamera, "Camera from the engine",
         "On: where the game adapter captures the engine's own camera (X-Ray), it goes with each frame, is proven against the "
         "frame's motion and then followed - the camera search in the game and the fit in the presenter sit out. Off: the "
         "camera search and the fit as before, for the A/B."},
    };
    ImGui::TextUnformatted("Unticked = switched off now (not saved). Each change is logged with the GPU time before it.");
    for (const auto& c : categories) {
        bool on = !fw::dev_off(s, c.bit);
        if (ImGui::Checkbox(c.name, &on)) s.dev_features_off = on ? (s.dev_features_off & ~c.bit) : (s.dev_features_off | c.bit);
        hint(c.what);
    }
    if (ImGui::Button("All as shipped")) s.dev_features_off = 0;
}

void Panel::upscaler_diagnostics() {
    if (ImGui::CollapsingHeader("FSR diagnostics (AMD FidelityFX 2 / 3.0 / 3.1 / 4)")) {
        const auto& f = sh.fsr;
        ImGui::Text("Hooks: amd_fidelityfx_dx12 %s, loader %s, upscaler %s", (f.hooks & 3) ? "yes" : "no", (f.hooks & 12) ? "yes" : "no",
                    (f.hooks & 48) ? "yes" : "no");
        ImGui::Text("Hooks: FSR 3.0 (ffx_fsr3upscaler_x64) %s, FSR 2 (ffx_fsr2_api_x64) %s", (f.hooks & 192) ? "yes" : "no",
                    (f.hooks & 768) ? "yes" : "no");
        ImGui::Text("Calls: upscale contexts %u, upscale dispatches %u, resets %u", f.upscale_creates, f.upscale_dispatches, f.resets);
        ImGui::Text("Render %ux%u -> output %ux%u, context flags 0x%X%s", f.render_w, f.render_h, f.out_w, f.out_h, f.create_flags,
                    (f.create_flags & 8) ? " (depth inverted)" : "");
        ImGui::Text("Depth fmt %u state 0x%X | motion fmt %u | output state 0x%X", f.depth_format, f.depth_state, f.mv_format, f.output_state);
        ImGui::Text("Camera: near %.3g far %.3g, vertical FOV %.1f deg | jitter %.3f, %.3f | MV scale %g, %g", f.near_plane, f.far_plane,
                    f.fov * 57.29578f, f.jitter[0], f.jitter[1], f.mv_scale[0], f.mv_scale[1]);
        ImGui::Text("Frames published from FSR (camera estimated): %u | outputs copied for HUD detection: %u", f.frames_published, f.outputs_copied);
    }
    if (ImGui::CollapsingHeader("NGX diagnostics (DLSS without Streamline)")) {
        const auto& n = sh.ngx;
        ImGui::Text("Hooks: D3D12 CreateFeature %s, EvaluateFeature %s | Vulkan CreateFeature %s, EvaluateFeature %s",
                    (n.hooks & 1) ? "yes" : "no", (n.hooks & 2) ? "yes" : "no", (n.hooks & 12) ? "yes" : "no", (n.hooks & 16) ? "yes" : "no");
        ImGui::Text("Calls: create %u (DLSS %u), evaluate %u (DLSS %u, unknown handle %u), resets %u", n.create_calls, n.dlss_creates,
                    n.evaluate_calls, n.dlss_calls, n.unknown_handle_calls, n.resets);
        for (int i = 0; i < 16; ++i)
            if (n.feature_calls[i]) ImGui::Text("  feature %2d: %u evaluations", i, n.feature_calls[i]);
        if (n.identified_by_inputs) ImGui::TextDisabled("  DLSS recognised from its inputs (it was created before the hooks)");
        if (n.frames_published) ImGui::Text("  frames published from DLSS (camera estimated): %u", n.frames_published);
        if (n.frames_joined) ImGui::Text("  depth and motion vectors taken at the DLSS call (the game's camera): %u", n.frames_joined);
        ImGui::Text("DLSS (%s) create: render %ux%u -> output %ux%u, flags 0x%X (%s%s%s%s)",
                    n.dlss_feature == 13 ? "Ray Reconstruction" : n.dlss_feature == 1 ? "Super Resolution" : "none yet", n.render_w, n.render_h, n.out_w, n.out_h,
                    n.create_flags, (n.create_flags & 1) ? "HDR " : "", (n.create_flags & 2) ? "MV-low-res " : "",
                    (n.create_flags & 4) ? "MV-jittered " : "", (n.create_flags & 8) ? "depth-inverted" : "");
        ImGui::Text("  depth %ux%u fmt %u | motion %ux%u fmt %u", n.depth_w, n.depth_h, n.depth_format, n.mv_w, n.mv_h, n.mv_format);
        ImGui::Text("  colour %ux%u fmt %u | output %ux%u fmt %u", n.color_w, n.color_h, n.color_format, n.output_w, n.output_h,
                    n.output_format);
        ImGui::Text("  render subrect %ux%u | jitter %.3f, %.3f | MV scale %.4g, %.4g", n.subrect_w, n.subrect_h, n.jitter[0], n.jitter[1],
                    n.mv_scale[0], n.mv_scale[1]);
    }
    if (ImGui::CollapsingHeader("Streamline diagnostics")) {
        ImGui::Text("Hooks: constants %s, tag %s, tagForFrame %s, PCL %s",
                    (h.hooks_installed & 1) ? "yes" : "NO", (h.hooks_installed & 2) ? "yes" : "NO",
                    (h.hooks_installed & 4) ? "yes" : "NO", (h.hooks_installed & 8) ? "yes" : "no");
        ImGui::Text("Calls: constants %u, tag %u, tagForFrame %u, markers %u", h.constants_calls, h.tag_calls,
                    h.tag_for_frame_calls, h.marker_calls);
        ImGui::Text("Layout base: constants %d, tags %d (stride %u) | published %u, dropped %u, copy failures %u",
                    h.constants_base, h.tag_base, h.pad, h.frames_published, h.slots_dropped, h.copies_failed);
        ImGui::Text("Markers: sim %u/%u submit %u/%u present %u/%u", h.marker_counts[0], h.marker_counts[1],
                    h.marker_counts[2], h.marker_counts[3], h.marker_counts[4], h.marker_counts[5]);
        for (int t = 0; t < 64; ++t) {
            if (!h.tag_count[t]) continue;
            const char* f = format_name(h.tag_format[t]);
            if (f) ImGui::Text("  tag type %2d: %ux%u %s (%u)", t, h.tag_width[t], h.tag_height[t], f, h.tag_count[t]);
            else ImGui::Text("  tag type %2d: %ux%u fmt %u (%u)", t, h.tag_width[t], h.tag_height[t], h.tag_format[t], h.tag_count[t]);
        }
        std::string exports = "Other exports:";
        for (int i = 0; i < fw::kCountedExportCount; ++i)
            exports += " " + std::string(fw::kCountedExports[i] + 2) + "=" + std::to_string(h.export_calls[i]);
        ImGui::TextWrapped("%s", exports.c_str());
        std::string features = "slIsFeatureLoaded (id:result/loaded):";
        for (int i = 0; i < fw::kProbedFeatureCount; ++i)
            features += " " + std::to_string(fw::kProbedFeatures[i]) + ":" + std::to_string(h.feature_result[i]) + "/" + std::to_string(h.feature_loaded[i]);
        ImGui::TextWrapped("%s", features.c_str());
        ImGui::Text("Marker lookup: PCL %d, Reflex %d", h.pcl_lookup_result, h.reflex_lookup_result);
        if (h.message[0]) ImGui::TextWrapped("Last message: %s", h.message);
        if (!fw::streamline_loaded()) ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "sl.interposer.dll is not loaded in this game.");
        else if (!h.tag_calls && !h.tag_for_frame_calls)
            ImGui::TextWrapped("No Streamline tags yet. Add r.Streamline.ForceTagging=1 under [ConsoleVariables] in Engine.ini.");
    }
}

}  // namespace

void fw::draw_panel(const PanelHost& host) { Panel(host).draw(); }
