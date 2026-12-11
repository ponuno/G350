#!/usr/bin/env python3
"""Find candidate stream/LOD distance constants in a recompiled AArch64 game library.

The GTA V recomp keeps the guest's own streaming code: the draw distance / LOD switch points are
float constants loaded by `ADRP`+`ADD` pairs from `.text`/`.rodata`. This tool walks `.text`,
decodes those pairs, reads the referenced 4-byte value, keeps the float-looking "distance"
candidates and names the containing `sub_XXXXXXXX` function, so a candidate can be patched and
tested in isolation.

usage: lod_scan.py GTAV_GAME_SO [--min 10] [--max 20000] [--out candidates.tsv]
"""

import argparse
import math
import struct
import sys

SHT_SYMTAB = 2
STT_FUNC = 2


class Elf:
    def __init__(self, path):
        with open(path, 'rb') as f:
            self.data = f.read()
        if self.data[:4] != b'\x7fELF' or self.data[4] != 2:
            raise SystemExit('not a 64-bit ELF')
        (self.e_shoff,) = struct.unpack_from('<Q', self.data, 0x28)
        self.e_shentsize, self.e_shnum, self.e_shstrndx = struct.unpack_from('<HHH', self.data, 0x3A)
        self.sections = []
        for i in range(self.e_shnum):
            off = self.e_shoff + i * self.e_shentsize
            name, sh_type, flags, addr, offset, size, link, info, align, entsize = struct.unpack_from(
                '<IIQQQQIIQQ', self.data, off)
            self.sections.append(dict(name=name, type=sh_type, addr=addr, offset=offset, size=size,
                                      link=link, entsize=entsize))
        strtab = self.sections[self.e_shstrndx]
        for s in self.sections:
            s['sname'] = self._cstr(strtab['offset'] + s['name'])
        self.symbols = self._load_symbols()

    def _cstr(self, off):
        end = self.data.find(b'\0', off)
        return self.data[off:end].decode('ascii', 'replace')

    def _load_symbols(self):
        out = []
        for s in self.sections:
            if s['type'] != SHT_SYMTAB:
                continue
            strtab = self.sections[s['link']]
            count = s['size'] // 24
            for i in range(count):
                off = s['offset'] + i * 24
                st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from(
                    '<IBBHQQ', self.data, off)
                if (st_info & 0xF) == STT_FUNC and st_size:
                    out.append((st_value, st_value + st_size, self._cstr(strtab['offset'] + st_name)))
        out.sort()
        return out

    def func_at(self, addr):
        lo, hi = 0, len(self.symbols)
        while lo < hi:
            mid = (lo + hi) // 2
            if self.symbols[mid][1] <= addr:
                lo = mid + 1
            else:
                hi = mid
        if lo < len(self.symbols):
            start, end, name = self.symbols[lo]
            if start <= addr < end:
                return name, addr - start
        return None, 0

    def section_of(self, addr):
        for s in self.sections:
            if s['addr'] and s['addr'] <= addr < s['addr'] + s['size']:
                return s
        return None

    def u32_at(self, addr):
        s = self.section_of(addr)
        if not s:
            return None
        off = s['offset'] + (addr - s['addr'])
        if off + 4 > len(self.data):
            return None
        return struct.unpack_from('<I', self.data, off)[0]


