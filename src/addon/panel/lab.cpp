// The panel's Lab page ([LARR] Lab=1): trials, the switches behind what LARR decides by itself, recordings and readouts.
#include "addon/panel/panel_state.hpp"
#include "addon/panel/capture_timer.hpp"
#include "addon/camera/direct_camera.hpp"
#include "addon/camera/input_feed.hpp"
#include "addon/camera/mouse_lead.hpp"
#include "addon/feed/reshade_feed.hpp"
#include "addon/hud/hud_learn.hpp"
#include "addon/transport/producer.hpp"
#include "addon/upscalers/streamline_hooks.hpp"
#include "addon/viewmodel/viewmodel_cover.hpp"
#include "addon/viewmodel/viewmodel_cover12.hpp"
#include "shared/direct_camera.hpp"
#include "shared/fill_rule.hpp"
#include "shared/game_input.hpp"
#include "shared/input_feed.hpp"
#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace fw::panel {
namespace {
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

// The adapter's parts with a switch of their own ([LARR] Adapter<Name>).
struct AdapterPart { fw::adapters::Capability cap; const char* name; const char* off; };
constexpr AdapterPart kAdapterParts[] = {
    {fw::adapters::kCapDirectCamera, "Camera from the engine", "Off: the camera is estimated."},
    {fw::adapters::kCapForegroundMouse, "Direct mouse input", "Off: Windows background input."},
    {fw::adapters::kCapFirstPerson, "Exact weapon outline", "Off: the outline is estimated from the motion."},
    {fw::adapters::kCapHud, "HUD separation", "Off: the HUD is found automatically, and the exact weapon outline may not be used either."},
};
}  // namespace

void Panel::lab() {
    ImGui::TextDisabled("Trials, tests and troubleshooting. This page shows with Lab=1 under [LARR] in ReShade.ini.");
    if (ImGui::CollapsingHeader("Trials", ImGuiTreeNodeFlags_DefaultOpen)) trials();
    if (ImGui::CollapsingHeader("Recording", ImGuiTreeNodeFlags_DefaultOpen)) recording();
    if ((adapter.name || adapter.match) && ImGui::CollapsingHeader("Game adapter")) adapter_parts();
    if (ImGui::CollapsingHeader("Detection")) detection();
    if (ImGui::CollapsingHeader("Readouts")) readouts();
    if (ImGui::CollapsingHeader("Upscaler readout")) upscaler_diagnostics();
}

void Panel::trials() {
    bool layer = s.hands_by_motion == 2;
    if (ImGui::Checkbox("Find the hands and weapon without an adapter", &layer)) s.hands_by_motion = layer ? 2 : 0;
    hint("By the distance they are held at, in any game. Takes over where no adapter gives their exact outline. The first time in a game, look around "
         "or walk for a moment; after that LARR remembers the distance.");
    if (layer && s.viewmodel_mask) note("Not in use now: the adapter gives the exact outline.");
    else if (layer && !s.keep_attached) note("Not in use now: the weapon is set not to be held still (Fix a problem).");
    else if (layer) note(alive && p.character_source == 3 ? "In use." : "Not in use now: nothing in the hands, or still learning (look around).");

    bool marks = s.carry_marks != 0;
    if (ImGui::Checkbox("Pin markers to objects", &marks)) s.carry_marks = marks;
    hint("Dots, prompts and names the game puts on a thing in the world stay on it while you turn, instead of holding still and jumping with each of the "
         "game's frames. Works where LARR has the picture without its HUD and knows the game's camera, its adapter's or one it found. On by default.");

    bool edges = s.edge_memory != 0;
    if (ImGui::Checkbox("Remember scenery at screen edges", &edges)) s.edge_memory = edges;
    hint("On a quick turn back, missing edges are filled from two game frames ago. Moving things can leave a ghost. Off by default.");
    if (edges && !s.viewmodel_mask && !fw::hands_by_layer(s)) note("Not in use now: it needs the outline of the weapon.");
    else if (edges) note(s.auto_prediction == 5 ? "With Fastest: helps most, its turns uncover the most at the edges." : "With Balanced: seldom needed, its edges are mostly covered already.");
}

