#!/usr/bin/env python3
"""Normalise the global section of SPIR-V produced by the g350 SPIR-V-only passes.

Why this exists
---------------
tools/g350/{fix_spirv_arrays,patch_bda_to_ssbo,strip_bda_remnants,
strip_image_queries}.py edit SPIR-V words in place.  They insert new
OpConstant / OpDecorate instructions at the *end* of the global section and
never re-sort it, so their output can be semantically right yet rejected by
spirv-val:

    OpTypeArray ... %uint_64_0    -> "Operand ... requires a previous definition"
    OpDecorate %arr ArrayStride 4 -> "Decorate is in an invalid layout section"

Some inputs additionally contain SSBO descriptors emitted with the
StorageBuffer storage class (SPV_KHR_storage_buffer_storage_class) while the
rest of the pack uses the Vulkan-1.0 legacy Uniform + BufferBlock form.
Vulkan 1.0 validation rejects that without the extension.

What this does (no semantic change to shader code)
--------------------------------------------------
1. Moves OpDecorate/OpMemberDecorate/OpDecorationGroup/OpGroupDecorate into
   the annotation section and drops decorations whose target id is undefined.
2. Re-emits module-scope instructions (types, constants, global variables) in
   dependency order (stable topological sort).
3. Rewrites storage class StorageBuffer(12) -> Uniform(2) and Block ->
   BufferBlock for those descriptors, unless GTAV_KEEP_STORAGEBUFFER=1.
Function bodies are left byte-identical.

usage: repair_spirv_module.py SRCDIR DSTDIR
"""
import os
import pathlib
import struct
import sys

PRE_OPS = {
    17,   # OpCapability
    10,   # OpExtension
    11,   # OpExtInstImport
    14,   # OpMemoryModel
    15,   # OpEntryPoint
    16,   # OpExecutionMode
    331,  # OpExecutionModeId
    7,    # OpString
    5,    # OpName
    6,    # OpMemberName
    4,    # OpSourceExtension
    330,  # OpModuleProcessed
    3,    # OpSource
    2,    # OpSourceContinued
}
ANNOTATION_OPS = {71, 72, 73, 74, 75}
TYPE_OPS = {19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39}
OP_FUNCTION = 54
OP_UNDEF = 1
OP_VARIABLE = 59
OP_FORWARD_POINTER = 39
CONST_OPS = {41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53}

STORAGE_UNIFORM = 2
STORAGE_STORAGEBUFFER = 12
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
            raise ValueError("truncated instruction at word %d" % i)
        out.append([op, words[i:i + wc]])
        i += wc
    return out


def result_id(op, ins):
    if op in PRE_OPS or op in ANNOTATION_OPS:
        return None
    if op in (OP_VARIABLE, OP_UNDEF):
        return ins[2] if len(ins) > 2 else None
    if op in TYPE_OPS:
        return ins[1] if len(ins) > 1 else None
    if op in CONST_OPS:
        return ins[2] if len(ins) > 2 else None
    return None


def id_operands(op, ins):
    """Id operands only; literals (width, storage class, offsets) excluded."""
    if op in (21, 22, 26):
        return []
    if op in (23, 24, 25, 27, 29):
        return [ins[2]]
    if op == 28:
        return [ins[2], ins[3]]
    if op == 30:
        return list(ins[2:])
    if op == 32:
        return [ins[3]]
    if op in (41, 42, 43, 46):
        return [ins[2]]
    if op in (44, 50, 51, 52, 53):
        return [ins[2]] + list(ins[3:])
    if op == 45:
        return [ins[2]]
    if op == OP_UNDEF:
        return [ins[2]]
    if op == OP_VARIABLE:
        return [ins[1]] + ([ins[4]] if len(ins) > 4 else [])
    return []


