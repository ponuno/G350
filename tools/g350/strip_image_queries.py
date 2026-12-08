#!/usr/bin/env python3
"""Replace OpImageQuery* results (Mali compiler hangs on them with dynamic texture arrays).

Diagnostic: every query result becomes an undefined value of the same type, then the real sizes
can be supplied from the renderer's texture-size table.
"""
import pathlib
import struct
import sys

OP_UNDEF = 1
OP_COPY_OBJECT = 83
OP_FUNCTION = 54
QUERY_OPS = {103, 104, 105, 106, 107}


def parse(words):
    out = []
    i = 5
    while i < len(words):
        wc = words[i] >> 16
        op = words[i] & 0xFFFF
        if wc == 0 or i + wc > len(words):
            raise ValueError("bad instruction at %d" % i)
        out.append((op, words[i:i + wc]))
        i += wc
    return out


def patch(path, out_path):
    words = list(struct.unpack("<%dI" % (len(path.read_bytes()) // 4), path.read_bytes()))
    instrs = parse(words)
    queries = [(op, ins) for op, ins in instrs if op in QUERY_OPS]
    if not queries:
        out_path.write_bytes(path.read_bytes())
        return 0

    next_id = words[3]
    undef = {}
    new_globals = []
    for _, ins in queries:
        t = ins[1]
        if t not in undef:
            uid = next_id
            next_id += 1
            undef[t] = uid
            new_globals.append([OP_UNDEF | (3 << 16), t, uid])

    final = []
    inserted = False
    replaced = 0
    for op, ins in instrs:
        if op == OP_FUNCTION and not inserted:
            final.extend(new_globals)
            inserted = True
        if op in QUERY_OPS:
            final.append([OP_COPY_OBJECT | (4 << 16), ins[1], ins[2], undef[ins[1]]])
            replaced += 1
            continue
        final.append(ins)
    if not inserted:
        final.extend(new_globals)

    body = [w for ins in final for w in ins]
    header = words[:5]
    header[3] = max(words[3], next_id)
    out_path.write_bytes(struct.pack("<%dI" % (len(header) + len(body)), *(header + body)))
    return replaced


def main():
    src = pathlib.Path(sys.argv[1])
    dst = pathlib.Path(sys.argv[2])
    dst.mkdir(parents=True, exist_ok=True)
    total = 0
    files = sorted(src.glob("*.spv"))
    for i, p in enumerate(files):
        total += patch(p, dst / p.name)
        if (i + 1) % 500 == 0:
            print("  %d/%d" % (i + 1, len(files)), flush=True)
    print("done: %d files, %d image queries replaced" % (len(files), total))


if __name__ == "__main__":
    main()
