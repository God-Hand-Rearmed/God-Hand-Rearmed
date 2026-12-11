#!/usr/bin/env python3
"""The state changes that run straight on into the new step (claude/fps60-notes.md family 10, Nov 29; by paths since Dec 7).

A handler often sets things up in one step, stores the next step in +0x2F6 and runs on into that step's code in the same
frame (setup step 2k, run step 2k + 1), or picks its first step just before it dispatches. The objects' handlers (F1, Dec 10:
claude/f1-map.md; their Moves hold an object the same way) do it with steps and with phases (+0x2F5). At 30 that frame is the new
step's first; at 60 the step hold (src/kamite/game/step_hold.h) would hold the next update, and the new step would lose
half a 30 FPS frame of its own work (a turn or a timer by the rate, a move: an enemy's 0.39 m drop, half of a 22.5 degree turn).

Walks every path of each handler with the step known: from the entry, which gives each step's first block (jump tables,
compare trees and plain ifs alike), and on from each `sb rX,0x2F6(object)`: "must" = every path to the return runs the new
step's block, "no" = none does, "may" = some do (READ_MUST: the ones read by hand as "must"). Branches on anything else are followed both ways.

    fallthrough_census.py <SLUS_215.03> recomp/kamite_functions.csv recomp/kamite.toml [0x<function>]   the list
    fallthrough_census.py <SLUS_215.03> recomp/kamite_functions.csv recomp/kamite.toml --toml           the generated block

--toml prints the [[patches.hooks]] block (an observer before each store: frame_patches.cpp stepFallThrough / phaseFallThrough;
--toml objects: only the objects' block, --toml enemies: only Gene's and the enemies'). A store that several steps share is
listed only when each of them runs on. Needs rabbitizer (pip install rabbitizer).
"""
import csv, os, re, struct, sys
import rabbitizer
CAT = rabbitizer.InstrCategory.R5900

class Elf:
    def __init__(s, path):
        d = s.d = open(path, 'rb').read()
        ph, n = struct.unpack_from('<I', d, 0x1C)[0], struct.unpack_from('<H', d, 0x2C)[0]
        s.segs = [(v[2], v[1], v[4]) for v in (struct.unpack_from('<8I', d, ph + 32 * i) for i in range(n)) if v[0] == 1]
    def u32(s, a):
        for va, off, fs in s.segs:
            if va <= a < va + fs - 3:
                return struct.unpack_from('<I', s.d, off + a - va)[0]
        return None

def sx16(w): return (w & 0xFFFF) - ((w & 0x8000) << 1)
OBJ = 'obj'
CALLER = list(range(1, 16)) + [24, 25]
STEP = 0x2F6
MAXSTEP = 48

class Fn:
    def __init__(s, elf, start, end, name):
        s.elf, s.start, s.end, s.name = elf, start, end, name
        s.ins = {}
    def w(s, a): return s.elf.u32(a)
    def dis(s, a):
        i = s.ins.get(a)
        if i is None:
            i = s.ins[a] = rabbitizer.Instruction(s.w(a) or 0, vram=a, category=CAT)
        return i

