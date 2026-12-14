#!/usr/bin/env python3
"""Rewrite Xenos descriptor heaps in compiled SPIR-V from runtime arrays to fixed-size arrays.

Mali-G31 (and many mobile GPUs) has no VK_EXT_descriptor_indexing runtime descriptor arrays, so
every pipeline using XenosRecomp's `Texture2D g_Texture2DDescriptorHeap[]` fails to compile. The
native renderer's heap holds 256 textures and 32 samplers, so turn each image/sampler runtime
array into OpTypeArray with that length and drop the RuntimeDescriptorArray capability.
"""
import pathlib
import struct
import sys

TEXTURE_COUNT = 256
SAMPLER_COUNT = 32

CAP_RUNTIME_DESCRIPTOR_ARRAY = 5302
OP_CAPABILITY = 17
OP_TYPE_INT = 21
OP_TYPE_IMAGE = 25
OP_TYPE_SAMPLER = 26
OP_TYPE_ARRAY = 28
OP_TYPE_RUNTIME_ARRAY = 29
OP_CONSTANT = 43
OP_FUNCTION = 54


def parse(words):
    out = []
    i = 5
    while i < len(words):
        wc = words[i] >> 16
        op = words[i] & 0xFFFF
        if wc == 0 or i + wc > len(words):
            raise ValueError("truncated instruction at %d" % i)
        out.append((op, words[i:i + wc]))
        i += wc
    return out


def patched(path, out_path):
    data = path.read_bytes()
    if len(data) % 4:
        raise ValueError("not word aligned")
    words = list(struct.unpack("<%dI" % (len(data) // 4), data))
    instrs = parse(words)

    # Element kinds, so only image/sampler heaps are resized.
    type_op = {}
    for op, ins in instrs:
        if op in (OP_TYPE_IMAGE, OP_TYPE_SAMPLER, OP_TYPE_INT, OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY):
            type_op[ins[1]] = op

    # Find (or create) a uint32 type.
    uint_id = None
    for op, ins in instrs:
        if op == OP_TYPE_INT and len(ins) >= 4 and ins[2] == 32 and ins[3] == 0:
            uint_id = ins[1]
            break
    # Header word 3 is the ID bound, so the highest ID is bound - 1.
    max_id = words[3] - 1

    new_globals = []
    new_consts = []
    next_id = max_id + 1
    if uint_id is None:
        uint_id = next_id
        next_id += 1
        new_globals.append([OP_TYPE_INT | (4 << 16), uint_id, 32, 0])
    # Fresh constants: an existing %uint_64 may be declared after the array type.
    const_texture = next_id
    next_id += 1
    const_sampler = next_id
    next_id += 1
    new_consts.append([OP_CONSTANT | (4 << 16), uint_id, const_texture, TEXTURE_COUNT])
    new_consts.append([OP_CONSTANT | (4 << 16), uint_id, const_sampler, SAMPLER_COUNT])

    rewritten = []
    resized = 0
    consts_inserted = False
    for op, ins in instrs:
        if op == OP_CAPABILITY and len(ins) >= 2 and ins[1] == CAP_RUNTIME_DESCRIPTOR_ARRAY:
            continue
        if op == OP_TYPE_RUNTIME_ARRAY and len(ins) == 3:
            elem = ins[2]
            kind = type_op.get(elem)
            if kind in (OP_TYPE_IMAGE, OP_TYPE_SAMPLER):
                length_id = const_sampler if kind == OP_TYPE_SAMPLER else const_texture
                rewritten.append((OP_TYPE_ARRAY, [OP_TYPE_ARRAY | (4 << 16), ins[1], elem, length_id]))
                resized += 1
                continue
        rewritten.append((op, ins))
        if op == OP_TYPE_INT and len(ins) >= 2 and ins[1] == uint_id and not consts_inserted:
            rewritten.extend((OP_CONSTANT, c) for c in new_consts)
            consts_inserted = True

    # Place new type/constant instructions before the first function.
    final = []
    inserted = False
    for op, ins in rewritten:
        if op == OP_FUNCTION and not inserted:
            final.extend(new_globals)
            inserted = True
        final.append(ins)
    if not inserted:
        final.extend(new_globals)

    body = [w for ins in final for w in ins]
    header = words[:5]
    header[3] = max(words[3], next_id)
    out = list(header) + body
    out_path.write_bytes(struct.pack("<%dI" % len(out), *out))
    return resized


def main():
    src = pathlib.Path(sys.argv[1])
    dst = pathlib.Path(sys.argv[2])
    dst.mkdir(parents=True, exist_ok=True)
    files = sorted(src.glob("*.spv"))
    resized_total = 0
    no_arrays = 0
    for i, path in enumerate(files):
        n = patched(path, dst / path.name)
        resized_total += n
        if n == 0:
            no_arrays += 1
        if (i + 1) % 500 == 0:
            print("  %d/%d" % (i + 1, len(files)), flush=True)
    print("done: %d files, %d heaps resized, %d files without image/sampler runtime arrays"
          % (len(files), resized_total, no_arrays))


if __name__ == "__main__":
    main()
