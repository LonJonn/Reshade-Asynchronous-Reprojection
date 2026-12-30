#pragma once
// What the panel's pages share (panel.cpp: Settings and Fix a problem, lab.cpp: Lab).
#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>
#include "addon/adapters/host.hpp"
#include "addon/panel/panel.hpp"
#include <string>

namespace fw::panel {

inline const ImVec4 kWarn(1.0f, 0.6f, 0.2f, 1.0f), kGood(0.5f, 0.84f, 0.58f, 1.0f);

void hint(const char* text);                   // an option's explanation, shown while the mouse rests on it
void hint(const char* text, const char* why);  // ...of a setting that is not in use (why; nullptr: it is)
void note(const char* text, const ImVec4* color = nullptr);  // a line under a setting, wrapped
std::string config(const char* key);
void set_config(const char* key, const char* value);

struct Panel {
    const PanelHost& host;
    Producer* const g_producer;
    Shared& sh;
    Settings& s;
    HookStats& h;
    PresenterStatus& p;
    const adapters::host::Status adapter;
    const bool alive;

    explicit Panel(const PanelHost& from);
    void draw();

    // The game's adapter: switched on by the player; one of its parts too; that part switched.
    static bool adapter_on() { return config("Adapter") != "off"; }
    bool part_on(adapters::Capability cap) const;
    void set_part(adapters::Capability cap, bool on);

    void header();
    void warnings();
    // Settings
    void settings();
    void predict();
    void support();
    void counter();
    void status();
    // Fix a problem
    void problems();
    void hud_problem();
    void weapon_problem();
    // Lab
    void lab();
    void trials();
    void recording();
    void adapter_parts();
    void adapter_details();
    void detection();
    void hud_status();
    void readouts();
    void input_status();
    void upscaler_diagnostics();
};

}  // namespace fw::panel
