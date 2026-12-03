"""Playable Olivia's taunts (K, Nov 30), fidgets and loops (K, Dec 1): an FBX clip -> a MOT on her 30-bone skeleton
laid out like Gene's taunts (pl00 139 / 551: the same bones and channels) + its SEQ. olivia_player_build puts them in
place of his (resources/olivia/*.mot / *.seq; claude/later.md "Olivia's taunts", claude/olivia-locomotion.md).

    python -I tools/models/olivia_taunt.py <clip.fbx> <extracted em/ema0.dat> <out.mot> <out.seq>
        [--kind taunt|fidget|loop|walk] [--voice <sound id> --voice-frame <frame>] [--upright] [--trim <a>:<b>]
        [--stance <extracted em/em00.dat>] [--settle] [--carry] [--lead] [--out-as-in] [--times <n>] [--no-upright] [--slide]
        [--cycle <a>:<b>] [--speed <m/s>] [--reverse]
        [--tolerance 0.004]
        [--report <hands.txt>]

--kind taunt (the default): the taunt's windows below. fidget: a one-off in the idle (Gene's pl00 173 slot): no windows,
only the hands and footsteps. loop: as fidget, the MOT flagged as a loop (her hurt idle; the clip must loop seamlessly).
walk: a walk / run / back-pedal loop that travels on the root (walk_loop; --cycle a:b the clip's frames, --speed an
in-place clip's speed, --reverse played backwards: a back-pedal): the build matches its pace to Gene's
(olivia_player_build, Loop::match).
--trim a:b keeps the clip's frames a..b (at 30 FPS): a fidget without the clip's still pose at its ends (K, Dec 1).
--stance: her legs step from her idle's stance into the clip's at its start and back at its end (stance_steps).
--settle (with --stance): the clip plays to its end, then she settles into her idle (settle) instead.
--lead (with --stance): frames added before the clip in which she goes over from her idle into its first pose (lead_in:
settle's way, backwards) instead of stance_steps changing its first frames (K, Dec 2: a blend in or out must not take
any of the clip's frames).
--out-as-in (with --lead --settle): a clip that ends on its first frame (within 0.01) goes out the way it came in,
backwards (K, Dec 3: Snake Dance).
--carry (with --settle): the settle starts moving as the clip ends, slowing (settle's carry), for a clip that stops
mid-move.
--times n (fidget): the whole clip played n times (its last frame must be its first: each repeat starts at its frame
1), nothing cut (K, Dec 2: the cross jumps twice).
Fidgets and loops are made upright (upright_ends, K Dec 2: "straightening her out as a standard element of importing"
the Mixamo clips: Excited ended tilted, so the step out looked awkward): the clip's mean sideways lean taken off, and a
fidget's first and last second eased to its own lean there, so she stands straight where she goes in and out (a loop:
the mean only, the seam kept). --no-upright: as the clip.
--slide: a foot that lifts slides instead, slower (slide_steps). Toes stay on the floor where the clip's are, no
higher than flat there.
resources/olivia: threatening (--voice 230 --voice-frame 24 --upright), loser (--voice 218 --voice-frame 19),
crazy_gesture (taunt, no voice; then retime_mot.py --map 0:0,21:31,28:45,132:150: the hip-cock x1.5, the pause
halved, K Dec 2), look_around / injured_fidget (fidget), injured_idle (loop); rounds 2-3 (K, Dec 1; the
commands: the notes' k-pc/olivia-locomotion/build_round2.sh): walk, gauge_walk, run (--cycle 172:214), sprint, back /
gauge_back (--reverse), hurt_walk, hurt_run, hurt_back, hurt_back_walk (walk); fidget_angry, fidget_thinking,
gauge_fidget_dance (fidget --stance, all but thinking --settle). K, Dec 2 (the notes' claude/motion-viewer.md "Round
10"): fidget_excited ("Normal - Fidget - Excited", once gauge_fidget_excited) and gauge_fidget_jumps (K's "Cross Jumps"
with --times 2) --kind fidget --stance --lead --settle; unleashed_idle = K's "Cross Jumps Rotation" --kind loop.

Needs Blender's Python module (pip install bpy), numpy and scipy. The retarget is the one K saw in the previews (Nov
30): each bone's world rotation relative to the clip's rest (both T-poses) carried over, her own bone lengths, the
hips' joint midpoint from the clip scaled by leg length. The legs are the clip's own through the game's leg IK: the
foot targets (20 / 24) are her toe joints (21 / 25) in model space where her ankles are the clip's and her feet turned
as the clip's (the game aims the leg so the toe joint reaches the target: the thighs' records carry the IK flag, so
func_00152448 marks the thigh 0x6000 and IK_InverseKinematics 0x152A20 puts the ankle at the target less the foot's
turn x the toe's offset, cModel_aimIkPart 0x153808; a planted foot's target at her toe's height, 0.033), their
rotation the foot's in model space, the thighs' rotations as hints; the knees are left to the IK. Keys at 30 FPS (every 2nd frame of a 60 FPS clip), no loop. --upright (Threatening; K, Nov 30:
"weirdly tilted", picked C): her pelvis and upper body turned as one about the forward axis, about the point between
her feet, by the clip's mean sideways lean (her feet to her head), so she stands upright over her feet (the point between
them then under her origin); the sway stays.
SEQ (the game's taunt reads it): bits 0x50 the whole motion and 0x20 from frame 15 (the windows the player can leave
the taunt by, as in both of Gene's), the taunt's moment (bit 0x01: the enemies' anger, the tension) at frames 50-51
as in both of his, his voice line at the frame given, footsteps (sound 70) where a foot lands, and the hand shapes
where the clip's fingers make them: 03 (index out: the L / pointing hand) and 01 (a fist), per side.
"""
import math, os, struct, sys
import numpy as np
from scipy.spatial.transform import Rotation as Rot, Slerp
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gamemodel import dat_read, scr_read, mdb_read
from mot import Mot
from npc_motion import fit_channel, write_mot

