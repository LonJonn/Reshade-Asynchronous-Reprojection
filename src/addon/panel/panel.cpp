// The settings panel (panel.hpp). A setting is on the page Settings only if it is a matter of taste or has a cost the player can notice (E143): LARR
// decides the rest and says in the status what came of it. What goes wrong is under Fix a problem, by what one sees. The rest is in lab.cpp.
#include "addon/panel/panel_state.hpp"
#include "addon/camera/direct_camera.hpp"
#include "addon/camera/input_feed.hpp"
#include "addon/camera/mouse_lead.hpp"
#include "addon/effects/output_effects.hpp"
#include "addon/feed/reshade_feed.hpp"
#include "addon/hud/hud_learn.hpp"
#include "addon/transport/producer.hpp"
#include "shared/input_feed.hpp"
#include "build_id.hpp"  // (written by the build: cmake/build_id.cmake)
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace fw::panel {

void hint(const char* text) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) return;
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 36.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}
void hint(const char* text, const char* why) {
    if (!why) { hint(text); return; }
    hint((std::string(text) + "\n\nNot in use now: " + why + ".").c_str());
}
void note(const char* text, const ImVec4* color) {
    ImGui::Indent(ImGui::GetFrameHeight());
    ImGui::PushTextWrapPos(0.0f);
    if (color) ImGui::TextColored(*color, "%s", text);
    else ImGui::TextDisabled("%s", text);
    ImGui::PopTextWrapPos();
    ImGui::Unindent(ImGui::GetFrameHeight());
}
std::string config(const char* key) {
    char value[64]{};
    size_t size = sizeof(value);
    return reshade::get_config_value(nullptr, "LARR", key, value, &size) ? value : "";
}
void set_config(const char* key, const char* value) { reshade::set_config_value(nullptr, "LARR", key, value); }

namespace {
std::string part_key(adapters::Capability cap) {
    int bit = 0;
    while (bit < adapters::kCapabilityCount - 1 && !(cap & (1u << bit))) ++bit;
    return std::string("Adapter") + adapters::capability_name(bit);
}
// "Learn again", and for a while after it what to do now.
bool learn_again(const char* id, const char* explained) {
    static const char* pressed = nullptr;
    static double until = 0;
    ImGui::PushID(id);
    const bool now = ImGui::Button("Learn again");
    ImGui::PopID();
    hint(explained);
    if (now) { pressed = id; until = ImGui::GetTime() + 15; }
    if (pressed && !std::strcmp(pressed, id) && ImGui::GetTime() < until) {
        ImGui::SameLine();
        ImGui::TextColored(kGood, "Close the menu and look around.");
    }
    return now;
}
}  // namespace

Panel::Panel(const PanelHost& from)
    : host(from), g_producer(from.producer), sh(*from.producer->shared()), s(sh.settings), h(sh.hooks), p(sh.presenter),
      adapter(adapters::host::status()), alive(from.presenter_running()) {}

bool Panel::part_on(adapters::Capability cap) const { return config(part_key(cap).c_str()).substr(0, 1) != "0"; }
void Panel::set_part(adapters::Capability cap, bool on) {
    set_config(part_key(cap).c_str(), on ? "1" : "0");
    s.adapter_off = adapters::host::switched_off();
}