void Panel::adapter_parts() {
    if (!adapter.name || !adapter_on()) { ImGui::TextDisabled("Not running."); return; }
    note("These switch at once. One that was off when the game started comes on after a restart.");
    for (const auto& part : kAdapterParts) {
        if (!(adapter.offered & part.cap)) continue;
        bool on = part_on(part.cap);
        const bool running = (adapter.started & part.cap) != 0;
        if (ImGui::Checkbox(part.name, &on)) {
            set_part(part.cap, on);
        }
        std::string text;
        if (!running) text = on ? "On after a restart." : "Not in use.";
        else if (!on) text = "Switched off.";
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
        if (running && on && part.cap == fw::adapters::kCapFirstPerson && fw::viewmodel_cover12::stats().by_depth)
            text += " In this game the outline goes by distance: not exact at its edges, and off while something else is as near as the weapon.";
        note((text + " " + part.off).c_str());
    }

    ImGui::Spacing();
    if (ImGui::Button("Reset adapter settings")) {
        fw::adapters::host::reset_switches();
        s.adapter_off = fw::adapters::host::switched_off();
    }
    adapter_details();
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

// How the HUD, the weapon and the character are found where neither the game nor its adapter tells them.
void Panel::detection() {
    // (the game hands its HUD over - HUD-less picture + UI layer: the presenter builds no HUD mask, see hud_source)
    const bool hud_from_game = alive && p.hud_source == 1;
    ImGui::SeparatorText("HUD");
    bool hud_kept = s.no_warp_mask != 0;
    ImGui::BeginDisabled(hud_from_game);
    if (ImGui::Checkbox("Keep the HUD still", &hud_kept)) s.no_warp_mask = hud_kept;
    ImGui::EndDisabled();
    hint("Off: a HUD that has to be detected turns with the picture.", hud_from_game ? "the game hands its HUD over, which always stays still" : nullptr);
    {
        const char* const why = !hud_kept ? "\"Keep the HUD still\" is off" : hud_from_game ? "the game hands its HUD over - nothing to find" : nullptr;
        static const char* const kHudFind[] = {"Learned from camera motion", "From the upscaler output (DLSS or FSR)",
                                               "Upscaler output + camera motion check (default)"};
        int find = s.hud_from_scene > 2 ? 2 : int(s.hud_from_scene);
        ImGui::BeginDisabled(why != nullptr);
        if (ImGui::Combo("Find the HUD", &find, kHudFind, 3)) {
            s.hud_from_scene = find;
        }
        ImGui::EndDisabled();
        hint(find == 0 ? "Learns what stays put while the camera moves; the only choice without an upscaler output."
             : find == 1 ? "Sharper and instant, but in some games it may keep parts of the scenery still; check with the mask view."
                         : "From the upscaler output, minus what is seen moving with the world when the camera turns; check with the mask view.",
             why);
    }
    hud_status();

    ImGui::SeparatorText("Weapon and character");
    const bool attached = s.keep_attached != 0;
    const char* const why_character = !attached ? "the weapon is set not to be held still (Fix a problem)"
                                    : hud_from_game && s.viewmodel_mask && p.viewmodel_state == 1 ? "the game adapter gives the exact outline"
                                    : hud_from_game && !s.viewmodel_mask && !s.hands_by_motion ? "the weapon is not looked for in this game (Fix a problem)" : nullptr;
    auto first = [](std::initializer_list<const char*> whys) -> const char* {
        for (const char* w : whys) if (w) return w;
        return nullptr;
    };
    {
        // (both rules mark what the analysis finds attached to the camera - cs_analyze - which the share reads too: cs_share_up)
        bool near_rule = s.near_camera_rule != 0;
        {
            ImGui::BeginDisabled(why_character != nullptr);
            if (ImGui::Checkbox("Keep near-camera motion still (weapon animations, hands)", &near_rule)) {
                s.near_camera_rule = near_rule;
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
                 "held or not. No edge for it to split along. Remembered per game.", why_character);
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
            }
            ImGui::EndDisabled();
            hint("For over-the-shoulder cameras that circle the character: what barely moves on screen while turning is held.", why_character);
        }
        bool reticles = s.hold_reticles != 0;
        {
            const char* const why = first({why_character,
                                           alive && p.memory_guard >= 1 ? "the sight window search is paused because video memory is low" : nullptr});
            ImGui::BeginDisabled(why != nullptr);
            if (ImGui::Checkbox("Hold sight reticles", &reticles)) s.hold_reticles = reticles;
            ImGui::EndDisabled();
            hint("If a red dot or holographic reticle skips while you turn, LARR can search for the sight window and keep "
                 "the reticle still in the warp mask. Sights drawn with their own depth are already held. Remembered per game.", why);
        }
    }
}

