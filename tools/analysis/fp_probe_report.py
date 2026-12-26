#!/usr/bin/env python3
"""Which of the game's own per-pixel data marks the first-person hands and weapon (E044).

  python tools/analysis/fp_probe_report.py <shot.fwp>=<look> ... [--out FOLDER]
  python tools/analysis/fp_probe_report.py --self-test

Reads the captures of the first-person probe (Ctrl+Shift+D with detailed diagnostics on: FrameWarp\\captures\\fp_probe_<n>.fwp).
look says what was on screen: "hands" (hands or a weapon in view), "none" (first person, nothing in view), "third" (third person).
--first-person-only: the game has no third person, so no such shot is asked for (S.T.A.L.K.E.R. 2).

For each shot with hands a reference is made from the frame itself, without the signals judged: the near pixels (closer than 1.2 m; the unit is
taken from the near plane: 0.5 or more is centimetres)
that, where the camera turned, did NOT move as the scenery does. Every stencil value and bit pattern, and every value of up to 8 bits
in each G-buffer channel, is then scored against it, and against the shots that must show nothing. A signal is named only if it holds in
EVERY shot. What cannot be decided is said, with what is missing. Needs numpy.
"""
import argparse, json, os, struct, sys
import numpy as np

NEAR = 1.2                            # metres
FORMATS = {  # DXGI: (dtype of a pixel's channels, channels) as raw bits
    2: ('<u4', 4), 9: ('<u2', 4), 10: ('<u2', 4), 11: ('<u2', 4), 12: ('<u2', 4), 16: ('<u4', 2), 33: ('<u2', 2), 34: ('<u2', 2), 35: ('<u2', 2), 36: ('<u2', 2),
    39: ('<u4', 1), 40: ('<u4', 1), 41: ('<u4', 1), 42: ('<u4', 1), 27: ('u1', 4), 28: ('u1', 4), 29: ('u1', 4), 30: ('u1', 4), 31: ('u1', 4),
    48: ('u1', 2), 49: ('u1', 2), 50: ('u1', 2), 53: ('<u2', 1), 54: ('<u2', 1), 56: ('<u2', 1), 57: ('<u2', 1), 60: ('u1', 1), 61: ('u1', 1), 62: ('u1', 1),
    87: ('u1', 4), 90: ('u1', 4), 91: ('u1', 4)}
PACKED = {23, 24, 25}                 # R10G10B10A2
NO_BITS = {26}                        # the add-on cannot read this one
BGRA = {87, 90, 91}


