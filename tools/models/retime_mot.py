"""A MOT + SEQ played on a new clock (K, Dec 2: her third taunt's hip-cock faster and its pause halved).

    python -I tools/models/retime_mot.py <in.mot> <in.seq> <out.mot> <out.seq> --map <out:in>,<out:in>,...
        [--smooth 2] [--tolerance 0.004]

--map: anchors from the new motion's frames to the old one's (both whole frames; the first 0:0, the last the new last
frame : the old last frame), joined by straight lines (a constant speed between two anchors), the corners rounded by a
Gaussian of --smooth frames (2; the lines stay exact away from them), so the speed changes over a few frames. Every
channel is sampled from its own curves at the old time each new frame maps to and fitted again (npc_motion.fit_channel,
the tolerance olivia_taunt.py builds with); bones, channels and flags (the IK flag on 18 / 22) stay as they were.
SEQ: sounds and the hand-shape windows move with the clock; the taunt's own windows (olivia_taunt.py: 0x50 the whole
motion, 0x20 from CANCEL, 0x01 the anger at ANGER, Gene's frames) keep their start, a window to the old end runs to the
new end.
"""
import os, struct, sys
import numpy as np
from scipy.ndimage import gaussian_filter1d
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


if __name__ == '__main__':
    main(sys.argv)
