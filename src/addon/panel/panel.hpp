#pragma once
// The settings panel in ReShade's menu (E047, E143): Settings, Fix a problem and, with [LARR] Lab=1, Lab.
#include "shared/protocol.hpp"

namespace fw {
class Producer;

// What the panel asks of the add-on (addon.cpp).
struct PanelHost {
    Producer* producer = nullptr;
    bool (*presenter_running)() = nullptr;
    void (*start_presenter)() = nullptr;
    void (*reset_all)(Settings&) = nullptr;  // every setting back to its default, the remembered ones too
    bool (*force_borderless)() = nullptr;    // the saved option
};

// Drawn inside ReShade's overlay window. Changes `Settings` in shared memory; the caller remembers them.
const char* build_name();  // (the version, the newest experiment in it and the commit)
void draw_panel(const PanelHost& host);
void draw_pages(const PanelHost& host);  // (the test game: every page in a window of its own)

}  // namespace fw
