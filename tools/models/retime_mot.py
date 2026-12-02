"""A MOT + SEQ played on a new clock (K, Dec 2: her third taunt's hip-cock faster and its pause halved).

    python -I tools/models/retime_mot.py <in.mot> <in.seq> <out.mot> <out.seq> --map <out:in>,<out:in>,...
        [--smooth 2] [--tolerance 0.004]
    python -I tools/models/retime_mot.py <in.mot> <in.seq> <out.mot> <out.seq> --repeat <a>:<b>[:<count>]
        [--fade 6] [--loop 0|1] [--open <k>] [--tolerance 0.004]
    python -I tools/models/retime_mot.py <in.mot> <in.seq> <out.mot> <out.seq> --cycle <a>:<b> [--lead] [--tolerance 0.004]

--map: anchors from the new motion's frames to the old one's (both whole frames; the first 0:0, the last the new last
frame : the old last frame), joined by straight lines (a constant speed between two anchors), the corners rounded by a
Gaussian of --smooth frames (2; the lines stay exact away from them), so the speed changes over a few frames. Every
channel is sampled from its own curves at the old time each new frame maps to and fitted again (npc_motion.fit_channel,
the tolerance olivia_taunt.py builds with); bones, channels and flags (the IK flag on 18 / 22) stay as they were.
--repeat: frames a..b-1 played count (1) more times after themselves (K, Dec 2: her cross jumps twice per play); at
each seam (b -> a) the next --fade frames go over from b's continuation to a's (channel values blended linearly), so
pick a and b with near poses. --loop sets the MOT's loop flag (default: the input's). --open k: the first k frames
go over from the last frame's pose (rotations slerped, eased), so a loop of it wraps without a jump.
--cycle: frames a..b as a loop (flagged; b's pose = a's): what is left of the difference between them (rotations the
short way round) spread evenly over the cycle (K, Dec 2: the cross jumps as her unleashed idle); sounds in a..b-1
moved to the loop's frames (a step's second row within 4 frames after another, round the seam, dropped), windows
clipped to it. --lead (with --cycle): frames 0..a-1 kept before the loop as its way in, the clip's own frames gone over
from its last frame's pose (rotations slerped, eased; --open's way), so a motion that starts in her idle pose runs into
the loop; the loop is a..b (b's pose = a's: the port puts the clock back to a, not 0, at each wrap: olivia_player's
kUnleashedLead; K, Dec 2: the cross jumps as her unleashed idle, jumping on without a stop).
SEQ: sounds and the hand-shape windows move with the clock (--repeat: the rows in a..b are repeated too); the taunt's own windows (olivia_taunt.py: 0x50 the whole
motion, 0x20 from CANCEL, 0x01 the anger at ANGER, Gene's frames) keep their start, a window to the old end runs to the
new end.
"""
import math, os, struct, sys
import numpy as np
from scipy.ndimage import gaussian_filter1d
from scipy.spatial.transform import Rotation as Rot, Slerp
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mot import Mot
from npc_motion import fit_channel, write_mot
import olivia_taunt as OT

TAUNT_BITS = (0x50, 0x20, 0x01)


def read_seq(b):
    so, sc, ao, ac = struct.unpack_from('<4H', b, 0x0C)
    sounds = [struct.unpack_from('<HH', b, so + 12 * i) for i in range(sc)]
    attacks = [struct.unpack_from('<HHI', b, ao + 8 * i) for i in range(ac)]
    return sounds, attacks