void Panel::draw() {
    {
        // Pulled out of ReShade's bar, the panel stays a loose window in the next sessions; docked again, a tab
        // (dock_panel_by_default). What is remembered is how the panel is, once it has been that way for a few
        // draws in a row - not a change seen happening: a tab that is not the open one is not drawn at all, so a
        // tab pulled straight out of the bar is first seen here when it is already loose.
        static int saved = -1, seen = -1, streak = 0;
        if (saved < 0) {
            char choice[8] = "";
            size_t choice_size = sizeof(choice);
            saved = reshade::get_config_value(nullptr, "LARR", "PanelDocked", choice, &choice_size) && choice[0] == '0' ? 0 : 1;
        }
        const int docked = ImGui::IsWindowDocked() ? 1 : 0;
        streak = docked == seen ? streak + 1 : 0;
        seen = docked;
        if (streak >= 10 && docked != saved) {
            reshade::set_config_value(nullptr, "LARR", "PanelDocked", docked ? "1" : "0");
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
    static const bool with_lab = config("Lab") == "1";
    if (ImGui::BeginTabItem("Settings")) { settings(); ImGui::EndTabItem(); }
    if (ImGui::BeginTabItem("Fix a problem")) { problems(); ImGui::EndTabItem(); }
    if (with_lab && ImGui::BeginTabItem("Lab")) { lab(); ImGui::EndTabItem(); }
    ImGui::EndTabBar();
}

void Panel::header() {
    bool enabled = s.enabled != 0;
    if (ImGui::Checkbox("LARR", &enabled)) s.enabled = enabled;
    hint((std::string("LonJonn's Asynchronous Reprojection ReShade ") + build_name() + ". Based on FrameWarp (XPAR) by xPoiler. On whenever the game starts.").c_str());
    ImGui::SameLine();
    const bool working = alive && s.enabled && !s.show_original && p.latewarp == 2 && p.memory_guard < 3 && p.frame_generation != 1;
    if (working) ImGui::TextColored(kGood, "Working");
    else if (!s.enabled) ImGui::TextDisabled("Off");
    else if (!alive) ImGui::TextColored(kWarn, "Not running");
    else if (p.latewarp == 0) ImGui::TextDisabled("Starting NVIDIA warp...");
    else if (p.latewarp == 1 || p.memory_guard >= 3 || p.frame_generation == 1) ImGui::TextColored(kWarn, "Paused");
    else ImGui::TextDisabled("Showing the game's own picture");
    if (alive && p.display_hz > 1.0f) {
        ImGui::SameLine();
        ImGui::TextDisabled("game %.0f FPS, shown at %.0f", p.source_fps, p.display_hz);
    }
    if (!alive && s.enabled && ImGui::Button("Start LARR")) host.start_presenter();
    ImGui::BeginDisabled(!s.enabled);
    bool original = s.show_original != 0;
    if (ImGui::Checkbox("Show original", &original)) s.show_original = original;
    ImGui::EndDisabled();
    hint("The game's own frames, to compare. Off again at the next start.");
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
                           "Frame generation is on in the game: LARR is paused, the game is shown as it is.\n"
                           "Turn the game's frame generation off to use LARR.");
    if (alive && p.memory_guard >= 3)
        ImGui::TextColored(kWarn,
                           "Not enough video memory for LARR next to the game: LARR is paused, the game is shown as it is.\n"
                           "It starts again by itself once there is room. Lower the game's texture quality to make room.");
    else if (alive && p.memory_guard)
        ImGui::TextColored(kWarn, "LARR paused the sight window search and the scenery behind the weapon because video memory is low.");
    if (alive && p.memory_guard) ImGui::TextDisabled("To try again now, switch LARR off and on.");
    if (alive && p.vram_pressure && p.memory_guard < 3) {
        if (p.vram_adapter_mb > 0 && p.vram_adapter_size_mb > 0)
            ImGui::TextColored(kWarn, "Video memory is nearly full (%.1f of %.1f GB in use): the game and LARR don't both fit,",
                               p.vram_adapter_mb / 1024.0f, p.vram_adapter_size_mb / 1024.0f);
        else
            ImGui::TextColored(kWarn, "Video memory is nearly full: the game and LARR don't both fit,");
        ImGui::TextColored(kWarn, "which makes both stutter. Lower the game's texture quality or resolution, or turn off frame generation.");
    }
    if (alive && p.outside_cap_fps)
        ImGui::TextColored(kWarn,
                           "LARR's output seems held up at %u fps by a frame rate limiter outside LARR. On NVIDIA GPUs it is usually\n"
                           "\"Background Application Max Frame Rate\": LARR's window is never the focused one, so it counts as a background\n"
                           "application. Turn it off in the NVIDIA Control Panel > Manage 3D settings (for all programs, or for\n"
                           "LARRPresenter.exe and this game). Other frame rate limiters can do the same.", p.outside_cap_fps);
}

void Panel::settings() {
    ImGui::SeparatorText("Response");
    // (Settings::auto_prediction: 5 the camera of this moment, always; 6 as new as it can be without uncovering what the game has not drawn)
    const bool fastest = s.auto_prediction == 5;
    if (ImGui::RadioButton("Fastest", fastest)) s.auto_prediction = 5;
    ImGui::SameLine();
    if (ImGui::RadioButton("Balanced", !fastest)) s.auto_prediction = 6;
    note(s.auto_prediction == 5 ? "The least delay. In quick turns the screen edges are filled in by guesswork." : "Fast, with clean screen edges in quick turns.");

    ImGui::Spacing();
    predict();
    ImGui::Spacing();
    bool carry = s.carry_objects != 0;
    if (ImGui::Checkbox("Object smoothing", &carry)) s.carry_objects = carry;
    hint("What moves by itself is moved on between the game's frames by its own motion. After a sudden stop or turn it can be shown a little too far, for "
         "one game frame.");
    note("People, vehicles and other moving things move at your screen's rate, not the game's.");
    if (carry && alive && p.objects_state != kObjectsOn && p.objects_state != kObjectsOff) note((std::string("Not in use now: ") + objects_text(p.objects_state) + ".").c_str());

    ImGui::Spacing();
    support();
    counter();
    status();
}

// Predict my turns: the game itself draws where the player is about to look. Two ways, one switch. The adapter's where there is one that is switched
// on: the aim is left alone. Else through the mouse. The one never stands in for the other by itself, also not when the adapter stops
// (addon.cpp, mouse_lead::Present::adapter_turns): the mouse way moves the aim, which the player has to have chosen.
void Panel::predict() {
    if (adapter.name && adapter_on() && (adapter.offered & adapters::kCapInputFeed)) {
        bool on = s.predict_camera == kCameraPredict;
        if (ImGui::Checkbox("Predict my turns", &on)) s.predict_camera = on ? kCameraPredict : kCameraOff;
        note("The game draws where you are about to look. Your aim is not changed.");
        if (!on) return;
        const auto f = input_feed::stats();
        const char* error = adapter.health == adapters::Health::kDetached ? "the game's support has stopped, see below" : f.install_error;
        if (!error) error = adapter.view_error;
        if (!error && f.view_status != kFeedOn) error = feed_reason_text(f.view_status);
        if (error) note((std::string("Not in use now: ") + error + ".").c_str(), &kWarn);
        return;
    }
    mouselead::Channel* const c = mouse_lead::channel();
    if (!c) return;
    bool on = c->wanted != 0;
    if (ImGui::Checkbox("Predict my turns", &on)) {
        mouse_lead::set(on, c->most_ms);
        set_config("MouseLead", on ? "1" : "0");
    }
    hint("The game is handed your mouse movement a little before you make it, and gives back what was too much. How far ahead is learned from how you "
         "turn. Not while a mouse button is held, nor in menus.");
    note("The game draws where you are about to look.");
    note("Single-player only. Your real aim runs a few degrees ahead while you turn.", &kWarn);
    const LONG state = c->state;
    // (the menu that shows this is itself a reason: what it says on the way is not of interest)
    if (on && alive && state != mouselead::kOn && state != mouselead::kMenu && state != mouselead::kButton && state != mouselead::kOff)
        note((std::string("Not in use now: ") + mouselead::reason_text(state) + ".").c_str());
}

void Panel::support() {
    if (!adapter.match && !adapter.name) return;
    // (the setting as it was when the game started: an adapter forced by its id is forced again when switched back on)
    static const std::string started_with = config("Adapter");
    const std::string name = std::string(adapter.short_name ? adapter.short_name : adapter.match ? adapter.match : adapter.name) + " support";
    bool use = adapter_on();
    if (ImGui::Checkbox((name + "###support").c_str(), &use)) {
        set_config("Adapter", !use ? "off" : started_with.empty() || started_with == "off" ? "auto" : started_with.c_str());
        s.adapter_off = adapters::host::switched_off();
    }
    hint("What LARR knows about this game in particular. Off: it finds everything by itself, as in any other game.");
    if (use && !adapter.name) { note("On after the game is restarted.", &kWarn); return; }
    if (!use) {
        note(adapter.name ? "Off: LARR finds the camera, weapon and HUD by itself. Look around for some seconds." : "Off: LARR finds the camera, weapon and HUD by itself.");
        return;
    }
    if (adapter.health == adapters::Health::kDetached) { note("Stopped for this session: the game is not as expected. LARR finds things by itself.", &kWarn); return; }
    std::string gives;
    const auto add = [&](adapters::Capability cap, const char* what) { if (adapter.offered & cap) gives += (gives.empty() ? "" : ", ") + std::string(what); };
    add(adapters::kCapDirectCamera, "camera");
    add(adapters::kCapFirstPerson, "weapon");
    add(adapters::kCapHud, "HUD");
    add(adapters::kCapForegroundMouse, "mouse");
    note(("Made for this game: exact " + gives + ".").c_str());
}

void Panel::counter() {
    ImGui::SeparatorText("On-screen counter");
    static const char* const kShown[] = {"Off", "FPS", "FPS and latency"};
    static const char* const kCorners[] = {"Top left", "Top right", "Bottom left", "Bottom right"};
    static const char* const kSizes[] = {"1x", "2x", "3x", "4x"};
    // (fps_counter: 0 off, else the corner. Off and on again it comes back where it was)
    static std::uint32_t corner_before = 2;
    if (s.fps_counter) corner_before = std::min<std::uint32_t>(s.fps_counter, 4u);
    int shown = !s.fps_counter ? 0 : s.latency_counter ? 2 : 1;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
    if (ImGui::Combo("###shown", &shown, kShown, 3)) {
        s.fps_counter = shown ? corner_before : 0;
        if (shown) s.latency_counter = shown == 2;
    }
    hint("GAME: the game's frames a second. OUT: how often LARR shows a new picture.\nWith latency also FT, the time the game takes for a frame, and LARR, "
         "what LARR adds (+) or takes off (-) against the game's own delay, in milliseconds.");
    if (!shown) return;
    ImGui::SameLine();
    int corner = static_cast<int>(corner_before) - 1;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.0f);
    if (ImGui::Combo("###corner", &corner, kCorners, 4)) s.fps_counter = static_cast<std::uint32_t>(corner + 1);
    ImGui::SameLine();
    int size = static_cast<int>(std::clamp<std::uint32_t>(s.fps_counter_scale, 1u, 4u)) - 1;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4.0f);
    if (ImGui::Combo("###size", &size, kSizes, 4)) s.fps_counter_scale = static_cast<std::uint32_t>(size + 1);
}

