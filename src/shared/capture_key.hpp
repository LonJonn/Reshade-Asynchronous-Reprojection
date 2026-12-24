#pragma once
// The capture shortcut (with detailed diagnostics on): Ctrl+Shift+D, or F10 - free of the movement keys, for captures while strafing.
#include <windows.h>

namespace fw {
inline bool capture_key_down() {
    const auto down = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
    return (down(VK_CONTROL) && down(VK_SHIFT) && down('D')) || down(VK_F10);
}
}  // namespace fw
