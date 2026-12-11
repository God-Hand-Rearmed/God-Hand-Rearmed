#!/usr/bin/env python3
"""Which steps of the enemies' handlers begin by starting a motion (src/kamite/fps60_setup_steps.inc, step_hold.cpp).

From each step's first blocks (fallthrough_census.py) every path is followed, both ways at each branch and through the
jump tables by kind, to its first motion call: func_002A8578 (starts a motion) or moveMotion (runs on). A step counts when
every path starts one.

    setup_census.py <SLUS_215.03> recomp/kamite_functions.csv > src/kamite/fps60_setup_steps.inc
    setup_census.py <SLUS_215.03> recomp/kamite_functions.csv --list     each phase: set / move / mixed steps
    setup_census.py <SLUS_215.03> recomp/kamite_functions.csv --kinds [--list] > src/kamite/fps60_kind_setup_steps.inc

--kinds: the 8 enemy classes with their own mode tables (batch E, claude/f1-map.md "The enemy kinds' step hold"): modes 0 - 2
(mode 0's phase table follows them), each a phase dispatcher (lbu +0x2F5, its bound, the phase table, one jalr): each phase's
handler, keyed by the mode's function and the phase (step_hold.cpp kindStartsMotion; the hold has the function in hand).
"""
import sys
from fallthrough_census import Elf, Fn, MAXSTEP, analyse, functions, sx16
START, MOVE = 0x2A8578, 0x157C18
TABLES = ((0, 0x3BF1C8, 174), (1, 0x3BF738, 40), (2, 0x3BF878, 5))
KIND_TABLES = (0x3BFAC0, 0x3BFB00, 0x3BFE00, 0x3BFE70, 0x3BFE98, 0x3BFF40, 0x3C03E0, 0x3C0468)  # cEm30 .. cEma5's mode tables


def table(fn, a):
    """the targets of the jump table `jr` at a (sltiu rX, rY, n ... lui / addiu base ... lw, jr), or None"""
    n = base = None; hi = {}
    for b in range(max(fn.start, a - 64), a, 4):
        w = fn.w(b); op = w >> 26; rs, rt = w >> 21 & 31, w >> 16 & 31
        if op == 0xB: n = w & 0xFFFF
        elif op == 0xF: hi[rt] = (w & 0xFFFF) << 16
        elif op == 9 and rs in hi and rs == rt: base = (hi[rs] + sx16(w)) & 0xFFFFFFFF
        elif op == 9 and rs in hi: base = (hi[rs] + sx16(w)) & 0xFFFFFFFF
    if n is None or base is None or n > 256: return None
    t = [fn.elf.u32(base + 4 * i) for i in range(n)]
    return t if all(x is not None and fn.start <= x < fn.end for x in t) else None


def first(fn, blocks):
    """what the paths from these blocks come to first: 'set', 'move', 'ret' (neither), '?' (a jump not followed)"""
    out, seen, todo = set(), set(), list(blocks)
    while todo:
        a = todo.pop()
        while a not in seen:
            seen.add(a)
            if not fn.start <= a < fn.end: out.add('?'); break
            w = fn.w(a); op = w >> 26; fnc = w & 63
            if op == 3:
                t = (w & 0x3FFFFFF) << 2
                if t in (START, MOVE): out.add('set' if t == START else 'move'); break
                a += 8; continue
            if op == 0 and fnc == 8:
                if w >> 21 & 31 == 31: out.add('ret'); break
                t = table(fn, a)
                if t is None: out.add('?')
                else: todo += t
                break
            if op == 2: a = (w & 0x3FFFFFF) << 2; continue
            if op in (1, 4, 5, 6, 7, 20, 21, 22, 23) or op == 0x11 and w >> 21 & 31 == 8:
                t = a + 4 + 4 * sx16(w)
                if op == 4 and w >> 16 & 0x3FF == 0: a = t; continue  # b
                todo.append(t); a += 8; continue
            a += 4
    return out


