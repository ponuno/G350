#!/usr/bin/env python3
"""Replace OpImageSample* results with a constant magenta colour (compile-bisection helper)."""
import struct
import sys

OP_TYPE_FLOAT = 22
OP_TYPE_VECTOR = 23
OP_CONSTANT = 43
OP_CONSTANT_COMPOSITE = 44
OP_FUNCTION = 54
OP_COPY_OBJECT = 83

SAMPLE_OPS = {87, 88, 89, 90}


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


def main():
    src, dst = sys.argv[1], sys.argv[2]
    words = list(struct.unpack("<%dI" % (len(open(src, "rb").read()) // 4), open(src, "rb").read()))
    instrs = parse(words)

    float_id = None
    for op, ins in instrs:
        if op == OP_TYPE_FLOAT and len(ins) >= 3 and ins[2] == 32:
            float_id = ins[1]
            break
    if float_id is None:
        raise ValueError("no float32")
    v4_id = None
    for op, ins in instrs:
        if op == OP_TYPE_VECTOR and len(ins) == 4 and ins[2] == float_id and ins[3] == 4:
            v4_id = ins[1]
            break
    if v4_id is None:
        raise ValueError("no vec4 float")

    c0 = c1 = None
    for op, ins in instrs:
        if op == OP_CONSTANT and len(ins) == 4 and ins[1] == float_id:
            if ins[3] == 0:
                c0 = ins[2]
            elif ins[3] == 0x3F800000:
                c1 = ins[2]

    next_id = words[3]
    new_globals = []
    if c0 is None:
        c0 = next_id
        next_id += 1
        new_globals.append([OP_CONSTANT | (4 << 16), float_id, c0, 0])
    if c1 is None:
        c1 = next_id
        next_id += 1
        new_globals.append([OP_CONSTANT | (4 << 16), float_id, c1, 0x3F800000])

    magenta = next_id
    next_id += 1
    new_globals.append([OP_CONSTANT_COMPOSITE | (7 << 16), v4_id, magenta, c1, c0, c1, c1])

    final = []
    inserted = False
    replaced = 0
    for op, ins in instrs:
        if op == OP_FUNCTION and not inserted:
            final.extend(new_globals)
            inserted = True
        if op in SAMPLE_OPS:
            final.append([OP_COPY_OBJECT | (4 << 16), ins[1], ins[2], magenta])
            replaced += 1
            continue
        final.append(ins)
    if not inserted:
        final.extend(new_globals)

    body = [w for ins in final for w in ins]
    header = words[:5]
    header[3] = max(words[3], next_id)
    open(dst, "wb").write(struct.pack("<%dI" % (len(header) + len(body)), *(header + body)))
    print("replaced samples:", replaced)


if __name__ == "__main__":
    main()