A = np.array([[1, 0, 0], [0, 0, 1], [0, -1, 0]], float)  # Blender (Z up, faces -Y) -> the game (Y up, faces +Z)
M_ = 'mixamorig:'
ANGER = (50, 51)        # both of Gene's taunts
CANCEL = 15             # bit 0x20 from here, as both of his
FOOTSTEP = 70           # Gene's walk / run / taunt footstep sound
TOE_GROUNDED = 0.015    # a clip's toe joint within 1.5 cm (her size) of its rest height: on the floor
# Hand shape bits (+0x3AC, func_001236E8): right 0x4000 = 1, 0x1000 = 2; left 0x8000 = 1, 0x2000 = 2.
HAND_BITS = {('R', 1): 0x4000, ('R', 3): 0x5000, ('L', 1): 0x8000, ('L', 3): 0xA000}
# Gene's taunt channels (pl00 139 / 551): rotations (x, y, z or x only), translations; bones 18 / 22 carry flag 1.
ROT3 = [1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 16, 17, 18, 20, 22, 24]
ROT1 = [9, 15, 21, 25, 26]


def dump(path):
    """Per-frame world matrices of the armature's bones and their rest (bind) world matrices, Blender space."""
    import bpy
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.fbx(filepath=path, automatic_bone_orientation=False)
    arm = next(o for o in bpy.data.objects if o.type == 'ARMATURE')
    act = arm.animation_data.action
    f0, f1 = [int(round(x)) for x in act.frame_range]
    names = [b.name for b in arm.data.bones]
    bind = np.array([np.array(arm.matrix_world @ b.matrix_local) for b in arm.data.bones])
    mats = []
    for f in range(f0, f1 + 1):
        bpy.context.scene.frame_set(f)
        mats.append([np.array(arm.matrix_world @ arm.pose.bones[n].matrix) for n in names])
    return names, bind, np.array(mats), bpy.context.scene.render.fps


def her_skeleton(path):
    ents = dat_read(open(path, 'rb').read())
    raw = next(b for t, b, _ in ents if t == 'MD' and b)
    _, nodes = scr_read(raw)
    bones = mdb_read(raw, nodes[0]['mdb_off'])['bones']
    pos = []
    for i, b in enumerate(bones):
        p = b['parent']; pos.append(np.array(b['t'], float) + (pos[p] if 0 <= p < i else 0))
    return bones, np.array(pos)


def ortho(R):
    u, _, vt = np.linalg.svd(R); return u @ vt