def main(argv):
    args = argv[1:]
    opt = lambda k, d: (args.pop(args.index(k) + 1), args.remove(k))[0] if k in args else d
    tol = float(opt('--tolerance', 0.004)); sigma = float(opt('--smooth', 2))
    rep = opt('--repeat', None); fade = int(opt('--fade', 6)); loop = opt('--loop', None); opening = opt('--open', 0)
    if rep is not None:
        return repeat(args, [int(x) for x in rep.split(':')], fade, tol, loop, int(opening))
    cyc = opt('--cycle', None)
    if cyc is not None:
        lead = '--lead' in args
        if lead:
            args.remove('--lead')
        return cycle(args, [int(x) for x in cyc.split(':')], tol, lead)
    anchors = [tuple(int(x) for x in p.split(':')) for p in opt('--map', '').split(',') if p]
    in_mot, in_seq, out_mot, out_seq = args[:4]
    M = Mot(open(in_mot, 'rb').read())
    old_n = M.frame_count
    new = [a for a, _ in anchors]; old = [b for _, b in anchors]
    if len(anchors) < 2 or new[0] != 0 or old[0] != 0 or old[-1] != old_n - 1 or any(np.diff(new) <= 0) or any(np.diff(old) <= 0):
        raise SystemExit('--map: increasing anchors from 0:0 to <new last>:%d' % (old_n - 1))
    n = new[-1] + 1
    f = np.arange(n, dtype=float)
    pad = int(4 * sigma) + 1
    ext = np.concatenate([old[0] + (old[1] - old[0]) / (new[1] - new[0]) * np.arange(-pad, 0, dtype=float),
                          np.interp(f, new, old),
                          old[-1] + (old[-1] - old[-2]) / (new[-1] - new[-2]) * np.arange(1, pad + 1, dtype=float)])
    t = gaussian_filter1d(ext, sigma)[pad:pad + n] if sigma > 0 else ext[pad:pad + n]
    t[0], t[-1] = 0.0, float(old_n - 1)
    if any(np.diff(t) <= 0):
        raise SystemExit('--map: the clock must move forwards')
    records = []
    for r in M.records:
        if r.sentinel:
            continue
        rec = ('const', r.constant) if r.constant is not None else fit_channel(np.array([r.sample(float(x)) for x in t]), False, tol)
        records.append((r.bone, r.component, r.flags, rec))
    mot = write_mot(n, M.loop, records)
    check = Mot(mot)
    # The new curves against the old ones at the mapped times.
    err = max(abs(a.sample(float(f)) - b.sample(float(t[f]))) for a, b in zip((x for x in check.records if not x.sentinel), (x for x in M.records if not x.sentinel)) for f in range(n))
    back = lambda f: int(np.argmin(np.abs(t - f)))  # the new frame nearest an old one
    sounds, attacks = read_seq(open(in_seq, 'rb').read())
    sounds2 = [(back(f), sid) for f, sid in sounds]
    attacks2 = []
    for a, b, bits in attacks:
        if bits in TAUNT_BITS:
            attacks2.append((min(a, n), n if b >= old_n else min(b, n), bits))
        else:
            attacks2.append((back(a), n if b >= old_n else back(b), bits))
    open(out_mot, 'wb').write(mot)
    open(out_seq, 'wb').write(OT.write_seq(n, sounds2, attacks2))
    print('%d -> %d frames (map %s); max curve error %.4f; speed %s' % (old_n, n, ','.join('%d:%d' % p for p in anchors), err, ' '.join('%.2f' % v for v in np.diff(t)[::4])))
    print('sounds %s -> %s' % (sounds, sounds2))
    print('windows %s -> %s' % ([(a, b, hex(p)) for a, b, p in attacks], [(a, b, hex(p)) for a, b, p in attacks2]))


def repeat(args, rep, fade, tol, loop, opening=0):
    in_mot, in_seq, out_mot, out_seq = args[:4]
    M = Mot(open(in_mot, 'rb').read())
    old_n = M.frame_count
    a, b = rep[0], rep[1]; count = rep[2] if len(rep) > 2 else 1
    if not (0 <= a < b < old_n) or count < 1:
        raise SystemExit('--repeat a:b[:count] with 0 <= a < b < %d' % old_n)
    L = b - a
    # Each new frame: (the old frame it shows, the old frame playing without the repeat, the weight of the first).
    frames = [(float(f), float(f), 1.0) for f in range(b)]
    for k in range(count):
        for i, f in enumerate(range(a, b)):
            w = min(1.0, (i + 1) / float(fade + 1)) if fade > 0 else 1.0
            frames.append((float(f), float(min(b + i, old_n - 1)), w))
    frames += [(float(f), float(f), 1.0) for f in range(b, old_n)]
    n = len(frames)
    records = []
    live = [r for r in M.records if not r.sentinel]
    V = {(r.bone, r.component): np.array([w * r.sample(t) + (1.0 - w) * r.sample(u) for t, u, w in frames])
         for r in live if r.constant is None}
    if opening > 0:
        # --open k: the first k frames from the last frame's pose (rotations slerped, eased), so a loop of it wraps from
        # its end straight into its start (K, Dec 2: her cross jumps as the unleashed idle).
        k = min(opening, n - 1)
        ease = lambda x: x * x * (3.0 - 2.0 * x)
        for bone in sorted({r.bone for r in live}):
            have = [c for c in (3, 4, 5) if (bone, c) in V]
            if have:
                e = lambda f: [V[(bone, c)][f] if (bone, c) in V else next((r.constant for r in live if r.bone == bone and r.component == c), 0.0) or 0.0 for c in (3, 4, 5)]
                end = Rot.from_euler('xyz', e(n - 1))
                out = []
                for i in range(k):
                    out.append(Slerp([0.0, 1.0], Rot.concatenate([end, Rot.from_euler('xyz', e(i))]))(ease(i / float(k))).as_euler('xyz'))
                for j, c in enumerate((3, 4, 5)):
                    if (bone, c) in V:
                        col = np.array([o[j] for o in out] + list(V[(bone, c)][k:]))
                        V[(bone, c)] = np.unwrap(col)
            for c in (0, 1, 2):
                if (bone, c) in V:
                    v = V[(bone, c)]
                    for i in range(k):
                        v[i] = v[-1] + (v[i] - v[-1]) * ease(i / float(k))
    records = []
    for r in live:
        if r.constant is not None:
            records.append((r.bone, r.component, r.flags, ('const', r.constant))); continue
        records.append((r.bone, r.component, r.flags, fit_channel(V[(r.bone, r.component)], False, tol)))
    mot = write_mot(n, M.loop if loop is None else int(loop), records)
    shift = lambda f: f if f < b else f + count * L
    sounds, attacks = read_seq(open(in_seq, 'rb').read())
    sounds2 = sorted([(shift(f), sid) for f, sid in sounds] + [(f + k * L, sid) for k in range(1, count + 1) for f, sid in sounds if a <= f < b])
    attacks2 = [(shift(x), old_n + count * L if y >= old_n else shift(y), bits) for x, y, bits in attacks]
    open(out_mot, 'wb').write(mot)
    open(out_seq, 'wb').write(OT.write_seq(n, sounds2, attacks2))
    print('%d -> %d frames (%d..%d x%d more, fade %d); loop %d' % (old_n, n, a, b - 1, count, fade, Mot(mot).loop))
    print('sounds %s -> %s' % (sounds, sounds2))
    print('windows %s -> %s' % ([(x, y, hex(p)) for x, y, p in attacks], [(x, y, hex(p)) for x, y, p in attacks2]))


