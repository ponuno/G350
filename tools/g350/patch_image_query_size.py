#!/usr/bin/env python3
"""Replace OpImageQuerySizeLod with a constant uint2 size (Mali g29p1 workaround).

Why
---
On this Mali-G31 blob (g29p1) vkCreateGraphicsPipelines crashes inside the shader compiler
(`cmpbe_v2_compile_multiple_shaders+0xea0`, SIGSEGV) for the GTA overlay pixel shaders; the
instruction responsible is OpImageQuerySizeLod.  Replacing it makes the resident port create the
pipeline (`test pipeline base layout: full+copy=true`).  The same module compiles in a standalone
Vulkan program, so it is the driver state inside the port that makes the query path fatal.

XenosRecomp emits the query from `getTexture2DDimensions()`: the XENOS_FETCH_ROUNDING texel
offset (1.5/1024) divided by the texture size (and, for tfetch2DPoint, the pixel clamp).  For the
texel-offset use any positive size changes the result by <1e-5 UV; SIZE (default 1024) is baked in.

Only modules that actually contain the query are rewritten; every other module is copied as-is.

usage: patch_image_query_size.py SRCDIR DSTDIR [SIZE]
"""
import pathlib
import struct
import sys

OP_TYPE_INT = 21
OP_TYPE_VECTOR = 23
OP_CONSTANT = 43
OP_FUNCTION = 54
OP_COMPOSITE_CONSTRUCT = 80
OP_IMAGE_QUERY_SIZE_LOD = 103


def instr(op, operands):
    return [((len(operands) + 1) << 16) | op] + operands


def parse(words):
    out = []
    i = 5
    while i < len(words):
        wc = words[i] >> 16
        if wc == 0 or i + wc > len(words):
            raise ValueError("truncated instruction at word %d" % i)
        out.append(words[i:i + wc])
        i += wc
    return out


def rewrite(ins, size, new_id):
    # module-scope facts
    uint_ty = None
    vec2_ty = None
    const_uint = {}       # id -> value for uint constants
    function_at = len(ins)
    for idx, w in enumerate(ins):
        op = w[0] & 0xFFFF
        if op == OP_TYPE_INT and len(w) >= 4 and w[2] == 32 and w[3] == 0:
            uint_ty = w[1]
        elif op == OP_TYPE_VECTOR and len(w) >= 4 and w[3] == 2:
            vec2_ty = w[1]
        elif op == OP_CONSTANT and len(w) >= 4 and w[1] == uint_ty:
            const_uint[w[2]] = w[3]
        elif op == OP_FUNCTION:
            function_at = idx
            break
    queries = [i for i, w in enumerate(ins) if (w[0] & 0xFFFF) == OP_IMAGE_QUERY_SIZE_LOD]
    if not queries:
        return ins, 0
    if uint_ty is None or vec2_ty is None:
        raise SystemExit("module uses OpImageQuerySizeLod without uint/uint2 types")
    value = None
    for cid, v in const_uint.items():
        if v == size:
            value = cid
            break
    if value is None:
        value = new_id
        ins.insert(function_at, instr(OP_CONSTANT, [uint_ty, value, size]))
        # ids shifted? no: insertion only moves instructions, ids unchanged
    # result type of the query: v2uint for 2D, v3uint for 3D/cube -> match the component count
    vec_comp = {}
    for w in ins:
        if (w[0] & 0xFFFF) == OP_TYPE_VECTOR and len(w) >= 4:
            vec_comp[w[1]] = w[3]
    for i, w in enumerate(ins):
        if (w[0] & 0xFFFF) == OP_IMAGE_QUERY_SIZE_LOD and len(w) == 5:
            comps = vec_comp.get(w[1], 2)
            ins[i] = instr(OP_COMPOSITE_CONSTRUCT, [w[1], w[2]] + [value] * comps)
    return ins, len(queries)


def main():
    src, dst = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
    size = int(sys.argv[3]) if len(sys.argv) > 3 else 1024
    dst.mkdir(parents=True, exist_ok=True)
    total = files = 0
    for p in sorted(src.glob('*.spv')):
        data = p.read_bytes()
        words = list(struct.unpack('<%dI' % (len(data) // 4), data))
        if words[0] != 0x07230203:
            raise SystemExit("not SPIR-V: %s" % p)
        ins, n = rewrite(parse(words), size, words[3])
        if not n:
            (dst / p.name).write_bytes(data)
            continue
        out = [words[0], words[1], words[2], words[3] + 1, words[4]]
        for w in ins:
            out.extend(w)
        (dst / p.name).write_bytes(struct.pack('<%dI' % len(out), *out))
        total += n
        files += 1
    print("rewrote %d OpImageQuerySizeLod in %d modules -> %s (size %d)" % (total, files, dst, size))


if __name__ == '__main__':
    main()

