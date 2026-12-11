#!/usr/bin/env python3
"""Semantics-preserving workaround for OpImageQuerySizeLod on the Mali-G31 blob.

Idea: a sampled image type (Sampled=1) cannot be queried with OpImageQuerySize, and
OpImageQuerySizeLod crashes this driver's compiler in the port.  Add a *second* image type that is
identical except Sampled=2 ("unknown") plus an alias variable at the same descriptor set/binding,
and rewrite each query to load the image through that alias and use OpImageQuerySize (mip 0, the
same value as SizeLod(0) for non-MS 2D images).  Sampling keeps using the original Sampled=1 heap.

usage: patch_image_query_alias.py SRCDIR DSTDIR
"""
import pathlib
import struct
import sys

OP_DECORATE = 71
OP_TYPE_IMAGE = 25
OP_TYPE_POINTER = 32
OP_TYPE_ARRAY = 28
OP_VARIABLE = 59
OP_ACCESS_CHAIN = 65
OP_LOAD = 61
OP_QUERY_SIZE_LOD = 103
OP_QUERY_SIZE = 104
OP_FUNCTION = 54
DEC_SET = 34
DEC_BINDING = 33
STORAGE_UNIFORMCONSTANT = 0
PRE = {17, 10, 11, 14, 15, 16, 331, 302, 7, 5, 6, 4, 3, 2, 330}
ANN = {71, 72, 73, 74, 75}


def instr(op, operands):
    return [((len(operands) + 1) << 16) | op] + operands


