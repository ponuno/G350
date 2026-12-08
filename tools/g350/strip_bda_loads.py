#!/usr/bin/env python3
"""Replace OpLoad from PhysicalStorageBuffer pointers with OpConstantNull (diagnostic).

If pipelines for these shaders then compile, the BDA loads are what the driver rejects.
"""
import pathlib
import struct
import sys

OP_TYPE_POINTER = 32
OP_CONSTANT_NULL = 46
OP_FUNCTION = 54
OP_FUNCTION_PARAMETER = 55
OP_VARIABLE = 59
OP_LOAD = 61
OP_ACCESS_CHAIN = 65
OP_COPY_OBJECT = 83
OP_BITCAST = 124
STORAGE_PHYSICAL = 5349


def parse(words):
    instrs = []
    i = 5
    while i < len(words):
        wc = words[i] >> 16
        op = words[i] & 0xFFFF
        if wc == 0 or i + wc > len(words):
            raise ValueError("bad instruction at %d" % i)
        instrs.append((op, words[i:i + wc]))
        i += wc
    return instrs


def patch(path, out_path):
    data = path.read_bytes()
    words = list(struct.unpack("<%dI" % (len(data) // 4), data))
    instrs = parse(words)

    ptr_storage = {}
    for op, ins in instrs:
        if op == OP_TYPE_POINTER and len(ins) >= 4:
            ptr_storage[ins[1]] = ins[2]

    # Type of every value id produced by instructions that can yield a pointer.
    value_type = {}
    for op, ins in instrs:
        if op in (OP_LOAD, OP_VARIABLE, OP_ACCESS_CHAIN, OP_COPY_OBJECT, OP_BITCAST) and len(ins) >= 3:
            value_type[ins[2]] = ins[1]
        elif op == OP_FUNCTION_PARAMETER and len(ins) >= 3:
            value_type[ins[2]] = ins[1]

    def is_psb(pid):
        tid = value_type.get(pid)
        return tid is not None and ptr_storage.get(tid) == STORAGE_PHYSICAL

    loads = [ins for op, ins in instrs if op == OP_LOAD and len(ins) >= 4 and is_psb(ins[3])]
    result_types = sorted({ins[1] for ins in loads})

    next_id = words[3]
    null_for = {}
    new_globals = []
    for rt in result_types:
        null_for[rt] = next_id
        new_globals.append([OP_CONSTANT_NULL | (3 << 16), rt, next_id])
        next_id += 1

    final = []
    inserted = False
    replaced = 0
    for op, ins in instrs:
        if op == OP_FUNCTION and not inserted:
            final.extend(new_globals)
            inserted = True
        if op == OP_LOAD and len(ins) >= 4 and is_psb(ins[3]):
            final.append([OP_COPY_OBJECT | (4 << 16), ins[1], ins[2], null_for[ins[1]]])
            replaced += 1
            continue
        final.append(ins)
    if not inserted:
        final.extend(new_globals)

    body = [w for ins in final for w in ins]
    header = words[:5]
    header[3] = max(words[3], next_id)
    out = header + body
    out_path.write_bytes(struct.pack("<%dI" % len(out), *out))
    return replaced


def main():
    for src in sys.argv[1:]:
        p = pathlib.Path(src)
        dst = p.with_name(p.stem + ".bdanull.spv")
        print(p.name, "loads replaced:", patch(p, dst), "->", dst.name)


if __name__ == "__main__":
    main()