def retarget(names, bind, mats, fps, bones, RB, step=None):
    K = {k: i for i, k in enumerate(names)}
    step = step or max(1, int(round(fps / 30.0)))
    frames = list(range(0, len(mats), step))
    if frames[-1] != len(mats) - 1 and float(np.abs(mats[0] - mats[-1]).max()) < 1e-6:
        # A clip that ends on its first frame whose last frame the 30 FPS steps miss (K, Dec 3: Snake Dance, 916 at 60:
        # 0..914 left it a 60th of a second short of its first pose): its last frame too (the last step half a frame).
        frames.append(len(mats) - 1)
    D = lambda f, n: ortho(A @ (mats[f][K[M_ + n]][:3, :3] @ np.linalg.inv(bind[K[M_ + n]][:3, :3])) @ A.T)
    P = lambda f, n: A @ mats[f][K[M_ + n]][:3, 3]
    leg_src = bind[K[M_ + 'RightUpLeg']][2, 3] - bind[K[M_ + 'RightFoot']][2, 3]
    s = (RB[18][1] - RB[20][1]) / leg_src                     # her thigh-to-ankle height / the clip's
    ankle_src = (A @ bind[K[M_ + 'RightFoot']][:3, 3])[1] * s
    lift = RB[20][1] - ankle_src                              # the clip's rest ankle onto hers
    hip_o = (RB[18] + RB[22]) / 2
    toe_rest = {n: (A @ bind[K[M_ + n]][:3, 3])[1] for n in ('RightToeBase', 'LeftToeBase')}
    out = []
    for f in frames:
        W = {0: np.eye(3), 17: D(f, 'Hips'), 1: D(f, 'Spine1'), 2: D(f, 'Spine2'), 3: D(f, 'Neck'), 4: D(f, 'Head'),
             5: D(f, 'RightShoulder'), 6: D(f, 'RightArm'), 7: D(f, 'RightArm'), 8: D(f, 'RightForeArm'), 10: D(f, 'RightHand'),
             11: D(f, 'LeftShoulder'), 12: D(f, 'LeftArm'), 13: D(f, 'LeftArm'), 14: D(f, 'LeftForeArm'), 16: D(f, 'LeftHand'),
             18: D(f, 'RightUpLeg'), 20: D(f, 'RightFoot'), 21: D(f, 'RightToeBase'),
             22: D(f, 'LeftUpLeg'), 24: D(f, 'LeftFoot'), 25: D(f, 'LeftToeBase')}
        W[26] = W[4]
        E = {}
        for tw, fa, ha in ((9, 8, 10), (15, 14, 16)):       # the twist bone: the forearm's half-way turn about x only
            mid = Slerp([0, 1], Rot.from_matrix([W[fa], W[ha]]))(0.5).as_matrix()
            x = Rot.from_matrix(W[fa].T @ mid).as_euler('xyz')[0]
            E[tw] = np.array([x, 0.0, 0.0]); W[tw] = W[fa] @ Rot.from_euler('x', x).as_matrix()
        for b in ROT3 + ROT1:
            if b in E:
                continue
            if b in (20, 24):
                R = W[b]                                       # the feet: model space, as the game reads them
            else:
                R = W[bones[b]['parent']].T @ W[b]
            e = Rot.from_matrix(R).as_euler('xyz')
            E[b] = np.array([e[0], 0.0, 0.0]) if b in ROT1 else e
        hm = s * (P(f, 'LeftUpLeg') + P(f, 'RightUpLeg')) / 2
        hips = hm - W[17] @ (hip_o - RB[0])
        hips[1] += lift
        ank = {20: s * P(f, 'RightFoot'), 24: s * P(f, 'LeftFoot')}
        for k in ank:
            ank[k][1] += lift
        # The targets: her toe joints, her ankle where the clip's is, her foot at the clip's turn ('ank' below).
        tgt = {}
        for k, toe, name in ((20, 21, 'RightToeBase'), (24, 25, 'LeftToeBase')):
            t = ank[k] + W[k] @ (RB[toe] - RB[k])
            # Toes on the floor where the clip's are (K, Dec 1: her left foot floated in Injured Idle, on its toes in
            # the clip; its toes sprang up): the toe joint at its rest height, the toe at most flat (it may not point up).
            if s * (P(f, name)[1] - toe_rest[name]) < TOE_GROUNDED:
                t[1] = RB[toe][1]
                up = lambda x: (W[k] @ Rot.from_euler('x', x).as_matrix() @ np.array([0.0, 0.0, 1.0]))[1]
                x = E[toe][0]
                if up(x) > 0.0 and up(0.0) <= 0.0:
                    lo, hi = x, 0.0                           # up(lo) > 0 >= up(hi)
                    for _ in range(40):
                        mid = (lo + hi) / 2.0
                        lo, hi = (mid, hi) if up(mid) > 0.0 else (lo, mid)
                    E[toe] = np.array([hi, 0.0, 0.0])
            tgt[k] = t
        out.append(dict(E=E, hips=hips, ank=tgt))
    # her hips start over the origin (x / z): the blend from her idle doesn't slide her
    o = out[0]['hips'].copy(); o[1] = 0.0
    for fr in out:
        fr['hips'] = fr['hips'] - o
        for k in fr['ank']:
            fr['ank'][k] = fr['ank'][k] - o
    return out, frames, s


def lean(seq, RB):
    """Per frame, her head's sideways lean (radians, atan2(x, y)) from the point between her foot targets (FK of 0-4)."""
    out = []
    for fr in seq:
        W = Rot.from_euler('xyz', fr['E'][1]).as_matrix(); P = fr['hips'] + (RB[1] - RB[0])
        for b in (2, 3, 4):
            P = P + W @ (RB[b] - RB[b - 1])
            W = W @ Rot.from_euler('xyz', fr['E'][b]).as_matrix()
        fm = (fr['ank'][20] + fr['ank'][24]) / 2
        out.append(math.atan2(P[0] - fm[0], P[1] - fm[1]))
    return np.array(out)


def upright(seq, RB, thetas=None):
    """Pelvis (17), spine (1) and the hips' position turned about z (the forward axis) round the mean point between her
    feet by the mean lean (or per frame by `thetas`): bone 0 has no rotation of its own, so 17 and 1 carry the whole body
    above the legs."""
    theta = float(lean(seq, RB).mean())
    if thetas is None:
        thetas = [theta] * len(seq)
    piv = np.mean([(fr['ank'][20] + fr['ank'][24]) / 2 for fr in seq], axis=0); piv[1] = 0.0
    for fr, th in zip(seq, thetas):
        c, s_ = math.cos(th), math.sin(th)
        R = np.array([[c, -s_, 0.0], [s_, c, 0.0], [0.0, 0.0, 1.0]])
        fr['hips'] = R @ (fr['hips'] - piv) + piv
        for b in (17, 1):
            fr['E'][b] = Rot.from_matrix(R @ Rot.from_euler('xyz', fr['E'][b]).as_matrix()).as_euler('xyz')
        # then the point between her feet over the origin (x): upright over them, her hips there too, as in a stance
        fr['hips'][0] -= piv[0]
        for k in fr['ank']:
            fr['ank'][k][0] -= piv[0]
    return theta


STEP_FRAMES = 15        # --stance: the step at each end, 0.5 s
WOMEN_IDLE = 1065       # her idle (em00): the women's


