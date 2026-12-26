"""The virtual display the test game runs on, so that it does not take the monitor somebody is using (E105).

  python -I tools/testing/virtual_display.py list | on [hz] | off

It is MikeTheTech's Virtual Display Driver (device "Virtual Display Driver"), set up once with an administrator's word; from then on it is only
joined to the desktop (on) and taken out of it (off), which any user may do. test_game.py does both around a run, and leaves alone one that is on already."""
import ctypes, sys, time
from ctypes import wintypes

U = ctypes.WinDLL("user32")
U.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
NAME = "Virtual Display Driver"
ATTACHED, PRIMARY = 1, 4


class Device(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("name", wintypes.WCHAR * 32), ("text", wintypes.WCHAR * 128), ("flags", wintypes.DWORD), ("id", wintypes.WCHAR * 128), ("key", wintypes.WCHAR * 128)]


class Mode(ctypes.Structure):
    _fields_ = [("device", wintypes.WCHAR * 32), ("spec", wintypes.WORD), ("driver", wintypes.WORD), ("size", wintypes.WORD), ("extra", wintypes.WORD), ("fields", wintypes.DWORD),
                ("x", wintypes.LONG), ("y", wintypes.LONG), ("orientation", wintypes.DWORD), ("fixed", wintypes.DWORD), ("color", ctypes.c_short), ("duplex", ctypes.c_short),
                ("yres", ctypes.c_short), ("tt", ctypes.c_short), ("collate", ctypes.c_short), ("form", wintypes.WCHAR * 32), ("logpixels", wintypes.WORD), ("bits", wintypes.DWORD),
                ("w", wintypes.DWORD), ("h", wintypes.DWORD), ("dflags", wintypes.DWORD), ("hz", wintypes.DWORD), ("rest", wintypes.DWORD * 8)]


U.ChangeDisplaySettingsExW.argtypes = [wintypes.LPCWSTR, ctypes.POINTER(Mode), wintypes.HWND, wintypes.DWORD, ctypes.c_void_p]


def mode_of(name, index=-1):  # (-1: as it is now)
    m = Mode(); m.size = ctypes.sizeof(Mode)
    return m if U.EnumDisplaySettingsExW(name, wintypes.DWORD(index & 0xFFFFFFFF), ctypes.byref(m), 0) else None


def displays():
    """[(name, text, flags, mode now or None)]"""
    out, i = [], 0
    while True:
        d = Device(); d.cb = ctypes.sizeof(d)
        if not U.EnumDisplayDevicesW(None, i, ctypes.byref(d), 0): return out
        out.append((d.name, d.text, d.flags, mode_of(d.name) if d.flags & ATTACHED else None)); i += 1


def find(): return next((d for d in displays() if d[1] == NAME), None)


def is_on():
    d = find()
    return bool(d and d[3])


def modes(name):
    out, i = set(), 0
    while m := mode_of(name, i): out.add((m.w, m.h, m.hz)); i += 1
    return sorted(out)


def change(name, m):
    r = U.ChangeDisplaySettingsExW(name, ctypes.byref(m), None, 1 | 0x10000000, None)  # (kept, but not applied yet)
    if r == 0: r = U.ChangeDisplaySettingsExW(None, None, None, 0, None)
    return r


def on(hz=0, w=1920, h=1080):
    """Joins it to the right of all others, never the primary one. (x, y, w, h, hz), or why not as text."""
    d = find()
    if not d: return f"no display of \"{NAME}\" on this computer: the driver is not set up"
    fit = [m for m in modes(d[0]) if m[:2] == (w, h)]
    if not fit: return f"{d[0]} has no {w}x{h}"
    now = min(fit, key=lambda f: abs(f[2] - (hz or 1000)))[2]
    if d[3] and (d[3].w, d[3].h, d[3].hz) == (w, h, now): return d[3].x, d[3].y, w, h, now  # (on already, and so)
    others = [x[3] for x in displays() if x[3] and x[0] != d[0]]
    m = Mode(); m.size = ctypes.sizeof(Mode)
    m.fields, m.w, m.h, m.bits = 0x20 | 0x40000 | 0x80000 | 0x100000 | 0x400000, w, h, 32
    m.hz = now
    m.x, m.y = max([o.x + o.w for o in others] or [0]), 0
    r = change(d[0], m)
    if r: return f"Windows refused ({r})"
    for _ in range(50):
        d = find()
        if d and d[3]: break
        time.sleep(0.1)
    if not d or not d[3]: return "it did not come on"
    if d[2] & PRIMARY: off(); return "it came on as the primary display"
    return d[3].x, d[3].y, d[3].w, d[3].h, d[3].hz


def off():
    d = find()
    if not d or not d[2] & ATTACHED: return 0
    m = Mode(); m.size = ctypes.sizeof(Mode); m.fields = 0x20 | 0x80000 | 0x100000
    return change(d[0], m)


if __name__ == "__main__":
    what = sys.argv[1] if len(sys.argv) > 1 else "list"
    if what == "on": print(on(int(sys.argv[2]) if len(sys.argv) > 2 else 0))
    elif what == "off": print(off() or "off")
    for name, text, flags, m in displays():
        if m or text == NAME: print(name, text, f"{m.w}x{m.h} at {m.x},{m.y}, {m.hz} Hz" if m else "not on the desktop", "(primary)" if flags & PRIMARY else "")