// What came of all that LARR decides by itself.
void Panel::status() {
    ImGui::SeparatorText("Status");
    if (!alive) { ImGui::TextDisabled("LARR is not running."); return; }
    const char* const look = "Look around to find it";
    const char* const camera = direct_camera::in_use(sh) ? "From the game" : g_producer->game_depth_seen() && !g_producer->upscaler_camera_estimated() && sh.game_camera_check != 1 ? "From the game"
                             : sh.camera_share > 0 ? "Found by LARR" : p.estimate_unreliable_pct ? "Uncertain" : "Estimated";
    const char* const hud = !s.no_warp_mask && p.hud_source != 1 ? "Turns with the view" : p.hud_source ? "Held still" : look;
    fw::Settings found = s;
    found.hands_by_motion = fw::hands_way(s, p.hud_source == 1);
    const char* const weapon = p.viewmodel_state == 1 ? "Exact outline" : !s.keep_attached ? "Turns with the view" : p.character_source == 3 ? "Found by LARR"
                             : hands_by_layer(found) || p.mv_scale_x == 0.0f ? look : "Estimated";
    const char* const objects = !s.carry_objects ? "At the game's rate" : p.objects_state == kObjectsOn ? "Smooth" : p.objects_state == kObjectsNoCamera ? "Waiting for the camera"
                              : p.objects_state == kObjectsNoOutline ? "Waiting for the weapon" : "Not smoothed now";
    if (ImGui::BeginTable("###status", 4, ImGuiTableFlags_SizingStretchSame)) {
        const char* const rows[4][2] = {{"Camera", camera}, {"HUD", hud}, {"Weapon", weapon}, {"Moving objects", objects}};
        for (const auto& r : rows) {
            ImGui::TableNextColumn();
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("%s", r[0]);
            ImGui::TextUnformatted(r[1]);
            ImGui::PopTextWrapPos();
        }
        ImGui::EndTable();
    }
    if (p.self_check & kSelfCheckCamera) note("LARR found its own picture uneven in this game and shows a simpler one, a little later. It goes back by itself once it is even. A recording is in LARR's logs folder.");
    if (p.self_check & kSelfCheckWeapon) note("The weapon kept getting lost, so LARR holds it in a simpler way for some minutes. A recording is in LARR's logs folder.");
    if (p.self_check & kSelfCheckPicture) {  // (E149: LARR's look at its own picture, presenter/detect/light_check.hpp)
        const char* const places[] = {"", " (top left)", " (top)", " (top right)", " (left)", " (middle)", " (right)", " (bottom left)", " (bottom)", " (bottom right)"};
        const std::uint32_t place = (p.self_check >> kSelfCheckPlaceShift) & 15;
        char what[420];
        std::snprintf(what, sizeof what, "LARR looked at its own picture and found a fault: %s%s. To help mend it, tick \"Record a problem\" (Fix a problem) and play a few minutes, turning a lot. "
                      "A picture of it is in LARR's logs folder.", p.self_check & kSelfCheckCarried ? "something that should stay on the screen, such as the HUD or the weapon, moves with the scenery"
                      : p.self_check & kSelfCheckStuck ? "a part of the scenery stands still as you turn" : "it turns further or less than the game does", places[place < 10 ? place : 0]);
        note(what);
    }
    // (what a game without an upscaler has to say, when something is missing)
    if (const char* const feed = reshade_feed_status(); feed[0] && std::strncmp(feed, "Motion vectors from", 19)) ImGui::TextWrapped("%s", feed);
}