def step_ins(fn, a, st, ev):
    """one plain instruction on st (regs: int | 'obj' | None; st['step'] int | None); ev(kind, a, ...)"""
    w = fn.w(a); op = w >> 26; rs, rt, rd = w >> 21 & 31, w >> 16 & 31, w >> 11 & 31
    r = st['r']; get = lambda i: 0 if i == 0 else r.get(i)
    def put(i, v):
        if i: r[i] = v
    dep = st['dep']  # registers whose value came from the step
    def putd(i, v, *src):
        put(i, v)
        if any(x in dep for x in src): dep.add(i)
        else: dep.discard(i)
    if w == 0: return
    if op == 0x24 or op == 0x20:  # lbu / lb
        if get(rs) == OBJ and sx16(w) == STEP:
            put(rt, st['step']); dep.add(rt); return
        putd(rt, None); return
    if op == 0x28:  # sb
        if get(rs) == OBJ and sx16(w) == STEP:
            ev('store', a, get(rt), rs, rt); st['step'] = get(rt) if isinstance(get(rt), int) else None
            if st['step'] is not None: st['step'] &= 0xFF
        else:
            ev('effect', a)
            if get(rs) == OBJ and sx16(w) == STEP - 1: ev('phase', a)
        return
    if op in (0x29, 0x2B, 0x3F, 0x1F, 0x39, 0x3E, 0x2A, 0x2E, 0x2C, 0x2D):  # stores
        if get(rs) == OBJ and op == 0x2B and sx16(w) == 0x2F4: ev('whole', a); st['step'] = None
        sp = rs == 29
        if sp and op in (0x3F, 0x1F, 0x2B): st['stk'][sx16(w)] = get(rt)
        elif not sp: ev('effect', a)
        return
    if op in (0x37, 0x1E, 0x23) and rs == 29:  # ld / lq / lw from the stack
        putd(rt, st['stk'].get(sx16(w))); return
    if op == 0x23 and isinstance(get(rs), int) and rs:  # a jump table's word
        putd(rt, fn.elf.u32((get(rs) + sx16(w)) & 0xFFFFFFFF), rs); return
    if op in (9, 0x19, 8):  # addiu / daddiu
        v = get(rs)
        putd(rt, (v + sx16(w)) & 0xFFFFFFFF if isinstance(v, int) else (OBJ if v == OBJ and sx16(w) == 0 else None), rs); return
    if op == 0xF: putd(rt, (w & 0xFFFF) << 16); return
    if op == 0xD:
        v = get(rs); putd(rt, v | (w & 0xFFFF) if isinstance(v, int) else None, rs); return
    if op == 0xC:
        v = get(rs); putd(rt, v & (w & 0xFFFF) if isinstance(v, int) else None, rs); return
    if op in (0xA, 0xB):  # slti / sltiu
        v = get(rs)
        if isinstance(v, int):
            x = v - (1 << 32) if op == 0xA and v >> 31 else v
            y = sx16(w) if op == 0xA else sx16(w) & 0xFFFFFFFF
            putd(rt, int(x < y), rs)
        else: putd(rt, None, rs)
        return
    if op == 0:
        f = w & 63; x, y = get(rs), get(rt)
        if f in (0x2D, 0x21, 0x25):  # daddu / addu / or
            if y == 0 and rt == 0: putd(rd, x, rs)
            elif x == 0 and rs == 0: putd(rd, y, rt)
            elif isinstance(x, int) and isinstance(y, int): putd(rd, (x | y) if f == 0x25 else (x + y) & 0xFFFFFFFF, rs, rt)
            else: putd(rd, None, rs, rt)
            return
        if f == 0: putd(rd, (y << (w >> 6 & 31)) & 0xFFFFFFFF if isinstance(y, int) else None, rt); return
        if f in (2, 3) : putd(rd, (y & 0xFFFFFFFF) >> (w >> 6 & 31) if isinstance(y, int) and not (f == 3 and y >> 31) else None, rt); return
        if f in (0x3C, 0x38, 0x3F, 0x3B, 0x3E, 0x3A):  # dsll32 ..: kept only for small values (sign-extension pairs)
            sh = (w >> 6 & 31) + (32 if f in (0x3C, 0x3F, 0x3E) else 0)
            if isinstance(y, int):
                putd(rd, (y << sh) & 0xFFFFFFFFFFFFFFFF if f in (0x3C, 0x38) else y >> sh, rt)
            else: putd(rd, None, rt)
            return
        if f == 0x23:
            putd(rd, (x - y) & 0xFFFFFFFF if isinstance(x, int) and isinstance(y, int) else None, rs, rt); return
        if f in (0x2A, 0x2B):
            putd(rd, int(x < y) if isinstance(x, int) and isinstance(y, int) and x < 1 << 31 and y < 1 << 31 else None, rs, rt); return
    i = fn.dis(a)
    if i.modifiesRd(): putd(rd, None, rs, rt)
    if i.modifiesRt(): putd(rt, None)
    if i.doesStore(): ev('effect', a)

def copy(st): return {'r': dict(st['r']), 'dep': set(st['dep']), 'stk': dict(st['stk']), 'step': st['step'], 'stored': st.get('stored'), 'cand': st.get('cand'), 'lev': st.get('lev', 0), 'gone': st.get('gone', False)}

def cond(fn, a, st):
    """(taken known? True / False / None, depends on the step)"""
    w = fn.w(a); op = w >> 26; rs, rt = w >> 21 & 31, w >> 16 & 31
    r = st['r']; x = 0 if rs == 0 else r.get(rs); y = 0 if rt == 0 else r.get(rt)
    dep = rs in st['dep'] or (op in (4, 5, 20, 21) and rt in st['dep'])
    if op in (4, 5, 20, 21):
        if rs == rt: return (op in (4, 20)), False
        if isinstance(x, int) and isinstance(y, int): return ((x == y) == (op in (4, 20))), dep
        return None, dep
    if isinstance(x, int):
        neg = x >> 31 & 1
        if op in (6, 22): return bool(neg or x == 0), dep
        if op in (7, 23): return not (neg or x == 0), dep
        if op == 1: return bool(neg) == (rt & 1 == 0), dep
    return None, dep

