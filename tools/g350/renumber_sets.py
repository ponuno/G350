#!/usr/bin/env python3
"""Renumber DescriptorSet decorations for PanVK's maxBoundDescriptorSets = 4.

PanVK (Mali-G31, Vulkan 1.0) reports maxBoundDescriptorSets = 4, so a pipeline layout may contain at
most four descriptor sets. The renderer's guest layouts use three:

    0 = texture heap (guest set 0/1/2: the same VkDescriptorSet was bound at all three)
    1 = sampler heap (guest set 3)
    2 = upload ring  (guest set 4, created by patch_bda_to_ssbo.py)

usage: renumber_sets.py SRCDIR DSTDIR
"""
import os
import pathlib
import struct
import sys

OP_DECORATE = 71
DEC_DESCRIPTOR_SET = 34

MAPPING = {0: 0, 1: 0, 2: 0, 3: 1, 4: 2}


def patch(path, out_path, stats):
    data = path.read_bytes()
    if len(data) < 20 or data[:4] != b'\x03\x02\x23\x07':
        raise ValueError('%s: not SPIR-V' % path)
    words = list(struct.unpack('<%dI' % (len(data) // 4), data))
    i = 5
    n = len(words)
    changed = 0
    while i < n:
        wc = words[i] >> 16
        op = words[i] & 0xFFFF
        if wc == 0 or i + wc > n:
            raise ValueError('%s: truncated instruction at %d' % (path, i))
        if op == OP_DECORATE and wc >= 4 and words[i + 2] == DEC_DESCRIPTOR_SET:
            old = words[i + 3]
            new = MAPPING.get(old, old)
            if new != old:
                words[i + 3] = new
                changed += 1
        i += wc
    out_path.write_bytes(struct.pack('<%dI' % len(words), *words))
    stats['decorations'] += changed
    return changed


def main():
    src = pathlib.Path(sys.argv[1])
    dst = pathlib.Path(sys.argv[2])
    dst.mkdir(parents=True, exist_ok=True)
    stats = {'decorations': 0}
    files = sorted(src.glob('*.spv'))
    for p in files:
        patch(p, dst / p.name, stats)
    print('renumbered %d DescriptorSet decorations in %d files -> %s' %
          (stats['decorations'], len(files), dst))


if __name__ == '__main__':
    main()