def decode_candidates(elf, lo, hi):
    text = next(s for s in elf.sections if s['sname'] == '.text')
    base, off, size = text['addr'], text['offset'], text['size']
    found = {}
    pending = {}  # reg -> (page, insn addr)

    def record(target, load_pc):
        val = elf.u32_at(target)
        if val is None:
            return
        f = struct.unpack('<f', struct.pack('<I', val))[0]
        if math.isfinite(f) and lo <= f <= hi and abs(f) > 1e-6:
            key = (target, val)
            if key not in found:
                name, delta = elf.func_at(load_pc)
                found[key] = (f, target, load_pc, name, delta)

    for i in range(0, size - 8, 4):
        insn = struct.unpack_from('<I', elf.data, off + i)[0]
        pc = base + i
        # ADRP
        if (insn & 0x9F000000) == 0x90000000:
            rd = insn & 0x1F
            immlo = (insn >> 29) & 3
            immhi = (insn >> 5) & 0x7FFFF
            imm = (immhi << 2) | immlo
            if imm & (1 << 20):
                imm -= 1 << 21
            pending[rd] = ((pc & ~0xFFF) + (imm << 12), pc)
            continue
        # ADD (immediate, 64-bit): ADD Xd, Xn, #imm{, LSL #12}
        if (insn & 0xFF800000) == 0x91000000:
            rd, rn = insn & 0x1F, (insn >> 5) & 0x1F
            if rn in pending:
                page, adrp_pc = pending[rn]
                imm12 = (insn >> 10) & 0xFFF
                shift = 12 if (insn >> 22) & 1 else 0
                record(page + (imm12 << shift), adrp_pc)
            continue
        # LDR (immediate, unsigned offset): 32-bit int 0xB9400000 / SIMD 32-bit 0xBD400000
        if (insn & 0xFFC00000) in (0xB9400000, 0xBD400000):
            rn = (insn >> 5) & 0x1F
            if rn in pending:
                page, adrp_pc = pending[rn]
                record(page + (((insn >> 10) & 0xFFF) << 2), adrp_pc)
            continue
        # LDR (literal): 32-bit int 0x18000000 / SIMD 32-bit 0x1C000000
        if (insn & 0xFF000000) in (0x18000000, 0x1C000000):
            imm19 = (insn >> 5) & 0x7FFFF
            if imm19 & (1 << 18):
                imm19 -= 1 << 19
            record(pc + (imm19 << 2), pc)
            continue
        # FMOV Sd, #imm8 (float literal in the instruction itself)
        if (insn & 0xFFE01FE0) == 0x1E201000:
            imm8 = (insn >> 13) & 0xFF
            sign = (imm8 >> 7) & 1
            exp = (imm8 >> 4) & 7
            frac = imm8 & 0xF
            if exp == 0:
                f = frac / 16.0 * 2.0 ** -2
            elif exp == 7:
                f = (1.0 + frac / 16.0) * 2.0 ** 8
            else:
                f = (1.0 + frac / 16.0) * 2.0 ** (exp - 3)
            if sign:
                f = -f
            if math.isfinite(f) and lo <= f <= hi and abs(f) > 1e-6:
                found[(pc, struct.unpack('<I', struct.pack('<f', f))[0])] = (
                    f, pc, pc, *elf.func_at(pc))
            continue
        # keep pending entries only for a few instructions
        if pending:
            for k in list(pending):
                if pc - pending[k][1] > 24:
                    del pending[k]
    return found


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('so')
    ap.add_argument('--min', type=float, default=10.0)
    ap.add_argument('--max', type=float, default=20000.0)
    ap.add_argument('--out', default='')
    args = ap.parse_args()

    elf = Elf(args.so)
    found = decode_candidates(elf, args.min, args.max)
    rows = sorted([(v[0], v[1], v[2], v[3], v[4]) for v in found.values()], key=lambda r: r[0])
    print(f'{len(rows)} candidate constants in [{args.min}, {args.max}]', file=sys.stderr)
    print('value\tconst_addr\tload_addr\tfunction\t+off')
    for f, const, load, name, delta in rows:
        print(f'{f:g}\t0x{const:x}\t0x{load:x}\t{name or "?"}\t0x{delta:x}')
    if args.out:
        with open(args.out, 'w') as fp:
            fp.write('value\tconst_addr\tload_addr\tfunction\toffset\n')
            for f, const, load, name, delta in rows:
                fp.write(f'{f:g}\t0x{const:x}\t0x{load:x}\t{name or "?"}\t0x{delta:x}\n')


if __name__ == '__main__':
    main()