def phase_dispatch(elf, f, ends):
    """(phase table, count) when f is a phase dispatcher (lbu +0x2F5; its bound: sltiu n, or `bnel phase, zero` = one phase;
    lui / addiu the table's base, in .data or copied to the stack first; one jalr), else None"""
    end = ends[f][0]
    ws = [elf.u32(a) for a in range(f, end, 4)]
    if end - f > 0x200 or sum(1 for w in ws if w & 0xFC00003F == 9) != 1 or not any(w >> 26 == 0x24 and w & 0xFFFF == 0x2F5 for w in ws):
        return None
    n = next((w & 0xFFFF for w in ws if w >> 26 == 0xB), None)
    if n is None and any(w >> 26 == 0x15 and w >> 16 & 31 == 0 for w in ws):  # bnel phase, zero: `if (phase) phase = 0`
        n = 1
    hi = {}; base = None
    for w in ws:
        op, rs, rt = w >> 26, w >> 21 & 31, w >> 16 & 31
        if op == 0xF: hi[rt] = (w & 0xFFFF) << 16
        elif op == 9 and rs in hi and base is None: base = (hi[rs] + sx16(w)) & 0xFFFFFFFF
    return (base, n) if n and base else None


def kinds(elf, ends, argv):
    """the kinds' rows: (mode function, phase or 0xFF, its handler, {step: first})"""
    fns = []
    for at in KIND_TABLES:  # modes 0 - 2 (mode 0's phase table follows them)
        for m in range(3):
            f = elf.u32(at + 8 * m + 4)
            if f not in ends: raise SystemExit(f'0x{at:X} mode {m}: 0x{f:X} is no function')
            if f not in fns: fns.append(f)
    rows, cache = [], {}
    def steps(h):
        if h not in cache:
            fn = Fn(elf, h, *ends[h]); entry = analyse(fn)[0]
            cache[h] = {t: first(fn, entry[t]) for t in range(MAXSTEP) if entry[t]}
        return cache[h]
    for f in sorted(fns):
        if ends[f][1].startswith('NoOp'): continue
        pd = phase_dispatch(elf, f, ends)
        if pd:
            base, n = pd
            for p in range(n):
                h = elf.u32(base + 8 * p + 4)
                if h in ends: rows.append((f, p, h, steps(h)))
        else:
            raise SystemExit(f'0x{f:X} ({ends[f][1]}): a mode function that is no phase dispatcher (the lookup has no row for it)')
    if '--list' in argv:
        for f, p, h, c in rows:
            print(f'0x{f:X}/{p} 0x{h:X} ' + ' '.join(f"{t}:{'+'.join(sorted(k))}" for t, k in c.items() if t < 16))
    else:
        print('// setup_census.py --kinds: the enemy kinds\' mode functions (phase dispatchers, modes 0 - 2) and their phases: the steps')
        print('// that begin by starting a motion (bit = step); sorted by function, phase')
        print('constexpr KindSetupSteps kKindSetupSteps[] = {')
        for f, p, h, c in rows:
            m = sum(1 << t for t, k in c.items() if k == {'set'} and t < 32)
            print(f'    {{0x{f:X}u, 0x{p:X}u, 0x{m:X}u}}, // 0x{h:X}')
        print('};')
    return 0


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 1
    elf = Elf(argv[0]); ends = {a: (b, n) for a, b, n in functions(argv[1])}; cache = {}
    if '--kinds' in argv:
        return kinds(elf, ends, argv)
    for mode, at, count in TABLES:
        rows = []
        for p in range(count):
            f = elf.u32(at + 8 * p + 4)
            if f not in cache:
                cache[f] = {}
                if f in ends:
                    fn = Fn(elf, f, *ends[f]); entry = analyse(fn)[0]
                    cache[f] = {t: first(fn, entry[t]) for t in range(MAXSTEP) if entry[t]}
            rows.append((p, f, cache[f]))
        if '--list' in argv:
            for p, f, c in rows:
                print(f'{mode}/{p} 0x{f:X} ' + ' '.join(f"{t}:{'+'.join(sorted(k))}" for t, k in c.items() if t < 16))
        else:
            print(f'// setup_census.py: mode {mode}, the steps of each phase that begin by starting a motion (bit = step)')
            print(f'constexpr uint32_t kSetupSteps{mode}[] = {{')
            m = [sum(1 << t for t, k in c.items() if k == {'set'} and t < 32) for _, _, c in rows]
            for i in range(0, count, 12): print('    ' + ' '.join(f'0x{x:X}u,' for x in m[i:i + 12]))
            print('};')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
