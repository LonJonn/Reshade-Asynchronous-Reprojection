#!/usr/bin/env python3
"""Proposes what marks the first-person hands and weapon in a Direct3D 12 game, from captures of the first-person probe (E067).

  python tools/analysis/hands_mark_search.py <fp_probe_1.fwp> <fp_probe_2.fwp> ... [--ignore-camera]
  python tools/analysis/hands_mark_search.py --self-test

For somebody writing an adapter: docs/game-adapters.md, "Writing one for another game". It is told nothing of the shots. By MOTION alone
it sorts each shot's pixels: carried (they stay where they are on screen although the camera moved: hands, weapon, but a cockpit or the
player's own body too), scenery (they move as the camera makes them), and what moves by itself. Then every bit, run of bits and value of
the stencil and of each G-buffer channel of up to 8 bits, in every copy the probe took, is held against that.

A PROPOSAL needs at least three shots with something carried and one with nothing carried, all agreeing, and one frame only in
which it fits. It is never more than a proposal: what no shot shows cannot be ruled out, and what the shots lack is printed with it.

A capture without the game's own camera (no Streamline) has one fitted to the motion of its farther half. --ignore-camera does so always.
Needs numpy.
"""
import argparse, collections, os, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fp_probe_report as probe

MOVED = 2.0                  # rendered pixels a pixel of scenery must move before it says anything (as viewmodel_cover12's "tested")
SOME, NONE = 1 / 500, 1 / 2000   # of the picture: something is carried; nothing is, or nothing is marked
PRECISE, WHOLE = .98, .95    # of the marked, carried; of the carried, marked
SHOTS = 3                    # with something carried
READ_ONLY = 0x4 | 0x8        # D3D12_RESOURCE_STATE_RENDER_TARGET | UNORDERED_ACCESS: a copy in such a state is not one host.cpp takes


def fit_camera(depth, uv, to, inverted):
    """The 4x4 that takes (x, y, depth, 1) of this frame to the last, from the motion of the farther half; None: no one motion there."""
    rng = np.random.default_rng(1)
    far = depth <= np.median(depth) if inverted else depth >= np.median(depth)   # (hands are never in it: one flat pair of hands and
    at = np.flatnonzero(far & np.isfinite(to).all(-1))                          # the scenery together would pass for a moving camera)
    if len(at) < 1000: return None
    at = rng.choice(at, min(len(at), 6000), replace=False)
    middle, spread = depth[at].mean(), max(float(depth[at].std()), 1e-9)
    p = np.column_stack([uv[at], (depth[at] - middle) / spread, np.ones(len(at))])
    t = to[at]

    def solve(i):
        a, b, z = p[i], t[i], np.zeros((len(i), 4))
        rows = np.concatenate([np.column_stack([a, z, -b[:, :1] * a[:, :3]]), np.column_stack([z, a, -b[:, 1:] * a[:, :3]])])
        k = 1e-7 * len(i)                                                        # (what the scenery does not decide stays 0)
        return np.linalg.solve(rows.T @ rows + k * np.eye(11), rows.T @ np.concatenate([b[:, 0], b[:, 1]]) + k * START)

    def off(h, q):
        with np.errstate(divide='ignore', invalid='ignore'):
            w = q[:, :3] @ h[8:] + 1
            return np.column_stack([q @ h[:4] / w, q @ h[4:8] / w])
    error = lambda h: np.nan_to_num(np.hypot(*((off(h, p) - t) * SCALE).T), nan=1e9)
    START = np.array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0], float)
    SCALE = np.array([860., 360.])                                               # (clip units to pixels, about)
    best = max((solve(rng.choice(len(p), 12, replace=False)) for _ in range(300)), key=lambda h: (error(h) < .5).sum())
    for _ in range(4):
        inside = np.flatnonzero(error(best) < .5)
        if len(inside) < .5 * len(p): return None
        best = solve(inside)
    h = best
    m = np.zeros((4, 4))
    for column, k in ((0, h[:4]), (1, h[4:8]), (3, np.append(h[8:], 1))):
        m[:, column] = k[0], k[1], k[2] / spread, k[3] - k[2] * middle / spread
    return m