def idle_stance(em00):
    """Her idle's frame 0 (em00 WOMEN_IDLE): the feet (their targets, their model-space turn) and the hips' height:
    the stance the game blends her from and back to."""
    M = Mot(dat_read(open(em00, 'rb').read())[WOMEN_IDLE][1])
    ch = {(r.bone, r.component): r for r in M.records if not r.sentinel}
    g = lambda b, c: ch[(b, c)].sample(0) if (b, c) in ch else 0.0
    ank = {k: np.array([g(k, 0), g(k, 1), g(k, 2)]) for k in (20, 24)}
    turn = {k: np.array([g(k, 3 + c) for c in range(3)]) for k in (20, 24)}
    return ank, turn, g(0, 1)


def idle_pose(em00):
    """Her idle's frame 0 (em00 WOMEN_IDLE) as one of retarget's frames: every bone's turn, the hips, the feet."""
    M = Mot(dat_read(open(em00, 'rb').read())[WOMEN_IDLE][1])
    ch = {(r.bone, r.component): r for r in M.records if not r.sentinel}
    g = lambda b, c: ch[(b, c)].sample(0) if (b, c) in ch else 0.0
    E = {b: np.array([g(b, 3 + c) for c in range(3)]) if b in ROT3 else np.array([g(b, 3), 0.0, 0.0]) for b in ROT3 + ROT1}
    return dict(E=E, hips=np.array([g(0, c) for c in range(3)]), ank={k: np.array([g(k, c) for c in range(3)]) for k in (20, 24)})


def settle(seq, idle, k=STEP_FRAMES, carry=False):
    """--settle (with --stance; K, Dec 1: four fidgets "end a little abruptly because the final part of their animations
    is clipped and blended back to the idle instead of playing closer to the end and then blending"): the clip plays
    to its last frame, then k frames are added in which she settles into her idle's frame 0 (idle_pose): every bone
    slerped, the hips eased, the feet stepping as stance_steps' do (right first, a lift on an arc). The game's blend into
    the idle then starts from the pose it blends to.
    carry (--carry; K, Dec 2: Snake Dance "clipped at the end": its clip stops mid-move, 0.1-0.2 rad a frame, and the
    settle started from a standstill): the pose it settles from goes on moving as the clip's last frame did, the speed
    dying away (k / 3 frames), so the dance runs out into the settle instead of stopping at the clip's end."""
    last = seq[-1]
    windows = {20: (0.0, 0.6), 24: (0.4, 1.0)}
    tau = k / 3.0
    wrap = lambda a: (a + math.pi) % (2.0 * math.pi) - math.pi
    vel = None
    if carry and len(seq) > 1:
        p = seq[-2]
        vel = dict(hips=last['hips'] - p['hips'], E={b: wrap(np.asarray(last['E'][b]) - np.asarray(p['E'][b])) for b in last['E']},
                   ank={f: last['ank'][f] - p['ank'][f] for f in last['ank']})
    for i in range(1, k + 1):
        u = i / float(k)
        w = ease(u)
        if vel is not None:  # where the clip would be by now, slowing (the travel of v over i frames with e^(-t / tau))
            g = tau * (1.0 - math.exp(-i / tau))
            src = dict(hips=last['hips'] + vel['hips'] * g, E={b: np.asarray(last['E'][b]) + vel['E'][b] * g for b in last['E']},
                       ank={f: last['ank'][f] + vel['ank'][f] * g for f in last['ank']})
        else:
            src = last
        fr = dict(E={}, hips=src['hips'] + (idle['hips'] - src['hips']) * w, ank={})
        for b in ROT3 + ROT1:
            if b in ROT1:
                fr['E'][b] = np.array([src['E'][b][0] + (idle['E'][b][0] - src['E'][b][0]) * w, 0.0, 0.0])
            else:
                fr['E'][b] = blend_turn(src['E'][b], idle['E'][b], w)
        for foot, (lo, hi) in windows.items():
            w_lin = min(max((u - lo) / (hi - lo), 0.0), 1.0)
            wf = ease(w_lin)
            dist = float(np.linalg.norm((idle['ank'][foot] - last['ank'][foot])[[0, 2]]))
            lift = min(0.06, 0.15 * dist) if dist > 0.03 else 0.0
            p = src['ank'][foot] + (idle['ank'][foot] - src['ank'][foot]) * wf
            p[1] += lift * math.sin(math.pi * w_lin)
            fr['ank'][foot] = p
            fr['E'][foot] = blend_turn(src['E'][foot], idle['E'][foot], wf)
        seq.append(fr)


def upright_ends(seq, RB, k=30):
    """A fidget made upright (K, Dec 2): per frame, the lean taken off is the clip's mean, eased over its first / last k
    frames (1 s) to its own lean at its first / last frame, so it starts and ends standing straight over her feet."""
    L = lean(seq, RB)
    n, m = len(seq), float(L.mean())
    th = []
    for i in range(n):
        t = m
        if i < k:
            t = L[0] + (m - L[0]) * ease(i / float(k))
        if i > n - 1 - k:
            t = L[-1] + (t - L[-1]) * ease((n - 1 - i) / float(k))
        th.append(t)
    upright(seq, RB, th)
    return m, float(L[0]), float(L[-1])


def lead_in(seq, idle, k=STEP_FRAMES):
    """--lead: k frames added before the clip, from her idle's frame 0 into the clip's first pose (settle's frames for
    that pose, backwards: every bone slerped, the hips eased, the feet stepping, the left first here)."""
    tmp = [seq[0]]
    settle(tmp, idle, k)
    seq[:0] = [tmp[i] for i in range(k, 0, -1)]


