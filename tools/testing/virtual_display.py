"""The virtual display the test game runs on, so that it does not take the monitor somebody is using (E105).

  python -I tools/testing/virtual_display.py list | on [hz] | off

It is MikeTheTech's Virtual Display Driver (device "Virtual Display Driver"), set up once with an administrator's word; from then on it is only
joined to the desktop (on) and taken out of it (off), which any user may do. test_game.py joins it for a run and has it taken out two minutes after the
last one: each change makes the other monitors flicker, and a series of runs did so twice a run (E142). One switched on by hand stays until "off"."""
import ctypes, os, subprocess, sys, tempfile, time
from pathlib import Path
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


def alone():
    """It is the only one: every monitor is switched off, so nobody is looking at one that a run could cover (E148)."""
    d = find()
    return bool(d and d[3]) and not any(x[3] for x in displays() if x[0] != d[0])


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
    """Joins it to the right of all others, never the primary one unless it is alone. (x, y, w, h, hz), or why not as text."""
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
    if d[2] & PRIMARY and not alone(): off(); return "it came on as the primary display"
    return d[3].x, d[3].y, d[3].w, d[3].h, d[3].hz


def off():
    d = find()
    if not d or not d[2] & ATTACHED: return 0
    m = Mode(); m.size = ctypes.sizeof(Mode); m.fields = 0x20 | 0x80000 | 0x100000
    return change(d[0], m)


LINGER = 120  # (s)
MARK = Path(tempfile.gettempdir()) / "larr_virtual_display_off.txt"  # (whose turn it is to take it out: the last run's)


def lingering(): return MARK.exists()


def keep():
    """Nobody takes it out from here on, until off_later."""
    MARK.unlink(missing_ok=True)


def off_later(wait=LINGER):
    """Taken out after so long, by a small process that ends then, unless a run began meanwhile."""
    mine = f"{os.getpid()} {time.time()}"
    MARK.write_text(mine)
    flags = 0x8 | 0x200 | 0x01000000  # (detached, a group of its own, out of the caller's job: it outlives the run)
    for f in (flags, flags & ~0x01000000):
        try:
            subprocess.Popen([sys.executable, "-I", str(Path(__file__).resolve()), "off-after", str(wait), mine], creationflags=f, close_fds=True,
                             stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, cwd=tempfile.gettempdir())
            return
        except OSError: pass  # (a job that lets nothing out)
    keep(); off()


def off_after(wait, mine):
    time.sleep(wait)
    try:
        while MARK.read_text() == mine and alone(): time.sleep(5)  # (Windows keeps the last one: taken out when a monitor is back)
        if MARK.read_text() != mine: return
        MARK.unlink()
    except OSError: return
    off()


if __name__ == "__main__":
    what = sys.argv[1] if len(sys.argv) > 1 else "list"
    if what == "off-after": off_after(float(sys.argv[2]), sys.argv[3]); sys.exit()
    if what in ("on", "off"): keep()
    if what == "on": print(on(int(sys.argv[2]) if len(sys.argv) > 2 else 0))
    elif what == "off": print(off() or "off")
    for name, text, flags, m in displays():
        if m or text == NAME: print(name, text, f"{m.w}x{m.h} at {m.x},{m.y}, {m.hz} Hz" if m else "not on the desktop", "(primary)" if flags & PRIMARY else "")
