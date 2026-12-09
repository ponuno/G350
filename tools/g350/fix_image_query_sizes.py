#!/usr/bin/env python3
"""Repair the sizes that strip_image_queries.py turned into OpUndef.

That pass replaced OpImageQuerySize* with an undefined value so Mali would not hang compiling
them, with the note that the real sizes would be supplied by the renderer. They never were, so a
shader that computes `uv + 1.0 / size` divides by zero: the coordinate becomes inf, every fragment
samples one texel, and whole screens come out as a single colour (the boot fade, the loading art).

The query result is only ever used here for a half-texel offset (`1.0 / size`) or a normalisation
that a zero keeps harmless, so the division result is replaced by a zero of the same type.

usage: fix_image_query_sizes.py IN_DIR OUT_DIR [--dry-run]
"""
import pathlib
import struct
import sys

OP_UNDEF = 1
OP_CONSTANT = 43
OP_CONSTANT_NULL = 46
OP_LOAD = 61
OP_STORE = 62
OP_VARIABLE = 59
OP_COPY_OBJECT = 83
OP_FUNCTION = 54
OP_CONVERT_U_TO_F = 112
OP_FDIV = 136
OP_FMUL = 133
OP_FADD = 129

QUERY_OPS = {103, 104, 105, 106, 107}


def parse(words):
    out = []
    i = 5
    while i < len(words):
        wc = words[i] >> 16
        op = words[i] & 0xFFFF
        if wc == 0 or i + wc > len(words):
            raise ValueError("bad instruction at %d" % i)
        out.append([op, list(words[i:i + wc])])
        i += wc
    return out


def uses_of(instrs, ident):
    """Indices of instructions whose operands mention ident."""
    out = []
    for i, (op, ins) in enumerate(instrs):
        if op in (OP_FUNCTION,):
            continue
        # operands start at 3 for instructions with a result, 1 otherwise; a plain scan is fine
        if ident in ins[1:]:
            out.append(i)
    return out


def one_float_constant(instrs):
    """IDs of float constants equal to 1.0 (scalar), for the 1.0 / size pattern."""
    ids = set()
    for op, ins in instrs:
        if op == OP_CONSTANT and len(ins) >= 4:
            bits = ins[3]
            if struct.unpack("<f", struct.pack("<I", bits))[0] == 1.0:
                ids.add(ins[2])
    return ids


def fix(path, out_path, dry):
    words = list(struct.unpack("<%dI" % (len(path.read_bytes()) // 4), path.read_bytes()))
    instrs = parse(words)
    has_undef = any(op == OP_UNDEF for op, _ in instrs)
    if not has_undef:
        if not dry:
            out_path.write_bytes(path.read_bytes())
        return "noquery", 0

    # Undef results produced by the strip pass, and the copies the repair pass made of them.
    undef_ids = {ins[2] for op, ins in instrs if op == OP_UNDEF and len(ins) >= 3}
    changed = True
    while changed:
        changed = False
        for op, ins in instrs:
            if op == OP_COPY_OBJECT and len(ins) >= 4 and ins[3] in undef_ids and ins[2] not in undef_ids:
                undef_ids.add(ins[2])
                changed = True
    # OpConvertUToF results fed by an undefined size (a direct OpUndef, or a load from a function
    # variable the repair pass created for it and never stored to).
    dead_vars = set()
    stored = set()
    for op, ins in instrs:
        if op == OP_STORE and len(ins) >= 3:
            stored.add(ins[2])
    for op, ins in instrs:
        if op == OP_VARIABLE and len(ins) >= 4 and ins[3] == 7 and ins[2] not in stored:
            dead_vars.add(ins[2])
    loads = {}  # load result -> pointer
    for op, ins in instrs:
        if op == OP_LOAD and len(ins) >= 4:
            loads[ins[2]] = ins[3]
    conv = {}  # result id -> result type
    for op, ins in instrs:
        if op == OP_CONVERT_U_TO_F and len(ins) >= 4:
            src = ins[3]
            if src in undef_ids or loads.get(src) in dead_vars:
                conv[ins[2]] = ins[1]

    replaced = 0
    leftover = 0
    new_consts = []
    next_id = words[3]
    for i, (op, ins) in enumerate(instrs):
        if op != OP_FDIV or len(ins) < 5:
            continue
        rtype, rid, den = ins[1], ins[2], ins[4]
        if den not in conv:
            continue
        nid = next_id
        next_id += 1
        new_consts.append([OP_CONSTANT_NULL | (3 << 16), rtype, nid])
        instrs[i] = [OP_COPY_OBJECT, [OP_COPY_OBJECT | (4 << 16), rtype, rid, nid]]
        replaced += 1

    # Any other uses of the undef-derived value are suspicious; report them.
    for cid in conv:
        for idx in uses_of(instrs, cid):
            op = instrs[idx][0]
            if op not in (OP_FDIV,):
                leftover += 1

    if not replaced:
        return "unfixed", leftover
    if not dry:
        final = []
        inserted = False
        for op, ins in instrs:
            if op == OP_FUNCTION and not inserted:
                final.extend(new_consts)
                inserted = True
            final.append(ins)
        if not inserted:
            final.extend(new_consts)
        body = [w for ins in final for w in ins]
        header = words[:5]
        header[3] = max(words[3], next_id)
        out_path.write_bytes(struct.pack("<%dI" % (len(header) + len(body)), *(header + body)))
    return "fixed", leftover


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    dry = "--dry-run" in sys.argv
    src, dst = pathlib.Path(args[0]), (pathlib.Path(args[1]) if len(args) > 1 else None)
    if dst and not dry:
        dst.mkdir(parents=True, exist_ok=True)
    stats = {"fixed": 0, "noquery": 0, "unfixed": 0}
    leftover = 0
    for p in sorted(src.glob("*.spv")):
        r, left = fix(p, dst / p.name if dst else None, dry)
        stats[r] += 1
        leftover += left
    print(stats, "leftover-uses", leftover)


if __name__ == "__main__":
    main()