def ease(u):
    u = min(max(u, 0.0), 1.0)
    return u * u * (3.0 - 2.0 * u)


def blend_turn(a, b, w):
    """Euler 'xyz' a -> b by w (a slerp)."""
    return Slerp([0, 1], Rot.from_euler('xyz', [a, b]))(w).as_euler('xyz')


def stance_steps(seq, stance, k=STEP_FRAMES, ends=(False, True)):
    """--stance (K, Dec 1: her legs snapped from her idle into the clip's stance and back in the game's 1/3 s blend; her
    idle is the women's wide fighting stance, the clips stand feet together): the first / last k frames step her legs
    from her idle's stance into the clip's and back. A foot that moves more than 3 cm lifts on an arc (up to 6 cm), the
    right foot (20) first, the left (24) after it, half overlapped; the feet's turn slerped, the hips' height eased; the
    upper body is the clip's throughout, the clip's own feet taking over at the step's end."""
    ank0, turn0, hips_y = stance
    n = len(seq)
    if n < 2 * k + 2:
        return
    windows = {20: (0.0, 0.6), 24: (0.4, 1.0)}
    for end in ends:
        frames = [n - 1 - i for i in range(k)] if end else list(range(k))
        b = seq[n - 1 - k] if end else seq[k]                 # the clip's stance where the step hands over
        for i, f in enumerate(frames):
            u = i / float(k)                                  # 0: her idle's stance, 1: the clip's
            fr = seq[f]
            fr['hips'][1] = hips_y + (fr['hips'][1] - hips_y) * ease(u)
            for foot, (lo, hi) in windows.items():
                w_lin = min(max((u - lo) / (hi - lo), 0.0), 1.0)
                w = ease(w_lin)
                dist = float(np.linalg.norm((b['ank'][foot] - ank0[foot])[[0, 2]]))
                lift = min(0.06, 0.15 * dist) if dist > 0.03 else 0.0
                p = ank0[foot] + (fr['ank'][foot] - ank0[foot]) * w
                p[1] += lift * math.sin(math.pi * w_lin)
                fr['ank'][foot] = p
                fr['E'][foot] = blend_turn(turn0[foot], fr['E'][foot], w)


def slide_steps(seq, loop, rise=0.02, near=15, slow=2.5, least=12):
    """--slide (K, Dec 1, the hurt idle: "awkward lifting of the leg that can just be removed and replaced with a slower
    sliding of the leg instead"; the toe sprang as the foot came down): where a foot lifts (its target more than 2 cm
    over its lowest within +-15 frames), it slides instead, flat, over 2.5x the lift's time (at least 12 frames each
    side of it): position, height, its turn and its toe's eased from the frame before to the frame after."""
    n = len(seq)
    at = (lambda i: i % n) if loop else (lambda i: min(max(i, 0), n - 1))
    for foot, toe in ((20, 21), (24, 25)):
        y = np.array([fr['ank'][foot][1] for fr in seq])
        lifted = [y[i] - min(y[at(j)] for j in range(i - near, i + near + 1)) > rise for i in range(n)]
        runs, i = [], 0
        while i < n:
            if lifted[i]:
                j = i
                while j + 1 < n and lifted[j + 1]:
                    j += 1
                runs.append((i, j))
                i = j + 1
            else:
                i += 1
        spans = []
        for a, b in runs:
            c, half = (a + b) / 2.0, max(slow * (b - a + 1) / 2.0, (b - a + 1) / 2.0 + least)
            spans.append([int(math.floor(c - half)), int(math.ceil(c + half))])
        spans.sort()
        merged = []
        for sp in spans:
            if merged and sp[0] <= merged[-1][1]:
                merged[-1][1] = max(merged[-1][1], sp[1])
            else:
                merged.append(sp)
        orig = [dict(ank=fr['ank'][foot].copy(), E=fr['E'][foot].copy(), T=fr['E'][toe].copy()) for fr in seq]
        for a, b in merged:
            if not loop:
                a, b = max(a, 0), min(b, n - 1)
            A, B = orig[at(a)], orig[at(b)]
            for f in range(a + 1, b):
                w = ease((f - a) / float(b - a))
                fr = seq[at(f)]
                fr['ank'][foot] = A['ank'] + (B['ank'] - A['ank']) * w
                fr['E'][foot] = blend_turn(A['E'], B['E'], w)
                fr['E'][toe] = A['T'] + (B['T'] - A['T']) * w


def planted_speed(seq, fps):
    """An in-place clip's ground speed (m/s, her size; + forward): how fast the planted foot's target moves back under
    her, the median over the frames where a foot is within 2 cm of its lowest and the lower of the two."""
    v = []
    for i in range(len(seq) - 1):
        k = min((20, 24), key=lambda f: seq[i]['ank'][f][1])
        lo = min(fr['ank'][k][1] for fr in seq)
        if seq[i]['ank'][k][1] < lo + 0.02 and seq[i + 1]['ank'][k][1] < lo + 0.02:
            v.append(-(seq[i + 1]['ank'][k][2] - seq[i]['ank'][k][2]) * fps)
    return float(np.median(v)) if v else 0.0


