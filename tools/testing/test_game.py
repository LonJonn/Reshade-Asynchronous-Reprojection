"""The whole of LARR without a person (E084): a made-up game under the real ReShade and add-on, with the real presenter and its
overlay, turned by a scripted mouse (Windows' own mouse is never touched), then judged by what they recorded.

  python -I tools/testing/test_game.py [--case plain modded resize reload bars generic killed second splash switches window cycles] [--build build/Release] [--api d3d12 d3d11] [--seconds n] [--load n] [--keep folder] [--display virtual|main]

It runs on a virtual display (virtual_display.py), joined to the desktop for the run and two minutes more: for several runs one after the
other it stays, and goes by itself after the last. --display main takes the whole of the monitor in
use: for the refresh timing, which a virtual display does not have. Ask whoever uses the computer first.

Alone it runs the plain case on Direct3D 12 and 11, 15 s each: enough after a change. The other cases only where the change is in what they
test, and all of them before main: generic 45 s (ReShade takes about 25 to find the depth), window 52, cycles 68, switches 80.

modded (E119, 30 s, Direct3D 11 only) is a game drawn as GAMMA is, under the X-Ray adapter: a laser on the weapon (told, not judged), a mark on a wall, an item
held before the eyes, ReShade's effects before the HUD. After any change to the adapter, the HUD, the weapon or the marks.

played (E147, 30 s) is what a player has: another program's overlay in the process first (Steam's own, from its folder), every option of the menu on, all
the rest automatic, no adapter. It fails where something is switched on and not in use, whatever LARR itself says of why. Run it after any change.
--played: the same for any other case (modded, generic).

--game mouse=raw (E140) hands the script to the game as raw input, which LARR's mouse lead (--set MouseLead=1) changes; without it that trial has
nothing to work on. The game plays Windows' part itself. --game fire=1 adds mouse buttons.

--game camera=0.8,12 (E149) puts a fault in: from second 12 on the camera the game tells of turns by that share of what the picture does. What LARR's
watch over its own picture says is printed with every run, and is "picture_watch" in the result: told, not judged.

--game zoom=0.84 (E142) zooms in and out, the turn per count with it, --game zoom=0.2,0.1 a scope that turns by a tenth: "zoom" in the result.

--build is the build judged, from any checkout; the game itself (build/test_game) comes from this one. --load repeats an earlier run's GPU
load (printed), to compare two builds. ReShade's dxgi.dll and nvngx_latewarp.dll come from the FrameWarp folder this checkout belongs to,
or from --reshade and --latewarp. It needs a display that is awake, an NVIDIA GPU and nothing else using it. Exit code: 0 pass, 1 fail, 2 could not be run. Details: result.json and
the recordings, in the folder given with --keep.

E089: switches (settings changed while it runs, as the panel does), window (minimised, resized, stalled, loading) and cycles (the same over and
over) last as long as they need. "held": what each process holds near the start and at the end (all of it, twice a second: watch.csv); for
a long run --case plain --seconds 300. CarryMovingThings needs an adapter's outline of the
weapon, so only modded runs its search (the presenter's log says "people and vehicles moved between frames: in use"), and nothing there moves by itself."""
import argparse, bisect, csv, ctypes, json, math, os, re, shutil, statistics, subprocess, sys, tempfile, time
from ctypes import wintypes
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[2]
K = ctypes.WinDLL("kernel32", use_last_error=True)
K.OpenProcess.restype = wintypes.HANDLE
K.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
K.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
K.GetExitCodeProcess.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
K.QueryFullProcessImageNameW.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD)]
K.K32EnumProcesses.argtypes = [ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD)]
K.TerminateProcess.argtypes = [wintypes.HANDLE, wintypes.UINT]
K.CloseHandle.argtypes = [wintypes.HANDLE]
K.SetPriorityClass.argtypes = [wintypes.HANDLE, wintypes.DWORD]
HIGH = 0x80  # (both processes: a build going on beside them at normal priority must not decide the numbers)


# What happens in a case, (s, what: see at= in tests/harness/test_game.cpp); --at adds to it. (E089)
EVENTS = {
    "second": [(8, "stall=1000")],  # (the other window presents on)
    "switches": [(8, "AutoLatency=5"), (12, "AutoLatency=6"), (20, "FrameCap=1"), (25, "FrameCap=0"), (29, "HandsByMotion=1"),
                 (33, "HandsByMotion=0"), (42, "CarryMovingThings=1"), (48, "CarryMovingThings=0"),
                 (51, "ShowOriginal=1"), (53, "ShowOriginal=0"), (57, "Enabled=0"), (60, "Enabled=1")]
                + [(64 + i * 0.13, f"Enabled={i % 2}") for i in range(16)],
    "window": [(8, "minimize"), (11, "restore"), (15, "stall=1000"), (20, "stall=3000")]
              + [(27 + i * 0.12, "size=" + v) for i, v in enumerate(("1600x900", "1280x720", "1700x1000", "801x603", "1600x900", "1920x1080"))]
              + [(33, "minimize"), (33.3, "restore"), (33.6, "minimize"), (33.9, "restore"), (37, "loading=1"), (40, "loading=0")],
    # (the same few things over and over: what each leaves behind adds up)
    "cycles": [(5 + i * 3 + dt, what) for i in range(18) for dt, what in ((0, "HandsByMotion=1"), (0.6, "HandsByMotion=0"), (0.7, "Enabled=0"), (1, "Enabled=1"), (1.4, "size=1280x720"),
               (1.7, "size=1920x1080"), (2.2, "minimize"), (2.4, "restore"), (2.7, f"AutoLatency={(5, 6)[i % 2]}"))],
}
EVENTS = {case: [(t + 5, what) for t, what in events] for case, events in EVENTS.items()}  # (the first warp comes some 6 s in)
HIDES = {"minimize": "restore", "Enabled=0": "Enabled=1", "ShowOriginal=1": "ShowOriginal=0", "loading=1": "loading=0"}  # (the warped picture away, and back)
# (what is switched on in the menu; everything else is left to LARR: a setting that hides what automatic does must not get in here)
PLAYED = {"Adapter": "off", "MouseLead": "1", "CameraUpdate": "2", "CarryMovingThings": "1", "LightCheck": "2"}  # (LightCheck: LARR's look at its own picture every 2 s, not every 5 min - E149)
OVERLAY = Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)")) / "Steam/gameoverlayrenderer64.dll"
LENGTH = {"played": 30, "modded": 30, "generic": 45, "switches": 80, "window": 52, "cycles": 68}  # (others 15 s: 6 to the first warp, 3 to settle, 5 judged - E107)


