#pragma once
// The settings remembered per game (ReShade.ini, [LARR]): which there are, and what an update does to them (E143).
// A key is written when its value changes and read when the game starts, whichever build wrote it: an update keeps what the player chose.
//   A setting that goes: take its row out. Its key stays in old files and is ignored.
//   A setting whose values change their meaning, or whose default must reach those who never touched it: give it a new key.
//   A value there is no more: put it right in valid().
#include "shared/protocol.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <string>

namespace fw::store {

// kPlayer: on the pages Settings and Fix a problem. kLab: on the Lab page, and read only with [LARR] Lab=1 (or in the test game): without
// that nothing would show that one is off its default.
enum Who { kPlayer, kLab };
struct Row { const char* key; std::uint32_t Settings::*value; Who who = kPlayer; bool before_3 = false; };  // (before_3: also taken over from 2.x)
inline constexpr Row kRows[] = {
    {"AutoLatency", &Settings::auto_prediction},
    {"CameraUpdate", &Settings::predict_camera, kPlayer, true},  // (Predict my turns, the adapter's way: 2 on, anything else off)
    {"CarryMovingThings", &Settings::carry_objects},
    {"FpsCounter", &Settings::fps_counter},
    {"FpsCounterScale", &Settings::fps_counter_scale, kPlayer, true},
    {"LatencyCounter", &Settings::latency_counter},
    {"KeepHudStill", &Settings::use_ui_tags},          // (these three: where the HUD is taken from)
    {"GameHudLayers", &Settings::game_hud_layers},
    {"HudLearn", &Settings::hud_learn},
    {"KeepStillCharacter", &Settings::keep_attached},  // (these two: how the weapon is found)
    {"HandsByMotion", &Settings::hands_by_motion},
    {"ReShadeOnOutput", &Settings::reshade_on_output},
    {"FrameCap", &Settings::frame_cap},
    {"RecordDiagnostics", &Settings::record_diagnostics},

    {"MarksWithScenery", &Settings::carry_marks, kLab},
    {"InfillWeapon", &Settings::infill_weapon, kLab},
    {"InfillEdges", &Settings::infill_edges, kLab},
    {"KeepStillHud", &Settings::no_warp_mask, kLab},
    {"HudFromDlssOutput", &Settings::hud_from_scene, kLab},
    {"NearCameraRule", &Settings::near_camera_rule, kLab},
    {"FollowShare", &Settings::follow_share, kLab},
    {"ShareFromInput", &Settings::share_from_input, kLab},
    {"HoldOrbitedCharacter", &Settings::turn_rule, kLab},
    {"HoldReticles", &Settings::hold_reticles, kLab},
};
inline constexpr std::size_t kCount = std::size(kRows);

// The file. get: "" for a key that is not there.
struct Ini { std::string (*get)(const char* key); void (*set)(const char* key, const char* value); };

inline void write(const Ini& ini, const Row& r, std::uint32_t v) { ini.set(r.key, std::to_string(v).c_str()); }
// Values of older builds that are no longer there.
inline void valid(Settings& s) {
    s.auto_prediction = latency_mode(s.auto_prediction);
    s.predict_camera = camera_selection(s.predict_camera);
    if (s.hud_from_scene > 2) s.hud_from_scene = 2;
    if (s.hands_by_motion > 2) s.hands_by_motion = 0;
    if (s.infill_weapon >= kInfillWeapons) s.infill_weapon = kInfillLit;
    if (s.infill_edges >= kInfillEdges) s.infill_edges = kEdgesStretched;
    s.fps_counter_scale = std::clamp<std::uint32_t>(s.fps_counter_scale, 1u, 4u);
}
// Whether the file's choices are taken over. Before 3.0.0 a key could mean something else, and every update set the defaults anyway.
inline bool takes_over(const std::string& version) { return std::atoi(version.c_str()) >= 3; }

class Store {
public:
    // At start, into the defaults. version: [LARR] SettingsVersion as found.
    void load(const Ini& ini, Settings& s, const std::string& version, bool lab) {
        const bool known = takes_over(version);
        for (std::size_t i = 0; i < kCount; ++i) {
            const Row& r = kRows[i];
            const std::string text = ini.get(r.key);
            char* end = nullptr;
            const double v = std::strtod(text.c_str(), &end);
            written_[i] = s.*(r.value);
            if (text.empty() || end == text.c_str() || !std::isfinite(v)) continue;
            const auto found = static_cast<std::uint32_t>(std::clamp(v, 0.0, 4294967295.0));
            if (r.who == kPlayer ? known || r.before_3 : lab) s.*(r.value) = written_[i] = found;
            else if (!known) write(ini, r, written_[i]);  // (an old file's: the next start must not take it for a choice)
        }
        valid(s);
        save(ini, s);  // (what was put right)
    }
    // Every panel frame: what changed since.
    void save(const Ini& ini, const Settings& s) {
        for (std::size_t i = 0; i < kCount; ++i)
            if (const std::uint32_t v = s.*(kRows[i].value); v != written_[i]) write(ini, kRows[i], written_[i] = v);
    }
    // Every key the file has back to its default (s: the defaults).
    void reset(const Ini& ini, const Settings& s) {
        for (std::size_t i = 0; i < kCount; ++i) {
            written_[i] = s.*(kRows[i].value);
            if (!ini.get(kRows[i].key).empty()) write(ini, kRows[i], written_[i]);
        }
    }

private:
    std::uint32_t written_[kCount]{};
};

}  // namespace fw::store
