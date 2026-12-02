#!/usr/bin/env python3
"""Per-frame counts for a ring capture (logs/ring_<mark>_<nnnn>.bin, written by F8 with `play_current.bat ring`):
bytes, vertex-program starts, program uploads (MPG), UNPACKs, DIRECT packets, and the GS primitives the DIRECT
packets draw. Flags frames where a count changes for one frame and comes back (a one-frame difference in what the
game sent), and lists, per frame, which program-start addresses differ from the frame before.

    python -I tools/ring_stats.py logs <mark> [--frames a b]
"""
import collections
import glob
import os
import struct
import sys

folder, mark = sys.argv[1], sys.argv[2]
files = sorted(glob.glob(os.path.join(folder, "ring_%s_*.bin" % mark)))


def stats(path):
    data = open(path, "rb").read()
    pos, n, cl, wl = 0, len(data), 1, 1
    c = collections.Counter()
    starts = collections.Counter()
    mpg = []
    while pos + 4 <= n:
        code, = struct.unpack_from("<I", data, pos)
        cmd, num, imm = (code >> 24) & 0x7F, (code >> 16) & 0xFF, code & 0xFFFF
        pos += 4
        if cmd == 0x01:
            cl, wl = imm & 0xFF, imm >> 8
        elif cmd in (0x50, 0x51):
            c["direct"] += 1
            pos += (imm or 65536) * 16
        elif cmd in (0x30, 0x31):
            pos += 16
        elif cmd == 0x20:
            pos += 4
        elif cmd == 0x4A:
            size = (num or 256) * 8
            mpg.append(hash(data[pos:pos + size]) & 0xFFFF)
            c["mpg"] += 1
            pos += size
        elif cmd in (0x14, 0x15):
            c["starts"] += 1
            starts["MSCAL@%d" % imm] += 1
        elif cmd == 0x17:
            c["starts"] += 1
            starts["MSCNT"] += 1
        elif cmd & 0x60 == 0x60:
            vn, vl = (cmd >> 2) & 3, cmd & 3
            cnt = num or 256
            elem = (32 >> vl) * (vn + 1) // 8 if vl != 3 else 2
            in_stream = cnt if (wl <= cl or cl == 0) else cl * (cnt // wl) + min(cnt % wl, cl)
            pos += (in_stream * elem + 3) & ~3
            c["unpack"] += 1
            c["unpacked_qw"] += cnt
    c["bytes"] = n
    return c, starts, tuple(mpg)


rows = [stats(f) for f in files]
print("mark %s: %d frames" % (mark, len(rows)))
keys = ("bytes", "starts", "mpg", "unpack", "unpacked_qw", "direct")
for key in keys:
    vals = [r[0][key] for r in rows]
    blips = [k for k in range(1, len(vals) - 1) if vals[k] != vals[k - 1] and vals[k] != vals[k + 1] and vals[k - 1] == vals[k + 1]]
    print("%-12s min %9d max %9d  one-frame changes: %d %s" % (key, min(vals), max(vals), len(blips),
                                                            " ".join("%d(%+d)" % (k, vals[k] - vals[k - 1]) for k in blips[:20])))
mpgs = [r[2] for r in rows]
blips = [k for k in range(1, len(mpgs) - 1) if mpgs[k] != mpgs[k - 1] and mpgs[k - 1] == mpgs[k + 1]]
print("program-upload sequence: one-frame changes: %d %s" % (len(blips), " ".join(map(str, blips[:30]))))
if "--frames" in sys.argv:
    a, b = int(sys.argv[sys.argv.index("--frames") + 1]), int(sys.argv[sys.argv.index("--frames") + 2])
    for k in range(a, b + 1):
        c, s, m = rows[k]
        print("frame %3d: %s  programs %s" % (k, " ".join("%s=%d" % (key, c[key]) for key in keys), dict(sorted(s.items()))))