class Watch:
    """Each process's memory, handles, threads, windows' objects and video memory, twice a second."""
    def __init__(self):
        self.rows, self.pdh, self.query, self.counter = [], ctypes.WinDLL("pdh"), wintypes.HANDLE(), wintypes.HANDLE()
        self.pdh.PdhOpenQueryW(None, None, ctypes.byref(self.query))
        self.pdh.PdhAddEnglishCounterW(self.query, "\\GPU Process Memory(*)\\Dedicated Usage", None, ctypes.byref(self.counter))
    def video(self):
        class Item(ctypes.Structure): _fields_ = [("name", wintypes.LPWSTR), ("status", wintypes.DWORD), ("value", ctypes.c_double)]
        size, count, out = wintypes.DWORD(), wintypes.DWORD(), {}
        self.pdh.PdhCollectQueryData(self.query)
        self.pdh.PdhGetFormattedCounterArrayW(self.counter, 0x200, ctypes.byref(size), ctypes.byref(count), None)
        room = ctypes.create_string_buffer(size.value + 4096); size.value += 4096
        if self.pdh.PdhGetFormattedCounterArrayW(self.counter, 0x200, ctypes.byref(size), ctypes.byref(count), room): return out
        for i in (Item * count.value).from_buffer(room):
            if m := re.match(r"pid_(\d+)_", i.name): out[int(m[1])] = out.get(int(m[1]), 0) + i.value / 2**20
        return out
    def look(self, t, who):  # (who: name -> (pid, handle))
        class Entry(ctypes.Structure): _fields_ = [("size", wintypes.DWORD), ("a", wintypes.DWORD), ("pid", wintypes.DWORD), ("b", ctypes.c_size_t), ("c", wintypes.DWORD), ("threads", wintypes.DWORD), ("d", wintypes.DWORD), ("e", wintypes.LONG), ("f", wintypes.DWORD), ("name", ctypes.c_wchar * 260)]
        class Memory(ctypes.Structure): _fields_ = [("size", wintypes.DWORD), ("faults", wintypes.DWORD)] + [(n, ctypes.c_size_t) for n in ("peak", "working", "a", "b", "c", "d", "page", "e", "private")]
        K.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
        snap, e, threads = K.CreateToolhelp32Snapshot(2, 0), Entry(), {}
        e.size, ok = ctypes.sizeof(e), True
        while ok and (K.Process32NextW if threads else K.Process32FirstW)(wintypes.HANDLE(snap), ctypes.byref(e)): threads[e.pid] = e.threads
        K.CloseHandle(snap)
        video = self.video()
        for name, (pid, h) in who.items():
            m, n = Memory(), wintypes.DWORD()
            m.size = ctypes.sizeof(m)
            if not K.K32GetProcessMemoryInfo(wintypes.HANDLE(h), ctypes.byref(m), m.size): continue
            K.GetProcessHandleCount(wintypes.HANDLE(h), ctypes.byref(n))
            objects = sum(ctypes.windll.user32.GetGuiResources(wintypes.HANDLE(h), k) for k in (0, 1))
            self.rows.append(dict(t=round(t, 2), who=name, private_mb=round(m.private / 2**20, 2), working_mb=round(m.working / 2**20, 2), video_mb=round(video.get(pid, 0), 2), handles=n.value, threads=threads.get(pid, 0), objects=objects))


def hooks_left():
    """Whether Windows still lets a DLL watch another program's messages. It keeps one small table of such DLLs for the whole session; once that is
    full, DirectInput gets no place either, and games that read keyboard and mouse through it get neither until the PC is restarted (E141:
    test runs from ever new folders had filled it). Asked with DirectInput's own DLL, the one that matters: only mapped, none of it runs."""
    U, k = ctypes.WinDLL("user32"), ctypes.WinDLL("kernel32")
    k.LoadLibraryExW.restype = wintypes.HMODULE; k.LoadLibraryExW.argtypes = [wintypes.LPCWSTR, wintypes.HANDLE, wintypes.DWORD]; k.FreeLibrary.argtypes = [wintypes.HMODULE]
    U.SetWindowsHookExW.restype = wintypes.HHOOK; U.SetWindowsHookExW.argtypes = [ctypes.c_int, ctypes.c_void_p, wintypes.HMODULE, wintypes.DWORD]; U.UnhookWindowsHookEx.argtypes = [wintypes.HHOOK]
    dll = k.LoadLibraryExW(os.path.join(os.environ["SystemRoot"], "System32", "dinput8.dll"), None, 1)
    if not dll: return True  # (cannot be asked)
    hook = U.SetWindowsHookExW(3, dll + 0x1000, dll, k.GetCurrentThreadId())
    if hook: U.UnhookWindowsHookEx(hook)
    k.FreeLibrary(dll)
    return bool(hook)


def stay_awake():
    """The display awake to the end of this process, and woken where Windows has switched it off (nobody at the PC for a while): asleep, Windows composes
    some 7 pictures a second, and every run fails whatever the build (E149). The nudge is the mouse, one pixel and back, only where nobody has touched
    the PC for a minute. No setting is changed."""
    class Last(ctypes.Structure): _fields_ = [("size", wintypes.UINT), ("time", wintypes.DWORD)]
    K.SetThreadExecutionState.argtypes = [wintypes.DWORD]
    K.SetThreadExecutionState(0x80000003)  # (continuous, system and display required)
    last, u = Last(ctypes.sizeof(Last)), ctypes.WinDLL("user32")
    if u.GetLastInputInfo(ctypes.byref(last)) and (K.GetTickCount() - last.time) % 2**32 < 60000: return
    for dx in (1, -1): u.mouse_event(1, dx, 0, 0, 0); time.sleep(0.2)
    time.sleep(3)  # (Windows and the driver settle)


HOOKS_FULL = "WINDOWS' TABLE OF MESSAGE HOOKS IS FULL: games that use DirectInput (Anomaly, GAMMA) get no keyboard or mouse. Restart the PC before anyone plays."


