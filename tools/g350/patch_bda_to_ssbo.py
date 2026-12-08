#!/usr/bin/env python3
"""Replace PhysicalStorageBuffer (BDA) loads in XenosRecomp SPIR-V with storage-buffer loads.

The native renderer passes byte offsets (into its upload ring) instead of 64-bit device
addresses once this pass has been applied, and binds that ring as a single SSBO at set 4,
binding 0, with a fixed 64 MiB (16,777,216 uint) array. Mali cannot compile the BDA path.
"""
import os
import pathlib
import struct
import sys

OP_CONSTANT_NULL = 46

TEXTURE_WORDS = 16777216  # 64 MiB / 4

OP_TYPE_VECTOR = 23
OP_TYPE_ARRAY = 28
OP_TYPE_RUNTIME_ARRAY = 29
OP_TYPE_STRUCT = 30
OP_TYPE_POINTER = 32
OP_TYPE_INT = 21
OP_CONSTANT = 43
OP_FUNCTION = 54
OP_VARIABLE = 59
OP_ACCESS_CHAIN = 65
OP_LOAD = 61
OP_COMPOSITE_CONSTRUCT = 80
OP_COPY_OBJECT = 83
OP_UCONVERT = 113
OP_BITCAST = 124
OP_IADD = 128
OP_SHIFT_RIGHT_LOGICAL = 195
OP_DECORATE = 71
OP_MEMBER_DECORATE = 72

STORAGE_PHYSICAL = 5349
STORAGE_UNIFORM = 2      # dxc/Vulkan-1.0 SSBO form: Uniform + BufferBlock
STORAGE_BUFFER = 12

DEC_ARRAY_STRIDE = 6
DEC_MEMBER_OFFSET = 35
DEC_NON_WRITABLE = 24
DEC_BLOCK = 2
DEC_BUFFER_BLOCK = 3
DEC_DESCRIPTOR_SET = 34
DEC_BINDING = 33


def parse(words):
    out = []
    i = 5
    while i < len(words):
        wc = words[i] >> 16
        op = words[i] & 0xFFFF
        if wc == 0 or i + wc > len(words):
            raise ValueError("bad instruction")
        out.append((op, words[i:i + wc]))
        i += wc
    return out


