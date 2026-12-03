"""One of K's disc picks (the Motion Viewer's game/<file>/<entry>: a motion from one of the disc's em*.dat) made into playable
Olivia's motion for one of Gene's pl00 entries (K, Dec 3: his evades, hit reactions and two contextual moves).

    python -I tools/models/disc_pick.py <em.dat> <entry> <pl00.dat> <slot> <out dir> <name>
        [--map new:old,...] [--smooth 0] [--seq-map his:new,...] [--steps] [--tolerance 0.004]

MOT: the disc motion on a new clock. --map: anchors from the new motion's frames to the clip's (whole frames,
increasing; the first new frame 0, the last the new last frame; the old ones may start after 0 (a trimmed start) and
end before the clip's last frame), straight between them, the corners rounded by a Gaussian of --smooth frames (0: none,
the anchors exact). Default: the clip as it is. Every channel is sampled from its own curves at the old time each new
frame maps to and fitted again (npc_motion.fit_channel, olivia_taunt's tolerance); bones, channels and flags (the IK
flag on 18 / 22) as they were, her root (travel) hers, from 0 at the new frame 0. Bones 27 / 28 (the parts camera) are Gene's records for that
slot byte for byte (gene_camera.py; none when he keys none); the jaw (26) hers, or a constant 0 as the port's asLoop
adds it.
SEQ: Gene's (slot + 1, and slot + 2 / + 3 when they are SEQs too: his glowing / unleashed ones) byte for byte, every
frame field (speed / attack first and last, sound frame, effect frame) through --seq-map: anchors from his frames to the
new motion's (default 0:0 and his last : the new last), straight between them, rounded to whole frames; a field at his
frame count (a window to his end) goes to the new frame count. The extra SEQs are written (<name>.2.seq, <name>.3.seq)
only when the map is not the identity (his clock kept: his files as they are).
--mirror: the clip reflected across her centre plane (K's standing rule, Dec 2: she strikes with Gene's limb; the
viewer cannot mirror a disc clip): left and right bones swapped (5-10 <-> 11-16, 18-21 <-> 22-25, by her skeleton's
rest offsets), translation x and rotation y / z negated (her bones carry no rest rotation: S R S, S = diag(-1, 1, 1),
is Euler (x, -y, -z)), the root's too.
--settle-root dx:dz: her root moved by that much (m) over the settle, eased the same way (a foot kept planted).
--his-root: his root records (travel, turn) in place of hers (his frame count only): the standing rule for techniques.
--own-hits: her clip's hit rows (attack params with bit 1 or 2) on the new clock in place of his hit rows, row for row
(their params his); the counts must match.
--steps: his footstep sounds (id 70), in order, on her own clip's footsteps instead (the enemies' id 170 rows of the
clip's SEQ, entry + 1, through --map backwards); the counts must match.
"""
import os, struct, sys
import numpy as np
from scipy.ndimage import gaussian_filter1d
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gamemodel import dat_read
from mot import Mot
from npc_motion import fit_channel, write_mot
import seq as S
import gene_camera as GC


PAIR = {a: b for x, y in ((5, 11), (6, 12), (7, 13), (8, 14), (9, 15), (10, 16), (18, 22), (19, 23), (20, 24), (21, 25)) for a, b in ((x, y), (y, x))}


def anchors(text):
    return [tuple(int(x) for x in p.split(':')) for p in text.split(',') if p]


def clock(amap, n_new, sigma):
    new = [a for a, _ in amap]; old = [b for _, b in amap]
    if new[0] != 0 or new[-1] != n_new - 1 or any(np.diff(new) <= 0) or any(np.diff(old) <= 0):
        raise SystemExit('--map: increasing anchors from 0:<a> to <new last>:<b>')
    f = np.arange(n_new, dtype=float)
    t = np.interp(f, new, old)
    if sigma > 0:
        pad = int(4 * sigma) + 1
        lo = old[0] + (old[1] - old[0]) / (new[1] - new[0]) * np.arange(-pad, 0, dtype=float)
        hi = old[-1] + (old[-1] - old[-2]) / (new[-1] - new[-2]) * np.arange(1, pad + 1, dtype=float)
        t = gaussian_filter1d(np.concatenate([lo, t, hi]), sigma)[pad:pad + n_new]
        t[0], t[-1] = float(old[0]), float(old[-1])
    if any(np.diff(t) <= 0):
        raise SystemExit('--map: the clock must move forwards')
    return t


def remap_seq(data, fwd, n_his, n_new):
    b = bytearray(data)
    def m(v):
        return n_new if v >= n_his else int(round(fwd(v)))
    rows = S.read(data)
    for r in rows['speed'] + rows['attack']:
        struct.pack_into('<HH', b, r['at'], m(r['first']), m(r['last']))
    for r in rows['sound']:
        struct.pack_into('<H', b, r['at'], m(r['frame']))
    for r in rows['effect']:
        struct.pack_into('<I', b, r['at'] + 4, m(r['frame']))
    return bytes(b)


