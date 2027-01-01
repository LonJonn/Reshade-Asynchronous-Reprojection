"""E049: jobs and scores for warp_bench.exe (tests/harness/warp_bench.cpp).

The captures' cameras hold no position or direction; those come from the sources.csv of the same session (by game frame number).
Everything is written to --out, never into the repository.

  python tools/testing/warp_bench.py reproduce --lab <FrameWarp folder> --out <folder>

  python tools/testing/warp_bench.py turn --lab ... --out ... --px 110 --variants "old:mask 0 0;new:mask 1 1"

turn: a made-up turn whose every refresh has a known right picture: capture 6 (no weapon out) as the scenery all round, capture 8's
rifle on it, the camera turning --px pixels a game frame, four refreshes a game frame. Scores what each variant puts into the strip
the turn uncovers beside the weapon: its error, and how much it changes from one refresh to the next.

reproduce: S.T.A.L.K.E.R. 2's capture 8 warped to the camera outputs.csv recorded for it, against the picture the presenter showed.
"""
import argparse, csv, os, struct, subprocess, time
from concurrent.futures import ProcessPoolExecutor
import numpy as np

W, H, DW, DH = 3440, 1440, 1720, 720
BUFFER = ''  # '2296 964': the captured depth's size where the game pads it (DW, DH: the frame's)
SESSION = 'Data/runs/E048-stalker2-engine/session2'
WHICH = {'prev2': 'prev2_', 'prev': 'prev_', 'current': ''}


def load(path):
    with open(path, 'rb') as f:
        w, h = struct.unpack('<II', f.read(8))
        return np.fromfile(f, np.float16).reshape(h, w, 4).astype(np.float32)


def save(path, a):
    with open(path, 'wb') as f:
        f.write(struct.pack('<II', a.shape[1], a.shape[0]))
        a.astype(np.float16).tofile(f)


class Session:
    def __init__(self, lab, session=SESSION, cameras=False):
        self.dir = f'{lab}/{session}'
        self.basis = {}
        if not cameras:
            return
        with open(self.dir + '/logs/sources.csv', errors='ignore') as f:
            r = csv.reader(f)
            at = {k: i for i, k in enumerate(next(r))}
            keys = [at[k] for k in 'px py pz rx ry rz ux uy uz fx fy fz'.split()]
            for x in r:
                if len(x) > max(keys):
                    self.basis[int(x[0])] = ' '.join(x[k] for k in keys)

    def cameras(self, n):
        return f'{self.dir}/captures/capture_{n}_cameras.txt'

    def number(self, n, which):
        for line in open(self.cameras(n)):
            if line.startswith(which + ' frame'):
                return int(line.split()[2])

    def frame(self, n, which):
        """the job's line for one of a capture's three game frames"""
        return f'frame {self.dir}/captures/capture_{n}_{WHICH[which]} {self.cameras(n)} {which} {self.basis[self.number(n, which)]}'

    def refreshes(self, number):
        """(yaw, pitch) of every refresh the presenter warped of this game frame"""
        with open(self.dir + '/logs/outputs.csv', errors='ignore') as f:
            return [(float(x['yaw']), float(x['pitch'])) for x in csv.DictReader(f) if x['source_frame'] == str(number)]


def run(lab, out, lines, exe=None):
    """One run of the bench, with the lab's GPU lock held (it is shared by every agent)."""
    os.makedirs(out, exist_ok=True)
    job = f'{out}/job.txt'
    with open(job, 'w') as f:
        f.write(f'size {W} {H} {DW} {DH} {BUFFER}\n' + '\n'.join(lines) + '\n')
    exe = exe or os.environ.get('FW_BENCH_EXE') or os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'build', 'Release', 'warp_bench.exe')
    lock = os.environ.get('FW_GPU_LOCK')
    while lock:
        try:
            os.mkdir(lock)
            break
        except FileExistsError:
            time.sleep(2)
    start = time.time()
    try:
        p = subprocess.run([exe, '--latewarp-dir', f'{lab}/Data/dependencies/latewarp/310.7', '--out', out, '--job', job], capture_output=True, text=True, timeout=240)
    finally:
        if lock:
            os.rmdir(lock)
    with open(f'{out}/bench.log', 'w') as f:
        f.write(p.stdout + p.stderr)
    if p.returncode or 'DONE' not in p.stdout:
        raise SystemExit(f'warp_bench failed ({p.returncode}):\n{p.stdout[-2000:]}{p.stderr[-2000:]}')
    return p.stdout + f'({time.time() - start:.0f} s with the GPU)\n'