def walk(fn, a0, st0, on_block, on_ev, limit=4000):
    """every path from a0; on_block(a, st, decided) -> True stops the path there; returns the set of exits"""
    seen = set(); todo = [(a0, st0, False)]; n = 0; exits = []
    while todo:
        a, st, decided = todo.pop()
        while True:
            n += 1
            if n > limit: return exits + ['limit']
            if on_block(a, st, decided): break
            if not fn.start <= a < fn.end: exits.append(a); break
            i = fn.dis(a); w = fn.w(a)
            if not i.hasDelaySlot():
                step_ins(fn, a, st, lambda *e: on_ev(st, *e)); a += 4; decided = False; continue
            op = w >> 26; fnc = w & 63
            if op == 0 and fnc == 8:
                rs = w >> 21 & 31
                if rs == 31:
                    step_ins(fn, a + 4, st, lambda *e: on_ev(st, *e)); exits.append('ret'); on_ev(st, 'ret', a); break
                # jump table: the load's address was kept as a constant
                t = st['r'].get(rs); step_ins(fn, a + 4, st, lambda *e: on_ev(st, *e))
                if isinstance(t, int): a, decided = t, 'jr'; continue
                exits.append('jr?'); break
            if op == 3 or op == 0 and fnc == 9:
                step_ins(fn, a + 4, st, lambda *e: on_ev(st, *e)); on_ev(st, 'effect', a)
                for q in CALLER: st['r'].pop(q, None); st['dep'].discard(q)
                a += 8; decided = False; continue
            if op == 2:
                t = (a & 0xF0000000) | (w & 0x3FFFFFF) << 2
                step_ins(fn, a + 4, st, lambda *e: on_ev(st, *e)); a = t; continue
            k = (a, st['step'], (st.get('stored') or (0,))[0])
            if op == 0x11: known, dep, likely = None, False, bool(w >> 17 & 1)
            else:
                known, dep = cond(fn, a, st); likely = op in (20, 21, 22, 23) or op == 1 and (w >> 16 & 31) in (2, 3)
            t = a + 4 + 4 * sx16(w)
            if known is None:
                if (k, 't') in seen: exits.append('loop'); break
                seen.add((k, 't'))
                s2 = copy(st); step_ins(fn, a + 4, s2, lambda *e: on_ev(s2, *e))
                todo.append((t, s2, False))
                if not likely: step_ins(fn, a + 4, st, lambda *e: on_ev(st, *e))
                a += 8; decided = False; continue
            if known and t <= a:  # a counted loop: round once, then out
                if (k, 'b') in seen: known = False
                seen.add((k, 'b'))
            if known: step_ins(fn, a + 4, st, lambda *e: on_ev(st, *e)); a = t
            else:
                if not likely: step_ins(fn, a + 4, st, lambda *e: on_ev(st, *e))
                a += 8
            if dep: decided = True
    return exits


def fresh(t): return {'r': {4: OBJ, 29: None}, 'dep': set(), 'stk': {}, 'step': t, 'stored': None, 'cand': None, 'lev': 0}

def analyse(fn):
    """entry[t]: step t's first blocks. A group of step tests with nothing done in between is one level; code before the
    dispatch can test the step too (`if (step != 0) ...`), so the blocks of up to four levels count"""
    levels = [{} for _ in range(4)]; jr = {}
    for t in range(MAXSTEP):
        for l in levels: l[t] = set()
        jr[t] = set()
        def block(a, st, decided):
            if decided == 'jr': jr[t].add(a); return True
            if decided: st['cand'] = a
            return st['lev'] >= len(levels)
        def ev(st, kind, *x):
            if st['cand'] is not None and st['lev'] < len(levels):
                if kind != 'ret': levels[st['lev']][t].add(st['cand'])
                st['cand'] = None; st['lev'] += 1
            if kind in ('store', 'whole'): st['lev'] = len(levels)
        walk(fn, fn.start, fresh(t), block, ev)
    if not any(jr.values()): entry = {t: set().union(*(l[t] for l in levels)) for t in range(MAXSTEP)}
    else: entry = {t: jr[t] | levels[0][t] for t in range(MAXSTEP)}
    res = {}; regs = {}
    for t in range(MAXSTEP):
        def block(a, st, decided):
            s = st['stored']
            if s and s[1] is not None and s[1] < MAXSTEP and a in entry[s[1]] and a != 0:
                res.setdefault(s, set()).add('hit'); return True
            return False
        def ev(st, kind, *x):
            if kind == 'store':
                a, v, base, rt = x
                if st.get('gone'): return
                st['stored'] = (a, v if isinstance(v, int) else None); regs[a] = (base, rt)
            if kind == 'whole' or kind == 'phase': st['stored'] = None; st['gone'] = True  # another phase: not this handler's step
            if kind == 'ret' and st['stored']: res.setdefault(st['stored'], set()).add('miss')
        walk(fn, fn.start, fresh(t), block, ev, 20000)
    return entry, res, regs

