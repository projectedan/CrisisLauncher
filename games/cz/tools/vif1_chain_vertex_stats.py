#!/usr/bin/env python3
"""Time Crisis II vertex batches (UNPACK of 199 qwords: a header, then position / texture / colour qwords per
vertex): per batch, the vertex count from the header and the range of x, y, z of the positions. A model whose z is
0 everywhere, or whose points all coincide, was flattened before it reached VU1.

    python -I tools/vif1_chain_vertex_stats.py <chain.bin> [batches to list, default 20]
"""
import struct
import sys

data = open(sys.argv[1], "rb").read()
show = int(sys.argv[2]) if len(sys.argv) > 2 else 20
pos, n, index = 0, len(data), 0
flat = total = 0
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
        c = num or 256
        if c == 199:
            head = struct.unpack_from("<4I", data, pos)
            count = head[0] & 0x7FFF
            xs, ys, zs = [], [], []
            for v in range(min(count, 66)):
                x, y, z, w = struct.unpack_from("<4f", data, pos + 16 + v * 48)
                xs.append(x); ys.append(y); zs.append(z)
            total += 1
            if xs:
                isflat = max(zs) == min(zs)
                flat += isflat
                if index < show:
                    print("batch %3d head %08x %08x %08x count %3d  x %9.4f..%9.4f  y %9.4f..%9.4f  z %9.4f..%9.4f%s" % (
                        index, head[0], head[1], head[2], count, min(xs), max(xs), min(ys), max(ys), min(zs), max(zs), "  FLAT" if isflat else ""))
            index += 1
        pos += c * 16
print("%d batches of 199, %d with every z equal" % (total, flat))