class Shot:
    def __init__(self, path, look):
        self.path, self.look = path, look
        self.name = os.path.basename(path)
        with open(path, 'rb') as f:
            data = f.read()
        if data[:8] != b'FWFP0001':
            raise SystemExit(f'{path}: not a first-person probe file')
        n = struct.unpack_from('<Q', data, 8)[0]
        self.j = json.loads(data[16:16 + n])
        self.base, self.data = 16 + n, memoryview(data)
        self.blobs = self.j['blobs']

    def raw(self, b):
        at = self.base + b['at']
        return np.frombuffer(self.data[at:at + b['row'] * b['rows']], np.uint8).reshape(b['rows'], b['row'])

    def find(self, start):
        return [b for b in self.blobs if b['what'].startswith(start)]

    def channels(self, b):
        """The pixels' channels as unsigned bits: (h, w, c), or None."""
        r, f = self.raw(b), b['format']
        if b['what'].startswith('stencil'):
            return r[:, :b['w'], None]
        if f in PACKED:
            v = r.reshape(-1).view('<u4').reshape(b['h'], b['w'])
            return np.stack([v & 1023, v >> 10 & 1023, v >> 20 & 1023, v >> 30], -1)
        if f not in FORMATS:
            return None
        t, c = FORMATS[f]
        v = r.reshape(-1).view(t).reshape(b['h'], b['w'], c)
        return v[..., [2, 1, 0, 3]] if f in BGRA else v          # (named as a shader reads them)

    def area(self, b, a):
        x, y, w, h = map(int, b['what'].split()[1:5])
        return a[y:y + h, x:x + w]

    def prepare(self):
        self.why = None
        d = self.find('depth ')
        cam = self.j.get('camera')
        if not d or not cam or not cam['valid']:
            self.why = 'no depth or no camera of that frame'
            return False
        b = d[0]
        self.size = (b['h'], b['w'])
        x, y, w, h = map(int, b['what'].split()[1:5])
        self.rect = (y, y + h, x, x + w)
        r = self.raw(b)
        if b['row'] == b['w'] * 2: depth = r.reshape(-1).view('<u2').reshape(b['h'], b['w']) / 65535.0
        elif b['format'] in (44, 45, 46): depth = (r.reshape(-1).view('<u4').reshape(b['h'], b['w']) & 0xffffff) / 16777215.0
        else: depth = r.reshape(-1).view('<f4').reshape(b['h'], b['w']).astype(np.float64)
        self.depth = self.area(b, depth)
        p = cam['projection']
        # row vectors: d = (z p10 + p14) / (z p11)
        with np.errstate(divide='ignore', invalid='ignore'):
            z = np.abs(p[14] / (self.depth * p[11] - p[10]))
        self.z = np.where(np.isfinite(z), z, 1e9)
        self.near = self.z < NEAR * (100 if abs(p[14]) >= .5 else 1)
        self.tested = self.carried = self.world = np.zeros_like(self.near)
        m = self.find('motion ')
        if m and m[0]['format'] in (33, 34, 16, 10):
            mb = m[0]
            t, c = {16: ('<f4', 2), 10: ('<f2', 4)}.get(mb['format'], ('<f2', 2))
            v = self.area(mb, self.raw(mb).reshape(-1).view(t).reshape(mb['h'], mb['w'], c))[..., :2].astype(np.float64)
            if v.shape[:2] == self.depth.shape:
                hh, ww = self.depth.shape
                u = (np.arange(ww) + .5) / ww
                t_ = (np.arange(hh) + .5) / hh
                U, V = np.meshgrid(u, t_)
                M = np.array(cam['clip_to_prev']).reshape(4, 4)
                q = np.stack([U * 2 - 1, 1 - V * 2, self.depth, np.ones_like(U)], -1) @ M
                with np.errstate(divide='ignore', invalid='ignore'):
                    c_ = np.stack([(q[..., 0] / q[..., 3] * .5 + .5 - U) * ww, (.5 - q[..., 1] / q[..., 3] * .5 - V) * hh], -1)
                vp = v * np.array(cam['mv_scale']) * [ww, hh]
                n = np.hypot(c_[..., 0], c_[..., 1])
                self.tested = np.isfinite(n) & (n >= 2) & (q[..., 3] > 0)
                self.carried = self.tested & (np.hypot(vp[..., 0], vp[..., 1]) < .4 * n)
                self.world = self.tested & (np.hypot(vp[..., 0] - c_[..., 0], vp[..., 1] - c_[..., 1]) < .4 * n)
        self.turning = self.tested.mean() > .5
        self.reference = self.near & ~self.world
        return True

    def planes(self):
        """(signal's source, the blob's name, channel bits (h, w)) of all that could mark them, over the rendered area."""
        y0, y1, x0, x1 = self.rect
        for b in self.blobs:
            if (b['h'], b['w']) != self.size: continue
            late = self.j['frame'] - b['frame']                      # (0, or 1: taken before the game's camera of that frame came)
            if b['what'].startswith('stencil'):
                yield 'stencil', b['what'] + (' of the number before' if late else ''), self.channels(b)[y0:y1, x0:x1, 0], True
            elif b['what'].startswith('target'):
                c = self.channels(b)
                if c is None: continue
                index = b['what'].split()[1] + ('-late' if late else '')
                for k in range(c.shape[2]):
                    yield f'target{index.split("-")[0]}.{"rgba"[k]}' + index[1:], b['what'], c[y0:y1, x0:x1, k], b['format'] not in NO_BITS


