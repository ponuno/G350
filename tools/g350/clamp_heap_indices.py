#!/usr/bin/env python3
"""Mask descriptor-heap indices (from guest data) to the heap size: idx & (size-1)."""
import struct
import sys

OP_TYPE_IMAGE = 25
OP_TYPE_SAMPLER = 26
OP_TYPE_ARRAY = 28
OP_TYPE_POINTER = 32
OP_TYPE_INT = 21
OP_CONSTANT = 43
OP_VARIABLE = 59
OP_ACCESS_CHAIN = 65
OP_BITWISE_AND = 199
OP_FUNCTION = 54
TYPE_OPS = set(range(19, 40))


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

    ptr_pointee = {}
    for op, ins in instrs:
        if op == OP_TYPE_POINTER and len(ins) >= 4:
            ptr_pointee[ins[1]] = (ins[2], ins[3])
    array_len_id = {}
    array_elem = {}
    for op, ins in instrs:
        if op == OP_TYPE_ARRAY and len(ins) >= 4:
            array_elem[ins[1]] = ins[2]
            array_len_id[ins[1]] = ins[3]
    const_value = {}
    for op, ins in instrs:
        if op == OP_CONSTANT and len(ins) == 4:
            const_value[ins[2]] = ins[3]
    elem_op = {}
    for op, ins in instrs:
        if op in (OP_TYPE_IMAGE, OP_TYPE_SAMPLER, OP_TYPE_ARRAY):
            elem_op[ins[1]] = op

    heaps = {}
    for op, ins in instrs:
        if op == OP_VARIABLE and len(ins) >= 4:
            ptr = ins[1]
            pointee = ptr_pointee.get(ptr, (None, None))[1]
            if pointee in array_len_id:
                ln = const_value.get(array_len_id[pointee])
                elem = array_elem.get(pointee)
                if ln and elem_op.get(elem) in (OP_TYPE_IMAGE, OP_TYPE_SAMPLER):
                    heaps[ins[2]] = ln

    result_type = {}
    for op, ins in instrs:
        if op not in TYPE_OPS and op > 16 and op not in (17, 71, 72, 73, 74) and len(ins) >= 3:
            result_type[ins[2]] = ins[1]

    next_id = words[3]
    new_consts = []
    mask_cache = {}

    def mask_const(tid, value):
        key = (tid, value)
        if key in mask_cache:
            return mask_cache[key]
        cid = next_id
        nonlocal_id[0] += 1
        new_consts.append([OP_CONSTANT | (4 << 16), tid, cid, value])
        mask_cache[key] = cid
        return cid

    nonlocal_id = [0]

    def alloc():
        nonlocal next_id
        v = next_id
        next_id += 1
        return v

    # Override alloc for constants so we can use next_id consistently.
    def mask_const2(tid, value):
        key = (tid, value)
        if key in mask_cache:
            return mask_cache[key]
        cid = alloc()
        new_consts.append([OP_CONSTANT | (4 << 16), tid, cid, value])
        mask_cache[key] = cid
        return cid

    final = []
    inserted = False
    masked = 0
    for op, ins in instrs:
        if op == OP_FUNCTION and not inserted:
            final.extend(new_consts)
            inserted = True
        if op == OP_ACCESS_CHAIN and len(ins) >= 5 and ins[3] in heaps:
            idx = ins[-1]
            if idx in const_value:
                final.append(ins)
                continue
            tid = result_type.get(idx)
            if tid is None:
                final.append(ins)
                continue
            mc = mask_const2(tid, heaps[ins[3]] - 1)
            nid = alloc()
            final.append([OP_BITWISE_AND | (5 << 16), tid, nid, idx, mc])
            ins = list(ins)
            ins[-1] = nid
            masked += 1
        final.append(ins)
    if not inserted:
        final.extend(new_consts)
    # Fix up constants that were created after the insertion point: re-inject before the function.
    if new_consts:
        final = [i for i in final if not (i[0] & 0xFFFF) == OP_CONSTANT or i not in new_consts]
        out2 = []
        ins2 = False
        for ins in final:
            if (ins[0] & 0xFFFF) == OP_FUNCTION and not ins2:
                out2.extend(new_consts)
                ins2 = True
            out2.append(ins)
        final = out2

    body = [w for ins in final for w in ins]
    header = words[:5]
    header[3] = max(words[3], next_id)
    open(dst, "wb").write(struct.pack("<%dI" % (len(header) + len(body)), *(header + body)))
    print("heaps:", {hex(k): v for k, v in heaps.items()}, "masked:", masked)


if __name__ == "__main__":
    main()
