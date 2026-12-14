#!/usr/bin/env python3
"""Audit the GR52 SPIR-V set 0 binding 0 heap. Optionally migrate 64-slot copies."""
import argparse
from collections import Counter
from pathlib import Path
import re
import shutil
import struct

SLOTS = 256


def inspect(data, migrate=False):
    if len(data) < 20 or len(data) % 4 or data[:4] != b"\x03\x02#\x07":
        raise ValueError("expected little-endian SPIR-V")
    words = list(struct.unpack(f"<{len(data) // 4}I", data))
    sets, bindings, arrays, pointers, constants, variables = {}, {}, {}, {}, {}, {}
    sampled_images = set()
    i = 5
    while i < len(words):
        count, op = words[i] >> 16, words[i] & 65535
        if not count or i + count > len(words):
            raise ValueError(f"invalid instruction at word {i}")
        ins = words[i:i + count]
        if op == 71 and count == 4:  # OpDecorate
            if ins[2] == 34:
                sets[ins[1]] = ins[3]
            elif ins[2] == 33:
                bindings[ins[1]] = ins[3]
        elif op == 25 and count >= 9 and ins[7] == 1:  # OpTypeImage, Sampled
            sampled_images.add(ins[1])
        elif op in (28, 29):  # OpTypeArray / OpTypeRuntimeArray
            arrays[ins[1]] = (i, ins[2], ins[3] if op == 28 else None)
        elif op == 32 and ins[2] == 0:  # OpTypePointer UniformConstant
            pointers[ins[1]] = ins[3]
        elif op == 43 and count == 4:  # OpConstant
            constants[ins[2]] = (ins[1], ins[3])
        elif op == 59 and ins[3] == 0:  # OpVariable UniformConstant
            variables[ins[2]] = ins[1]
        i += count

    lengths, edits = Counter(), {}
    for var, ptr in variables.items():
        if sets.get(var) != 0 or bindings.get(var) != 0:
            continue
        array = pointers.get(ptr)
        if array not in arrays or arrays[array][1] not in sampled_images:
            continue
        offset, _, length = arrays[array]
        kind, size = constants.get(length, (None, "runtime" if length is None else "unknown"))
        lengths[size] += 1
        if migrate and size == 64:
            if any(pointers.get(other) == array and (sets.get(v), bindings.get(v)) != (0, 0)
                   for v, other in variables.items()):
                raise ValueError("array type shared with a different descriptor binding")
            edits[offset] = kind
    # Change only the array's length operand. Its old constant may also be used for arithmetic.
    for offset, kind in sorted(edits.items(), reverse=True):
        new_id = words[3]
        words[3] += 1
        words[offset + 3] = new_id
        words[offset:offset] = [(4 << 16) | 43, kind, new_id, SLOTS]
    return lengths, struct.pack(f"<{len(words)}I", *words) if edits else data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--output", type=Path, help="new directory for a migrated copy including sidecars")
    args = parser.parse_args()
    src = args.source.resolve()
    if src.is_file() and src.suffix == ".h":
        if args.output:
            parser.error("rebuild headers with DXC instead of migrating them")
        match = re.search(r"g_native_resolve_ps\[\]\s*=\s*\{([^}]*)\}", src.read_text())
        if not match:
            parser.error("expected a DXC native_resolve_ps.h header")
        data = bytes(int(x.strip(), 0) for x in match[1].split(",") if x.strip())
        sizes, _ = inspect(data)
        print(f"PSResolve set 0 binding 0: {dict(sizes)}")
        if sizes != Counter({SLOTS: 1}):
            parser.error(f"rebuild PSResolve with a {SLOTS}-entry heap")
        return
    files = sorted(src.rglob("*.spv"))
    if not files:
        parser.error("no .spv files found")
    dst = args.output.resolve() if args.output else None
    if dst and (dst.exists() or src in dst.parents):
        parser.error("choose a new output directory outside the source tree")
    totals, changes = Counter(), {}
    for path in files:
        data = path.read_bytes()
        try:
            sizes, patched = inspect(data, dst is not None)
        except (ValueError, IndexError) as error:
            parser.error(f"{path}: {error}")
        totals.update(sizes)
        if patched != data:
            changes[path.relative_to(src)] = patched
    print(f"{len(files)} modules, sampled image arrays by original length: {dict(totals)}")
    if dst:
        shutil.copytree(src, dst)
        for relative, data in changes.items():
            (dst / relative).write_bytes(data)
        print(f"Updated {len(changes)} modules in {dst}. Only fixed 64-slot arrays were migrated.")


if __name__ == "__main__":
    main()