def patterns(sets, bits):
    """Masks worth trying: each set bit alone, the runs of bits, and all."""
    masks = {(1 << bits) - 1}
    for a in range(bits):
        for b in range(a, bits):
            masks.add((1 << (b + 1)) - (1 << a))
    used = 0
    for s in sets: used |= int(np.bitwise_or.reduce(s)) if len(s) else 0
    return sorted(m for m in {m & used for m in masks} if m)


def histogram(p, r):
    """Pixels of each 8-bit value: in the reference, and in all."""
    p = p.astype(np.int64)
    return np.bincount(p[r], minlength=256)[:256], np.bincount(p.ravel(), minlength=256)[:256]


def score(shots, log):
    """[(worst IoU, ambiguity, source, mask, value, usable, per-shot text)]"""
    table = {}
    for i, s in enumerate(shots):
        last = {}
        for source, name, p, usable in s.planes():
            if p.max(initial=0) > 255 and p.dtype != np.uint8: continue  # (more than 8 bits in use: not an id)
            last.setdefault(source, []).append((name, histogram(p, s.reference), usable))
        for source, l in last.items(): table.setdefault(source, {})[i] = l
    found = []
    for source, per in table.items():
        if len(per) < len(shots):
            log(f'  {source}: not captured in {len(shots) - len(per)} of {len(shots)} shots - left out')
            continue
        # The stencil as the add-on takes it is the one at the tag; the others are looked at where the game overwrites it before.
        copies = ['stencil tag'] if source == 'stencil' and all(any(n == 'stencil tag' for n, _, _ in per[i]) for i in per) else [None]
        if source == 'stencil': copies += sorted({n for l in per.values() for n, _, _ in l if n != 'stencil tag'})
        for copy in copies:
            rows = []
            for i, s in enumerate(shots):
                l = [x for x in per[i] if copy is None or x[0] == copy]
                if not l: break
                rows.append(l[-1])
            if len(rows) < len(shots): continue
            values = [np.nonzero(h[1])[0] for _, h, _ in rows]
            for mask in patterns(values, 8):
                keep = np.arange(256) & mask
                cand = {int(v) for h, s in zip(rows, shots) if s.look == 'hands' for v in keep[np.nonzero(h[1][0])[0]]}
                for value in cand:
                    on = keep == value
                    worst, text = 1.0, []
                    for (_, h, _), s in zip(rows, shots):
                        marked, right = int(h[1][on].sum()), int(h[0][on].sum())
                        if s.look == 'hands':
                            total = int(h[0].sum())
                            # (at rest the near scenery cannot be told from the hands: only what is marked is then held against a signal)
                            iou = right / max(1, marked + total - right) if s.turning else right / max(1, marked) * (marked >= 2000)
                            text.append(f'{s.name}: {"IoU" if s.turning else "near of the marked"} {iou:.4f} (marked {marked}, hands {total}, both {right})')
                        elif s.look == 'none':
                            iou = 1.0 - min(1.0, marked / (s.depth.size / 2000))
                            text.append(f'{s.name}: {marked} marked, none wanted')
                        else:  # (third person: marked is harmless only if beyond the hands' reach - the add-on hides it)
                            near = right
                            iou = 1.0 if not marked or near < .98 * marked else 0.0
                            text.append(f'{s.name}: {marked} marked, {near} of them near')
                        worst = min(worst, iou)
                    found.append((worst, bin(mask).count('1'), source if copy in (None, 'stencil tag') else f'{source} ({copy})', mask, value, all(r[2] for r in rows), text))
    found.sort(key=lambda f: (-round(f[0], 3), f[4] == 0, f[1]))  # (a bit set for the hands before one that is only not set for them)
    return found


