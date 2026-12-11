#!/usr/bin/env python3
"""The objects' Moves and their step hold's hooks (F1, Dec 10: claude/f1-map.md, src/kamite/game/step_hold.h "objects").

A prop's or gimmick's Move (one per class, 0x171200 .. 0x1C9860) reads its mode (lbu +0x2F4), takes the mode's handler
from a member-function table and calls it (one jalr). The step hold decides at that call whether the handler is held
on this update (step_hold.cpp decideObject) and records what the handler left after it. A hook can't sit on the jalr
(nor on a jal: the recompiler takes hooks on plain instructions only), so: before the jalr on every way into it (an
unconditional b's delay slot, and the instruction that falls into the jalr), after it at the return address (the
delay slot of the jal there, when there is one). Each spot is checked: no other path reaches a "before" spot that
doesn't go on to the jalr, and no branch lands on an "after" spot.

    object_dispatch_census.py <SLUS_215.03> recomp/kamite_functions.csv            the list
    object_dispatch_census.py <SLUS_215.03> recomp/kamite_functions.csv --toml     the generated block for kamite.toml
    object_dispatch_census.py <SLUS_215.03> recomp/kamite_functions.csv --kinds [--toml]

--kinds: the 8 enemy classes whose update dispatches its mode the same way (batch E, Dec 11: claude/f1-map.md "The enemy
kinds' step hold"); they take the enemies' hold (km_fps60_kind_hold_<object>_<handler>: frame_patches.cpp kindStepHold,
step_hold.cpp dispatchHook with Dispatch::kind) and the enemies' km_fps60_hold_handler_end.

Hooks: km_fps60_obj_hold_<object register>_<handler register> (frame_patches.cpp objectStepHold), km_fps60_obj_hold_end.
The three native Moves (om_ticks.cpp modeTick) get theirs too: tools/native/fps60_reference.py moves them into the
reference. Needs rabbitizer.
"""
import csv
import struct
import sys

import rabbitizer

CAT = rabbitizer.InstrCategory.R5900
REG = {2: 'v0', 3: 'v1', 4: 'a0', 5: 'a1', 6: 'a2', 7: 'a3', 16: 's0', 17: 's1', 18: 's2', 19: 's3', 20: 's4'}
LO, HI = 0x171200, 0x1C9860  # the Moves (the last one starts at HI)
KINDS = {0x277568: 'cEm30', 0x278390: 'cEm32', 0x27BB78: 'cEm63', 0x27E0B0: 'cEm66', 0x27F1B0: 'cEm6b', 0x281968: 'cEm6c',
         0x2856C0: 'cEma2', 0x289E38: 'cEma5'}  # their updates (natives: 0x277568, 0x2856C0, 0x289E38)


class Elf:
    def __init__(self, path):
        d = self.d = open(path, 'rb').read()
        ph, n = struct.unpack_from('<I', d, 0x1C)[0], struct.unpack_from('<H', d, 0x2C)[0]
        self.segs = [(v[2], v[1], v[4]) for v in (struct.unpack_from('<8I', d, ph + 32 * i) for i in range(n)) if v[0] == 1]

    def u32(self, a):
        for va, off, fs in self.segs:
            if va <= a < va + fs - 3:
                return struct.unpack_from('<I', self.d, off + a - va)[0]
        return 0

    def ins(self, a):
        return rabbitizer.Instruction(self.u32(a), vram=a, category=CAT)


def sx(w):
    return (w & 0xFFFF) - ((w & 0x8000) << 1)


def target(elf, a):
    """a branch's or j's target (None for jr / jalr / jal)"""
    i, w = elf.ins(a), elf.u32(a)
    if i.isBranch():
        return a + 4 + 4 * sx(w)
    if w >> 26 == 2:
        return (a & 0xF0000000) | (w & 0x3FFFFFF) << 2
    return None


