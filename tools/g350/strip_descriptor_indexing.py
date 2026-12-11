#!/usr/bin/env python3
"""Remove OpExtension "SPV_EXT_descriptor_indexing" from SPIR-V modules.

Why: the Mali-G31 blob (g29p1-12eac0, Arch-R) returns VK_ERROR_INITIALIZATION_FAILED from
vkCreateGraphicsPipelines for *any* module that declares this extension, even when the module
uses no descriptor-indexing feature and the device reports descriptorIndexing=false. XenosRecomp
emits the declaration in every guest shader, so every guest pipeline failed on this board
(0 drawn, black frame). Removing the (unused) declaration makes the same modules compile.

Modules that still validate after the removal are written; the rest are copied unchanged
(spirv-val --target-env vulkan1.1 is the gate, so a module that really uses descriptor indexing
keeps its extension).

usage: strip_descriptor_indexing.py IN_DIR OUT_DIR
"""
import pathlib
import struct
import subprocess
import sys

EXT = "SPV_EXT_descriptor_indexing"


def strip(path, out_path):
    data = path.read_bytes()
    w = list(struct.unpack("<%dI" % (len(data) // 4), data))
    out = w[:5]
    i = 5
    removed = 0
    while i < len(w):
        wc = w[i] >> 16
        op = w[i] & 0xFFFF
        if wc == 0 or i + wc > len(w):
            out.extend(w[i:])
            break
        if op == 10:  # OpExtension
            words = w[i + 1:i + wc]
            s = b"".join(struct.pack("<I", x) for x in words).split(b"\0", 1)[0].decode("utf-8", "replace")
            if s == EXT:
                removed += 1
                i += wc
                continue
        out.extend(w[i:i + wc])
        i += wc
    out_path.write_bytes(struct.pack("<%dI" % len(out), *out))
    return removed


def valid(path):
    return subprocess.run(["spirv-val", "--target-env", "vulkan1.1", str(path)],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0


def main():
    src, dst = sys.argv[1], sys.argv[2]
    pathlib.Path(dst).mkdir(parents=True, exist_ok=True)
    removed = kept = reverted = 0
    for p in pathlib.Path(src).glob("*.spv"):
        o = pathlib.Path(dst) / p.name
        if not valid(p):
            o.write_bytes(p.read_bytes())
            reverted += 1
            continue
        n = strip(p, o)
        if n and not valid(o):
            o.write_bytes(p.read_bytes())
            reverted += 1
        elif n:
            removed += 1
        else:
            kept += 1
    print("removed", removed, "no-ext", kept, "kept-invalid-or-used", reverted)


if __name__ == "__main__":
    main()