def psnr(d):
    return -10 * np.log10(max(float((d ** 2).mean()), 1e-12))


def reproduce(a):
    s = Session(a.lab, cameras=True)
    yaw, pitch = s.refreshes(s.number(8, 'current'))[0]
    print(run(a.lab, a.out, ['mask 0 0', s.frame(8, 'prev2'), 'warp skip 0.01 0 discard', s.frame(8, 'prev'), 'warp skip 0.01 0 discard', s.frame(8, 'current'),
                             f'warp old {yaw} {pitch}', 'mask 1 1', s.frame(8, 'current'), f'warp new {yaw} {pitch}', 'dump ui 26']))
    shown = load(f'{s.dir}/captures/capture_8_output.f16')[..., :3]
    still = load(f'{s.dir}/captures/capture_8_frame.f16')[..., :3]
    print(f'capture 8, yaw {yaw:.5f} pitch {pitch:.5f} rad. Against the picture the presenter showed (values 0-1):')
    for name, p in (('the game frame, not warped', still), ('bench, mask before 227070a', load(a.out + '/old.f16')[..., :3]), ('bench, mask of 227070a', load(a.out + '/new.f16')[..., :3])):
        d = np.abs(p - shown).max(2)
        print(f'  {name:28s} mean {d.mean():.5f}  PSNR {psnr(p - shown):.1f} dB  over 0.02: {(d > .02).mean() * 100:.3f}%  identical: {(d == 0).mean() * 100:.1f}%')


# ---------------------------------------------------------------------------------------------------------------- the made-up turn
CROP = (900, 640, 1800, 800)  # x, y, w, h: where the rifle is
FX, FY = 1.0, H and W / H  # capture 6's projection (90 degrees across)
REFRESHES = 4


def grow(m, r):
    """a mask grown by r pixels (a square walked as an octagon: near enough to a disc)"""
    for i in range(int(r)):
        g = m.copy()
        g[1:] |= m[:-1]; g[:-1] |= m[1:]; g[:, 1:] |= m[:, :-1]; g[:, :-1] |= m[:, 1:]
        if i % 2:
            g[1:, 1:] |= m[:-1, :-1]; g[1:, :-1] |= m[:-1, 1:]; g[:-1, 1:] |= m[1:, :-1]; g[:-1, :-1] |= m[1:, 1:]
        m = g
    return m


def bilinear(a, x, y):
    x = np.clip(x, 0, a.shape[1] - 1.001); y = np.clip(y, 0, a.shape[0] - 1.001)
    i, j = x.astype(np.int32), y.astype(np.int32)
    u, v = (x - i).astype(np.float32), (y - j).astype(np.float32)
    if a.ndim == 3:
        u, v = u[..., None], v[..., None]
    return (a[j, i] * (1 - u) + a[j, i + 1] * u) * (1 - v) + (a[j + 1, i] * (1 - u) + a[j + 1, i + 1] * u) * v


def rays(w, h, box=None):
    x0, y0, cw, ch = box or (0, 0, w, h)
    x, y = np.meshgrid((np.arange(x0, x0 + cw) + .5) * 2 / w - 1, 1 - (np.arange(y0, y0 + ch) + .5) * 2 / h)
    return x / FX, y / FY


def vertical():
    return os.environ.get('FW_BENCH_AXIS') == 'pitch'


