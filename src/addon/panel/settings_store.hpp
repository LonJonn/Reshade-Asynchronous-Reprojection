#pragma once
// The settings remembered per game (ReShade.ini, [LARR]): which there are, who sets them, and what an update does to them (E143).
// A key is written when its value changes and read when the game starts, whichever build wrote it: an update keeps what the player chose.
//   A setting that goes: take its row out. Its key stays in old files and is ignored.
//   A setting whose values change their meaning, or whose default must reach those who never touched it: give it a new key.
//   A value there is no more: put it right in valid().
#include "shared/protocol.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>

namespace fw::store {

// Who sets it. kPlayer: on the pages Settings and Fix a problem. kLab: on the Lab page. kAuto: LARR decides, no page has it.
// The last two are read only with [LARR] Lab=1 (or in the test game): without that nothing would show that one is off its default.
enum Who { kPlayer, kLab, kAuto };
struct Row { const char* key; std::uint32_t Settings::*u; float Settings::*f; Who who = kPlayer; bool before_3 = false; };  // (before_3: also taken over from 2.x)
inline constexpr Row kRows[] = {
    {"AutoLatency", &Settings::auto_prediction, nullptr},
    {"CameraUpdate", &Settings::predict_camera, nullptr, kPlayer, true},  // (Predict my turns, the adapter's way: 2 on, anything else off)
    {"CarryMovingThings", &Settings::carry_objects, nullptr},
    {"FpsCounter", &Settings::fps_counter, nullptr},
    {"FpsCounterScale", &Settings::fps_counter_scale, nullptr, kPlayer, true},
    {"LatencyCounter", &Settings::latency_counter, nullptr},
    {"KeepHudStill", &Settings::use_ui_tags, nullptr},          // (these three: where the HUD is taken from)
    {"GameHudLayers", &Settings::game_hud_layers, nullptr},
    {"HudLearn", &Settings::hud_learn, nullptr},
    {"KeepStillCharacter", &Settings::keep_attached, nullptr},  // (these two: how the weapon is found)
    {"HandsByMotion", &Settings::hands_by_motion, nullptr},
    {"ReShadeOnOutput", &Settings::reshade_on_output, nullptr},
    {"FrameCap", &Settings::frame_cap, nullptr},
    {"RecordDiagnostics", &Settings::record_diagnostics, nullptr},

    {"MarksWithScenery", &Settings::carry_marks, nullptr, kLab},
    {"EdgeMemory", &Settings::edge_memory, nullptr, kLab},
    {"OverscanPercent", nullptr, &Settings::overscan_pct, kLab},
    {"OverscanView", nullptr, &Settings::overscan_view, kLab},
    {"KeepStillHud", &Settings::no_warp_mask, nullptr, kLab},
    {"HudFromDlssOutput", &Settings::hud_from_scene, nullptr, kLab},
    {"NearCameraRule", &Settings::near_camera_rule, nullptr, kLab},
    {"FollowShare", &Settings::follow_share, nullptr, kLab},
    {"ShareFromInput", &Settings::share_from_input, nullptr, kLab},
    {"HoldOrbitedCharacter", &Settings::turn_rule, nullptr, kLab},
    {"HoldReticles", &Settings::hold_reticles, nullptr, kLab},

    {"UseMouse", &Settings::use_mouse, nullptr, kAuto},
    {"Controller", &Settings::use_controller, nullptr, kAuto},
    {"LearnedFrameTime", &Settings::learned_frame_time, nullptr, kAuto},
    {"ExactFrameTime", &Settings::exact_frame_time, nullptr, kAuto},
    {"PredictStrength", nullptr, &Settings::predict_strength, kAuto},
    {"PredictHorizon", nullptr, &Settings::predict_horizon_ms, kAuto},
    {"PresentLead", nullptr, &Settings::present_lead_ms, kAuto},
    {"PresentLeadAuto", &Settings::present_lead_auto, nullptr, kAuto},
    {"GpuPriority", &Settings::gpu_priority, nullptr, kAuto},
    {"EvenPacing", &Settings::even_pacing, nullptr, kAuto},
    {"MovementFrames", &Settings::movement_frames, nullptr, kAuto},
    {"ManualMouseGain", &Settings::manual_gain, nullptr, kAuto},
    {"ManualGainYaw", nullptr, &Settings::manual_gain_x, kAuto},
    {"ManualGainPitch", nullptr, &Settings::manual_gain_y, kAuto},
    {"ManualInputDelay", nullptr, &Settings::manual_delay_ms, kAuto},
    {"FillBehindWeapon", &Settings::fill_behind, nullptr, kAuto},
    {"HoldMenus", &Settings::hold_menus, nullptr, kAuto},
};
inline constexpr std::size_t kCount = std::size(kRows);

// The file. get: "" for a key that is not there.
struct Ini { std::string (*get)(const char* key); void (*set)(const char* key, const char* value); };

inline double value_of(const Settings& s, const Row& r) { return r.u ? double(s.*(r.u)) : double(s.*(r.f)); }
inline void put(Settings& s, const Row& r, double v) {
    if (r.u) s.*(r.u) = static_cast<std::uint32_t>(std::clamp(v, 0.0, 4294967295.0));
    else s.*(r.f) = static_cast<float>(v);
}
inline void write(const Ini& ini, const Row& r, double v) {
    char text[32];
    if (r.u) std::snprintf(text, sizeof(text), "%u", static_cast<unsigned>(v));
    else std::snprintf(text, sizeof(text), "%.9g", v);
    ini.set(r.key, text);
}
// Values of older builds that are no longer there.
inline void valid(Settings& s) {
    s.auto_prediction = latency_mode(s.auto_prediction);
    s.predict_camera = camera_selection(s.predict_camera);
    if (s.hud_from_scene > 2) s.hud_from_scene = 2;
    if (s.gpu_priority > 2) s.gpu_priority = 0;
    if (s.hands_by_motion > 2) s.hands_by_motion = 0;
    s.fps_counter_scale = std::clamp<std::uint32_t>(s.fps_counter_scale, 1u, 4u);
}
// Whether the file's choices are taken over. Before 3.0.0 a key could mean something else, and every update set the defaults anyway.
inline bool takes_over(const std::string& version) { return std::atoi(version.c_str()) >= 3; }

class Store {
public:
    // At start, into the defaults. version: [LARR] SettingsVersion as found.
    void load(const Ini& ini, Settings& s, const std::string& version, bool lab) {
        const bool known = takes_over(version);
        double found[kCount];
        bool there[kCount]{};
        const Settings defaults = s;
        for (std::size_t i = 0; i < kCount; ++i) {
            const Row& r = kRows[i];
            const std::string text = ini.get(r.key);
            char* end = nullptr;
            const double v = std::strtod(text.c_str(), &end);
            if (text.empty() || end == text.c_str() || !std::isfinite(v)) continue;
            there[i] = true;
            found[i] = v;
            if (r.who == kPlayer ? known || r.before_3 : lab) put(s, r, v);
        }
        valid(s);
        for (std::size_t i = 0; i < kCount; ++i) {
            const Row& r = kRows[i];
            written_[i] = value_of(s, r);
            // (what was read and is put right, and what an old file has that the next start must not take for a choice)
            const bool read = r.who == kPlayer ? known || r.before_3 : lab;
            if (there[i] && !read && !known) write(ini, r, value_of(defaults, r));
            else if (there[i] && read && written_[i] != (r.u ? found[i] : double(static_cast<float>(found[i])))) write(ini, r, written_[i]);
        }
    }
    // Every panel frame: what changed since.
    void save(const Ini& ini, const Settings& s) {
        for (std::size_t i = 0; i < kCount; ++i)
            if (const double v = value_of(s, kRows[i]); v != written_[i]) { write(ini, kRows[i], v); written_[i] = v; }
    }
    // Every key the file has back to its default (s: the defaults).
    void reset(const Ini& ini, const Settings& s) {
        for (std::size_t i = 0; i < kCount; ++i) {
            written_[i] = value_of(s, kRows[i]);
            if (!ini.get(kRows[i].key).empty()) write(ini, kRows[i], written_[i]);
        }
    }

private:
    double written_[kCount]{};
};

}  // namespace fw::store
