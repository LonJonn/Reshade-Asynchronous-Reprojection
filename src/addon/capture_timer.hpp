#pragma once
// The panel's timed captures: as if Ctrl+Shift+D were pressed a while after the button, then again every few seconds - time to close
// the menu and turn, and no keys to hold while moving. Pure bookkeeping: the add-on asks at each present of the game (addon.cpp).
namespace fw {

struct CaptureTimer {
    static constexpr double kDelay = 5, kApart = 3;  // seconds (a capture holds the presenter up for about one)
    int left = 0;
    double next = 0;

    void start(double now, int count) { left = count; next = now + kDelay; }
    void stop() { left = 0; }
    // Once per present; true: press now.
    bool due(double now) {
        if (left <= 0 || now < next) return false;
        --left;
        next = now + kApart;
        return true;
    }
};

inline CaptureTimer g_capture_timer;  // (the panel is drawn inside the game's present: one thread)

}  // namespace fw
