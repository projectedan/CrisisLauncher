#!/usr/bin/env python3
"""Follow the camera through consecutive VIF1 chain dumps (logs/chain_<n>.bin, TC3_VIF1_CHAIN_DUMP=<first>:<count>).

Time Crisis II sends an 18-row block (UNPACK v4-32 x 18, code 0x6c12....) before its batches: rows 0-3 are the
view-projection matrix, rows 12-15 a view matrix, rows 8-9 light levels. This prints, per chain, how far rows 0-3
of the first such block moved since the chain before, and flags one-frame jumps: a camera that goes somewhere for
one frame and comes back (the game's one-frame flicker).

    python -I tools/chain_camera.py logs <first> <count> [--all]
"""
import os
import struct
import sys

folder, first, count = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
show_all = "--all" in sys.argv


def camera(path):
    data = open(path, "rb").read()
    pos, n, cl, wl = 0, len(data), 1, 1
    while pos + 4 <= n:
        code, = struct.unpack_from("<I", data, pos)
        cmd, num, imm = (code >> 24) & 0x7F, (code >> 16) & 0xFF, code & 0xFFFF
        pos += 4
        if cmd == 0x01:
            cl, wl = imm & 0xFF, imm >> 8
        elif cmd in (0x50, 0x51):
            pos += (imm or 65536) * 16
        elif cmd in (0x30, 0x31):
            pos += 16
        elif cmd == 0x20:
            pos += 4
        elif cmd == 0x4A:
            pos += (num or 256) * 8
        elif cmd & 0x60 == 0x60:
            vn, vl = (cmd >> 2) & 3, cmd & 3
            cnt = num or 256
            elem = (32 >> vl) * (vn + 1) // 8 if vl != 3 else 2
            in_stream = cnt if (wl <= cl or cl == 0) else cl * (cnt // wl) + min(cnt % wl, cl)
            size = (in_stream * elem + 3) & ~3
            if vl == 0 and vn == 3 and cnt == 18 and pos + size <= n:
                return struct.unpack_from("<72f", data, pos)
            pos += size
    return None


def moved(a, b):
    return max(abs(x - y) for x, y in zip(a[:16], b[:16]))


cams = []
for i in range(first, first + count):
    path = os.path.join(folder, "chain_%d.bin" % i)
    cams.append(camera(path) if os.path.exists(path) else None)
jumps = 0
for k in range(1, len(cams) - 1):
    a, b, c = cams[k - 1], cams[k], cams[k + 1]
    if not a or not b or not c:
        continue
    d_prev, d_next, d_around = moved(b, a), moved(b, c), moved(a, c)
    one_frame = d_prev > 0.5 and d_next > 0.5 and d_around < 0.25 * min(d_prev, d_next)
    jumps += one_frame
    if one_frame or show_all:
        print("chain %d: moved %.2f from the one before, %.2f to the next; neighbours %.2f apart%s" % (
            first + k, d_prev, d_next, d_around, "   <<< one-frame jump" if one_frame else ""))
        if one_frame:
            for row in range(4):
                print("      row %d  before %s   this %s" % (row, " ".join("%10.2f" % v for v in a[row * 4:row * 4 + 4]),
                                                          " ".join("%10.2f" % v for v in b[row * 4:row * 4 + 4])))
still = sum(1 for k in range(1, len(cams)) if cams[k] and cams[k - 1] and moved(cams[k], cams[k - 1]) == 0)
print("%d chains with a camera block, %d unchanged from the one before, %d one-frame camera jumps" % (
    sum(1 for c in cams if c), still, jumps))
