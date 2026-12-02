#!/usr/bin/env python3
"""Print the data of one UNPACK of a VIF1 chain dump as qwords, each shown as four floats and four hex words
(x y z w), to read a game's vertex batches by.

    python -I tools/vif1_chain_batch.py <chain.bin> <unpack index, 0 = first> [first qword] [count]
"""
import struct
import sys

data = open(sys.argv[1], "rb").read()
want = int(sys.argv[2])
first = int(sys.argv[3]) if len(sys.argv) > 3 else 0
count = int(sys.argv[4]) if len(sys.argv) > 4 else 24
pos, n, index = 0, len(data), 0
while pos + 4 <= n:
    code, = struct.unpack_from("<I", data, pos)
    cmd, num, imm = (code >> 24) & 0x7F, (code >> 16) & 0xFF, code & 0xFFFF
    pos += 4
    if cmd in (0x50, 0x51):
        pos += (imm or 65536) * 16
    elif cmd in (0x30, 0x31):
        pos += 16
    elif cmd == 0x20:
        pos += 4
    elif cmd == 0x4A:
        pos += (num or 256) * 8
    elif cmd & 0x60 == 0x60:
        vn, vl = (cmd >> 2) & 3, cmd & 3
        c = num or 256
        size = ((c * ((32 >> vl) * (vn + 1)) // 8) + 3) & ~3 if vl != 3 else ((c * 2) + 3) & ~3
        if index == want:
            print("unpack %d at 0x%x: %d vectors, format v%d-%d" % (index, pos - 4, c, vn + 1, 32 >> vl))
            for q in range(first, min(c, first + count)):
                w = struct.unpack_from("<4I", data, pos + q * 16)
                f = struct.unpack_from("<4f", data, pos + q * 16)
                print("%4d  %08x %08x %08x %08x   %12.5g %12.5g %12.5g %12.5g" % ((q,) + w + f))
            break
        index += 1
        pos += size
