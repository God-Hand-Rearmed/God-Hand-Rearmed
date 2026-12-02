"""Gene's parts camera into a motion of hers that stands in for one of his (K, Dec 2: her La Bomba left the screen one
colour).

    python -I tools/models/gene_camera.py <pl00.dat> <entry> <her.mot> [<out.mot>] [--lift <follow>]

Bones 27 and 28 of Gene's motions are the parts camera (claude/boobplex.md "The punish camera"): 27 the eye, 28 the
look-at (translations), 27's rot y the field of view, 28's the roll. A move that hands the view to the parts camera
(La Bomba, a roulette move; his Pimp Hand keys one too) looks through them; a motion of hers built with 27 / 28 at 0 and
no field of view gives the camera an eye on its look-at and a zero-wide view. This puts his 27 / 28 records in place of
hers, byte for byte (his curve blocks as they are; his clock: her attacks run on his frame count), every other record of
hers as it was; where he keys no 27 / 28, hers stay. Out = in when no out is given.
--lift f (K, Dec 2: La Bomba, "try with the last camera Claude had implemented"): 5c1baf8's camera lift (camera.cpp
setCameraLift: the look point and the eye raised by f x how far her hips are above where they are at the motion's frame
0, at most 1 m) put on his parts camera itself, since La Bomba is seen through it, not the player camera: 27's and 28's
y each frame + f x max(0, her hips y - her hips y at frame 0), fitted again (0.002 m); his other camera channels as
they are. His La Bomba barely leaves the ground (hips 1.08 -> 1.11 m), hers leaps (1.81 m at frame 18). build_attack.py (the notes' k-pc/motion-viewer) does the same as it builds.
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mot import Mot
from npc_motion import write_mot
from gamemodel import dat_read

CAMERA = (27, 28)


def records(data, keep):
    """(bone, component, flags, rec) of every record of `data` whose bone `keep` takes, as they are (raw curve blocks)."""
    M = Mot(data)
    out = []
    for r in M.records:
        if r.sentinel or not keep(r.bone):
            continue
        rec = ('const', r.constant) if r.constant is not None else ('raw', r.channel, r.curve_count, data[r.payload:r.payload + 12 + 4 * r.curve_count])
        out.append((r.bone, r.component, r.flags, rec))
    return out


def with_his_camera(his, hers):
    H, M = Mot(his), Mot(hers)
    if H.frame_count != M.frame_count:
        raise SystemExit('his motion has %d frames, hers %d: the camera is keyed on his clock' % (H.frame_count, M.frame_count))
    cam = records(his, lambda b: b in CAMERA)
    if not cam:
        return hers  # he keys none: hers stay (her 0s; a part with no record keeps what it had, not 0)
    recs = records(hers, lambda b: b not in CAMERA) + cam
    recs.sort(key=lambda r: (r[0] if r[0] != 255 else -1, r[1]))
    return write_mot(M.frame_count, M.loop, recs)


def lift_camera(mot, follow):
    """--lift: his eye / look-at y (27.1 / 28.1) raised by follow x her hips' rise above frame 0 (capped at 1 m)."""
    import numpy as np
    from npc_motion import fit_channel
    M = Mot(mot)
    n = M.frame_count
    hips = next(r for r in M.records if not r.sentinel and r.bone == 0 and r.component == 1)
    h0 = hips.sample(0.0)
    up = [min(1.0, follow * max(0.0, hips.sample(float(f)) - h0)) for f in range(n)]
    recs = records(mot, lambda b: True)
    out = []
    for b, c, fl, rec in recs:
        if b in CAMERA and c == 1:
            r = next(x for x in M.records if not x.sentinel and x.bone == b and x.component == c)
            rec = fit_channel(np.array([r.sample(float(f)) + up[f] for f in range(n)]), False, 0.002)
        out.append((b, c, fl, rec))
    return write_mot(n, M.loop, out), max(up)


def main(argv):
    lift = None
    if '--lift' in argv:
        i = argv.index('--lift'); lift = float(argv[i + 1]); argv = argv[:i] + argv[i + 2:]
    if len(argv) < 4:
        print(__doc__); return 1
    pl, entry, src = argv[1], int(argv[2]), argv[3]
    out = argv[4] if len(argv) > 4 else src
    ents = dat_read(open(pl, 'rb').read())
    if ents[entry][0] != 'MOT':
        raise SystemExit('entry %d is not a MOT' % entry)
    his, hers = ents[entry][1], open(src, 'rb').read()
    mot = with_his_camera(his, hers)
    if mot is hers:
        print('%s: he keys no parts camera; unchanged' % os.path.basename(src)); return 0
    # Check: hers unchanged off the camera, his on it, at every frame.
    A, B, C = Mot(mot), Mot(hers), Mot(his)
    val = lambda M: {(r.bone, r.component): r for r in M.records if not r.sentinel}
    a, b, c = val(A), val(B), val(C)
    n = A.frame_count
    for k, r in a.items():
        ref = c[k] if k[0] in CAMERA else b[k]
        if any(r.sample(float(f)) != ref.sample(float(f)) for f in range(n)):
            raise SystemExit('channel %s differs from its source' % (k,))
    gone = [k for k in b if k[0] not in CAMERA and k not in a] + [k for k in c if k[0] in CAMERA and k not in a]
    if gone:
        raise SystemExit('channels lost: %s' % gone)
    if lift is not None:
        mot, top = lift_camera(mot, lift)
        L = Mot(mot)
        for r in L.records:  # off the camera's y, the lifted motion = the unlifted one
            if not r.sentinel and not (r.bone in CAMERA and r.component == 1):
                ref = a[(r.bone, r.component)]
                if any(r.sample(float(f)) != ref.sample(float(f)) for f in range(n)):
                    raise SystemExit('--lift changed channel %s' % ((r.bone, r.component),))
        print('lifted his eye / look-at by up to %.2f m (follow %g)' % (top, lift))
    open(out, 'wb').write(mot)
    cam = sorted(k for k in a if k[0] in CAMERA)
    print('%s: %d frames; camera channels %s (his: %s)' % (os.path.basename(out), n, cam,
          ', '.join('%d.%d %s' % (k[0], k[1], 'const %.3f' % c[k].constant if c[k].constant is not None else '%d keys' % len(c[k].keys)) for k in cam) or 'none'))


if __name__ == '__main__':
    sys.exit(main(sys.argv))