def patch(path, out_path, stats, limit=-1):
    legacy = os.environ.get("GTAV_SSBO_LEGACY") == "1"
    storage_class = STORAGE_BUFFER if legacy else STORAGE_UNIFORM
    words = list(struct.unpack("<%dI" % (len(path.read_bytes()) // 4), path.read_bytes()))
    instrs = parse(words)

    value_type = {}
    for op, ins in instrs:
        if op in (OP_LOAD, OP_VARIABLE, OP_ACCESS_CHAIN, OP_COPY_OBJECT, OP_BITCAST) and len(ins) >= 3:
            value_type[ins[2]] = ins[1]
        elif op == 55 and len(ins) >= 3:
            value_type[ins[2]] = ins[1]

    ptr_storage = {}
    for op, ins in instrs:
        if op == OP_TYPE_POINTER and len(ins) >= 4:
            ptr_storage[ins[1]] = ins[2]

    # Pointer value -> source address (OpBitcast only).
    addr_of = {}
    for op, ins in instrs:
        if op == OP_BITCAST and len(ins) >= 4:
            addr_of[ins[2]] = ins[3]

    def psb_ptr(pid):
        t = value_type.get(pid)
        return t is not None and ptr_storage.get(t) == STORAGE_PHYSICAL

    loads = [(i, ins) for i, (op, ins) in enumerate(instrs)
             if op == OP_LOAD and len(ins) >= 4 and psb_ptr(ins[3])]
    if not loads:
        out_path.write_bytes(path.read_bytes())
        return 0

    # Type info.
    def find_type(decl):
        for op, ins in instrs:
            if op in (OP_TYPE_INT, 22, OP_TYPE_VECTOR, OP_TYPE_ARRAY, OP_TYPE_STRUCT) and ins[0] & 0xFFFF == op:
                if tuple(ins[1:]) == decl:
                    return ins[1]
        return None

    uint_id = None
    for op, ins in instrs:
        if op == OP_TYPE_INT and len(ins) >= 4 and ins[2] == 32 and ins[3] == 0:
            uint_id = ins[1]
            break

    const_zero = None
    const_two = None
    for op, ins in instrs:
        if op == OP_CONSTANT and len(ins) == 4 and ins[1] == uint_id:
            if ins[3] == 0:
                const_zero = ins[2]
            elif ins[3] == 2:
                const_two = ins[2]

    vec = {}
    for op, ins in instrs:
        if op == OP_TYPE_VECTOR and len(ins) == 4 and ins[2] == uint_id:
            vec[ins[3]] = ins[1]

    next_id = words[3]
    new_globals = []
    new_decorations = []

    def alloc():
        nonlocal next_id
        i = next_id
        next_id += 1
        return i

    if uint_id is None:
        raise ValueError("no uint type")
    consts = {}
    for op, ins in instrs:
        if op == OP_CONSTANT and len(ins) == 4 and ins[1] == uint_id and ins[3] <= 3:
            consts[ins[3]] = ins[2]
    if const_zero is None:
        consts[0] = const_zero = alloc()
        new_globals.append([OP_CONSTANT | (4 << 16), uint_id, const_zero, 0])
    for value in (1, 2, 3):
        if value not in consts:
            consts[value] = alloc()
            new_globals.append([OP_CONSTANT | (4 << 16), uint_id, consts[value], value])
    const_two = consts[2]
    for n in (2, 4):
        if n not in vec:
            vid = alloc()
            new_globals.append([OP_TYPE_VECTOR | (4 << 16), vid, uint_id, n])
            vec[n] = vid
    arr_id = alloc()
    if legacy:
        length_id = alloc()
        new_globals.append([OP_CONSTANT | (4 << 16), uint_id, length_id, TEXTURE_WORDS])
        new_globals.append([OP_TYPE_ARRAY | (4 << 16), arr_id, uint_id, length_id])
    else:
        new_globals.append([OP_TYPE_RUNTIME_ARRAY | (3 << 16), arr_id, uint_id])
    struct_id = alloc()
    new_globals.append([OP_TYPE_STRUCT | (3 << 16), struct_id, arr_id])
    ptr_uint_id = alloc()
    new_globals.append([OP_TYPE_POINTER | (4 << 16), ptr_uint_id, storage_class, uint_id])
    ptr_struct_id = alloc()
    new_globals.append([OP_TYPE_POINTER | (4 << 16), ptr_struct_id, storage_class, struct_id])
    # Loads beyond the diagnostic limit become null constants (global), copied in place.
    null_consts = []
    null_ids = {}
    if limit >= 0:
        beyond = loads[limit:]
        for t in sorted({ins[1] for _, ins in beyond}):
            cid = alloc()
            null_ids[t] = cid
            null_consts.append([OP_CONSTANT_NULL | (3 << 16), t, cid])
    new_globals.extend(null_consts)
    var_id = alloc()
    new_globals.append([OP_VARIABLE | (4 << 16), ptr_struct_id, var_id, storage_class])
    new_decorations.append([OP_DECORATE | (4 << 16), arr_id, DEC_ARRAY_STRIDE, 4])
    new_decorations.append([OP_MEMBER_DECORATE | (5 << 16), struct_id, 0, DEC_MEMBER_OFFSET, 0])
    new_decorations.append([OP_MEMBER_DECORATE | (4 << 16), struct_id, 0, DEC_NON_WRITABLE])
    new_decorations.append([OP_DECORATE | (3 << 16), struct_id, DEC_BLOCK if legacy else DEC_BUFFER_BLOCK])
    new_decorations.append([OP_DECORATE | (4 << 16), var_id, DEC_DESCRIPTOR_SET, 4])
    new_decorations.append([OP_DECORATE | (4 << 16), var_id, DEC_BINDING, 0])

    def result_kind(tid):
        for op, ins in instrs:
            if op == 22 and ins[1] == tid:  # OpTypeFloat 32
                return ("f32", 1)
            if op == OP_TYPE_INT and ins[1] == tid:
                width, signed = ins[2], ins[3]
                if width == 64 and signed == 0:
                    return ("u64", 1)
                if width == 32:
                    return ("u32" if signed == 0 else "s32", 1)
            if op == OP_TYPE_VECTOR and ins[1] == tid:
                comp, n = ins[2], ins[3]
                for op2, x in instrs:
                    if op2 == 22 and x[1] == comp:
                        return ("fvec", n)
                    if op2 == OP_TYPE_INT and x[1] == comp and x[2] == 32:
                        return ("ivec" if x[3] else "uvec", n)
        return (None, 0)

    final = []
    inserted_globals = False
    inserted_decorations = False
    first_type_idx = None
    for idx, (op, ins) in enumerate(instrs):
        if 19 <= op <= 39:  # types section start
            first_type_idx = idx
            break
    uint_def_idx = None
    for idx, (op, ins) in enumerate(instrs):
        if op == OP_TYPE_INT and len(ins) >= 2 and ins[1] == uint_id:
            uint_def_idx = idx
            break
    replaced = 0
    for idx, (op, ins) in enumerate(instrs):
        if first_type_idx is not None and idx == first_type_idx and not inserted_decorations:
            final.extend(new_decorations)
            inserted_decorations = True
        if op == OP_FUNCTION and not inserted_globals:
            final.extend(new_globals)
            inserted_globals = True
        if op == OP_LOAD and len(ins) >= 4 and psb_ptr(ins[3]):
            if limit >= 0 and replaced >= limit:
                final.append([OP_COPY_OBJECT | (4 << 16), ins[1], ins[2], null_ids[ins[1]]])
                stats["nulled"] += 1
                continue
            addr = addr_of.get(ins[3])
            kind, n = result_kind(ins[1])
            if addr is None or kind is None:
                stats["skipped"] += 1
                final.append(ins)
                continue
            rv = ins[2]
            a32 = alloc()
            index = alloc()
            final.append([OP_UCONVERT | (4 << 16), uint_id, a32, addr])
            final.append([OP_SHIFT_RIGHT_LOGICAL | (5 << 16), uint_id, index, a32, const_two])
            comps = []
            for k in range(n):
                at = index
                if k:
                    at = alloc()
                    final.append([OP_IADD | (5 << 16), uint_id, at, index, consts[k]])
                ptr = alloc()
                val = alloc()
                final.append([OP_ACCESS_CHAIN | (6 << 16), ptr_uint_id, ptr, var_id, const_zero, at])
                final.append([OP_LOAD | (4 << 16), uint_id, val, ptr])
                comps.append(val)
            if kind == "u32":
                final.append([OP_COPY_OBJECT | (4 << 16), ins[1], rv, comps[0]])
            elif kind == "s32" or kind == "f32":
                final.append([OP_BITCAST | (4 << 16), ins[1], rv, comps[0]])
            else:
                solid = comps[0] if n == 1 else None
                if n == 1:
                    # u64: two words -> uvec2 -> bitcast
                    pass
                if kind == "u64":
                    # n was 1 above; emit the high word too
                    at = alloc()
                    final.append([OP_IADD | (5 << 16), uint_id, at, index, consts[1]])
                    ptr = alloc()
                    val = alloc()
                    final.append([OP_ACCESS_CHAIN | (6 << 16), ptr_uint_id, ptr, var_id, const_zero, at])
                    final.append([OP_LOAD | (4 << 16), uint_id, val, ptr])
                    comps = [val, comps[0]]
                    n = 2
                cid = alloc()
                final.append([OP_COMPOSITE_CONSTRUCT | ((3 + n) << 16), vec[n], cid] +
                             [comps[0]] + comps[1:])
                final.append([OP_BITCAST | (4 << 16), ins[1], rv, cid])
            replaced += 1
            continue
        if op == 15:  # OpEntryPoint: SPIR-V 1.0 lists only Input/Output variables
            pass
        final.append(ins)
        if idx == uint_def_idx and not inserted_globals:
            final.extend(new_globals)
            inserted_globals = True
    if not inserted_globals:
        final.extend(new_globals)
    if not inserted_decorations:
        final.extend(new_decorations)

    body = [w for ins in final for w in ins]
    header = words[:5]
    header[3] = max(words[3], next_id)
    out_path.write_bytes(struct.pack("<%dI" % (len(header) + len(body)), *(header + body)))
    stats["replaced"] += replaced
    return replaced


def main():
    src = pathlib.Path(sys.argv[1])
    dst = pathlib.Path(sys.argv[2])
    dst.mkdir(parents=True, exist_ok=True)
    files = sorted(src.glob("*.spv"))
    stats = {"replaced": 0, "skipped": 0, "nulled": 0}
    limit = int(os.environ.get("GTAV_BDA_LIMIT", "-1"))
    for i, p in enumerate(files):
        patch(p, dst / p.name, stats, limit)
        if (i + 1) % 500 == 0:
            print("  %d/%d" % (i + 1, len(files)), flush=True)
    print("done: %d files, %d loads -> SSBO, %d nulled, %d unhandled" %
          (len(files), stats["replaced"], stats["nulled"], stats["skipped"]))


if __name__ == "__main__":
    main()