def functions(path):
    out = []
    for r in csv.reader(open(path)):
        try: out.append((int(r[1], 16), int(r[2], 16), r[0]))
        except (ValueError, IndexError): pass
    return sorted(out)

# (start, end, label, the state byte: 0x2F6 the step, 0x2F5 the phase, the toml group)
RANGES = ((0x10A000, 0x128000, "Gene's states", 0x2F6, 'enemies'), (0x208000, 0x290000, "the common enemy code", 0x2F6, 'enemies'),
          (0x170000, 0x1D0000, "the objects' steps", 0x2F6, 'objects'), (0x170000, 0x1D0000, "the objects' phases", 0x2F5, 'objects'),
          (0x277000, 0x28B000, "the enemy kinds' phases", 0x2F5, 'kinds'))  # batch E (their steps: the enemies' range above)
# "may" read by hand as "must": every path runs the new state's code, but one enters it past its first block.
READ_MUST = {
    0x1BF200: "func_001BEBA0 phase 3 -> 4: the beql at 0x1BF208 runs phase 4's first load (lw +0x60C) in its delay slot",
}
REG = {0: 'zero', 16: 's0', 17: 's1', 18: 's2', 19: 's3', 2: 'v0', 3: 'v1', 4: 'a0', 5: 'a1', 6: 'a2', 7: 'a3'}


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 1
    elf, fns, patches = Elf(argv[0]), functions(argv[1]), open(argv[2], newline='').read()
    ref = os.path.join(os.path.dirname(argv[2]), 'fps60_reference.toml')  # native functions' hooks (tools/native/fps60_reference.py)
    if os.path.exists(ref):
        with open(ref, newline='') as f:
            patches += f.read()
    have = set(int(x, 16) for x in re.findall(r'address = "(0x[0-9A-Fa-f]+)"\r?\nhook = "km_fps60_(?:step|phase)_ft', patches))
    toml = '--toml' in argv
    group = argv[argv.index('--toml') + 1] if toml and argv.index('--toml') + 1 < len(argv) else None
    only = [int(x, 16) for x in argv[3:] if x.startswith('0x')]
    global STEP
    for lo, hi, label, field, grp in RANGES:
        if group and group != grp:
            continue
        STEP = field
        kind = 'step' if field == 0x2F6 else 'phase'
        rows, sites = [], []
        for start, end, name in fns:
            if not lo <= start < hi or only and start not in only:
                continue
            fn = Fn(elf, start, end, name)
            if not any(fn.w(a) >> 26 == 0x28 and fn.w(a) & 0xFFFF == STEP for a in range(start, end, 4)):
                continue
            _, res, regs = analyse(fn)
            by = {}
            for (a, v), k in res.items():
                by.setdefault(a, {})[v] = 'must' if k == {'hit'} else 'may' if 'hit' in k else 'no'
            for a, v in sorted(by.items()):
                rows.append(f"{name} 0x{a:X} " + ', '.join(f'-> {t} {k}' for t, k in v.items()) + ('' if a not in have else ' (hooked)'))
                if set(v.values()) == {'must'} or a in READ_MUST:
                    sites.append((a, start, '/'.join(map(str, sorted(v))), *regs[a]))
        if toml:
            print(f"# {label}: {len(sites)} stores")
            for a, f, t, base, val in sites:
                print(f"[[patches.hooks]] # func_{f:08X} -> {kind} {t}")
                print(f'address = "0x{a:08X}"')
                print(f'hook = "km_fps60_{kind}_ft_{REG[base]}_{REG[val]}"')
                print('flag = "fps60"')
        else:
            print('\n'.join(rows))
            print(f"{label}: {len(sites)} fall-through stores")
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