def marked_of(shot, source, mask, value):
    result = None
    for s, name, p, _ in shot.planes():
        if s == source and (source != 'stencil' or name == 'stencil tag'): result = (p & mask) == value
    return result


def smooth(a, n):
    """Mean over (2n+1) x (2n+1)."""
    for axis in (0, 1):
        p = np.cumsum(np.pad(a, [(n + 1, n) if k == axis else (0, 0) for k in (0, 1)], 'edge'), axis)
        a = np.take(p, range(2 * n + 1, p.shape[axis]), axis) - np.take(p, range(0, p.shape[axis] - 2 * n - 1), axis)
    return a / (2 * n + 1) ** 2


def jitter_sign(shots, source, mask, value, log):
    """How far the finished picture lies from the mark, measured across the mark's edges: -sign x the frame's jitter."""
    X, Y, B_ = [], [], []                                          # (along each edge's normal: the jitter, the offset; and a bin)
    for s in shots:
        cam, pics = s.j['camera'], s.find('picture')
        c = s.channels(pics[0]) if pics and s.look == 'hands' else None
        if c is None: continue
        m = marked_of(s, source, mask, value).astype(np.float64)
        lum = c[..., :3].astype(np.float32).sum(-1)
        hh, ww = m.shape
        ph, pw = pics[0]['h'], pics[0]['w']
        k = min(pw / ww, ph / hh)                                   # (the picture as large as it fits, in the middle)
        x0, y0 = (pw - ww * k) / 2, (ph - hh * k) / 2
        reach = int(np.ceil(1.6 * k))
        ny, nx = np.gradient(smooth(m, 4))                          # (the edge's direction, over 9 pixels)
        A, B = [], []
        for axis in (1, 0):
            picture, mark, along, other = (lum, m, nx, ny) if axis == 1 else (lum.T, m.T, ny.T, nx.T)
            at, across = (x0, y0) if axis == 1 else (y0, x0)
            e = np.argwhere(np.diff(mark, axis=1) != 0)
            e = e[(e[:, 0] > 6) & (e[:, 0] < mark.shape[0] - 7) & (e[:, 1] > 6) & (e[:, 1] < mark.shape[1] - 7)]
            n1 = (along[e[:, 0], e[:, 1]] + along[e[:, 0], e[:, 1] + 1]) / 2
            n2 = (other[e[:, 0], e[:, 1]] + other[e[:, 0], e[:, 1] + 1]) / 2
            size = np.hypot(n1, n2)
            keep = np.abs(n1) > .75 * size                           # (crossed nearly straight)
            e, n1, n2 = e[keep], (n1 / size)[keep], (n2 / size)[keep]
            if not len(e): continue
            edge = at + (e[:, 1] + 1) * k                             # (between two rendered pixels)
            row = np.clip((across + (e[:, 0] + .5) * k).astype(int), 0, picture.shape[0] - 1)
            first = np.round(edge).astype(int)
            steps, place = [], []
            for o in range(-reach, reach + 1):
                b = np.clip(first + o, 1, picture.shape[1] - 1)
                steps.append(np.abs(picture[row, b] - picture[row, b - 1])); place.append((first + o - edge) / k)
            w, d = np.array(steps) ** 2, np.array(place)
            clear = (w.max(0) > .5 * w.sum(0)) & (w.max(0) > 900)      # one clear step, not a texture
            off = (w * d).sum(0)[clear] / w.sum(0)[clear]
            n = np.stack([n1, n2] if axis == 1 else [n2, n1], -1)[clear]
            A.append(n); B.append(off * n1[clear])
        if not A or sum(map(len, A)) < 200: continue
        n, off = np.concatenate(A), np.concatenate(B)
        j = np.array(cam['jitter'])
        x = n @ j
        log(f'  {s.name}: jitter ({j[0]:+.3f}, {j[1]:+.3f}); over {len(x)} edges the picture lies {float((x * off).sum() / max(1e-9, (x * x).sum())):+.2f} x jitter from the mark')
        X.append(x); Y.append(off); B_.append(len(X) * 100 + np.round(np.arctan2(n[:, 1], n[:, 0]) / np.pi * 6).astype(int))
    if not X: return 0
    X, Y, B_ = np.concatenate(X), np.concatenate(Y), np.concatenate(B_)
    if np.sqrt((X * X).mean()) < .08: return 0                       # (hardly any jitter across these edges)
    slope = float(-(X * Y).sum() / (X * X).sum())
    # by shot and direction of the edge: what the jitter does not explain
    bins = [(float((Y + slope * X)[B_ == b].mean()), int((B_ == b).sum())) for b in np.unique(B_) if (B_ == b).sum() >= 30]
    if not bins: return 0
    rest = float(np.sqrt(sum(m * m * c for m, c in bins) / sum(c for _, c in bins)))
    log(f'  the picture = the mark {-slope:+.2f} x jitter, {rest:.3f} px unexplained')
    return (1 if slope > 0 else -1) if .6 <= abs(slope) <= 1.4 and rest < .15 else 0