def scenery(a, yaw, box=None, nearest=False):
    """capture 6 seen turned by yaw (radians, to the right): a cylinder round the camera, mirrored at the picture's sides"""
    k = a.shape[1] / W
    b = tuple(int(v * k) for v in box) if box else None
    x, y = rays(a.shape[1], a.shape[0], b)
    fold = lambda v, edge: np.abs((v + edge) % (4 * edge) - 2 * edge) - edge
    if vertical():  # (yaw: upwards, the cylinder's axis across, mirrored above and below)
        up, across = fold(np.arctan(y) + yaw, np.arctan(1 / FY) * .995), x / np.sqrt(1 + y * y)
        sx, sy = across / np.cos(up), np.tan(up)
    else:
        side, height = fold(np.arctan(x) + yaw, np.pi / 4 * .995), y / np.sqrt(1 + x * x)
        sx, sy = np.tan(side), height / np.cos(side)
    px, py = (-sx * FX + 1) / 2 * a.shape[1] - .5, (1 - sy * FY) / 2 * a.shape[0] - .5
    if nearest:
        return a[np.clip(np.rint(py), 0, a.shape[0] - 1).astype(int), np.clip(np.rint(px), 0, a.shape[1] - 1).astype(int)]
    return bilinear(a, px, py)


def turned(yaw, box):
    """where the pixels of box, seen turned by yaw, are in the picture not turned"""
    x, y = rays(W, H, box)
    c, s = np.cos(yaw), np.sin(yaw)
    if vertical():
        z = c - y * s
        return (x / z * FX + 1) / 2 * W - .5, (1 - (y * c + s) / z * FY) / 2 * H - .5
    z = c - x * s
    return ((x * c + s) / z * FX + 1) / 2 * W - .5, (1 - y / z * FY) / 2 * H - .5


def lamp(box=(0, 0, W, H)):
    """a light that goes with the camera, 1 everywhere unless FW_BENCH_LIGHT is set: a flashlight left of the weapon, dark to its right, or (spot)
    a cone round the crosshair and a darker rim, redder outwards, as S.T.A.L.K.E.R. 2's captures of 31 December 2026 have it (E148)"""
    k = float(os.environ.get('FW_BENCH_LIGHT') or 0)
    x = (np.arange(box[0], box[0] + box[2], dtype=np.float32) + .5) / W
    if os.environ.get('FW_BENCH_LAMP') == 'spot':
        y = (np.arange(box[1], box[1] + box[3], dtype=np.float32) + .5) / H
        r2 = (2 * x[None, :] - 1) ** 2 + ((2 * y[:, None] - 1) * H / W) ** 2
        return np.exp(-np.sqrt(r2 + .004)[..., None] * np.array([.85, 1.05, 1.15], np.float32) * k)  # (as steep beside the crosshair as far out)
    return np.exp(-k / (1 + np.exp(-(x - .55) / .03)))[None, :, None]


def world(session):
    """the made-up turn's scenery: capture 6, or a picture without a weapon of one's own (FW_BENCH_SCENE, .npy)"""
    own = os.environ.get('FW_BENCH_SCENE')
    return np.load(own).astype(np.float32) if own else tone(load(f'{session.dir}/captures/capture_6_hudless.f16')[..., :3])


def tone(colour):
    """capture 6 is nearly black: under the spot it is lifted, or no light on it could be seen to be wrong"""
    return .25 + .5 * np.sqrt(np.clip(colour, 0, 1)) if os.environ.get('FW_BENCH_LAMP') == 'spot' else colour


