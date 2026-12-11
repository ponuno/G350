#!/usr/bin/env python3
"""Census of BDA (physical-storage-buffer) usage in a SPIR-V directory.

Reports, per module, whether it can read a guest pointer as a GPU address:
  - capability PhysicalStorageBufferAddresses (5347)
  - extension SPV_EXT_physical_storage_buffer / SPV_KHR_physical_storage_buffer
  - OpTypePointer with storage class PhysicalStorageBuffer (5349)
  - OpConvertUToPtr (123)

usage: scan_bda.py SPIRV_DIR [--list]
"""
import os
import struct
import sys

MAGIC = 0x07230203
OP_EXTENSION = 10
OP_CAPABILITY = 17
OP_TYPE_POINTER = 32
OP_CONVERT_U_TO_PTR = 123
CAP_PSBA = 5347
SC_PSB = 5349


def scan(path):
    data = open(path, 'rb').read()
    if len(data) < 20:
        return None
    words = struct.unpack_from('<%dI' % (len(data) // 4), data)
    if words[0] != MAGIC:
        return None
    caps, exts, psb_ptr, conv, nconv = [], [], 0, 0, 0
    i = 5
    while i < len(words):
        wc = words[i] >> 16
        op = words[i] & 0xFFFF
        if wc == 0:
            break
        if op == OP_CAPABILITY and wc >= 2:
            caps.append(words[i + 1])
        elif op == OP_EXTENSION and wc >= 2:
            raw = words[i + 1:i + wc]
            s = b''.join(struct.pack('<I', w) for w in raw).split(b'\0')[0].decode('ascii', 'replace')
            exts.append(s)
        elif op == OP_TYPE_POINTER and wc >= 4:
            if words[i + 2] == SC_PSB:
                psb_ptr += 1
        elif op == OP_CONVERT_U_TO_PTR:
            conv += 1
        i += wc
    return dict(caps=caps, exts=exts, psb_ptr=psb_ptr, conv=conv)


def main():
    d = sys.argv[1]
    show = '--list' in sys.argv
    total = bda = 0
    rows = []
    for name in sorted(os.listdir(d)):
        if not name.endswith('.spv'):
            continue
        r = scan(os.path.join(d, name))
        if r is None:
            continue
        total += 1
        uses = (CAP_PSBA in r['caps']) or r['psb_ptr'] > 0 or r['conv'] > 0 or \
            any('physical_storage_buffer' in e for e in r['exts'])
        if uses:
            bda += 1
            rows.append((name, r['conv'], r['psb_ptr'], CAP_PSBA in r['caps']))
    print(f'{total} modules, {bda} use BDA ({100.0 * bda / max(total, 1):.1f}%)')
    if show:
        for name, conv, ptr, cap in rows[:60]:
            print(f'  {name}: ConvertUToPtr={conv} psb_pointer={ptr} cap={cap}')
    else:
        for name, conv, ptr, cap in rows[:10]:
            print(f'  {name}: ConvertUToPtr={conv} psb_pointer={ptr} cap={cap}')


if __name__ == '__main__':
    main()