def draws(shot, log):
    j = shot.j
    q = shot.find('queries')
    passed = shot.raw(q[0]).reshape(-1).view('<u8') if q else np.zeros(0, 'u8')
    rows = {}
    for d in j.get('draws', []):
        p = j['pipelines'].get(d['pso'], {})
        key = (d['targets'], p.get('stencil', '?'), d['ref'] if p.get('stencil') else '-', p.get('write_mask', '?'), p.get('pass', '?'), p.get('func', '?'))
        r = rows.setdefault(key, [0, 0, set(), set(), set()])
        r[0] += 1
        r[1] += int(passed[d['query']]) if 0 <= d['query'] < len(passed) else 0
        r[2].add(p.get('ps', '?')); r[3].add(tuple(sorted(d['constants'].items()))); r[4].add(d['kind'])
    log(f'  {len(j.get("draws", []))} draws into a depth buffer with stencil; by targets, stencil test, reference, write mask, pass op, depth func:')
    for k, r in sorted(rows.items(), key=lambda x: str(x[0])):
        log(f'    {k[0]} targets, stencil {k[1]}, ref {k[2]}, write mask {k[3]}, op {k[4]}, depth func {k[5]}: {r[0]} draws ({", ".join(sorted(r[4]))}), {r[1]} pixels passed, '
            f'{len(r[2])} pixel shaders, {len(r[3])} sets of root constants')