def moves(elf, csv_path, kinds=False):
    out = []
    for r in csv.DictReader(open(csv_path)):
        s, e = int(r['Start'], 16), int(r['End'], 16)
        if (s not in KINDS) if kinds else not LO <= s <= HI:
            continue
        loads = [a for a in range(s, e, 4) if elf.u32(a) >> 26 == 0x24 and elf.u32(a) & 0xFFFF == 0x2F4]
        jalrs = [a for a in range(s, e, 4) if elf.u32(a) & 0xFC00003F == 0x9]
        if not loads or not jalrs:
            continue
        if len(jalrs) != 1:
            raise SystemExit(f"{r['Name']}: {len(jalrs)} jalr")
        j = jalrs[0]
        obj, fn = elf.u32(loads[-1]) >> 21 & 31, elf.u32(j) >> 21 & 31
        into = {}  # address -> label of every branch / jump that lands there
        for a in range(s, e, 4):
            t = target(elf, a)
            if t is not None:
                into.setdefault(t, []).append(a)
        before = []
        for a in into.get(j, []):
            if elf.ins(a).getOpcodeName() != 'b':
                raise SystemExit(f"{r['Name']}: a conditional branch into the jalr at 0x{a:X}")
            if a + 4 in into:
                raise SystemExit(f"{r['Name']}: the delay slot 0x{a + 4:X} is a branch target")
            before.append(a + 4)
        p8 = elf.ins(j - 8)
        if p8.hasDelaySlot():
            raise SystemExit(f"{r['Name']}: 0x{j - 4:X} is a delay slot")
        if not (elf.ins(j - 4).isBranch() or elf.ins(j - 4).isJump()):
            before.append(j - 4)
        after = j + 12 if elf.ins(j + 8).hasDelaySlot() else j + 8
        for a in (j + 8, after):
            if a in into:
                raise SystemExit(f"{r['Name']}: 0x{a:X} (after the call) is a branch target")
        out.append((r['Name'], s, j, obj, fn, sorted(before), after))
    return out


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 1
    kinds = '--kinds' in argv
    found = moves(Elf(argv[0]), argv[1], kinds)
    if kinds and len(found) != len(KINDS):
        raise SystemExit(f'{len(found)} of the {len(KINDS)} kinds\' updates found')
    if kinds and '--toml' in argv:
        print(f'# 60 FPS, the enemy kinds (batch E, Dec 11, claude/f1-map.md): the enemies\' step hold at the {len(found)} enemy classes\'')
        print('# own mode calls: before the jalr on every way into it (frame_patches.cpp kindStepHold: decide, the record, the')
        print('# repeats and the jalr to NoOp_100318 when held), after it km_fps60_hold_handler_end. Generated: python3')
        print('# tools/fps60/object_dispatch_census.py <SLUS_215.03> recomp/kamite_functions.csv --kinds --toml')
        for name, s, j, obj, fn, before, after in found:
            for a in before:
                print(f'[[patches.hooks]] # {name} {KINDS[s]} (jalr 0x{j:X})')
                print(f'address = "0x{a:08X}"')
                print(f'hook = "km_fps60_kind_hold_{REG[obj]}_{REG[fn]}"')
                print('flag = "fps60"')
            print('[[patches.hooks]]')
            print(f'address = "0x{after:08X}"')
            print('hook = "km_fps60_hold_handler_end"')
            print('flag = "fps60"')
    elif '--toml' in argv:
        print(f'# 60 FPS, F1 (Dec 10, claude/f1-map.md): the objects\' step hold at their {len(found)} Moves\' handler calls: before the jalr on')
        print('# every way into it (frame_patches.cpp objectStepHold: decide, the record, the jalr to NoOp_100318 when held) and')
        print('# after it (km_fps60_obj_hold_end: what the handler left). Generated: python3 tools/fps60/object_dispatch_census.py')
        print('# <SLUS_215.03> recomp/kamite_functions.csv --toml')
        for name, s, j, obj, fn, before, after in found:
            for a in before:
                print(f'[[patches.hooks]] # {name} (jalr 0x{j:X})')
                print(f'address = "0x{a:08X}"')
                print(f'hook = "km_fps60_obj_hold_{REG[obj]}_{REG[fn]}"')
                print('flag = "fps60"')
            print('[[patches.hooks]]')
            print(f'address = "0x{after:08X}"')
            print('hook = "km_fps60_obj_hold_end"')
            print('flag = "fps60"')
    else:
        for name, s, j, obj, fn, before, after in found:
            print(f"{name} 0x{s:X}: jalr {REG[fn]} at 0x{j:X}, object {REG[obj]}, before " + ' '.join(f'0x{a:X}' for a in before) + f", after 0x{after:X}")
        print(f'{len(found)} ' + ('kinds' if kinds else 'Moves'))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
