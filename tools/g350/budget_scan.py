#!/usr/bin/env python3
"""Find MOVZ/MOVK-built integer constants that look like memory budgets (8 MB .. 512 MB).

GTA V's streamer keeps its own residency budget; on the 360 it is a fixed number of bytes. If the
constant is built in code (MOVZ/MOVK), it shows up here with the containing function.
"""
import struct
import sys
sys.path.insert(0, '/home/vasya/gtav-lod/tools/g350')
from lod_scan import Elf

SO = sys.argv[1] if len(sys.argv) > 1 else \
    '/mnt/c/Users/vasya/AppData/Local/Temp/opencode/syms/storage/roms/ports/gtav-g350/runtime_candidate26/gtav_game.so'
LO, HI = 8 << 20, 512 << 20

elf = Elf(SO)
text = next(s for s in elf.sections if s['sname'] == '.text')
base, off, size = text['addr'], text['offset'], text['size']

mz = {}
hits = []
for i in range(0, size - 8, 4):
    insn = struct.unpack_from('<I', elf.data, off + i)[0]
    pc = base + i
    # MOVZ Wd/Xd, #imm16, LSL #hw  (32/64-bit, opc=10)
    if (insn & 0x7F800000) == 0x52800000:
        rd = insn & 0x1F
        hw = (insn >> 21) & 3
        imm = (insn >> 5) & 0xFFFF
        mz[rd] = (imm << (16 * hw), pc)
        val = mz[rd][0]
        if LO <= val <= HI:
            name, delta = elf.func_at(pc)
            hits.append((val, pc, name, delta))
        continue
    # MOVK Wd, #imm16, LSL #hw
    if (insn & 0x7F800000) == 0x72800000:
        rd = insn & 0x1F
        if rd in mz:
            hw = (insn >> 21) & 3
            imm = (insn >> 5) & 0xFFFF
            val = (mz[rd][0] & ~(0xFFFF << (16 * hw))) | (imm << (16 * hw))
            mz[rd] = (val, mz[rd][1])
            if LO <= val <= HI:
                name, delta = elf.func_at(mz[rd][1])
                hits.append((val, mz[rd][1], name, delta))
        continue

seen = set()
uniq = []
for val, pc, name, delta in hits:
    key = (val, name)
    if key in seen:
        continue
    seen.add(key)
    uniq.append((val, pc, name, delta))
uniq.sort()
print('value\tbytes\tcount\tsample_function')
from collections import Counter
cnt = Counter(v for v, _, _, _ in uniq)
first = {}
for v, pc, name, delta in uniq:
    first.setdefault(v, (pc, name, delta))
for val, n in cnt.most_common(40):
    pc, name, delta = first[val]
    print('%d\t0x%x\t%d\t%s+0x%x' % (val, val, n, name or '?', delta))
print('%d candidates, %d distinct values' % (len(uniq), len(cnt)), file=sys.stderr)