class Rifle:
    """capture 8's rifle and hands: colour, a soft edge as DLSS leaves it, and depth"""
    def __init__(self, session):
        kept = os.environ.get('FW_BENCH_FRAMES', '')
        if kept and os.path.exists(kept + 'rifle.npz'):
            with np.load(kept + 'rifle.npz') as z:
                self.colour, self.alpha, self.near, self.depth = (z[k].astype(np.float32) if k != 'near' else z[k] for k in ('colour', 'alpha', 'near', 'depth'))
            return
        c = f'{session.dir}/captures/capture_8_'
        colour = load(c + 'hudless.f16')[..., :3]
        depth = load(c + 'depth.f16')[..., 0]
        near = depth > 1 / 20
        solid = np.repeat(np.repeat(near, 2, 0), 2, 1)
        core = ~grow(~solid, 4)
        have, colour = core.copy(), np.where(core[..., None], colour, 0)
        for _ in range(12):  # (the core's own colours carried outwards: the captured edge holds the captured scenery's)
            n, t = np.zeros(have.shape, np.float32), np.zeros_like(colour)
            for dy, dx in ((0, 1), (0, -1), (1, 0), (-1, 0), (1, 1), (-1, -1), (1, -1), (-1, 1)):
                m = np.roll(have, (dy, dx), (0, 1)); n += m; t += np.roll(colour, (dy, dx), (0, 1)) * m[..., None]
            new = ~have & (n > 0)
            colour[new] = (t[new] / n[new][:, None]); have |= new
        a = solid.astype(np.float32)
        k = np.array([.06, .12, .2, .24, .2, .12, .06], np.float32)  # (its spread: 25% one pixel out, 11% two - E048's profile of the captures)
        for ax in (0, 1):
            a = sum(w * np.roll(a, i - 3, ax) for i, w in enumerate(k))
        self.colour, self.alpha, self.near, self.depth = colour, a, near, depth
        if kept:
            np.savez(kept + 'rifle.npz', colour=colour.astype(np.float16), alpha=a, near=near, depth=depth)

    def on(self, picture, box=(0, 0, W, H)):
        x, y, w, h = box
        a = self.alpha[y:y + h, x:x + w, None]
        return picture * (1 - a) + self.colour[y:y + h, x:x + w] * a


_shared = {}


def _make_frame(job):
    path, yaw, step = job
    s = _shared
    if not s:
        ses = Session(job_lab())
        s['rifle'] = Rifle(ses)
        s['colour'] = world(ses)
        s['depth'] = load(f'{ses.dir}/captures/capture_6_depth.f16')[..., 0]
    r = s['rifle']
    full = np.ones((H, W, 4), np.float32); full[..., :3] = r.on(scenery(s['colour'], yaw) * lamp()); save(path + 'hudless.f16', full)
    d = np.zeros((DH, DW, 4), np.float32); d[..., 0] = np.where(r.near, r.depth, scenery(s['depth'], yaw, nearest=True)); save(path + 'depth.f16', d)
    x, y = rays(DW, DH)
    c, n = np.cos(step), np.sin(step)  # (this frame's rays in the frame before)
    z = c - (y if vertical() else x) * n
    px, py = (x / z, (y * c + n) / z) if vertical() else ((x * c + n) / z, y / z)
    m = np.zeros((DH, DW, 4), np.float32)
    m[..., 0] = np.where(r.near, 0, (px - x) * FX / 2 * DW)
    m[..., 1] = np.where(r.near, 0, -(py - y) * FY / 2 * DH)
    save(path + 'motion.f16', m)
    back = [1, 0, 0, 0, 0, c, 0, -n / FY, 0, 0, 1, 0, 0, n * FY, 0, c] if vertical() else [c, 0, 0, -n, 0, 1, 0, 0, 0, 0, 1, 0, n, 0, 0, c]
    with open(path + 'cameras.txt', 'w') as f:
        f.write(f'current frame 1 mv_scale {1 / DW} {1 / DH} 1\ncurrent view_to_clip {FX} 0 0 0 0 {FY} 0 0 0 0 0 1 0 0 1 0\n'
                'current clip_to_prev_clip ' + ' '.join(map(str, back)) + '\n')
    return path


def job_lab():
    return os.environ['FW_BENCH_LAB']


def _truth(yaw):
    """the crop of the right picture at this yaw (kept on disk: every variant is held against the same ones)"""
    s = _shared
    if 'rifle' not in s:
        s['rifle'] = Rifle(Session(job_lab()))
    path = f"{os.environ['FW_BENCH_FRAMES']}truth_{yaw:.6f}.npy"
    if os.path.exists(path):
        return np.load(path).astype(np.float32)
    if 'colour' not in s:
        s['colour'] = world(Session(job_lab()))
    t = s['rifle'].on(scenery(s['colour'], yaw, CROP) * lamp(CROP), CROP)
    np.save(path, t.astype(np.float16))
    return t