def walk_loop(seq, fps, rest, speed=None):
    """--kind walk: a locomotion clip's frames (whole gait cycles: --cycle a:b, the clip's own frames, chosen where the
    pose at b is closest to the one at a) as a seamless loop at 30 FPS that travels on the root (255), as Gene's walk /
    run / back-pedal and the women's loops do. The clip's travel (a straight line from its first frame to its last; an
    in-place clip moves at its planted feet's speed, planted_speed, or --speed) goes from the hips and feet into the
    root. The loop closes: what is left of the difference between the last pose and the first is spread over the cycle,
    a foot's only while it is off the ground (a planted foot doesn't slide). Each foot's lowest point is put at her toe
    joint's rest height (`rest`: on the floor, neither hovering nor sunk), eased out as it lifts. Resampled to whole 30 FPS frames (the build's
    speed window sets the pace), the hips centred over the root. Returns the frames (the last = the first), the root's z
    per frame, the clip frame each came from (counted from the cycle's start) and the speed (m/s at the clip's pace)."""
    n = len(seq) - 1
    N = max(2, int(round(n * 30.0 / fps)))
    hips = np.array([fr['hips'] for fr in seq])
    ank = {k: np.array([fr['ank'][k] for fr in seq]) for k in (20, 24)}
    rot = {b: np.unwrap(np.array([fr['E'][b] for fr in seq]), axis=0) for b in ROT3 + ROT1}
    travel = hips[-1] - hips[0]
    if speed is None and abs(travel[2]) > 0.2:
        v = travel[2] * fps / n
    else:
        v = planted_speed(seq, fps) if speed is None else speed
        travel = np.zeros(3)
    line = np.arange(n + 1)[:, None] / float(n) * np.array([travel[0], 0.0, travel[2]])
    i = np.arange(n + 1)[:, None] / float(n)
    hips = hips - line
    hips = hips - (hips[-1] - hips[0]) * i
    rot = {b: arr - (arr[-1] - arr[0]) * i for b, arr in rot.items()}
    for k in ank:
        a = ank[k] - line
        y = a[:, 1]
        air = np.clip((y - (y.min() + 0.01)) / 0.03, 0.0, 1.0)
        A = np.concatenate([[0.0], np.cumsum((air[1:] + air[:-1]) / 2.0)])
        w = (A / A[-1])[:, None] if A[-1] > 1e-6 else i
        a = a - (a[-1] - a[0]) * w
        a[:, 1] -= (a[:, 1].min() - rest[k]) * (1.0 - air)
        ank[k] = a
    u = np.arange(N + 1) * n / float(N)
    lerp = lambda arr: np.array([np.interp(u, np.arange(n + 1), arr[:, c]) for c in range(arr.shape[1])]).T
    hips, rot = lerp(hips), {b: lerp(arr) for b, arr in rot.items()}
    ank = {k: lerp(arr) for k, arr in ank.items()}
    centre = np.array([hips[:-1, 0].mean(), 0.0, hips[:-1, 2].mean()])
    out = []
    for k in range(N + 1):
        E = {b: (np.array([rot[b][k][0], 0.0, 0.0]) if b in ROT1 else rot[b][k]) for b in rot}
        out.append(dict(E=E, hips=hips[k] - centre, ank={f: ank[f][k] - centre for f in ank}))
    root = u * v / fps
    return out, root, np.rint(u).astype(int), v


def build_mot(seq, tol, loop=0, root=None):
    n = len(seq)
    recs = [(255, c, 0, ('const', 0.0)) for c in range(2)]
    recs.append((255, 2, 0, ('const', 0.0) if root is None else fit_channel(np.asarray(root, float), False, 0.0005)))
    for c in range(3):
        recs.append((0, c, 0, fit_channel(np.array([fr['hips'][c] for fr in seq]), False, 0.002)))
    for b in ROT3 + ROT1:
        arr = np.unwrap(np.array([fr['E'][b] for fr in seq]), axis=0)
        for c in (range(3) if b in ROT3 else range(1)):
            recs.append((b, 3 + c, 1 if b in (18, 22) else 0, fit_channel(arr[:, c], False, tol)))
    for b in (20, 24):
        for c in range(3):
            v = np.array([fr['ank'][b][c] for fr in seq])
            recs.append((b, c, 0, fit_channel(v, False, 0.002)))
    for b in (27, 28):
        recs += [(b, c, 0, ('const', 0.0)) for c in range(3)]
    recs.sort(key=lambda r: (r[0] if r[0] != 255 else -1, r[1]))
    return write_mot(n, loop, recs)


def touchdowns(y, up=0.03, near=0.01):
    lo = y.min(); out, air = [], False
    for f, v in enumerate(y):
        if v > lo + up: air = True
        elif air and v < lo + near: out.append(f); air = False
    return out