void Panel::problems() {
    hud_problem();
    weapon_problem();
    ImGui::SeparatorText("Turning feels wrong");
    if (learn_again("turning", "Forgets how your mouse and controller turn the view in this game and learns it from scratch.")) ++s.reset_calibration;

    ImGui::SeparatorText("Something else");
    bool borderless = host.force_borderless();
    if (ImGui::Checkbox("Force a borderless window", &borderless)) set_config("ForceBorderless", borderless ? "1" : "0");
    note("For a game that only runs in fullscreen. Needs a game restart.");
    bool effects = s.reshade_on_output != 0;
    if (ImGui::Checkbox("ReShade effects on LARR's picture", &effects)) s.reshade_on_output = effects;
    hint("The game's ReShade effects drawn on the picture LARR shows, and switched off in the game meanwhile. Without it they can be missing. Costs their GPU "
         "time at every refresh instead of every game frame. Effects that use depth get none. Applies from LARR's next start.");
    if (effects && alive && g_producer->effects_before_hud()) note("Not needed: this game draws its effects before its HUD, so LARR's picture has them.");
    else if (effects && alive && p.reshade_state == 1) note((std::string("Not available: ") + p.reshade_note).c_str(), &kWarn);
    else if (effects && alive && p.reshade_state == 3 && p.reshade_gpu_ms > 0.0f) {
        char text[80];
        std::snprintf(text, sizeof(text), "In use. Costs %.2f ms of GPU time at every refresh.", p.reshade_gpu_ms);
        note(text);
    } else note("Switch it off if the effects cost too much.");
    bool cap = s.frame_cap != 0;
    if (ImGui::Checkbox("Prevent GPU queueing", &cap)) s.frame_cap = cap;
    hint("Not a frame rate limit: while the GPU is the limit, each frame of the game starts just late enough that it hardly waits for it. Stands aside "
         "while the game's NVIDIA Reflex is on.");
    note("LARR times the game's frames to cut delay. If the game stutters, switch it off to compare.");
    bool record = s.record_diagnostics != 0;
    if (ImGui::Checkbox("Record a problem", &record)) s.record_diagnostics = record;
    note("Saves details in the game's LARR\\logs folder, to send with a report.");

    ImGui::Spacing();
    static double sure_until = 0;
    if (ImGui::GetTime() < sure_until) {
        if (ImGui::Button("Reset everything?")) { host.reset_all(s); sure_until = 0; }
        ImGui::SameLine();
        ImGui::TextDisabled("Press again to reset.");
    } else if (ImGui::Button("Reset everything")) sure_until = ImGui::GetTime() + 4;
    hint("Every setting for this game back to its default. What LARR has learned stays.");
}