def _score(job):
    """one game frame of a variant: its refreshes and the first of the next, against the truth"""
    out, name, n, yaw, step, following, last = job
    if 'rifle' not in _shared:
        _shared['rifle'] = Rifle(Session(job_lab()))
    weapon = _shared['rifle'].alpha
    x0, y0, cw, ch = CROP
    here = weapon[y0:y0 + ch, x0:x0 + cw]
    clear = here < .004
    r, before = [], None
    for k in range(REFRESHES + (0 if last else 1)):
        frame, ahead = (n, step * (k + 1) / REFRESHES) if k < REFRESHES else (n + 1, following / REFRESHES)
        got = load(f'{out}/{name}_{frame}_{k % REFRESHES}.f16')[..., :3]
        right = _truth(yaw + ahead + (step if k == REFRESHES else 0))
        light = right.mean() + 1e-6
        wrong = (got - right) / light
        sx, sy = turned(ahead, CROP)
        strip = clear & (bilinear(weapon, sx, sy) > .004)
        beside = grow(strip, 24) & clear & ~strip
        e = np.abs(wrong).mean(2)
        row = dict(refresh=k, px=int(strip.sum()), strip=float(e[strip].mean()) if strip.any() else np.nan, beside=float(e[beside].mean()), rest=float(e[clear & ~strip & ~beside].mean()),
                   weapon=float(e[here > .5].mean()), ring=float(e[(here < .3) & grow(here > .3, 4)].mean()), change=np.nan)
        s = strip
        if s.any():
            row['light'] = float(np.log((got[s].mean() + 1e-4) / (right[s].mean() + 1e-4)))
        if before is not None:  # (the scenery held still: what a refresh changed in it. The first refresh of the next picture is one step on)
            wx, wy = turned((step if k < REFRESHES else following) / REFRESHES, CROP)
            was, there = bilinear(before[0], wx - x0, wy - y0), bilinear(before[1].astype(np.float32), wx - x0, wy - y0)
            inside = (wx > x0 + 1) & (wx < x0 + cw - 2) & (wy > y0 + 1) & (wy < y0 + ch - 2) & clear & (bilinear(weapon, wx, wy) < .004)
            both = (strip | (there > .5)) & inside
            row['change'] = float(np.abs(wrong - was).mean(2)[both].mean())
            row['reset'] = k == REFRESHES
        before = (wrong, strip)
        if k < REFRESHES or not last:
            r.append(row)
    return name, n, r