def cycle(args, ab, tol, lead=False):
    in_mot, in_seq, out_mot, out_seq = args[:4]
    M = Mot(open(in_mot, 'rb').read())
    a, b = ab
    if not (0 <= a < b < M.frame_count) or (lead and a < 2):
        raise SystemExit('--cycle a:b with 0 <= a < b < %d (--lead: a >= 2)' % M.frame_count)
    n = b - a + 1
    k = a if lead else 0  # the way in: frames 0..k-1, then the loop
    live = [r for r in M.records if not r.sentinel]
    V, worst = {}, 0.0
    for r in live:
        if r.constant is not None:
            continue
        d = r.sample(float(a)) - r.sample(float(b))
        if r.component >= 3:
            d = (d + math.pi) % (2 * math.pi) - math.pi
        worst = max(worst, abs(d))
        V[(r.bone, r.component)] = [r.sample(float(i)) for i in range(k)] + [r.sample(float(a + i)) + d * i / float(n - 1) for i in range(n)]
    if lead:
        # From the clip's last pose (where its fidget settles into her idle) over to its own frames by frame a.
        last = float(M.frame_count - 1)
        ease = lambda x: x * x * (3.0 - 2.0 * x)
        const = {(r.bone, r.component): r.constant for r in live if r.constant is not None}
        sample = {(r.bone, r.component): r for r in live}
        for bone in sorted({r.bone for r in live}):
            if any((bone, c) in V for c in (3, 4, 5)):
                e = lambda t: [sample[(bone, c)].sample(t) if (bone, c) in V else (const.get((bone, c)) or 0.0) for c in (3, 4, 5)]
                end = Rot.from_euler('xyz', e(last))
                out = [Slerp([0.0, 1.0], Rot.concatenate([end, Rot.from_euler('xyz', e(float(i)))]))(ease(i / float(k))).as_euler('xyz') for i in range(k)]
                for j, c in enumerate((3, 4, 5)):
                    if (bone, c) in V:
                        V[(bone, c)] = list(np.unwrap(np.array([o[j] for o in out] + V[(bone, c)][k:])))
            for c in (0, 1, 2):
                if (bone, c) in V:
                    v, end = V[(bone, c)], sample[(bone, c)].sample(last)
                    for i in range(k):
                        v[i] = end + (v[i] - end) * ease(i / float(k))
    records = []
    for r in live:
        if r.constant is not None:
            records.append((r.bone, r.component, r.flags, ('const', r.constant))); continue
        records.append((r.bone, r.component, r.flags, fit_channel(np.array(V[(r.bone, r.component)]), False, tol)))  # as olivia_taunt's loops
    mot = write_mot(k + n, 1, records)
    sounds, attacks = read_seq(open(in_seq, 'rb').read())
    sounds2 = [(f - a, sid) for f, sid in sounds if a <= f < b]
    # A step heard just before the seam is the one a cut-in-two pair's later row repeats after it: keep the earlier.
    sounds2 = [(f, sid) for f, sid in sounds2 if not any(0 < (f - g) % (n - 1) <= 4 for g, _ in sounds2)]
    sounds2 = [(f, sid) for f, sid in sounds if f < k] + [(f + k, sid) for f, sid in sounds2]
    attacks2 = [(0 if lead else max(x, a) - a, (min(y, b) - a if y < b else n) + k, bits) for x, y, bits in attacks if y > a and x < b]
    open(out_mot, 'wb').write(mot)
    open(out_seq, 'wb').write(OT.write_seq(k + n, sounds2, attacks2))
    print('%d frames: %s%d..%d as a %d-frame loop (frames %d..%d); largest difference spread %.3f'
          % (M.frame_count, '0..%d as the way in, ' % (k - 1) if lead else '', a, b, n, k, k + n - 1, worst))
    print('sounds %s; windows %s' % (sounds2, [(x, y, hex(p)) for x, y, p in attacks2]))


if __name__ == '__main__':
    main(sys.argv)
