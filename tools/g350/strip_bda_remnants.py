#!/usr/bin/env python3
"""Remove PhysicalStorageBuffer leftovers (capability 5347, dead PSB pointer types and casts).

Mali reports bufferDeviceAddress support but its shader compiler rejects the capability. After
patch_bda_to_ssbo.py has replaced the loads, everything PSB-related is dead and can go.
"""
import os
import pathlib
import struct
import sys
from collections import defaultdict

KEEP_PHYS_MODEL = os.environ.get("GTAV_KEEP_PHYS_MODEL") == "1"

OP_CAPABILITY = 17
OP_MEMORY_MODEL = 14
ADDRESSING_LOGICAL = 0
ADDRESSING_PHYSICAL = 5348
OP_TYPE_POINTER = 32
STORAGE_PHYSICAL = 5349
CAP_PHYSICAL_STORAGE = 5347

TYPE_OPS = {19, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 32, 33, 34, 35, 36, 37, 38, 39}


def result_id(op, ins):
    if op <= 16 or op in (17, 71, 72):
        return None
    if op in TYPE_OPS:
        return ins[1] if len(ins) > 1 else None
    if len(ins) > 2:
        return ins[2]
    return None


def operands(op, ins):
    if result_id(op, ins) is None:
        return ins[1:]
    if op in TYPE_OPS:
        return ins[2:]
    return ins[3:]


def strip(path, out_path):
    words = list(struct.unpack("<%dI" % (len(path.read_bytes()) // 4), path.read_bytes()))
    instrs = []
    i = 5
    while i < len(words):
        wc = words[i] >> 16
        op = words[i] & 0xFFFF
        instrs.append((op, words[i:i + wc]))
        i += wc

    psb_types = {ins[1] for op, ins in instrs
                 if op == OP_TYPE_POINTER and len(ins) >= 4 and ins[2] == STORAGE_PHYSICAL}

    # Reference counts of actual operands (text/debug instructions carry no ids).
    uses = defaultdict(int)
    for op, ins in instrs:
        if op <= 16:
            continue
        for w in operands(op, ins):
            uses[w] += 1

    removed = [False] * len(instrs)

    def ridx(idx):
        op, ins = instrs[idx]
        return result_id(op, ins)

    changed = True
    while changed:
        changed = False
        for idx, (op, ins) in enumerate(instrs):
            if removed[idx]:
                continue
            rid = ridx(idx)
            if rid is None or uses.get(rid, 0) != 0:
                continue
            is_psb_type = op == OP_TYPE_POINTER and len(ins) >= 4 and ins[2] == STORAGE_PHYSICAL
            value_of_psb = (op not in TYPE_OPS and len(ins) > 1 and ins[1] in psb_types)
            if not (is_psb_type or value_of_psb):
                continue
            removed[idx] = True
            changed = True
            for w in operands(op, ins):
                if uses.get(w):
                    uses[w] -= 1

    psb_left = any((not removed[idx]) and op == OP_TYPE_POINTER and len(ins) >= 4 and ins[2] == STORAGE_PHYSICAL
                   for idx, (op, ins) in enumerate(instrs))

    # The capability may only go if no PSB types survive; the addressing model must follow it.
    for idx, (op, ins) in enumerate(instrs):
        if removed[idx]:
            continue
        if op == OP_CAPABILITY and len(ins) >= 2 and ins[1] == CAP_PHYSICAL_STORAGE and not psb_left:
            removed[idx] = True
        elif op == 71 and len(ins) >= 2 and ins[1] in psb_types and uses.get(ins[1], 0) == 0:
            removed[idx] = True
        elif op == OP_MEMORY_MODEL and not psb_left and not KEEP_PHYS_MODEL and len(ins) >= 3 and ins[1] == ADDRESSING_PHYSICAL:
            ins = list(ins)
            ins[1] = ADDRESSING_LOGICAL
            instrs[idx] = (op, ins)

    kept = [ins for idx, (op, ins) in enumerate(instrs) if not removed[idx]]
    body = [w for ins in kept for w in ins]
    out_path.write_bytes(struct.pack("<%dI" % (5 + len(body)), *(words[:5] + body)))
    return sum(removed), psb_left


def main():
    src = pathlib.Path(sys.argv[1])
    dst = pathlib.Path(sys.argv[2])
    dst.mkdir(parents=True, exist_ok=True)
    files = sorted(src.glob("*.spv"))
    total = 0
    stuck = 0
    for i, p in enumerate(files):
        n, left = strip(p, dst / p.name)
        total += n
        stuck += 1 if left else 0
        if (i + 1) % 500 == 0:
            print("  %d/%d" % (i + 1, len(files)), flush=True)
    print("done: %d files, %d instructions removed, %d files with live PSB types" % (len(files), total, stuck))


if __name__ == "__main__":
    main()