// Where the HUD is taken from: three switches of ReShade.ini as one choice. The first way is the default; the others are for a game where it is wrong.
void Panel::hud_problem() {
    ImGui::SeparatorText("The HUD moves or smears");
    struct Way { const char* name; bool tags, layers, learn; };
    static constexpr Way kWays[] = {{"automatic", true, true, true}, {"only the game's own HUD layer", true, true, false},
                                    {"only the point where the game was found to draw it", false, false, true}, {"found in the finished picture", false, false, false}};
    int now = -1;
    for (int i = 0; i < 4; ++i)
        if (kWays[i].tags == (s.use_ui_tags != 0) && kWays[i].layers == (s.game_hud_layers != 0) && kWays[i].learn == (s.hud_learn != 0)) now = i;
    ImGui::TextDisabled("Now: %s", now < 0 ? "set by hand in ReShade.ini" : kWays[now].name);
    if (ImGui::Button("Try another way###hud")) {
        const Way& w = kWays[(now + 1) % 4];
        s.use_ui_tags = w.tags; s.game_hud_layers = w.layers; s.hud_learn = w.learn;
    }
    hint("Four ways in turn. Close the menu and look around after each; the last press comes back to automatic.");
    ImGui::SameLine();
    if (learn_again("hud", "Forgets where this game draws its HUD and finds it again.")) {
        if (s.hud_learn) ++s.hud_relearn;
        else hud_learn::forget_saved();
    }
}