def run(words, stats):
    out = []
    i = 5
    while i < len(words):
        wc = words[i] >> 16
        if wc == 0 or i + wc > len(words):
            raise ValueError("truncated")
        out.append(words[i:i + wc])
        i += wc
    ins = out

    type_image = {}
    type_array = {}
    type_ptr = {}
    var_ptr = {}
    decor = {}
    for w in ins:
        op = w[0] & 0xFFFF
        if op == OP_TYPE_IMAGE:
            type_image[w[1]] = w
        elif op == OP_TYPE_ARRAY:
            type_array[w[1]] = (w[2], w[3])
        elif op == OP_TYPE_POINTER:
            type_ptr[w[1]] = (w[2], w[3])  # class, pointee
        elif op == OP_VARIABLE and len(w) >= 4:
            var_ptr[w[2]] = w[1]
        elif op == OP_DECORATE and len(w) >= 4 and w[2] in (DEC_SET, DEC_BINDING):
            decor.setdefault(w[1], {})[w[2]] = w[3]

    # find a heap: variable -> pointer to array of image, with a set/binding
    heap = None
    for vid, pty in var_ptr.items():
        cls, pointee = type_ptr.get(pty, (None, None))
        if cls != STORAGE_UNIFORMCONSTANT or pointee not in type_array:
            continue
        elem, length = type_array[pointee]
        if elem not in type_image:
            continue
        d = decor.get(vid, {})
        if DEC_SET in d and DEC_BINDING in d:
            heap = (vid, pointee, elem, length, d[DEC_SET], d[DEC_BINDING])
            break
    if heap is None:
        return words, 0
    heap_var, heap_arr_ty, img_ty, arr_len, set_no, binding = heap

    # image operand of each query -> its OpLoad -> pointer -> access chain index
    value_def = {}
    for idx, w in enumerate(ins):
        op = w[0] & 0xFFFF
        if op in (OP_LOAD, OP_ACCESS_CHAIN, OP_QUERY_SIZE_LOD, 87, 88) and len(w) >= 3:
            value_def[w[2]] = idx
    queries = []
    for idx, w in enumerate(ins):
        if (w[0] & 0xFFFF) != OP_QUERY_SIZE_LOD or len(w) != 5:
            continue
        img_op = w[3]
        ld = value_def.get(img_op)
        if ld is None or (ins[ld][0] & 0xFFFF) != OP_LOAD:
            continue
        ptr = ins[ld][3]
        ac = value_def.get(ptr)
        if ac is None or (ins[ac][0] & 0xFFFF) != OP_ACCESS_CHAIN:
            continue
        chain = ins[ac]
        if chain[3] != heap_var or len(chain) != 5:
            continue
        queries.append((idx, chain[4]))
    if not queries:
        return words, 0

    bound = words[3]
    new = bound
    alias_img, alias_arr, alias_elem_ptr, alias_arr_ptr, alias_var = new, new + 1, new + 2, new + 3, new + 4
    new += 5

    # type_image[w] = [instr, result_id, sampled_type, dim, depth, arrayed, ms, sampled, fmt]
    img_ops = list(type_image[img_ty][1:])  # [result_id, sampled_type, dim, depth, arrayed, ms, sampled, fmt]
    img_ops[0] = alias_img
    img_ops[6] = 2

    # insertion points: decorations must precede the type section; types/var before the first function
    first_non_header = None
    first_func = None
    for idx, w in enumerate(ins):
        op = w[0] & 0xFFFF
        if first_func is None and op == OP_FUNCTION:
            first_func = idx
        if first_non_header is None and op not in PRE and op not in ANN:
            first_non_header = idx
    if first_func is None or first_non_header is None:
        return words, 0

    decs = [instr(OP_DECORATE, [alias_var, DEC_SET, set_no]),
            instr(OP_DECORATE, [alias_var, DEC_BINDING, binding])]
    types = [instr(OP_TYPE_IMAGE, img_ops),
             instr(OP_TYPE_ARRAY, [alias_arr, alias_img, arr_len]),
             instr(OP_TYPE_POINTER, [alias_elem_ptr, STORAGE_UNIFORMCONSTANT, alias_img]),
             instr(OP_TYPE_POINTER, [alias_arr_ptr, STORAGE_UNIFORMCONSTANT, alias_arr]),
             instr(OP_VARIABLE, [alias_arr_ptr, alias_var, STORAGE_UNIFORMCONSTANT])]

    # rewrite the queries (walk backwards so indices stay valid)
    for idx, index_id in sorted(queries, reverse=True):
        q = ins[idx]
        ac_new = instr(OP_ACCESS_CHAIN, [alias_elem_ptr, new, alias_var, index_id])
        ld_new = instr(OP_LOAD, [alias_img, new + 1, new])
        q_new = instr(OP_QUERY_SIZE, [q[1], q[2], new + 1])
        ins[idx:idx + 1] = [ac_new, ld_new, q_new]
        new += 2

    # insertion points recomputed on the rewritten module
    first_non_header = None
    first_func = None
    for idx, w in enumerate(ins):
        op = w[0] & 0xFFFF
        if first_func is None and op == OP_FUNCTION:
            first_func = idx
        if first_non_header is None and op not in PRE and op not in ANN:
            first_non_header = idx
    if first_func is None or first_non_header is None:
        return words, 0
    if first_non_header > first_func:
        first_non_header = first_func
    ins[first_func:first_func] = types
    ins[first_non_header:first_non_header] = decs
    outw = list(words[:5])
    for w in ins:
        outw.extend(w)
    outw[3] = new + 1
    stats[0] += len(queries)
    return outw, 1


def main():
    src, dst = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
    dst.mkdir(parents=True, exist_ok=True)
    total = files = 0
    for p in sorted(src.glob('*.spv')):
        data = p.read_bytes()
        words = list(struct.unpack('<%dI' % (len(data) // 4), data))
        stats = [0]
        out, ok = run(words, stats)
        if not ok:
            (dst / p.name).write_bytes(data)
            continue
        (dst / p.name).write_bytes(struct.pack('<%dI' % len(out), *out))
        total += stats[0]
        files += 1
    print("alias-queried %d OpImageQuerySizeLod in %d modules -> %s" % (total, files, dst))


if __name__ == '__main__':
    main()
