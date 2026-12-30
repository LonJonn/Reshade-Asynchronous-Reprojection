#!/usr/bin/env python3
"""Photographs LARR's menu in the running test game: python tools/testing/menu_photo.py <picture.png>

Start the test game first, in the background, with the pages shown side by side (ShowPages, only with the test game's TestBench):
  fw.py smoke --case plain --api d3d11 --seconds 25 --set Lab=1 --set ShowPages=1
This waits for its window and opens ReShade's menu with a posted Home key. The real mouse is never touched, and ReShade takes no posted clicks.
Needs Pillow. With the menu open, the run's own verdict on turns and the HUD says nothing."""
import ctypes, subprocess, sys, time
from ctypes import wintypes as w
from PIL import ImageGrab

u = ctypes.WinDLL("user32"); u.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
u.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
CALLBACK = ctypes.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)


def window():
    said = subprocess.run(["tasklist", "/fi", "imagename eq LARRTestGame.exe", "/fo", "csv", "/nh"], capture_output=True, text=True).stdout
    if '","' not in said: return None
    pid, found = int(said.split('","')[1]), []
    def each(h, _):
        owner, r = w.DWORD(), w.RECT()
        u.GetWindowThreadProcessId(h, ctypes.byref(owner)); u.GetWindowRect(h, ctypes.byref(r))
        if owner.value == pid and u.IsWindowVisible(h): found.append(((r.right - r.left) * (r.bottom - r.top), h, (r.left, r.top, r.right, r.bottom)))
        return True
    u.EnumWindows(CALLBACK(each), 0)
    return max(found)[1:] if found else None


def main():
    until = time.time() + 60
    while not window():
        if time.time() > until: sys.exit("no test game")
        time.sleep(0.5)
    time.sleep(12)  # (warping by then)
    handle, box = window()
    scan = u.MapVirtualKeyW(0x24, 0) << 16
    u.PostMessageW(handle, 0x100, 0x24, 1 | scan); time.sleep(0.08); u.PostMessageW(handle, 0x101, 0x24, 0xC0000001 | scan)
    time.sleep(1.5)
    ImageGrab.grab(bbox=box, all_screens=True).save(sys.argv[1])


if __name__ == "__main__": main()
