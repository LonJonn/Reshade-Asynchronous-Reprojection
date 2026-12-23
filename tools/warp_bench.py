"""E049: jobs and scores for warp_bench.exe (tests/warp_bench.cpp).

The captures' cameras hold no position or direction; those come from the sources.csv of the same session (by game frame number).
Everything is written to --out, never into the repository.

  python tools/warp_bench.py reproduce --lab <FrameWarp folder> --out <folder>

reproduce: S.T.A.L.K.E.R. 2's capture 8 warped to the camera outputs.csv recorded for it, against the picture the presenter showed.
"""
import argparse, csv, os, struct, subprocess, time
import numpy as np

W, H, DW, DH = 3440, 1440, 1720, 720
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
    def __init__(self, lab, session=SESSION):
        self.dir = f'{lab}/{session}'
        self.basis = {}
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
        f.write(f'size {W} {H} {DW} {DH}\n' + '\n'.join(lines) + '\n')
    exe = exe or os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'build', 'Release', 'warp_bench.exe')
    lock = os.environ.get('FW_GPU_LOCK')
    while lock:
        try:
            os.mkdir(lock)
            break
        except FileExistsError:
            time.sleep(2)
    try:
        p = subprocess.run([exe, '--latewarp-dir', f'{lab}/Data/dependencies/latewarp/310.7', '--out', out, '--job', job], capture_output=True, text=True, timeout=240)
    finally:
        if lock:
            os.rmdir(lock)
    with open(f'{out}/bench.log', 'w') as f:
        f.write(p.stdout + p.stderr)
    if p.returncode or 'DONE' not in p.stdout:
        raise SystemExit(f'warp_bench failed ({p.returncode}):\n{p.stdout[-2000:]}{p.stderr[-2000:]}')
    return p.stdout


def psnr(d):
    return -10 * np.log10(max(float((d ** 2).mean()), 1e-12))


def reproduce(a):
    s = Session(a.lab)
    yaw, pitch = s.refreshes(s.number(8, 'current'))[0]
    print(run(a.lab, a.out, ['mask 0 0', s.frame(8, 'prev2'), 'warp skip 0.01 0 discard', s.frame(8, 'prev'), 'warp skip 0.01 0 discard', s.frame(8, 'current'),
                             f'warp old {yaw} {pitch}', 'mask 1 1', s.frame(8, 'current'), f'warp new {yaw} {pitch}', 'dump ui 26']))
    shown = load(f'{s.dir}/captures/capture_8_output.f16')[..., :3]
    still = load(f'{s.dir}/captures/capture_8_frame.f16')[..., :3]
    print(f'capture 8, yaw {yaw:.5f} pitch {pitch:.5f} rad. Against the picture the presenter showed (values 0-1):')
    for name, p in (('the game frame, not warped', still), ('bench, mask before 227070a', load(a.out + '/old.f16')[..., :3]), ('bench, mask of 227070a', load(a.out + '/new.f16')[..., :3])):
        d = np.abs(p - shown).max(2)
        print(f'  {name:28s} mean {d.mean():.5f}  PSNR {psnr(p - shown):.1f} dB  over 0.02: {(d > .02).mean() * 100:.3f}%  identical: {(d == 0).mean() * 100:.1f}%')


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('what', choices=['reproduce'])
    p.add_argument('--lab', required=True)
    p.add_argument('--out', required=True)
    a = p.parse_args()
    globals()[a.what](a)