def processes_of(exe):
    """Handles of the running processes of this very file."""
    ids, got, found = (wintypes.DWORD * 8192)(), wintypes.DWORD(), {}
    K.K32EnumProcesses(ids, ctypes.sizeof(ids), ctypes.byref(got))
    for pid in ids[:got.value // 4]:
        h = K.OpenProcess(0x101651, False, pid) or K.OpenProcess(0x101000, False, pid)  # (query, read, copy handles, set information, terminate, synchronize)
        if not h: continue
        name, n = ctypes.create_unicode_buffer(1024), wintypes.DWORD(1024)
        if K.QueryFullProcessImageNameW(h, 0, name, ctypes.byref(n)) and os.path.normcase(name.value) == os.path.normcase(str(exe)): found[pid] = h
        else: K.CloseHandle(h)
    return found


def rows(path):
    if not path.exists(): return []
    with open(path, newline="", errors="replace") as f:
        out = []
        for r in csv.DictReader(f):
            try: out.append({k: float(v) if "." in v or "e" in v else int(v) for k, v in r.items() if k and v is not None and re.fullmatch(r"-?[\d.]+(e[+-]?\d+)?", v)})
            except ValueError: pass
        return out


def events_of(args, case): return sorted(EVENTS.get(case, []) + [(float(t), what) for t, _, what in (a.partition(":") for a in args.at)], key=lambda e: e[0])


def everything(args, case): return args.played or case == "played"


def run(args, case, folder):
    build = Path(args.build).resolve()
    (folder / "LARR").mkdir(parents=True)
    copies = [(SOURCE / "build/test_game/Release/LARRTestGame.exe", "LARRTestGame.exe"), (args.reshade, "dxgi.dll"),
              (SOURCE / "build/exit_harness/Release/sl.interposer.dll", "sl.interposer.dll"), (build / "LARR.addon64", "LARR.addon64"),
              (build / "LARR/LARRPresenter.exe", "LARR/LARRPresenter.exe"), (args.latewarp, "LARR/nvngx_latewarp.dll")]
    for source, name in copies:
        if not Path(source).exists():
            print(f"cannot run: {source} is missing"); return None
        shutil.copyfile(source, folder / name)
    shaders = next((p for p in (build / "reshade-shaders/Shaders/LARR.addonfx", build.parent.parent / "shaders/LARR.addonfx") if p.exists()), None)
    (folder / "reshade-shaders/Shaders").mkdir(parents=True)
    if shaders: shutil.copyfile(shaders, folder / "reshade-shaders/Shaders/LARR.addonfx")
    include = Path(args.reshade).parent / "reshade-shaders/Shaders/ReShade.fxh"
    if case == "generic" and include.exists(): shutil.copyfile(include, folder / "reshade-shaders/Shaders/ReShade.fxh")  # (else no effect at all: ReShade draws nothing)
    # (FrameCap, "prevent GPU queueing", off unless asked for: it tries again now and then, which moves the game's own delay by a frame in
    # mid-run, which no one delay fits)
    addon = (folder / "LARR.addon64").read_bytes()  # (settings count only under the mark of the build that saved them: see addon_build)
    version = re.search(rb"\0(\d+\.\d+\.\d+)\0", addon)[1].decode()
    stamp = int.from_bytes(addon[(pe := int.from_bytes(addon[60:64], "little")) + 8:pe + 12], "little")
    settings = [f"SettingsVersion={version}+{stamp:08x}"] + ([] if any(s.startswith("FrameCap=") for s in args.set) else ["FrameCap=0"]) + ([] if case != "modded" else ["ReShadeOnOutput=0"] + ([] if any(s.startswith("Adapter=") for s in args.set) else ["Adapter=xray"])) + args.set
    if everything(args, case): settings += [f"{k}={v}" for k, v in PLAYED.items() if not any(s.startswith(k + "=") for s in args.set)]
    if case == "modded":  # (an effect that changes nothing, on: ReShade then draws, and when is what matters)
        (folder / "reshade-shaders/Shaders/TestEffect.fx").write_text("texture B : COLOR; sampler S { Texture = B; };\nvoid V(uint id : SV_VertexID, out float4 p : SV_Position, out float2 uv : TEXCOORD) "
            "{ uv = float2(id == 2 ? 2 : 0, id == 1 ? 2 : 0); p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
            "float4 P(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target { return tex2D(S, uv); }\ntechnique TestEffect { pass { VertexShader = V; PixelShader = P; } }\n")
        (folder / "ReShadePreset.ini").write_text("Techniques=TestEffect@TestEffect.fx\nTechniqueSorting=TestEffect@TestEffect.fx\n")
    (folder / "ReShade.ini").write_text("[GENERAL]\nPresetPath=.\\ReShadePreset.ini\nEffectSearchPaths=.\\reshade-shaders\\Shaders\\**\nTextureSearchPaths=\n[OVERLAY]\nTutorialProgress=4\n"
                                        "[LARR]\nTestBench=1\nDiagnosticsOn=1\nRecordDiagnostics=1\n" + "".join(s + "\n" for s in settings))
    command = [str(folder / "LARRTestGame.exe"), str(args.seconds), f"case={case}"] + ([f"load={args.load}"] if args.load else []) + [f"api={args.api}"] + ([f"x={args.at_xy[0]}", f"y={args.at_xy[1]}"] if args.at_xy else []) + args.game + ([a for a in ("mouse=raw", f"overlay={OVERLAY}") if not any(g.split("=")[0] == a.split("=")[0] for g in args.game)] if everything(args, case) else []) + [f"at={t:.3f}:{what}" for t, what in events_of(args, case)]
    presenter, seen = folder / "LARR/LARRPresenter.exe", {}
    began, watch, seconds = time.time(), Watch(), args.seconds or LENGTH.get(case, 15)
    command[1] = str(seconds)
    with open(folder / "game.log", "w") as log:
        game = subprocess.Popen(command, cwd=folder, stdout=log, stderr=log, stdin=subprocess.DEVNULL, env={**os.environ, "FW_GAME_COST": "1"}, creationflags=HIGH)
        while game.poll() is None and time.time() - began < seconds + 25:
            for pid, h in processes_of(presenter).items():
                if pid in seen: K.CloseHandle(h)
                else: seen[pid] = h; K.SetPriorityClass(h, HIGH)
            watch.look(time.time() - began, {"game": (game.pid, int(game._handle)), **({"presenter": list(seen.items())[-1]} if seen else {})})
            time.sleep(0.5)
    hung = game.poll() is None
    with open(folder / "watch.csv", "w", newline="") as f:
        w = csv.DictWriter(f, list(watch.rows[0]) if watch.rows else ["t"]); w.writeheader(); w.writerows(watch.rows)
    if hung: game.kill()
    ended, left, codes = time.time(), 0, []
    for pid, h in seen.items():
        if K.WaitForSingleObject(h, int(max(0, 3 - (time.time() - ended)) * 1000)):  # (still there: where its threads are, for a debugger)
            import msvcrt
            with open(folder / "presenter_hang.dmp", "wb") as f:
                ctypes.WinDLL("dbghelp").MiniDumpWriteDump(wintypes.HANDLE(h), wintypes.DWORD(pid), wintypes.HANDLE(msvcrt.get_osfhandle(f.fileno())), 0, None, None, None)
        K.WaitForSingleObject(h, int(max(0, 8 - (time.time() - ended)) * 1000))
        code = wintypes.DWORD()
        K.GetExitCodeProcess(h, ctypes.byref(code))
        if code.value == 259: left += 1; K.TerminateProcess(h, 1)
        else: codes.append(code.value)
        K.CloseHandle(h)
    return {"game_code": None if hung else game.returncode, "presenters": len(seen), "presenter_codes": codes, "presenters_left": left,
            "presenter_exit_s": round(time.time() - ended, 1)}


def grown(folder, first, last):
    """What each process holds, in two stretches of the run (medians), as text and numbers."""
    with open(folder / "watch.csv", newline="") as f: seen = list(csv.DictReader(f))
    out = {}
    for who in ("game", "presenter"):
        for k in ("private_mb", "video_mb", "handles", "threads", "objects"):
            of = lambda span: [float(r[k]) for r in seen if r["who"] == who and span[0] <= float(r["t"]) <= span[1]]
            if of(first) and of(last): out[f"{who}_{k}"] = (statistics.median(of(first)), statistics.median(of(last)))
    return out


def judge(folder, case, seconds, res):
    logs, checks, notes = folder / "LARR/logs", [], []
    def check(name, ok, text): checks.append((name, None if ok is None else bool(ok), text))  # (None: not judged)
    said = (folder / "game.log").read_text(errors="replace")
    m = re.search(r"qpc (\d+) from (\d+)", said)
    freq, start = (int(m[1]), int(m[2])) if m else (10**7, 0)
    log = "".join(p.read_text(errors="replace") for p in sorted(logs.glob("presenter*.log"), key=lambda p: p.stat().st_mtime)) if logs.exists() else ""
    res["load"] = int((re.search(r"load (\d+)", said) or [0, 0])[1])
    res["said"] = [l for l in said.splitlines() if not l.startswith(("qpc", "overlay", "event"))]
    game, refresh, script = rows(folder / "game.csv"), rows(folder / "refresh.csv"), rows(folder / "script.csv")
    outputs, sources, pictures = rows(logs / "outputs.csv"), rows(logs / "sources.csv"), rows(folder / "picture.csv")
    check("game ran and left", res["game_code"] == 0, f"exit code {res['game_code']}, {len(game)} frames")
    check("presenter started and left", res["presenters"] >= 1 and not res["presenters_left"] and not any(res["presenter_codes"]),
          f"{res['presenters']} started, codes {res['presenter_codes']}, {res['presenters_left']} still there after 8 s (gone after {res['presenter_exit_s']} s)")
    crash = logs / "crash.txt"
    check("no fault recorded", not crash.exists() or "fault" not in crash.read_text(errors="replace"), "crash.txt " + ("there" if crash.exists() else "not there"))
    good = [r for r in refresh if r["flags"] & 1 and not r["flags"] & 4]
    check("warps with Latewarp", len(good) > 100, f"{len(good)} of {len(refresh)} refreshes warped and shown" + (f", the first {(good[0]['present_call'] - start) / freq:.1f} s in" if good else ""))
    if not good: return checks, notes + log.splitlines()[-15:]
    # --- never an old picture: what the overlay shows, against the frames the game has presented by then (E089)
    presented = [r["qpc_present"] for r in game]
    def apart(r, q): return game[max(0, bisect.bisect_right(presented, q) - 1)]["frame"] - r["source_frame"]
    # (generic: nothing hands the game's own frame numbers over, the add-on counts by itself from another start - against the newest it ever was)
    start_apart = min((apart(r, r["present_call"]) for r in good), default=0) if case == "generic" else 0
    def behind(r, q): return apart(r, q) - start_apart
    calls, old = [r["present_call"] for r in refresh], []
    for m in re.finditer(r"^overlay 1 ([\d.]+)", said, re.M):  # (as it comes back it still holds what was presented last)
        q = start + float(m[1]) * freq
        i = bisect.bisect_right(calls, q) - 1
        if i >= 0 and behind(refresh[i], q) > 4: old.append(f"{m[1]} s: {(q - refresh[i]['source_present']) / freq * 1000:.0f} ms old as the overlay comes back")
    stale = [r for r in refresh if not r["flags"] & 4 and r["source_frame"] and behind(r, r["present_call"]) > 4]
    # (known: a window that opens during play is followed until the game has presented 30 times more)
    if case == "splash": stale = [r for r in stale if not 0 <= (r["present_call"] - start) / freq - seconds / 3 < 0.7]
    # (known: building its weapon, fill and mark passes the first time holds the presenter some 0.2 s, once, as it starts)
    if case == "modded" and stale:
        early = [r for r in stale if r["present_call"] - good[0]["present_call"] < 1.5 * freq]
        stale = [r for r in stale if r not in early]
        notes.append(f"starting up: {len(early)} refreshes with an old picture in the first 1.5 s, up to {max((r['present_call'] - r['source_present'] for r in early), default=0) / freq * 1000:.0f} ms - known, not judged")
    if stale: old.append(f"{len(stale)} refreshes, up to {max(r['present_call'] - r['source_present'] for r in stale) / freq * 1000:.0f} ms old, the first at {(stale[0]['present_call'] - start) / freq:.2f} s")
    res["old_pictures"] = len(old)
    check("never an old picture", not old, "; ".join(old[:4]) or "none")
    # (from 5 s on, as long after each change, to the end)
    cuts = {"resize": [seconds / 3, seconds * 2 / 3], "reload": [seconds / 2], "splash": [seconds / 3]}.get(case, [])
    said_events = [(float(m[1]), m[2].strip()) for m in re.finditer(r"^event ([\d.]+) (.+)$", said, re.M)]
    # (an event: from it to when it can be back; a stall is over after its time, what hides the picture with the event after)
    cuts = [(c, c + 5) for c in cuts]
    away, hidden = set(), []  # (hidden: whether the picture is away after each event)
    for _, what in said_events:
        away = {h for h in away | ({what} & HIDES.keys()) if HIDES[h] != what}
        hidden.append(bool(away))
    for (t, what), after, hides in zip(said_events, said_events[1:] + [(seconds, "")], hidden):
        cuts.append((t, after[0] if hides else t + 1.5 + (int(what[6:]) / 1000 if what.startswith("stall=") else 0)))
    first = (good[0]["present_call"] - start) / freq
    def steady(q):
        t = (q - start) / freq
        return t > max(5, first + 3) and t < seconds - 0.3 and not any(a - 0.2 < t < b for a, b in cuts)
    window = [r for r in refresh if steady(r["present_call"])]
    shown = [r for r in window if not r["flags"] & 4]
    span = sum(b["present_call"] - a["present_call"] for a, b in zip(window, window[1:]) if b["present_call"] - a["present_call"] < freq) / freq
    if not window or span < 1: check("a steady stretch", False, "none"); return checks, notes
    warped = [r for r in shown if r["flags"] & 1]
    check("keeps warping", len(warped) > 0.98 * len(window), f"{len(warped)} of {len(window)} refreshes, {len(window) - len(shown)} not shown, {sum(1 for r in window if r['flags'] & 2)} with nothing new")
    # (too few pictures to say anything of the rest: a display asleep, say)
    if len(warped) < 20 * span: check("enough pictures to judge", False, f"{len(warped) / span:.0f} a second: is the display asleep?"); return checks, notes + log.splitlines()[-15:]
    # (the script's thread asks to wake every millisecond: where it could not, the CPU was taken by something else)
    late = [b["qpc"] - a["qpc"] for a, b in zip(script, script[1:]) if steady(a["qpc"])]
    res["cpu_stalls"] = sum(1 for d in late if d > 0.015 * freq)
    res["cpu_stall_max_ms"] = round(max(late) * 1000 / freq, 1)
    if res["cpu_stalls"] > 0.5 * span: notes.append(f"THE COMPUTER WAS BUSY: {res['cpu_stalls']} stalls over 15 ms, the longest {res['cpu_stall_max_ms']} ms - the timing numbers say nothing"); res["busy"] = True
    # --- refreshes: Windows' own statistics, else the gaps between presents
    hz = window[-1]["hz_x1000"] / 1000 or max([float(x) for x in re.findall(r"display refresh rate: ([\d.]+) Hz", log)] or [60])
    res["display_hz"], res["presents_per_s"] = hz, round(len(window) / span, 1)
    stats = [(r["present_count"], r["present_refresh"]) for r in outputs if steady(r["qpc"]) and r.get("stats_hr") == 0 and r.get("present_refresh")]  # (0: none came)
    stats = [p for i, p in enumerate(stats) if not i or p != stats[i - 1]]
    if len(stats) > len(window) / 4:
        steps = [(b[1] - a[1], b[0] - a[0]) for a, b in zip(stats, stats[1:]) if 0 < b[1] - a[1] < 200 and b[0] >= a[0]]
        total, missed = sum(s[0] for s in steps), sum(max(0, s[0] - s[1]) for s in steps)
        queued = sum(max(0, s[1] - s[0]) for s in steps)
        res["missed_pct"] = round(100 * missed / max(1, total), 2)
        check("refreshes missed", None if res["display"] == "virtual" else missed < 0.03 * total, ("not judged on a virtual display: Windows counts by the monitor's clock - " if res["display"] == "virtual" else "") + f"{missed} of {total} showed the picture before again ({res['missed_pct']} %), {queued} presents never on screen (Windows' statistics)")
    else:
        gaps = [(b["present_call"] - a["present_call"]) / freq * hz for a, b in zip(window, window[1:])]
        gaps = [g for g in gaps if g < 200]
        missed = sum(round(g) - 1 for g in gaps if g > 1.6)
        res["missed_pct"] = round(100 * missed / max(1, len(gaps)), 2)
        notes.append("Windows gave no statistics of what was shown (the display asleep, or on another adapter): judged by the gaps between presents")
        # (then its last present sometimes stays in Windows' queue and the presenter ends itself after 5 s: 21 of 73 killed runs, and older builds; none of
        # 109 logs of real play has it. Told, not judged - with the display awake it fails)
        if "the render thread did not end within 5 s" in log and res["presenter_codes"] == [3]:
            i = next(i for i, c in enumerate(checks) if c[0] == "presenter started and left")
            checks[i] = (checks[i][0], None, checks[i][2] + " - it gave up waiting for its last present; not judged with the display asleep")
        check("refreshes missed", missed < 0.03 * len(gaps), f"about {missed} of {len(gaps)} ({res['missed_pct']} %), by the gaps between presents")
    twice = sum(1 for a, b in zip(window, window[1:]) if a["target_vblank"] and abs(b["target_vblank"] - a["target_vblank"]) < 0.5 * freq / max(hz, 1))
    res["aimed_twice_pct"] = round(100 * twice / len(window), 2)
    check("refreshes aimed at twice", twice < 0.02 * len(window), f"{twice} ({res['aimed_twice_pct']} %)")
    # --- the game's frames
    made = {r["frame"] for r in game if steady(r["qpc_read"])}
    used, took = {r["source_frame"] for r in window}, {r["frame"] for r in sources}
    res["game_fps"] = round(len(made) / span, 1)
    if case != "generic":
        res["frames_lost_pct"], res["frames_unshown_pct"] = round(100 * len(made - took) / len(made), 2), round(100 * len(made - used) / len(made), 2)
        check("game frames taken in", len(made - took) < 0.02 * len(made), f"{len(made & took)} of {len(made)} made ({res['game_fps']} a second), {len(made & used)} used for a refresh")
    # --- the turn: the camera shown, against the script some constant time earlier
    times, turn = [r["qpc"] for r in script], script
    def at(q):
        i = min(max(bisect.bisect_left(times, q), 1), len(times) - 1)
        a, b = turn[i - 1], turn[i]
        k = min(max((q - a["qpc"]) / max(1, b["qpc"] - a["qpc"]), 0), 1)
        return a["yaw"] + (b["yaw"] - a["yaw"]) * k, a["pitch"] + (b["pitch"] - a["pitch"]) * k
    def error(points, lag):
        return [math.degrees(math.hypot(math.remainder(y - s[0], 2 * math.pi), p - s[1])) for q, y, p in points for s in [at(q - lag * freq / 1000)]]
    def fit(points):  # (each stretch by itself: a change of size or device changes the game's own delay)
        starts = [0] + [i for i in range(1, len(points)) if points[i][0] - points[i - 1][0] > freq] + [len(points)]
        lags, e = [], []
        for part in (points[a:b] for a, b in zip(starts, starts[1:]) if b - a > 50):
            rms = lambda lag: math.sqrt(statistics.fmean(x * x for x in error(part[::7], lag)))
            lag = min(range(-20, 121, 4), key=rms)
            lags.append(min((lag + d / 4 for d in range(-16, 17)), key=rms))
            e += error(part, lags[-1])
        e.sort()
        return max(lags), math.sqrt(statistics.fmean(x * x for x in e)), e[int(len(e) * 0.99)], e[-1]
    def points(prefix, only): return [(r["present_call"], math.atan2(r[prefix + "x"], r[prefix + "z"]), math.asin(max(-1, min(1, r[prefix + "y"])))) for r in only]
    if case != "generic":  # (an estimated camera lives in a space of its own)
        # (turned ahead with the hand the picture is some 20 ms younger from then on: judged from when it is)
        if res["played"] and (begins := re.search(r"^status ([\d.]+) .*lead=0 ", said, re.M)):
            warped = [r for r in warped if r["present_call"] > start + (float(begins[1]) + 1.5) * freq] or warped
        lag, rms, p99, most = fit(points("f", warped))
        glag, grms, _, _ = fit(points("s", warped))  # (the game's frames held; Balanced shows up to one of them later, evenly)
        res.update(turn_lag_ms=lag, turn_rms_deg=round(rms, 4), turn_p99_deg=round(p99, 4), turn_max_deg=round(most, 3), game_lag_ms=glag, game_rms_deg=round(grms, 4))
        check("shown turn follows the script", None if case == "modded" else rms < 0.45 * grms and lag < glag + 1000 / max(1, res["game_fps"]), f"{lag:.1f} ms behind, off by {rms:.3f} deg rms, {p99:.3f} p99, {most:.2f} at most; the game's frames alone {glag:.1f} ms, {grms:.3f} deg rms" + (" (judged in the plain case: over 30 s one slow GPU frame of another program decides it)" if case == "modded" else ""))
        d = [math.degrees(math.hypot(b[1] - a[1], b[2] - a[2])) for a, b in zip(points("f", warped), points("f", warped)[1:])]
        res["turn_step_max_deg"] = round(max(d), 3)
        # (--game zoom=..., E142: the shown turn by itself in the half second after each change of the field of view, and elsewhere. Told, not judged)
        changes = [b["qpc_read"] for a, b in zip(game, game[1:]) if a.get("zoomed", 0) in (0, 1) and b.get("zoomed", 0) != a.get("zoomed", 0)]
        if changes:
            inside = lambda q: (i := bisect.bisect_right(changes, q)) > 0 and q - changes[i - 1] < 0.5 * freq
            of = lambda only: (lambda e: {"refreshes": len(e), "median_deg": round(e[len(e) // 2], 4), "p95_deg": round(e[int(len(e) * 0.95)], 4), "p99_deg": round(e[int(len(e) * 0.99)], 4)} if e else None)(sorted(error(points("f", only), lag)))
            res["zoom"] = {"changes": len(changes), "after": of([r for r in warped if inside(r["present_call"])]), "elsewhere": of([r for r in warped if not inside(r["present_call"])])}
            if m := re.search(r"^\[([\d.]+)\] frame times: by the mouse read learned", log, re.M):  # (and the same from when the turn per count was learned: no zoom matters before)
                known = [r for r in warped if r["present_call"] > (float(m[1]) + 0.5) * freq]
                res["zoom"].update(learned_s=round(float(m[1]) - start / freq, 1), learned_after=of([r for r in known if inside(r["present_call"])]), learned_elsewhere=of([r for r in known if not inside(r["present_call"])]))
    # (E141: Windows refused LARR's hook on the game's mouse thread: nothing measured of the mouse lead counts then)
    if "the message hook was refused" in log: check("Windows let LARR watch the game's mouse", False, "the message hook was refused")
    # --- the pictures
    serials = {r["serial"]: r for r in warped}
    pics = [p for p in pictures if p["serial"] in serials]
    if pics and case != "generic":
        moved = [p for p in pics if p["room_still"] > 0.02]
        mean = lambda k, of: statistics.fmean(p[k] for p in of)
        if moved:
            res.update(picture_off=round(mean("room", moved), 4), picture_off_unwarped=round(mean("room_still", moved), 4))
            check("picture is the turned room", mean("room", moved) < 0.4 * mean("room_still", moved), f"off by {mean('room', moved):.4f} where the frame as it was is off by {mean('room_still', moved):.4f} ({len(moved)} of {len(pics)} pictures, in motion)")
        else: check("picture is the turned room", False, f"no picture in motion among {len(pics)}")
        res.update(hud_off=round(mean("hud", pics), 4), weapon_off=round(mean("weapon", pics), 4))
        check("HUD stands still", mean("hud", pics) < 0.02, f"off by {mean('hud', pics):.4f}; the weapon by {mean('weapon', pics):.4f}" )
        # (E147: from E082 on this was printed and "not judged" while automatic held nothing here, in every run, until Leon saw it in a game)
        if case in ("plain", "played"): check("weapon stands still", mean("weapon", pics) < 0.005, f"off by {mean('weapon', pics):.4f}")
        if case == "modded":
            check("weapon and held item stand still", mean("weapon", pics) < 0.02, f"off by {mean('weapon', pics):.4f}")
            marks = [p for p in pics if p["mark_still"] + p["mark"] > 0.05]
            check("mark on the wall turns with it", len(marks) > 5 and mean("mark", marks) < 0.5 * mean("mark_still", marks), f"off by {mean('mark', marks):.4f} where held still it is off by {mean('mark_still', marks):.4f} ({len(marks)} pictures)" if marks else "never seen in motion")
            laser = [p for p in pics if p["beam_seen"] > 50 and p["room_still"] > 0.02]
            # (the laser is told, not judged: LARR gives it no treatment of its own since 3.0.4, Leon's decision of 29 December 2026)
            check("inventory is not seen through", mean("panel", pics) < 0.005, f"off by {mean('panel', pics):.4f}")
            res.update(panel_off=round(mean("panel", pics), 4), mark_off=round(mean("mark", marks), 4) if marks else None, laser_off=round(mean("beam", laser), 4) if laser else None)
            carts = [p for p in pics if p["cart_seen"] > 300 and abs(p["cart"] - p["cart_later"]) > 0.01]
            if carts: res["cart"] = {"pictures": len(carts), "off_as_drawn": round(mean("cart", carts), 4), "off_a_frame_later": round(mean("cart_later", carts), 4)}  # (--game cart=1: held as drawn the first is near 0; moved on, the two come nearer to each other)
            overlay = (folder / "ReShade.log").read_text(errors="replace") if (folder / "ReShade.log").exists() else ""
            fell = re.findall(r"fallback(?: over)?: .+", log + overlay)
            check("nothing fell back in play", not fell, "; ".join(fell[:4]) or "none said")
            drawn = int((re.search(r"effects drawn by the game on (\d+) frames", said) or [0, 0])[1])
            check("ReShade drew before the HUD", drawn > 100 and re.search(r"compiled.*TestEffect", overlay), f"asked for by the game on {drawn} frames, its effect " + ("compiled" if re.search(r"compiled.*TestEffect", overlay) else "NOT compiled"))
        if case == "bars": res["bars_off"] = round(mean("bars", pics), 4); check("bars stay black", mean("bars", pics) < 0.003, f"off by {res['bars_off']}")
    elif case != "generic" and not list(folder.glob("shown_*.ppm")): check("picture is the turned room", False, "no picture handed over")
    # --- what is switched on is in use (E147): what the menu would say, from when all of it can be learned
    if res["played"]:
        check("the overlay is in the process", "overlay: in the process" in said, str(OVERLAY))
        told = [dict(p.split("=") for p in m[2].split()) | {"why": m[3]} for m in re.finditer(r"^status ([\d.]+) ([^|]+) \| (.+)$", said, re.M) if first + 8 < float(m[1]) < seconds - 0.5]
        for what, there in (("the HUD held as the game's own", lambda s: s["hud"] == "1"), ("the weapon found", lambda s: s["weapon"] == "3" or s["outline"] == "1"),
                            ("moving objects smoothed", lambda s: s["objects"] == "1"), ("turns predicted", lambda s: s["lead"] in ("0", "16")), ("LARR's own watch content", lambda s: s["fallen"] == "0")):
            lacks = [s["why"] for s in told if not there(s)]
            check("in use: " + what, len(told) > 5 and len(lacks) < 0.2 * len(told), f"in {len(told) - len(lacks)} of {len(told)} seconds" + (f"; else: {max(set(lacks), key=lacks.count)}" if lacks else ""))
        looks = len(re.findall(r"\] light check: look \d+, ", log))  # (E149: it looked, or its word above is worth nothing)
        check("in use: LARR looks at its own picture", looks >= 2, f"{looks} looks")
        # (from when the turn per count is learned, which it has 15 s for; a view that stands still, reason 12, has nothing to turn)
        begins = re.search(r"^status ([\d.]+) .*lead=0 ", said, re.M)
        since = float(begins[1]) if begins else seconds
        check("the mouse is learned soon", since - first < 15, f"{since - first:.0f} s after the first picture" if begins else "never")
        with open(logs / "outputs.csv", newline="", errors="replace") as f:  # (rows() keeps numbers only)
            led = [r.get("active") for r in csv.DictReader(f) if None not in r.values() and r["warped"] == "1" and r.get("reason") != "12" and (float(r["qpc"]) - start) / freq > since + 1]
        ahead = led.count("mouse")
        check("pictures turned ahead with the hand", len(led) > 300 and ahead > 0.95 * len(led), f"{ahead} of {len(led)} refreshes with the view turning, once learned")
        never = sorted(set(re.findall(r"fallback: (.+? - not once so far: .+)", log)))
        check("nothing asked for in vain", not never, "; ".join(never[:4]) or "nothing")
    # --- each event: how long until it warps again for good (20 refreshes in a row), and what the picture and turn are after that
    if said_events:
        slow, table = [], []
        for (t, what), (end, _), hides in zip([(first + 3, "start")] + said_events, said_events + [(seconds - 0.3, "")], [False] + hidden):
            if what.startswith("stall="): t += int(what[6:]) / 1000  # (over then)
            inside = [r for r in refresh if t <= (r["present_call"] - start) / freq < end]
            if hides or end - t < 1: continue
            ran = back = 0
            for i, r in enumerate(inside):
                ran = ran + 1 if r["flags"] & 5 == 1 else 0
                if ran == 20: back = (inside[i - 19]["present_call"] - start) / freq - t; break
            if ran < 20 or back > 0.5: slow.append(what)
            quiet = [r for r in warped if t <= (r["present_call"] - start) / freq < end]
            ps = [p["room"] / max(p["room_still"], 1e-6) for p in pictures if p["serial"] in {r["serial"] for r in quiet} and p["room_still"] > 0.02]
            row = {"at": round(t, 1), "after": what, "back_s": round(back, 2) if ran >= 20 else None, "picture_share": round(statistics.fmean(ps), 3) if ps else None}
            if len(quiet) > 60 and case != "generic":
                a, b = fit(points("f", quiet)), fit(points("s", quiet))
                row.update(lag_ms=a[0], rms_deg=round(a[1], 3), game_lag_ms=b[0])
            row["unseen"] = end - t > 3 and not any(p["serial"] in {r["serial"] for r in quiet} for p in pictures)  # (another window is followed, say)
            costs = [r["gpu_ms"] for r in outputs if t + 1.5 < (r["qpc"] - start) / freq < end and r["warped"] == 1]
            if costs: row["gpu_ms"] = round(statistics.median(costs), 3)
            table.append(row)
        res["events"] = table
        check("warps again after each event", not slow, f"{len(table)} judged, the slowest {max((r['back_s'] or 0 for r in table), default=0)} s" + (f"; not within 0.5 s: {', '.join(slow)}" if slow else ""))
        bad = [r["after"] for r in table if r["picture_share"] is not None and r["picture_share"] > 0.4]
        bad += [r["after"] + " (no picture of the game's size)" for r in table if r.pop("unseen")]
        check("picture right after each event", not bad, f"off by {max((r['picture_share'] or 0 for r in table), default=0):.2f} of what the frame as it was is off, at most" + (f"; {', '.join(bad)}" if bad else ""))
    # --- LARR's own picture by its own watch (E149). Told, not judged
    res["picture_watch"] = [[round(float(t) - start / freq, 1), what] for t, what in re.findall(r"^\[([\d.]+)\] picture watch: (.+)$", log, re.M)]
    notes += [f"picture watch at {t} s: {what}" for t, what in res["picture_watch"]]
    if pics and case == "generic":
        res.update(hud_off=round(statistics.fmean(p["hud"] for p in pics), 4), weapon_off=round(statistics.fmean(p["weapon"] for p in pics), 4))
        notes.append(f"not judged: the HUD off by {res['hud_off']}, the weapon by {res['weapon_off']} (above 0.02 other cases fail)")
    res["held"] = {k: [round(x, 1) for x in v] for k, v in grown(folder, (first + 5, first + 5 + max(3, seconds / 10)), (seconds - max(3, seconds / 10), seconds - 0.5)).items()}
    # --- the cost
    gpu = [r["gpu_ms"] for r in outputs if steady(r["qpc"]) and r["warped"] == 1]
    own = [r["gpu_ms"] for r in game if steady(r["qpc_read"])]
    if gpu: res.update(warp_gpu_ms=round(statistics.median(gpu), 3), warp_gpu_p99_ms=round(sorted(gpu)[int(len(gpu) * 0.99)], 3))
    if own: res["game_gpu_ms"] = round(statistics.median(own), 2)
    share = re.findall(r"presenter GPU: (\d+)% of the time \| game frames [\d.]+/s, ([\d.]+) ms each", log)
    if share: res["presenter_gpu_pct"], res["intake_gpu_ms"] = statistics.fmean(int(s[0]) for s in share[1:] or share), statistics.fmean(float(s[1]) for s in share[1:] or share)
    cost = {}
    try:
        with open(logs / "game_cost.csv", newline="") as f:
            for r in csv.DictReader(f):
                if not r["cat"].startswith("@") and r["present_thread"] == "1": cost[r["cat"]] = cost.get(r["cat"], 0) + float(r["excl_us"])
    except (OSError, ValueError, KeyError, TypeError, AttributeError): pass  # (a killed game leaves half a row)
    if cost: res["addon_cpu_ms"] = round(sum(v for k, v in cost.items() if "wait" not in k and "original" not in k) / 1000 / max(1, len(game)), 3); res["addon_wait_ms"] = round(sum(v for k, v in cost.items() if "wait" in k) / 1000 / max(1, len(game)), 3)
    notes += list(dict.fromkeys(re.sub(r"^\[[\d.]+\] ", "", l) for l in log.splitlines() if re.search(r"fail|refus|lost|error|mismatch|left out|unavailable", l, re.I)))[:12]
    return checks, notes


def main():
    root = Path(subprocess.run(["git", "rev-parse", "--path-format=absolute", "--git-common-dir"], cwd=SOURCE, capture_output=True, text=True).stdout.strip() or SOURCE).parent.parent
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--case", nargs="+", default=["plain"], choices=["plain", "played", "modded", "resize", "reload", "bars", "generic", "killed", "splash", *EVENTS])
    p.add_argument("--build", default=SOURCE / "build/Release"); p.add_argument("--api", nargs="+", default=["d3d12", "d3d11"], choices=["d3d12", "d3d11"]); p.add_argument("--seconds", type=int, default=0, help="15, or what the case needs"); p.add_argument("--load", type=int, default=0)
    p.add_argument("--reshade", default=root / "Games/Anomaly/bin/dxgi.dll"); p.add_argument("--latewarp", default=root / "Data/dependencies/latewarp/310.7/nvngx_latewarp.dll")
    p.add_argument("--game", action="append", default=[], help="passed to the game: look=1 saves pictures, lists=<n> how it submits its load")
    p.add_argument("--at", action="append", default=[], metavar="seconds:what", help="something to happen, as in EVENTS")
    p.add_argument("--set", action="append", default=[], metavar="Key=value", help="a [LARR] setting of ReShade.ini"); p.add_argument("--keep", help="keep the recordings in this new folder")
    p.add_argument("--played", action="store_true", help="the case as a player has it: every option on, an overlay in the process")
    p.add_argument("--display", default="virtual", choices=["virtual", "main"]); p.add_argument("--hz", type=int, default=120, help="the virtual display's rate: the nearest it has")
    args, args.at_xy = p.parse_args(), None
    stay_awake()
    if args.display == "main": return cases(args)
    sys.path.insert(0, str(SOURCE / "tools/testing"))
    import virtual_display
    stays = virtual_display.is_on() and not virtual_display.lingering()  # (switched on by hand: left on. Else it goes two minutes after the last run)
    fresh = not virtual_display.is_on()
    virtual_display.keep()
    at = virtual_display.on(args.hz)
    try:
        if isinstance(at, str): print("cannot run:", at); return 2
        args.at_xy = at[:2]
        print(f"on the virtual display: {at[2]}x{at[3]}, {at[4]} Hz")
        if fresh: time.sleep(2)  # (Windows and the driver settle)
        return cases(args)
    finally:
        if not stays: virtual_display.off_later()


def cases(args):
    worst, began, apis, had = 0, time.time(), args.api, hooks_left()
    if not had: print(HOOKS_FULL)
    for args.api, case in [(api, case) for case in args.case for api in apis if case != "modded" or api == "d3d11"]:
        scratch = Path(tempfile.mkdtemp(prefix="fw_test_game_"))
        folder = scratch / case
        try:
            res = run(args, case, folder)
            if res is None: return 2
            res["display"], res["played"] = args.display, everything(args, case)
            checks, notes = judge(folder, case, args.seconds or LENGTH.get(case, 15), res)
            left = hooks_left()  # (full before: told, not this build's doing)
            checks.append(("Windows still has room for message hooks", left if had else None, "yes" if left else HOOKS_FULL)); had = left
            failed = sum(c[1] is False for c in checks)
            print(f"\n{case}: {'too busy to judge' if res.get('busy') else 'FAIL' if failed else 'pass'}  ({args.api}, {args.build})")
            for name, ok, text in checks: print(f"  {'?   ' if ok is None else 'ok  ' if ok else 'FAIL'} {name}: {text}")
            print("  " + json.dumps({k: v for k, v in res.items() if k not in ("said", "events")}))
            for r in res.get("events", []): print("  - " + json.dumps(r))
            for n in res.get("said", []) + notes: print("  | " + n[:220])
            (folder / "result.json").write_text(json.dumps({"case": case, "api": args.api, "build": str(args.build), "checks": checks, "numbers": res, "notes": notes}, indent=1))
            if args.keep:
                Path(args.keep).mkdir(parents=True, exist_ok=True)
                shutil.copytree(folder, Path(args.keep) / f"{case}-{args.api}", ignore=shutil.ignore_patterns("*.exe", "*.dll", "*.addon64"))
            worst = max(worst, 2 if res.get("busy") else 1 if failed else 0)
        finally: shutil.rmtree(scratch, ignore_errors=True)
    print(f"\n{time.time() - began:.0f} s in all")
    return worst


if __name__ == "__main__": sys.exit(main())