def legacy_storage_class(instrs, stats):
    """StorageBuffer(12)+Block -> Uniform(2)+BufferBlock (Vulkan 1.0 SSBO form)."""
    if os.environ.get("GTAV_KEEP_STORAGEBUFFER") == "1":
        return
    pointees = set()
    touched = 0
    for instr in instrs:
        op, ins = instr
        if op == 32 and ins[2] == STORAGE_STORAGEBUFFER:
            ins[2] = STORAGE_UNIFORM
            pointees.add(ins[3])
            touched += 1
        elif op == OP_VARIABLE and ins[3] == STORAGE_STORAGEBUFFER:
            ins[3] = STORAGE_UNIFORM
            touched += 1
    if not touched:
        return
    for instr in instrs:
        op, ins = instr
        if op == 71 and len(ins) >= 3 and ins[1] in pointees and ins[2] == DEC_BLOCK:
            ins[2] = DEC_BUFFER_BLOCK
    stats["storagebuffer_converted"] += 1


def repair(path, out_path, stats):
    data = path.read_bytes()
    if len(data) % 4:
        raise ValueError("not word aligned")
    words = list(struct.unpack("<%dI" % (len(data) // 4), data))
    instrs = parse(words)

    func_start = None
    for idx, (op, _ins) in enumerate(instrs):
        if op == OP_FUNCTION:
            func_start = idx
            break
    if func_start is None:
        raise ValueError("no OpFunction found")

    legacy_storage_class(instrs[:func_start], stats)

    pre, ann, module = [], [], []
    for op, ins in instrs[:func_start]:
        if op in PRE_OPS:
            pre.append((op, ins))
        elif op in ANNOTATION_OPS:
            ann.append((op, ins))
        else:
            if op == OP_FORWARD_POINTER:
                stats["forward_pointers"] += 1
            module.append((op, ins))

    defined = {rid for op, ins in module
               if (rid := result_id(op, ins)) is not None}

    kept_ann = []
    for op, ins in ann:
        if op in (71, 72) and len(ins) > 1 and ins[1] not in defined:
            stats["dropped_annotations"] += 1
            continue
        kept_ann.append((op, ins))
    ann = kept_ann

    index_of = {}
    for i, (op, ins) in enumerate(module):
        rid = result_id(op, ins)
        if rid is not None:
            index_of[rid] = i
    deps = []
    for i, (op, ins) in enumerate(module):
        d = set()
        for w in id_operands(op, ins):
            j = index_of.get(w)
            if j is not None and j != i:
                d.add(j)
        deps.append(d)

    pending = [len(d) for d in deps]
    users = [[] for _ in module]
    for i, d in enumerate(deps):
        for j in d:
            users[j].append(i)
    ready = sorted(i for i, c in enumerate(pending) if c == 0)
    order, done = [], [False] * len(module)
    while ready:
        i = ready.pop(0)
        if done[i]:
            continue
        done[i] = True
        order.append(i)
        for u in users[i]:
            pending[u] -= 1
            if pending[u] == 0:
                ready.append(u)
        ready.sort()
    if len(order) != len(module):
        stats["cycles"] += 1
        order += [i for i in range(len(module)) if not done[i]]
    if order != list(range(len(module))):
        stats["reordered"] += 1

    body = [w for _op, ins in pre for w in ins]
    body += [w for _op, ins in ann for w in ins]
    body += [w for i in order for w in module[i][1]]
    body += [w for _op, ins in instrs[func_start:] for w in ins]

    out = list(words[:5]) + body
    out_path.write_bytes(struct.pack("<%dI" % len(out), *out))


def main():
    src = pathlib.Path(sys.argv[1])
    dst = pathlib.Path(sys.argv[2])
    dst.mkdir(parents=True, exist_ok=True)
    stats = {"forward_pointers": 0, "dropped_annotations": 0, "cycles": 0,
             "reordered": 0, "storagebuffer_converted": 0}
    files = sorted(src.glob("*.spv"))
    for p in files:
        try:
            repair(p, dst / p.name, stats)
        except Exception as e:
            print("FAILED %s: %s" % (p.name, e), file=sys.stderr)
            raise
    print("done: %d files, %d reordered, %d StorageBuffer->Uniform, "
          "%d dangling decorations dropped, %d OpTypeForwardPointer, %d cycles"
          % (len(files), stats["reordered"], stats["storagebuffer_converted"],
             stats["dropped_annotations"], stats["forward_pointers"], stats["cycles"]))


if __name__ == "__main__":
    main()