def hand_windows(names, mats, frames):
    """Per side, runs of frames where the clip's fingers make Gene's shape 03 (index out, the rest curled) or 01."""
    K = {k: i for i, k in enumerate(names)}
    P = lambda f, n: mats[f][K[M_ + n]][:3, 3]
    def shape(f, side):
        h = P(f, side + 'Hand'); hd = P(f, side + 'HandMiddle1') - h; hd /= np.linalg.norm(hd)
        ext = {}
        for fin in ('Index', 'Middle', 'Ring', 'Pinky'):
            d = P(f, side + 'Hand' + fin + '4') - P(f, side + 'Hand' + fin + '1'); ext[fin] = np.dot(d / np.linalg.norm(d), hd)
        curled = all(ext[x] < 0.3 for x in ('Middle', 'Ring', 'Pinky'))
        if curled and ext['Index'] > 0.8: return 3
        if curled and ext['Index'] < 0.3: return 1
        return 0
    wins = []
    for side in ('Right', 'Left'):
        sh = [shape(f, side) for f in frames]
        for k in (1, 3):                                      # fill gaps of up to 2 frames, keep runs of 3 or more
            on = np.array([x == k for x in sh])
            for i in range(1, len(on) - 2):
                if not on[i] and on[i - 1] and (on[i + 1] or on[i + 2]): on[i] = True
            i = 0
            while i < len(on):
                if on[i]:
                    j = i
                    while j + 1 < len(on) and on[j + 1]: j += 1
                    if j - i + 1 >= 3: wins.append((i, j + 1, HAND_BITS[(side[0], k)], side, k))
                    i = j + 1
                else:
                    i += 1
    return wins


def write_seq(n, sounds, attacks):
    """"SEQ\\0", (offset, count) for speed / sound / attack / effect, the files' filler word, the rows, zeros to 64."""
    hdr_end = 0x20
    snd = b''.join(struct.pack('<HH8x', f, sid) for f, sid in sounds)
    atk = b''.join(struct.pack('<HHI', a, b, p) for a, b, p in attacks)
    so = hdr_end; ao = so + len(snd); eo = ao + len(atk)
    b = struct.pack('<Q', 0x514553) + struct.pack('<8H', so, 0, so, len(sounds), ao, len(attacks), eo, 0)
    b += bytes.fromhex('0101010101efefef') + snd + atk
    return b + bytes((-len(b)) % 64)


def main(argv):
    args = argv[1:]
    opt = lambda k, d: (args.pop(args.index(k) + 1), args.remove(k))[0] if k in args else d
    tol = float(opt('--tolerance', 0.004)); voice = int(opt('--voice', -1)); vframe = int(opt('--voice-frame', 0))
    report = opt('--report', None)
    kind = opt('--kind', 'taunt')
    if kind not in ('taunt', 'fidget', 'loop', 'walk'):
        raise SystemExit('--kind: taunt, fidget, loop or walk')
    cycle = opt('--cycle', None)
    speed = opt('--speed', None)
    reverse = '--reverse' in args
    if reverse:
        args.remove('--reverse')
    up = '--upright' in args
    if up:
        args.remove('--upright')
    slide = '--slide' in args
    if slide:
        args.remove('--slide')
    stance = opt('--stance', None)
    calm = '--settle' in args
    if calm:
        args.remove('--settle')
    lead = '--lead' in args
    if lead:
        args.remove('--lead')
    carry = '--carry' in args
    if carry:
        args.remove('--carry')
    out_as_in = '--out-as-in' in args
    if out_as_in:
        args.remove('--out-as-in')
    straight = '--no-upright' not in args
    if not straight:
        args.remove('--no-upright')
    times = int(opt('--times', 1))
    if (lead or calm) and not stance:
        raise SystemExit('--lead / --settle need --stance <em00.dat> (her idle)')
    trim = opt('--trim', None)
    clip, ema0, out_mot, out_seq = args[:4]
    names, bind, mats, fps = dump(os.path.abspath(clip))
    if trim:                                                  # frames a..b at 30 FPS, both kept
        a, b = (int(x) for x in trim.split(':'))
        step = max(1, int(round(fps / 30.0)))
        mats = mats[a * step:b * step + 1]
    bones, RB = her_skeleton(ema0)
    if kind == 'walk':
        return main_walk(clip, names, bind, mats, fps, bones, RB, cycle, speed, tol, out_mot, out_seq, report, reverse)
    seq, frames, s = retarget(names, bind, mats, fps, bones, RB)
    wins = hand_windows(names, mats, frames)
    one = len(seq)
    if times > 1:
        # The whole clip again from its frame 1 (its last frame is its first: one frame where the plays meet).
        L0 = np.array([np.concatenate([seq[0]['hips']] + [seq[0]['E'][b] for b in ROT3 + ROT1])])
        L1 = np.array([np.concatenate([seq[-1]['hips']] + [seq[-1]['E'][b] for b in ROT3 + ROT1])])
        if float(np.abs(L0 - L1).max()) > 1e-3:
            raise SystemExit('--times: the clip\'s last frame is not its first (%.4f apart)' % float(np.abs(L0 - L1).max()))
        import copy
        base = list(wins)
        for k in range(1, times):
            seq += copy.deepcopy(seq[1:one])
            wins += [(a + k * (one - 1), b + k * (one - 1), bits, side, sh) for a, b, bits, side, sh in base]
        merged = []
        for w in sorted(wins, key=lambda w: (w[2], w[0])):
            if merged and merged[-1][2] == w[2] and w[0] <= merged[-1][1]:
                merged[-1] = (merged[-1][0], max(merged[-1][1], w[1])) + merged[-1][2:]
            else:
                merged.append(w)
        wins = merged
    lean0 = math.degrees(float(lean(seq, RB).mean()))
    if up:
        theta = upright(seq, RB)
        straight_info = 'turned upright by %.1f deg' % math.degrees(theta)
    elif straight and kind == 'loop':
        theta = upright(seq, RB)
        straight_info = 'upright (standard): %.1f deg off' % math.degrees(theta)
    elif straight and kind == 'fidget':
        m, a, b = upright_ends(seq, RB)
        straight_info = 'upright (standard): %.1f deg off, its ends straight (were %.1f / %.1f)' % tuple(math.degrees(x) for x in (m, a, b))
    else:
        straight_info = 'as the clip'
    if slide:
        slide_steps(seq, kind == 'loop')
    head = 0
    pose_vec = lambda fr: np.concatenate([fr['hips']] + [np.asarray(fr['E'][b]) for b in ROT3 + ROT1])
    same_ends = float(np.abs(pose_vec(seq[0]) - pose_vec(seq[-1])).max()) < 0.01
    if stance:
        if not lead:
            stance_steps(seq, idle_stance(stance), ends=(False,) if calm else (False, True))
        elif not calm:
            stance_steps(seq, idle_stance(stance), ends=(True,))
        if calm:
            settle(seq, idle_pose(stance), carry=carry)
        if lead:
            lead_in(seq, idle_pose(stance))
            head = STEP_FRAMES
            if calm and out_as_in:
                if not same_ends:
                    raise SystemExit('--out-as-in: the clip does not end on its first frame')
                # The clip ends on its first frame (K, Dec 3: Snake Dance): its way out is its way in backwards.
                seq[-STEP_FRAMES:] = seq[:STEP_FRAMES][::-1]
    wins = [(w[0] + head, w[1] + head) + tuple(w[2:]) for w in wins]
    mot = build_mot(seq, tol, 1 if kind == 'loop' else 0)
    Mot(mot)
    n = len(seq)
    steps = sorted(touchdowns(np.array([fr['ank'][20][1] for fr in seq])) + touchdowns(np.array([fr['ank'][24][1] for fr in seq])))
    sounds = ([(vframe, voice)] if voice >= 0 else []) + [(f, FOOTSTEP) for f in steps]
    windows = [(0, n, 0x50), (CANCEL, n, 0x20), (ANGER[0], ANGER[1], 0x01)] if kind == 'taunt' else []
    attacks = windows + [(a, b, bits) for a, b, bits, _, _ in wins]
    seqb = write_seq(n, sounds, attacks)
    open(out_mot, 'wb').write(mot); open(out_seq, 'wb').write(seqb)
    lines = ['%s (%s): %d frames at 30 FPS (%d at %g), size x%.3f; %d bytes MOT, %d bytes SEQ' % (os.path.basename(clip), kind, n, len(mats), fps, s, len(mot), len(seqb)),
             'sideways lean (mean) %.1f deg; %s%s%s' % (lean0, straight_info, '; the clip x%d (%d frames each)' % (times, one) if times > 1 else '', '; %d frames led in' % head if head else ''),
             'footsteps: %s' % steps] + ['hand %s shape %02d: frames %d-%d' % (side, k, a, b) for a, b, _, side, k in wins]
    print('\n'.join(lines))
    if report:
        open(report, 'w').write('\n'.join(lines) + '\n')