// How the weapon, the hands or the character are found.
void Panel::weapon_problem() {
    ImGui::SeparatorText("The weapon or character smears");
    static const char* const kWays[] = {"automatic", "by the distance it is held at", "by how it moves", "not held still: it turns with the view"};
    const bool outline = adapter.name && adapter_on() && (adapter.offered & adapters::kCapFirstPerson);
    const int now = outline && part_on(adapters::kCapFirstPerson) ? 0 : !s.keep_attached ? 3 : s.hands_by_motion == 2 ? 1 : s.hands_by_motion == 1 || outline ? 2 : 0;
    // (what automatic does here: the adapter's exact outline, else one of the two others - which then is no other way to try)
    const int itself = outline ? 0 : fw::hands_way({}, p.hud_source == 1) == fw::kHandsByLayer ? 1 : 2;
    if (now == 0) ImGui::TextDisabled("Now: automatic (%s)", itself ? kWays[itself] : "the game adapter's exact outline");
    else ImGui::TextDisabled("Now: %s", kWays[now]);
    if (ImGui::Button("Try another way###weapon")) {
        int next = (now + 1) % 4;
        if (next == itself && next) ++next;
        s.keep_attached = next != 3;
        s.hands_by_motion = next == 1 ? 2 : next == 2 ? 1 : 0;
        if (outline) set_part(adapters::kCapFirstPerson, next == 0);
    }
    hint("Other ways in turn. Close the menu and look around after each; the last press comes back to automatic.");
    ImGui::SameLine();
    if (learn_again("weapon", "Forgets how the weapon or character was told from the scenery and learns it again.")) ++s.hands_relearn;
}

}  // namespace fw::panel

const char* fw::build_name() { return FW_VERSION FW_BUILD_ID; }

void fw::draw_panel(const PanelHost& host) { panel::Panel(host).draw(); }

void fw::draw_pages(const PanelHost& host) {
    panel::Panel panel(host);
    const auto page = [&](const char* title, int place, auto draw) {
        ImGui::SetNextWindowPos(ImVec2(10.0f + 630.0f * float(place), 10));
        ImGui::SetNextWindowSize(ImVec2(620, 1060));
        ImGui::SetNextWindowFocus();
        if (ImGui::Begin(title, nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking)) {
            ImGui::PushTextWrapPos(0.0f);
            draw();
            ImGui::PopTextWrapPos();
        }
        ImGui::End();
    };
    page("LARR: Settings", 0, [&] { panel.header(); panel.warnings(); panel.settings(); });
    page("LARR: Fix a problem", 1, [&] { panel.problems(); });
    page("LARR: Lab", 2, [&] { panel.lab(); });
}
