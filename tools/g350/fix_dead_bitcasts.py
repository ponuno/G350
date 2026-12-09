#!/usr/bin/env python3
"""Drop dead OpBitcast instructions that name a type the BDA->texel patch removed.

patch_bda_to_texbuf.py rewrites guest-memory loads to fetch from the set-4 texel ring and deletes
the PhysicalStorageBuffer pointer types, but some modules keep a now-unused
    %x = OpBitcast %removed_pointer_type %uint
The module then fails spirv-val ("ID has not been defined") and the port skips every draw that
uses that shader (GTA V's boot/Bink shaders among them). Removing such an instruction is safe when
its result has no users; when it does, the users take the bitcast's source value instead (a
uint->pointer bitcast of a value that is now consumed as a uint is a no-op).

usage: fix_dead_bitcasts.py IN_DIR OUT_DIR
Needs spirv-dis/spirv-as/spirv-val on PATH.
"""
import os
import re
import subprocess
import sys
import tempfile

DIS = "spirv-dis"
AS = "spirv-as"
VAL = "spirv-val"
TARGET = "vulkan1.1"

DEF = re.compile(r"^\s*%(\d+)\s*=\s*(Op\w+)")
BITCAST = re.compile(r"^(\s*)%(\d+)\s*=\s*OpBitcast\s+%(\d+)\s+(.+?)\s*$")
IDENT = re.compile(r"%(\d+)")


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, **kw)


def defined_ids(lines):
    ids = set()
    for line in lines:
        m = DEF.match(line)
        if m:
            ids.add(m.group(1))
    return ids


def type_ids_defined(lines):
    """Result IDs of OpType* instructions (what a bitcast result type must name)."""
    out = set()
    for line in lines:
        m = DEF.match(line)
        if m and m.group(2).startswith("OpType"):
            out.add(m.group(1))
    return out


def fix_module(src, dst):
    dis = run([DIS, "--raw-id", src])
    if dis.returncode != 0 or not dis.stdout:
        return False, "disassemble"
    lines = dis.stdout.splitlines(keepends=True)
    types = type_ids_defined(lines)

    removed = []
    for i, line in enumerate(lines):
        m = BITCAST.match(line.rstrip("\n"))
        if not m:
            continue
        res, ty = m.group(2), m.group(3)
        if ty in types:
            continue
        removed.append((i, res, m.group(4)))

    if not removed:
        return False, "no dead bitcast"

    for i, res, value in removed:
        # Re-point users of the removed instruction at its source operand.
        pat = re.compile(r"%" + res + r"\b")
        for j, line in enumerate(lines):
            if j == i:
                continue
            if pat.search(line):
                lines[j] = pat.sub(value, lines[j])
        lines[i] = ""
    text = "".join(l for l in lines if l.strip())

    with tempfile.NamedTemporaryFile("w", suffix=".spvasm", delete=False) as f:
        f.write(text)
        asm = f.name
    try:
        built = run([AS, "--target-env", TARGET, asm, "-o", dst])
        if built.returncode != 0:
            return False, "assemble: " + (built.stderr.strip().splitlines() or [""])[0]
        val = run([VAL, "--target-env", TARGET, dst])
        if val.returncode != 0:
            return False, "validate: " + (val.stderr.strip().splitlines() or [""])[0]
    finally:
        os.unlink(asm)
    return True, "ok"


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 1
    src_dir, dst_dir = sys.argv[1], sys.argv[2]
    os.makedirs(dst_dir, exist_ok=True)
    fixed = skipped = 0
    for name in sorted(os.listdir(src_dir)):
        if not name.endswith(".spv"):
            continue
        ok, why = fix_module(os.path.join(src_dir, name), os.path.join(dst_dir, name))
        if ok:
            fixed += 1
            print("fixed", name)
        else:
            skipped += 1
            print("skip ", name, "-", why)
    print(f"fixed={fixed} skipped={skipped}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