def report(shots, log, out=None, third=True):
    log('SHOTS')
    ok = []
    for s in shots:
        if not s.prepare() or not s.j.get('complete'):
            log(f'  {s.name} ({s.look}): NOT USABLE - {s.why or "the capture is incomplete"}; take it again')
            continue
        n = int(s.reference.sum())
        log(f'  {s.name} ({s.look}): {s.depth.shape[1]}x{s.depth.shape[0]}, camera {"turning" if s.turning else "nearly still"}, near {int(s.near.sum())} px, '
            f'of them not moving as the scenery {n} px; captured: {", ".join(sorted({b["what"].split(" #")[0] for b in s.blobs}))}; {s.j.get("refused", 0)} refused')
        if s.look == 'hands' and n < 2000:
            log('    ...no hands found near the camera in it: left out')
            continue
        ok.append(s)
    for s in ok:
        log(f'\nDRAWS of {s.name}')
        draws(s, log)
    hands = [s for s in ok if s.look == 'hands']
    turning = [s for s in hands if s.turning]
    log('\nSIGNALS')
    missing = []
    if not turning: missing.append('a shot with hands WHILE THE CAMERA TURNS (only there are the hands told from near scenery)')
    if len(hands) < 2: missing.append('a second shot with hands')
    if not any(s.look == 'none' for s in ok): missing.append('a first-person shot with nothing in the hands (none)')
    if third and not any(s.look == 'third' for s in ok): missing.append('a third-person shot (third)')
    found = score(ok, log) if hands else []
    for f in found[:12]:
        log(f'  {f[2]} & 0x{f[3]:X} == 0x{f[4]:X}: worst {f[0]:.4f}' + ('' if f[5] else '  (the add-on cannot read this format)'))
        for t in f[6]: log(f'      {t}')
    good = [f for f in found if f[0] >= .97 and f[5] and '(' not in f[2]]
    log('\nRESULT')
    for m in missing: log(f'  missing: {m}')
    if not good:
        log('  NO signal of the stencil at the tag or of the G-buffer marks the hands in every shot. Leave the capability off.')
        other = [f for f in found if f[0] >= .97]
        if other: log(f'  (but {other[0][2]} & 0x{other[0][3]:X} == 0x{other[0][4]:X} does: the add-on would have to take the plane there)')
        return None
    _, _, source, mask, value, _, _ = good[0]
    sign = jitter_sign(ok, source, mask, value, log)
    late = source.endswith('-late')
    line = f'AdapterFirstPersonSignal={source.removesuffix("-late")}:0x{mask:X}:0x{value:X}' + (f':{sign}' if sign or late else '') + (':1' if late else '')
    log(f'  jitter sign: {sign if sign else "not decided (the edge is then placed without it)"}')
    log(('  PROVISIONAL (see what is missing) - ' if missing else '  DECIDED - ') + f'in ReShade.ini:\n[FrameWarp]\n{line}')
    if out:
        for s in hands:
            m = marked_of(s, source, mask, value)
            img = np.zeros(m.shape + (3,), np.uint8)
            img[..., 1] = np.where(m & s.reference, 200, 0); img[..., 0] = np.where(m & ~s.reference, 255, 0); img[..., 2] = np.where(~m & s.reference, 255, 0)
            with open(os.path.join(out, s.name + '.ppm'), 'wb') as f:
                f.write(b'P6 %d %d 255\n' % (m.shape[1], m.shape[0]) + img.tobytes())
    return None if missing else line