// (where the HUD comes from now)
void Panel::hud_status() {
    const bool hud_kept = s.no_warp_mask != 0;
    if (s.hud_learn && g_producer && g_producer->shared()) {
        const auto& lh = g_producer->shared()->hooks;
        if (g_producer->game_gives_hud())  // (see hud_learn::on_present: nothing tried or copied meanwhile)
            ImGui::TextDisabled("HUD learning: paused - the game gives its HUD itself%s", lh.learn_locked ? " (a learned point kept)" : "");
        else if (lh.learn_locked)
            ImGui::TextDisabled("HUD learning: learned (%08x), the HUD taken from there on %u frames", lh.learn_locked, lh.learn_used);
        else
            ImGui::TextDisabled("HUD learning: learning - %u candidates, trying %08x, %u copies taken", lh.learn_candidates, lh.learn_active,
                                lh.learn_probes);
    } else if (fw::hud_learn::saved_point()) {
        // (learning off: nothing learned is in use, the saved point waits for learning to be on again)
        ImGui::TextDisabled("HUD learning: off - a learned point is saved for when it is on");
    }
    // Where the HUD comes from right now, and the game's own HUD layer if LARR found one.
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

void Panel::readouts() {
    ImGui::SeparatorText("Picture");
    if (fw::reshade_feed_status()[0]) ImGui::TextWrapped("%s", fw::reshade_feed_status());
    if (alive) {
        ImGui::Text("Output %.1f fps | game %.1f fps | warp GPU %.2f ms | source age %.1f ms", p.output_fps, p.source_fps, p.warp_gpu_ms, p.source_age_ms);
        if (p.message[0]) ImGui::TextWrapped("%s", p.message);
        ImGui::Text("Scenery behind the weapon: %s", p.fill_state == fw::FillRule::kOn ? "in use" : fw::FillRule::text(p.fill_state));
        if (p.picture_w) ImGui::Text("Black bars: only the picture between them is turned, %ux%u", p.picture_w, p.picture_h);
    }
    if (p.lat_age_ms > 0.0f)
        ImGui::Text("Latency: camera shown %.1f ms behind | present to screen %.1f ms | camera age on screen %.1f ms | presents queued %.1f | present lead %.1f ms",
                    p.lat_behind_ms, p.lat_display_ms, p.lat_age_ms, p.presents_queued, p.present_lead_ms);
    ImGui::SeparatorText("Mouse and controller");
    if (const fw::mouselead::Channel* c = fw::mouse_lead::channel(); c && c->wanted)
        ImGui::Text("Predict my turns, through the mouse: %s | %.0f ms ahead at most%s | read by %s", fw::mouselead::reason_text(c->state), fw::mouselead::most_ahead(*c),
                    c->learned_ms > 0 ? " (learned)" : "", fw::mouselead::kind_text(c->kind));
    input_status();
}

void Panel::input_status() {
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
                    p.stick_gain_y, p.stick_power_y, s.use_controller ? "" : " (learned, not applied)");
}

void Panel::recording() {
    bool strip = s.overlay_debug != 0;
    if (ImGui::Checkbox("Debug strip (top-left, shows every presented frame)", &strip)) s.overlay_debug = strip;
    if (s.no_warp_mask || s.keep_attached) {
        bool show = s.show_mask != 0;
        if (ImGui::Checkbox("Show the mask (magenta = kept still; learned HUD: green = being learned)", &show)) s.show_mask = show;
    }
    if (!s.record_diagnostics) { ImGui::TextDisabled("Captures: switch on \"Record a problem\" first (Fix a problem)."); return; }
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

// (only what the game uses)
void Panel::upscaler_diagnostics() {
    const bool fsr = sh.fsr.upscale_creates || sh.fsr.upscale_dispatches, ngx = sh.ngx.create_calls || sh.ngx.evaluate_calls, sl = fw::streamline_loaded();
    if (!fsr && !ngx && !sl)
        ImGui::TextDisabled("No DLSS, FSR or Streamline seen in this game yet (hooks: FSR 0x%X, DLSS 0x%X).", sh.fsr.hooks, sh.ngx.hooks);
    if (fsr) {
        ImGui::SeparatorText("FSR");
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
    if (ngx) {
        ImGui::SeparatorText("DLSS");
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
    if (sl) {
        ImGui::SeparatorText("Streamline");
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
        if (!h.tag_calls && !h.tag_for_frame_calls)
            ImGui::TextWrapped("No Streamline tags yet. Add r.Streamline.ForceTagging=1 under [ConsoleVariables] in Engine.ini.");
    }
}

}  // namespace fw::panel