def turn(a):
    os.environ['FW_BENCH_LAB'] = a.lab
    step = np.arctan(a.px / (W / 2)) * (1 if a.px else 0)
    # (an uneven turn: how much of --px each game frame turns; the picture is turned ahead by what the next one will)
    share = [1.0] * (a.count + 2) if not a.uneven else [([.5, 1, 1, .8, .4, 0, -.4, -.9, -1, -.7, -.2, .3, .8, 1, 1, .6, .2, -.5, -1, -1])[i % 20] for i in range(a.count + 2)]
    if a.pitch:  # (up, so that the scenery beside the weapon leaves the picture below, and down again)
        share = [([.5, 1, 1, 1, 1, .6, 0, -.5, -1, -1, -1, -1, -.6, 0, .4, 1, 1, .6, 0, -1])[i % 20] for i in range(a.count + 2)]
    steps = [step * v for v in share]
    yaws = np.concatenate([[0], np.cumsum(steps[1:])])
    names = [v.split(':', 1) for v in a.variants.split(';')]
    os.environ['FW_BENCH_LIGHT'] = f'{a.light:g}'
    os.environ['FW_BENCH_LAMP'] = a.lamp
    os.environ['FW_BENCH_AXIS'] = 'pitch' if a.pitch else 'yaw'
    frames = f'{a.frames or a.out}/turn_{a.px:g}_' + ('pitch_' if a.pitch else '') + ('uneven_' if a.uneven else '') + (f'{a.lamp if a.lamp != "side" else "light"}{a.light:g}_' if a.light else '')
    basis = lambda yaw: f'0 0 0 {-np.sin(yaw):.9f} {-np.cos(yaw):.9f} 0 0 0 1 {np.cos(yaw):.9f} {-np.sin(yaw):.9f} 0'
    if a.pitch:
        basis = lambda up: f'0 0 0 0 -1 0 {-np.sin(up):.9f} 0 {np.cos(up):.9f} {np.cos(up):.9f} 0 {np.sin(up):.9f}'
    os.makedirs(os.path.dirname(frames), exist_ok=True); os.makedirs(a.out, exist_ok=True)
    os.environ['FW_BENCH_FRAMES'] = frames
    t0 = time.time()
    lap = lambda what: print(f'[{time.time() - t0:.0f} s] {what}')
    if not os.path.exists(frames + 'rifle.npz'):
        Rifle(Session(a.lab))
    with ProcessPoolExecutor(4) as pool:
        todo = [(f'{frames}{n}_', yaws[n], steps[n] if n else 0) for n in range(a.count) if not os.path.exists(f'{frames}{n}_cameras.txt')]
        list(pool.map(_make_frame, todo))
        lap('frames made')
        for name, setup in names:  # (one run each: what the renderer remembers starts empty)
            lines = [f'crop {CROP[0]} {CROP[1]} {CROP[2]} {CROP[3]}'] + setup.split(',')
            for n in range(a.count):
                lines.append(f'frame {frames}{n}_ {frames}{n}_cameras.txt current {basis(yaws[n])}')
                ahead = [steps[n + 1] * (k + 1) / REFRESHES for k in range(REFRESHES)]
                lines += [f'warp {name}_{n}_{k} ' + (f'0 {v}' if a.pitch else f'{-v} 0') for k, v in enumerate(ahead)]
            print(name, [x for x in run(a.lab, a.out, lines + ['cost all']).splitlines() if x.startswith(('GPU', '(', 'time'))])
        lap('warped')
        done = list(pool.map(_score, [(a.out, name, n, yaws[n], steps[n + 1], steps[n + 2] if n + 2 < len(steps) else 0, n == a.count - 1) for name, _ in names for n in range(a.count)]))
    lap('scored')
    print(f'{a.px:g} px a game frame. Error in the parts of the picture beside the weapon, as a share of the mean brightness:')
    for name, _ in names:
        groups = [(f'pictures {i}-{min(i + 2, a.count - 1)}', i, i + 3) for i in range(0, a.count, 3)]
        for label, first, end in groups:
            r = [x for m, n, rows in done if m == name and first <= n < end for x in rows]
            own = [x for x in r if x['refresh'] < REFRESHES]
            mean = lambda k, q=own: float(np.nanmean([x[k] for x in q])) if q else float('nan')
            print(f"  {name:14s} {label:13s} strip {mean('strip'):.3f} (by refresh {' '.join('%.3f' % mean('strip', [x for x in own if x['refresh'] == k]) for k in range(REFRESHES))})"
                  f"  change {np.nanmean([x['change'] for x in r if not x.get('reset')]):.3f}, at a new picture {np.nanmean([x['change'] for x in r if x.get('reset')] or [np.nan]):.3f}"
                  f"  beside it {mean('beside'):.3f}  rest {mean('rest'):.3f}  weapon {mean('weapon'):.3f}  ring {mean('ring'):.3f}  strip px {mean('px'):.0f}  light off {float(np.nanmean([abs(x.get('light', np.nan)) for x in own])):.3f}")