class Look:
    """One shot, sorted by motion."""
    def __init__(self, shot, ignore_camera=False):
        self.shot, self.name, self.why, self.fitted = shot, shot.name, '', False
        self.kind, self.counted = 'unusable', None
        d, m, cam = shot.find('depth '), shot.find('motion '), shot.j.get('camera')
        if not d or not m or not cam: self.why = 'no depth, motion or camera notes in it'; return
        b, mb = d[0], m[0]
        x, y, w, h = map(int, b['what'].split()[1:5])
        self.size, self.rect = (b['h'], b['w']), (y, y + h, x, x + w)
        r = shot.raw(b)
        if b['row'] == b['w'] * 2: depth = r.reshape(-1).view('<u2').reshape(b['h'], b['w']) / 65535.0
        elif b['format'] in (44, 45, 46): depth = (r.reshape(-1).view('<u4').reshape(b['h'], b['w']) & 0xffffff) / 16777215.0
        else: depth = r.reshape(-1).view('<f4').reshape(b['h'], -1)[:, ::b['row'] // (4 * b['w'])].astype(np.float64)
        self.depth = depth[y:y + h, x:x + w]
        kinds = {2: ('<f4', 4), 10: ('<f2', 4), 16: ('<f4', 2), 33: ('<f2', 2), 34: ('<f2', 2)}
        if mb['format'] not in kinds: self.why = f'motion vectors of a format this cannot read ({mb["format"]})'; return
        t, c = kinds[mb['format']]
        v = shot.area(mb, shot.raw(mb).reshape(-1).view(t).reshape(mb['h'], mb['w'], c))[..., :2].astype(np.float64)
        if v.shape[:2] != (h, w):                                                # (motion of another resolution: the nearest one)
            v = v[(np.arange(h) * v.shape[0] // h)[:, None], np.arange(w) * v.shape[1] // w]
        self.motion = v * np.array(cam['mv_scale']) * [w, h]                     # rendered pixels
        self.camera = np.array(cam['clip_to_prev'], float).reshape(4, 4)
        if ignore_camera or not cam['valid'] or cam['estimated']:
            U, V = np.meshgrid((np.arange(w) + .5) / w * 2 - 1, 1 - (np.arange(h) + .5) / h * 2)
            uv = np.stack([U, V], -1)
            self.camera = fit_camera(self.depth.ravel(), uv.reshape(-1, 2), (uv + self.motion * [2 / w, -2 / h]).reshape(-1, 2), cam['inverted'])
            self.fitted = True
            if self.camera is None: self.why = 'its scenery does not move as one camera would make it'; return
        self.sort()

    def expected(self):
        h, w = self.depth.shape
        U, V = np.meshgrid((np.arange(w) + .5) / w, (np.arange(h) + .5) / h)
        q = np.stack([U * 2 - 1, 1 - V * 2, self.depth, np.ones_like(U)], -1) @ self.camera
        with np.errstate(divide='ignore', invalid='ignore'):
            c = np.stack([(q[..., 0] / q[..., 3] * .5 + .5 - U) * w, (.5 - q[..., 1] / q[..., 3] * .5 - V) * h], -1)
        return c, q[..., 3] > 0

    def sort(self):
        c, front = self.expected()
        n = np.hypot(c[..., 0], c[..., 1])
        with np.errstate(invalid='ignore'):
            self.tested = np.isfinite(n) & (n >= MOVED) & front & np.isfinite(self.motion).all(-1)
            self.carried = self.tested & (np.hypot(self.motion[..., 0], self.motion[..., 1]) < .4 * n)
            self.world = self.tested & ~self.carried & (np.hypot(self.motion[..., 0] - c[..., 0], self.motion[..., 1] - c[..., 1]) < .4 * n)
        self.other = self.tested & ~self.carried & ~self.world
        self.moved = float(np.median(n[np.isfinite(n)])) if np.isfinite(n).any() else 0.0
        share = self.carried.mean()
        self.why = ''
        if self.tested.mean() < .5: self.kind, self.why = 'unusable', 'the camera hardly moved: turn while pressing the keys'
        elif share >= SOME: self.kind = 'carried'
        elif share <= NONE: self.kind = 'nothing'
        else: self.kind, self.why = 'unusable', 'too little stands with the camera to say that something does'

    def planes(self):
        """(name, frames late, copy, channel letter, D3D12 state), values: the channels with nothing above 8 bits."""
        y0, y1, x0, x1 = self.rect
        seen = collections.Counter()
        for b in self.shot.blobs:
            stencil = b['what'].startswith('stencil')
            if (b['h'], b['w']) != self.size or not (stencil or b['what'].startswith('target')): continue
            c = self.shot.channels(b)
            if c is None or b['format'] in probe.NO_BITS: continue
            words = b['what'].split()
            name = ' '.join(words[:2]) if stencil else f'target{words[1]}'
            of = 0 if stencil else int(words[3])
            late = self.shot.j['frame'] - b['frame']
            seen[name, of, late] += 1
            for k in range(c.shape[2]):
                v = c[y0:y1, x0:x1, k]
                if v.max(initial=0) <= 255: yield (name, of, late, seen[name, of, late], '' if stencil else 'rgba'[k], b['state']), v.astype(np.uint8)

    def counts(self):
        """Of each channel: the pixels of every value - in all, where the camera's motion shows, and carried."""
        if self.counted is None:
            count = lambda v, m: np.bincount(v[m], minlength=256)
            self.counted = {key: (np.bincount(v.ravel(), minlength=256), count(v, self.tested), count(v, self.carried)) for key, v in self.planes()}
        return self.counted


Candidate = collections.namedtuple('Candidate', 'worst key mask value rows')         # rows: a shot's (precise, whole, marked)
where = lambda c: (c.key[0], c.key[4], c.key[2])                                     # (plane, channel, frames late: what must be the only one)


def text_of(c):
    name, of, late, copy, channel, state = c.key
    return f'{name}{"." + channel if channel else ""} & 0x{c.mask:X} == 0x{c.value:X}' + (f' (of {of} targets, copy {copy}{", one frame late" if late else ""})' if of else f' ({"one frame late" if late else "the same frame"})')


def usable(key):
    """Whether the add-on takes this copy: the stencil as the game hands its depth on, a target as it becomes readable."""
    return key[0] == 'stencil tag' if key[0].startswith('stencil') else 0 <= key[2] <= 1 and not key[5] & READ_ONLY


def candidates(looks):
    """Every plane, copy, mask and value in all usable shots, the best first."""
    shots = [l for l in looks if l.kind in ('carried', 'nothing')]
    if not shots: return [], []
    table = collections.defaultdict(dict)
    for i, l in enumerate(shots):
        for key, counts in l.counts().items(): table[key][i] = counts
    found = []
    for key, per in table.items():
        if len(per) < len(shots): continue
        for mask in probe.patterns([np.flatnonzero(h[0]) for h in per.values()], 8):
            keep = np.arange(256) & mask                                             # (all values of the mask at once: [shot, count, value])
            sums = np.array([[np.bincount(keep, h, 256) for h in per[i]] for i in range(len(shots))])
            with np.errstate(divide='ignore', invalid='ignore'):
                precise = np.nan_to_num(sums[:, 2] / sums[:, 1])
            whole = sums[:, 2] / np.array([[max(1, int(l.carried.sum()))] for l in shots])
            empty = 1 - np.minimum(1, sums[:, 0] / np.array([[l.depth.size] for l in shots]) / NONE * (1 - WHOLE))
            held = np.array([[l.kind == 'carried'] for l in shots])
            worst = np.where(held, np.minimum(precise, whole), empty).min(0)
            for value in np.flatnonzero(sums[:, 2].any(0)):
                rows = [(float(precise[i, value]), float(whole[i, value]), int(sums[i, 0, value])) for i in range(len(shots))]
                found.append(Candidate(float(worst[value]), key, int(mask), int(value), rows))
    found.sort(key=lambda c: (-round(c.worst, 4), not usable(c.key), c.value == 0, bin(c.mask).count('1')))
    return shots, found


def agrees(c, shots):
    return all((r[0] >= PRECISE and r[1] >= WHOLE) if l.kind == 'carried' else r[2] <= l.depth.size * NONE for l, r in zip(shots, c.rows))


def search(looks, log):
    """The proposed candidate, or None; says why."""
    log('SHOTS (sorted by motion alone)')
    for l in looks:
        if l.kind == 'unusable': log(f'  {l.name}: not used - {l.why}'); continue
        log(f'  {l.name}: scenery moved {l.moved:.1f} px (median{", camera fitted" if l.fitted else ""}); {int(l.carried.sum())} px carried ({"something" if l.kind == "carried" else "nothing"} '
            f'held), {int(l.world.sum())} as scenery, {int(l.other.sum())} by themselves')
    shots, found = candidates(looks)
    carried = [l for l in shots if l.kind == 'carried']
    log('\nBEST CANDIDATES (worst shot; then of the marked, carried / of the carried, marked, per shot)')
    shown = []
    for c in found:                                                                  # (one of each plane, channel and frame)
        if len(shown) < 8 and where(c) not in map(where, shown): shown.append(c)
    for c in shown:
        log(f'  {c.worst:.3f} {text_of(c)}: ' + ', '.join(f'{r[0]:.3f}/{r[1]:.3f}' if l.kind == 'carried' else f'{r[2]} px where nothing is held' for l, r in zip(shots, c.rows)))
    good = [c for c in found if agrees(c, shots)] if carried else []
    log('\nRESULT')
    if len(carried) < SHOTS: log(f'  no proposal: {len(carried)} usable shots with something held, {SHOTS} needed'); return None
    if len(carried) == len(shots): log('  no proposal: a shot with nothing held is needed (it shows what the mark must not be on)'); return None
    if not good: log('  no proposal: nothing the game writes is on all that is carried and on nothing else'); return None
    usables = [c for c in good if usable(c.key)]
    if not usables: log(f'  no proposal: {text_of(good[0])} fits, but the add-on does not take that copy'); return None
    others = lambda c: [g for g in good if where(g)[:2] == where(c)[:2] and where(g) != where(c)]
    c = next((g for g in usables if not others(g)), usables[0])                      # (a plane that fits in one frame before one that fits in two)
    frames = others(c)
    if frames:                                                                       # (one of the two is a frame off the picture)
        log('  no proposal: the same mark fits in two frames; take a shot in a faster turn:')
        for g in (c, frames[0]): log('    ' + text_of(g))
        return None
    also = next((g for g in usables if where(g) != where(c)), None)
    rival = next((r for r in found if where(r) != where(c)), None)
    name, of, late, _, channel, _ = c.key
    log(f'  PROPOSED, not proven: {text_of(c)}; the next plane does {rival.worst:.3f} in its worst shot' if rival else f'  PROPOSED, not proven: {text_of(c)}')
    signal = f'stencil:0x{c.mask:X}:0x{c.value:X}' if name.startswith('stencil') else f'{name}.{channel}:0x{c.mask:X}:0x{c.value:X}:0:{late}'
    log(f'  AdapterFirstPersonSignal={signal}')
    log('  (for an adapter that reads it' + ('' if name.startswith('stencil') else f'; its min_targets is {of}; the 0: the jitter\'s sign, not known') + ')')
    if also: log(f'  as good: {text_of(also)}')
    log('  Not ruled out by these shots:')
    if not any(l.other.mean() > NONE for l in shots): log('  - a mark for everything that MOVES, or for every character: nothing in them moved by itself. Take one with somebody walking in view')
    log('  - a mark shared with people, pickups, doors, vehicles or the player\'s own legs, if none was in view: a program cannot see that')
    log('  - a weapon, tool or empty hands that carry another mark: take a shot of each kind')
    return c


def self_test():
    import tempfile
    H, W = 180, 320
    Y, X = np.mgrid[0:H, 0:W]
    quiet = lambda *_: None

    def shot(folder, name, held=1, turn=9, person=None, cockpit=False, camera=True, late=0, mark='bit', still_mark=0, gun=False):
        """held: which of two poses, 0: none. person: 'walks' or 'stands', with the mark of a character."""
        rng = np.random.default_rng(len(name) + held)
        hands = (np.hypot(X - 170 - 30 * held, Y - 170) < 55) & (held > 0)
        body = (abs(X - 60) < 12) & (Y > 60) & (person is not None)
        frame = (Y < 25) & cockpit
        depth = np.where(Y < 90, .01 / (8 + X / 40), .01 / (3 + (Y % 7))).astype('<f4')
        depth[body] = .01 / 2; depth[frame] = .01 / .7; depth[hands] = .01 / .3
        mv = np.zeros((H, W, 2), '<f2'); mv[..., 0] = turn / W
        mv[body] = (turn / W, .03) if person == 'walks' else (turn / W, 0)
        mv[hands | frame] = .2 / W
        g = rng.integers(0, 64, (H, W, 4), np.uint8)
        on = hands & (Y < 150) if gun else hands
        if mark: g[..., 3] = np.where(on, 0x61, 0x21) if mark == 'bit' else np.where(hands | body, 0x61, 0x21)
        old = np.roll(g, turn, 1) if turn else g                                      # (the same target of the frame beside it)
        again = g.copy(); again[..., 3] &= np.where(X % 3 == 0, 0xff, 0x3f).astype(np.uint8)   # (written again later, most of the mark gone)
        stencil = np.where(depth > .01 / 5, 0x80, 0).astype(np.uint8)                # (near things: a rival)
        notes = dict(frame=7, complete=True, refused=0, pipelines={}, signatures={}, buffers={}, draws=[],
                     camera=dict(valid=1, estimated=0 if camera else 1, inverted=1, jitter=[0, 0], mv_scale=[1, 1], projection=[1, 0, 0, 0, 0, 1.78, 0, 0, 0, 0, 0, -1, 0, 0, .01, 0],
                                 clip_to_prev=[1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 2 * turn / W if camera else 0, 0, 0, 1]))
        path = os.path.join(folder, name + '.fwp')
        probe.write(path, [(f'depth 0 0 {W} {H}', 19, depth), ('stencil tag', 19, stencil), (f'motion 0 0 {W} {H}', 34, mv), ('target 2 of 7 #0', 28, g), ('target 2 of 7 #1', 28, again)], notes)
        s = probe.Shot(path, '')
        for i, b in enumerate(x for x in s.blobs if x['what'].startswith('target')): b.update(state=0xC0 if i == 0 else 8, frame=7 - late)
        return Look(s)

    with tempfile.TemporaryDirectory() as d:
        def run(empty=True, log=quiet, **k):
            shots = [shot(d, 'a', 1, 9, **k), shot(d, 'bb', 2, 14, **k), shot(d, 'ccc', 1, 25, **k)]
            return search(shots + ([shot(d, 'dddd', 0, 9, **k)] if empty else []), log)
        right = lambda c: c is not None and c.key[0] == 'target2' and c.key[4] == 'a' and (c.mask, c.value) == (0x40, 0x40) and c.key[3] == 1
        none = lambda c: c is None
        verbose = print if '-v' in sys.argv else quiet
        checks = [('the bit, in the copy before it is written over', run(log=verbose), right),
                  ('...of the frame before', run(late=1), lambda c: right(c) and c.key[2] == 1),
                  ('...without the game\'s camera', run(camera=False), right),
                  ('...beside a person without it, standing', run(person='stands'), right),
                  ('...and walking', run(person='walks'), right),
                  ('nothing where the game marks nothing', run(mark=''), none),
                  ('a mark on people too, one standing in view', run(mark='people', person='stands'), none),
                  ('a mark on the weapon but not the hands', run(gun=True), none),
                  ('a cockpit that turns along, not marked', run(cockpit=True), none),
                  ('no shot with nothing held', run(empty=False), none),
                  ('too few shots', search([shot(d, 'a', 1), shot(d, 'bb', 2), shot(d, 'dddd', 0)], quiet), none),
                  ('the camera standing still', search([shot(d, 'e' * i, 1, 0) for i in range(1, 5)], quiet), none)]
        # Two frames' copies that the shots cannot tell apart (hardly any turn) must not be chosen between.
        twice = [shot(d, 'a', 1), shot(d, 'bb', 2), shot(d, 'ccc', 1), shot(d, 'dddd', 0)]
        for l in twice: l.shot.blobs.append(dict(next(b for b in l.shot.blobs if b['what'].startswith('target')), frame=6))
        checks.append(('two frames that do equally well', search(twice, quiet), none))
        both = [shot(d, 'a', 1, 9), shot(d, 'bb', 2, 14), shot(d, 'ccc', 1, 25), shot(d, 'dddd', 0, 9)]
        for l in both: l.shot.blobs.append(dict(next(b for b in l.shot.blobs if b['what'].startswith('target')), what='target 3 of 7 #0'))
        clear = [shot(d, 'a', 1), shot(d, 'bb', 2), shot(d, 'ccc', 1), shot(d, 'dddd', 0)]
        for l in clear:
            first = next(b for b in l.shot.blobs if b['what'].startswith('target'))
            l.shot.blobs += [dict(first, frame=6), dict(first, what='target 3 of 7 #0')]
        checks.append(('...but a plane that fits in one frame only is taken', search(clear, quiet), lambda c: c and c.key[0] == 'target3'))
        lines = []
        checks.append(('a second plane marked alike is named too', search(both, lines.append), lambda c: right(c) and any('as good: target3.a' in l for l in lines)))
        checks.append(('...and the signal as the ini takes it', run(late=1, log=lines.append), lambda c: any(l.strip() == 'AdapterFirstPersonSignal=target2.a:0x40:0x40:0:1' for l in lines)))
    bad = 0
    for name, c, ok in checks:
        print(('ok   ' if ok(c) else 'FAIL ') + name + ': ' + (text_of(c) if c else 'no proposal'))
        bad += not ok(c)
    return bad


if __name__ == '__main__':
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('shots', nargs='*'); a.add_argument('--ignore-camera', action='store_true'); a.add_argument('--self-test', action='store_true'); a.add_argument('-v', action='store_true')
    o = a.parse_args()
    if o.self_test: sys.exit(1 if self_test() else 0)
    if not o.shots: a.error('no shots given')
    search([Look(probe.Shot(p, ''), o.ignore_camera) for p in o.shots], print)
