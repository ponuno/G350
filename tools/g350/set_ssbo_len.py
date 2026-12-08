#!/usr/bin/env python3
"""Rewrite the SSBO Block array length constant in patched SPIR-V (diagnostic)."""
import pathlib
import struct
import sys

data = pathlib.Path(sys.argv[1]).read_bytes()
words = list(struct.unpack("<%dI" % (len(data) // 4), data))
old = int(sys.argv[2])
new = int(sys.argv[3])
changed = 0
i = 5
while i < len(words):
    wc = words[i] >> 16
    op = words[i] & 0xFFFF
    if op == 43 and wc == 4 and words[i + 3] == old:
        words[i + 3] = new
        changed += 1
    i += wc
pathlib.Path(sys.argv[1]).write_bytes(struct.pack("<%dI" % len(words), *words))
print(pathlib.Path(sys.argv[1]).name, "constants changed:", changed)