def real(a):
    """capture 8, three game frames of a real turn: the second one warped to the third one's camera, against the third one itself"""
    s = Session(a.lab, cameras=True)
    b = {k: np.array([float(v) for v in s.basis[s.number(8, k)].split()]) for k in WHICH}
    yaw = [float(np.arctan2(b[k][10], b[k][9])) for k in WHICH]
    pitch = [float(np.arcsin(b[k][11])) for k in WHICH]
    c = f'{s.dir}/captures/capture_8_'
    truth = load(c + 'hudless.f16')[..., :3]
    solid = {k: grow(np.repeat(np.repeat(load(f'{c}{WHICH[k]}depth.f16')[..., 0] > 1 / 20, 2, 0), 2, 1), 6) for k in ('prev', 'current')}
    move = b['current'][:3] - b['prev'][:3]
    side, ahead = float(move @ b['prev'][3:6]), float(move @ b['prev'][9:12])
    # the camera the presenter follows from frame to frame, against the pictures: the frame before looked up with it
    for line in open(s.cameras(8)):
        if line.startswith('current clip_to_prev_clip'):
            m = np.array([float(v) for v in line.split()[2:]]).reshape(4, 4)
    was = load(c + 'prev_hudless.f16')[..., :3]
    far = np.repeat(np.repeat(load(c + 'depth.f16')[..., 0], 2, 0), 2, 1)
    x, y = np.meshgrid((np.arange(W) + .5) / W * 2 - 1, 1 - (np.arange(H) + .5) / H * 2)
    q = np.stack([x, y, far, np.ones_like(x)], -1) @ m
    px, py = (q[..., 0] / q[..., 3] + 1) / 2 * W - .5, (1 - q[..., 1] / q[..., 3]) / 2 * H - .5
    ok = (px > 4) & (px < W - 5) & (py > 4) & (py < H - 5) & ~solid['current'] & (bilinear(solid['prev'].astype(np.float32), px, py) == 0)
    light = truth.mean()
    ok &= np.random.default_rng(1).random(ok.shape) < .04  # (enough of them)
    qx, qy, right = px[ok], py[ok], truth[ok]
    off = lambda dx, dy: float(np.abs(was[np.rint(qy + dy).astype(int), np.rint(qx + dx).astype(int)] - right).mean() / light)
    best = min((off(dx, dy), dx, dy) for dx in np.arange(-3, 3.1, .5) for dy in np.arange(-3, 3.1, .5))
    print(f'the frame before followed by the camera: error {off(0, 0):.3f}; best with a shift of {best[1]:g}, {best[2]:g} px: {best[0]:.3f}', flush=True)
    for name, setup in [v.split(':', 1) for v in a.variants.split(';')]:
        run(a.lab, a.out, setup.split(',') + [s.frame(8, 'prev2'), 'warp skip 0.01 0 discard', s.frame(8, 'prev')] +
            [f'warp {name}_{k} {(yaw[2] - yaw[1]) * k / 4} {(pitch[2] - pitch[1]) * k / 4} {side * k / 4} {ahead * k / 4}' for k in (1, 2, 3, 4)])
        got = load(f'{a.out}/{name}_4.f16')[..., :3]
        t = yaw[2] - yaw[1]
        sx, sy = turned(t, (0, 0, W, H))  # (its world is left-handed: a growing angle turns right)
        strip = ~solid['current'] & (bilinear(solid['prev'].astype(np.float32), sx, sy) > 0)
        e = np.abs(got - truth).mean(2) / light
        rest = ~solid['current'] & ~grow(strip, 24)
        print(f'  {name:10s} strip {e[strip].mean():.3f} ({int(strip.sum())} px)  rest {e[rest].mean():.3f}')


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('what', choices=['reproduce', 'turn', 'real'])
    p.add_argument('--lab', required=True)
    p.add_argument('--out', required=True)
    p.add_argument('--px', type=float, default=110)
    p.add_argument('--light', type=float, default=0, help='turn: how much darker (as a power of e) the light that goes with the camera is right of the weapon')
    p.add_argument('--lamp', choices=['side', 'spot'], default='side', help='turn: where that light is')
    p.add_argument('--uneven', action='store_true', help='turn: speeding up, stopping and swinging back, as a hand does')
    p.add_argument('--pitch', action='store_true', help='turn: up and down again')
    p.add_argument('--count', type=int, default=8, help='game frames')
    p.add_argument('--frames', help='folder for the made-up frames, kept between runs')
    p.add_argument('--variants', default='old:mask 0 0;new:mask 1 1')
    a = p.parse_args()
    globals()[a.what](a)