def write(path, blobs, notes, late=0):
    at, meta, body = 0, [], b''
    for what, fmt, a in blobs:
        a = np.ascontiguousarray(a)
        raw = a.tobytes()
        meta.append(dict(what=what, res='1', frame=1 - late * what.startswith('target'), format=fmt, sub=0, w=a.shape[1], h=a.shape[0], state=0, at=at, row=len(raw) // a.shape[0], rows=a.shape[0]))
        body += raw; at += len(raw)
    text = json.dumps(dict(blobs=meta, **notes)).encode()
    with open(path, 'wb') as f: f.write(b'FWFP0001' + struct.pack('<Q', len(text)) + text + body)


def self_test():
    import tempfile
    H, W = 360, 640
    Y, X = np.mgrid[0:H, 0:W]
    rng = np.random.default_rng(1)
    def shot(folder, name, look, turn, jitter, mark=True, second=False, gbuffer=False, late=0, bgra=False):
        inside = lambda x, y: (np.hypot(x - 400, (y - 330) * .8) < 90) | ((abs(x - 380 - .37 * (y - 260)) < 24) & (y > 150 + .3 * (x - 340)))
        h = inside(X + .5 - jitter[0], Y + .5 - jitter[1]) if look == 'hands' else np.zeros((H, W), bool)
        post = (X > 40) & (X < 80)                                   # near scenery: 0.7 m, not the hands
        depth = np.full((H, W), .01 / 6, '<f4'); depth[post] = .01 / .7; depth[h] = .01 / .35
        body = (abs(X - 320) < 40) & (Y > 120) if look == 'third' else np.zeros((H, W), bool)
        depth[body] = .01 / 2
        st = np.full((H, W), 0x01, np.uint8); st[post] = 0x21
        if mark: st[h | body] = 0x48 if second else 0x40
        g = rng.integers(0, 256, (H, W, 4), np.uint8); g[..., 3] = 0
        if gbuffer: g[..., 3][h] = 3
        if bgra: g[..., 3] = 7; g[..., 2] = np.where(h, 5, 0)       # (red, third in memory)
        mv = np.zeros((H, W, 2), '<f2'); mv[..., 0] = turn / W; mv[h | body] = 0
        yy, xx = np.mgrid[0:H * 2, 0:W * 2]
        pic = np.where(inside(xx / 2 + .25, yy / 2 + .25)[..., None] & (look == 'hands'), 30, 150).astype(np.uint8).repeat(4, -1)
        notes = dict(frame=1, complete=True, refused=0, camera=dict(valid=1, estimated=0, inverted=1, jitter=jitter, mv_scale=[1, 1],
                     projection=[1, 0, 0, 0, 0, 1.78, 0, 0, 0, 0, 0, -1, 0, 0, .01, 0], clip_to_prev=[1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 2 * turn / W, 0, 0, 1]),
                     pipelines={}, signatures={}, buffers={}, draws=[])
        p = os.path.join(folder, name)
        write(p, [('depth 0 0 640 360', 19, depth), ('stencil tag', 19, st), ('motion 0 0 640 360', 34, mv), ('target 1 of 5 #0', 90 if bgra else 28, g), ('picture', 28, pic)], notes, late)
        return Shot(p, look)
    quiet = lambda *_: None
    with tempfile.TemporaryDirectory() as d:
        full = lambda **k: [shot(d, 'a', 'hands', 9, [.4, .3], **k), shot(d, 'b', 'hands', 8, [-.35, -.4], second=True, **k), shot(d, 'c', 'none', 9, [0, .2], **k), shot(d, 'e', 'third', 9, [.1, 0], **k)]
        checks = [('the stencil bit, and the jitter sign', report(full(), print if '-v' in sys.argv else quiet), lambda r: r and r.startswith('AdapterFirstPersonSignal=stencil:0x') and int(r.split(':')[1], 16) & 0x40 and r.endswith(':1')),
                  ('no signal where there is none', report(full(mark=False), quiet), lambda r: r is None),
                  ('a G-buffer value', report(full(mark=False, gbuffer=True), quiet), lambda r: r and 'target1.a:' in r),
                  ('...written before its frame has a number', report(full(mark=False, gbuffer=True, late=1), quiet), lambda r: r and 'target1.a:' in r and r.endswith(':1:1')),
                  ('...in a BGRA target', report(full(mark=False, bgra=True), quiet), lambda r: r and 'target1.r:' in r),
                  ('undecided without a turning shot', report([shot(d, 'f', 'hands', 0, [.4, .3])], quiet), lambda r: r is None)]
        bad = 0
        for name, r, ok in checks:
            print(('ok   ' if ok(r) else 'FAIL ') + name + f': {r}')
            bad += not ok(r)
    return bad


if __name__ == '__main__':
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('shots', nargs='*'); a.add_argument('--out'); a.add_argument('--first-person-only', action='store_true'); a.add_argument('--self-test', action='store_true'); a.add_argument('-v', action='store_true')
    o = a.parse_args()
    if o.self_test: sys.exit(1 if self_test() else 0)
    if not o.shots: a.error('no shots given')
    lines = []
    def log(t): print(t); lines.append(t)
    list_ = []
    for s in o.shots:
        path, _, look = s.rpartition('=')
        if look not in ('hands', 'none', 'third'): a.error(f'{s}: say what it shows, as <file>=hands, =none or =third')
        list_.append(Shot(path, look))
    if o.out: os.makedirs(o.out, exist_ok=True)
    report(list_, log, o.out, not o.first_person_only)
    if o.out:
        with open(os.path.join(o.out, 'report.txt'), 'w', encoding='utf-8') as f: f.write('\n'.join(lines) + '\n')