def main_walk(clip, names, bind, mats, fps, bones, RB, cycle, speed, tol, out_mot, out_seq, report, reverse=False):
    a, b = (int(x) for x in cycle.split(':')) if cycle else (0, len(mats) - 1)
    mats = mats[a:b + 1][::-1] if reverse else mats[a:b + 1]     # --reverse: the cycle played backwards
    seq, _, s = retarget(names, bind, mats, fps, bones, RB, step=1)
    loop, root, src, v = walk_loop(seq, fps, {20: RB[21][1], 24: RB[25][1]}, None if speed is None else float(speed))
    mot = build_mot(loop, tol, 1, root)
    Mot(mot)
    N = len(loop) - 1
    steps = []
    for foot in (20, 24):                                     # landings, round the loop (the first lap finds `air`)
        y = np.array([fr['ank'][foot][1] for fr in loop[:-1]]); lo = y.min(); air = False
        for k in range(2 * N):
            if y[k % N] > lo + 0.03: air = True
            elif air and y[k % N] < lo + 0.01:
                air = False
                if k >= N: steps.append(k - N)
    steps.sort()
    wins = hand_windows(names, mats, list(src))
    seqb = write_seq(N + 1, [(f, FOOTSTEP) for f in steps], [(x, y, bits) for x, y, bits, _, _ in wins])
    open(out_mot, 'wb').write(mot); open(out_seq, 'wb').write(seqb)
    lines = ['%s (walk): clip frames %d-%d at %g -> a %d-frame loop at 30 FPS, size x%.3f; %.3f m/s at the clip\'s pace (%s); %d bytes MOT, %d bytes SEQ'
             % (os.path.basename(clip), a, b, fps, N, s, v, 'travelled' if speed is None and abs(seq[-1]['hips'][2] - seq[0]['hips'][2]) > 0.2 else 'in place', len(mot), len(seqb)),
             'footsteps: %s' % steps] + ['hand %s shape %02d: frames %d-%d' % (side, k, x, y) for x, y, _, side, k in wins]
    print('\n'.join(lines))
    if report:
        open(report, 'w').write('\n'.join(lines) + '\n')


if __name__ == '__main__':
    main(sys.argv)