def main(argv):
    a = argv[1:]
    opt = lambda k, d: (a.pop(a.index(k) + 1), a.remove(k))[0] if k in a else d
    amap = opt('--map', None); smap = opt('--seq-map', None)
    sigma = float(opt('--smooth', 0)); tol = float(opt('--tolerance', 0.004))
    steps = '--steps' in a
    if steps:
        a.remove('--steps')
    mirror = '--mirror' in a
    if mirror:
        a.remove('--mirror')
    settle = opt('--settle', None); sroot = opt('--settle-root', None)
    his_root = '--his-root' in a
    if his_root:
        a.remove('--his-root')
    own_hits = '--own-hits' in a
    if own_hits:
        a.remove('--own-hits')
    em_path, entry, pl_path, slot, out_dir, name = a[0], int(a[1]), a[2], int(a[3]), a[4], a[5]
    em = dat_read(open(em_path, 'rb').read()); pl = dat_read(open(pl_path, 'rb').read())
    if em[entry][0] != 'MOT' or pl[slot][0] != 'MOT' or pl[slot + 1][0] != 'SEQ':
        raise SystemExit('not a MOT (+ SEQ) at those entries')
    clip, his = em[entry][1], pl[slot][1]
    C, H = Mot(clip), Mot(his)
    amap = anchors(amap) if amap else [(0, 0), (C.frame_count - 1, C.frame_count - 1)]
    n = amap[-1][0] + 1
    if amap[-1][1] > C.frame_count - 1:
        raise SystemExit('--map: the clip has %d frames' % C.frame_count)
    t = clock(amap, n, sigma)
    ns, goal = 0, {}
    if settle:
        sf, se, ns = settle.split(':'); ns = int(ns)
        G = Mot(dat_read(open(sf, 'rb').read())[int(se)][1])
        goal = {(r.bone, r.component): r.sample(0.0) for r in G.records if not r.sentinel}
    N = n + ns
    ease = lambda k: (k / ns) ** 2 * (3 - 2 * k / ns)
    shift = dict(zip((0, 2), map(float, sroot.split(':')))) if sroot else {}
    recs = []
    for r in C.records:
        if r.sentinel or r.bone in GC.CAMERA or (his_root and r.bone == 255):
            continue
        sign = -1.0 if mirror and r.component in (0, 4, 5) else 1.0
        ob = PAIR.get(r.bone, r.bone) if mirror else r.bone
        v = sign * np.array([r.sample(float(x)) for x in t])
        if r.bone == 255 and r.constant is None:
            v = v - v[0]                 # her root from 0 at the new frame 0 (a trimmed start moved it)
        if ns:
            last = v[-1]; g = goal.get((ob, r.component), last) if ob != 255 else last + shift.get(r.component, 0.0)
            if r.component >= 3:
                g = last + (g - last + np.pi) % (2 * np.pi) - np.pi
            v = np.concatenate([v, [last + (g - last) * ease(k) for k in range(1, ns + 1)]])
        rec = ('const', float(v[0])) if np.ptp(v) == 0.0 else fit_channel(v, False, tol)
        recs.append((ob, r.component, r.flags, rec))
    if not any(r[0] == 26 and r[1] == 3 for r in recs):
        recs.append((26, 3, 0, ('const', 0.0)))
    if his_root:
        if H.frame_count != N:
            raise SystemExit('--his-root: his %d frames, the new motion %d' % (H.frame_count, N))
        recs += GC.records(his, lambda b: b == 255)
    recs.sort(key=lambda r: (-1 if r[0] == 255 else r[0], r[1]))
    # SEQ map (his frames -> the new ones); his parts camera on it.
    n_his = H.frame_count
    smap = anchors(smap) if smap else [(0, 0), (n_his - 1, N - 1)]
    sx = [p for p, _ in smap]; sy = [q for _, q in smap]
    if sx[0] != 0 or sx[-1] != n_his - 1 or sy[0] != 0 or sy[-1] != N - 1 or any(np.diff(sx) <= 0) or any(np.diff(sy) <= 0):
        raise SystemExit('--seq-map: increasing anchors from 0:0 to %d:%d' % (n_his - 1, N - 1))
    identity = n_his == N and all(p == q for p, q in smap)
    if identity:
        recs += GC.records(his, lambda b: b in GC.CAMERA)
    else:
        th = np.interp(np.arange(N, dtype=float), sy, sx)
        for r in H.records:
            if not r.sentinel and r.bone in GC.CAMERA:
                recs.append((r.bone, r.component, r.flags, ('const', r.constant) if r.constant is not None else
                             fit_channel(np.array([r.sample(float(x)) for x in th]), False, tol)))
    recs.sort(key=lambda r: (-1 if r[0] == 255 else r[0], r[1]))
    mot = write_mot(N, C.loop, recs)
    check = Mot(mot)
    err = 0.0
    live = {(r.bone, r.component): r for r in C.records if not r.sentinel}
    for r in check.records:
        k = (PAIR.get(r.bone, r.bone) if mirror else r.bone, r.component)
        if r.sentinel or r.bone in GC.CAMERA or k not in live or (his_root and r.bone == 255):
            continue
        sign = -1.0 if mirror and r.component in (0, 4, 5) else 1.0
        z = live[k].sample(float(t[0])) if r.bone == 255 and live[k].constant is None else 0.0
        err = max(err, max(abs(r.sample(float(f)) - sign * (live[k].sample(float(t[f])) - z)) for f in range(n)))
    # SEQ: his, on the new clock.
    fwd = lambda v: float(np.interp(v, sx, sy))
    seqs = [remap_seq(pl[slot + 1][1], fwd, n_his, N)]
    for k in (2, 3):
        if slot + k < len(pl) and pl[slot + k][0] == 'SEQ' and all(pl[slot + j][0] == 'SEQ' for j in range(1, k)):
            seqs.append(None if identity else remap_seq(pl[slot + k][1], fwd, n_his, N))
    if own_hits:   # her clip's hit rows (bits 1 / 2) on the new clock in place of his, row for row
        back = lambda f: int(np.argmin(np.abs(t - f)))
        hers = sorted((x['first'], x['last']) for x in S.read(em[entry + 1][1])['attack'] if struct.unpack('<I', bytes(x['params']))[0] & 3)
        for i, sq in enumerate(seqs):
            if sq is None:
                continue
            b = bytearray(sq); rows = sorted((r for r in S.read(sq)['attack'] if struct.unpack('<I', bytes(r['params']))[0] & 3), key=lambda r: r['first'])
            if len(rows) != len(hers):
                raise SystemExit('--own-hits: his %d hit rows, her clip %d' % (len(rows), len(hers)))
            for r, (f0, f1) in zip(rows, hers):
                struct.pack_into('<HH', b, r['at'], back(f0), back(f1))
            seqs[i] = bytes(b)
    if steps:
        back = lambda f: int(np.argmin(np.abs(t - f)))
        hers = sorted(back(r['frame']) for r in S.read(em[entry + 1][1])['sound'] if r['sound'] == 170 and amap[0][1] <= r['frame'] <= amap[-1][1])
        b = bytearray(seqs[0]); rows = [r for r in S.read(bytes(b))['sound'] if r['sound'] == 70]
        if len(rows) != len(hers):
            raise SystemExit('--steps: his %d footsteps, her clip %d' % (len(rows), len(hers)))
        for r, f in zip(sorted(rows, key=lambda r: r['frame']), hers):
            struct.pack_into('<H', b, r['at'], f)
        seqs[0] = bytes(b)
    os.makedirs(out_dir, exist_ok=True)
    open(os.path.join(out_dir, name + '.mot'), 'wb').write(mot)
    open(os.path.join(out_dir, name + '.seq'), 'wb').write(seqs[0])
    for k, s in enumerate(seqs[1:], 2):
        if s is not None:
            open(os.path.join(out_dir, '%s.%d.seq' % (name, k)), 'wb').write(s)
    def show(d):
        r = S.read(d)
        return 'speed %s sound %s attack %s effect %s' % ([(x['first'], x['last'], round(x['multiplier'], 2)) for x in r['speed']],
                                                         [(x['frame'], x['sound']) for x in r['sound']],
                                                         [(x['first'], x['last'], hex(struct.unpack('<I', bytes(x['params']))[0])) for x in r['attack']],
                                                         [x['frame'] for x in r['effect']])
    print('%s: clip %d frames -> %d%s (map %s, smooth %g), his %d; max curve error %.4f; camera: his %d records' % (
        name, C.frame_count, N, (', mirrored' if mirror else '') + (', settled %d frames' % ns if ns else ''), ','.join('%d:%d' % p for p in amap), sigma, n_his, err,
        sum(1 for r in recs if r[0] in GC.CAMERA)))
    print('  clip time at new frames: %s' % ' '.join('%d:%.1f' % (f, t[f]) for f in range(0, n, max(1, n // 12))))
    print('  his  %s' % show(pl[slot + 1][1]))
    for k, s in enumerate(seqs):
        print('  new%s %s' % ('' if k == 0 else '.%d' % (k + 1), show(s) if s is not None else '(his, as is)'))


if __name__ == '__main__':
    main(sys.argv)
