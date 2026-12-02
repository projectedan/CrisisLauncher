#!/usr/bin/env python3
"""Per-object matrix check for a ring capture (logs/ring_<mark>_<nnnn>.bin).

Time Crisis II sends an 18-row block (UNPACK v4-32 x 18) before each object's batches; rows 0-3 are that
object's view-projection matrix. For three consecutive frames with the same number of blocks, block i of the
middle frame "jumps" when it differs from block i of both neighbours by more than <level> (relative to the
matrix's size) while the neighbours agree within a quarter of that: an object placed wrongly for one frame
(drawn off screen, squashed, or not at all), which is what a prop popping out for one frame would be.

    python -I tools/ring_objects.py logs <mark> [level, default 0.05] [--show frame]
"""
import glob
import os
import struct
import sys

folder, mark = sys.argv[1], sys.argv[2]
level = float(sys.argv[3]) if len(sys.argv) > 3 and not sys.argv[3].startswith("--") else 0.05
files = sorted(glob.glob(os.path.join(folder, "ring_%s_*.bin" % mark)))


def blocks(path):
    data = open(path, "rb").read()
    pos, n, cl, wl, out = 0, len(data), 1, 1, []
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
            # object blocks: 18 rows in the first room, 10, 16 or 17 rows outdoors; rows 0-3 are the object's
            # view-projection matrix in all of them (perspective w in row 3, not 1)
            if vl == 0 and vn == 3 and cnt in (10, 16, 17, 18) and pos + cnt * 16 <= n:
                f = struct.unpack_from("<%df" % (cnt * 4), data, pos)
                if f[15] != 1.0 and abs(f[14]) > 1000.0:
                    out.append((pos, f))
            pos += size
    return out


def dist(a, b):
    return max(abs(x - y) for x, y in zip(a[:16], b[:16]))


def scale(a):
    return max(1.0, max(abs(x) for x in a[:12]))


frames = [blocks(f) for f in files]
print("mark %s: %d frames, objects per frame %d..%d" % (mark, len(frames), min(map(len, frames)), max(map(len, frames))))
show = int(sys.argv[sys.argv.index("--show") + 1]) if "--show" in sys.argv else -1
total, framesHit, compared = 0, [], 0
for k in range(1, len(frames) - 1):
    a, b, c = frames[k - 1], frames[k], frames[k + 1]
    if not (len(a) == len(b) == len(c)):
        continue
    compared += 1
    hits = []
    for i in range(len(b)):
        s = scale(a[i][1])
        dp, dn, da = dist(b[i][1], a[i][1]), dist(b[i][1], c[i][1]), dist(a[i][1], c[i][1])
        if dp > level * s and dn > level * s and da < 0.25 * min(dp, dn):
            hits.append((i, dp / s))
    if hits:
        total += len(hits)
        framesHit.append(k)
        print("frame %3d: %d of %d objects jump (%s)" % (k, len(hits), len(b), " ".join("#%d:%.2f" % h for h in hits[:12])))
    if k == show:
        for i in range(len(b)):
            print("   object %d  before row0 %s   this %s   after %s" % (i, " ".join("%.2f" % v for v in a[i][1][:4]),
                  " ".join("%.2f" % v for v in b[i][1][:4]), " ".join("%.2f" % v for v in c[i][1][:4])))
print("%d frame triples compared (same object count), %d frames with jumping objects, %d object jumps" % (compared, len(framesHit), total))
counts = [len(f) for f in frames]
dips = [k for k in range(1, len(counts) - 1) if abs(counts[k - 1] - counts[k + 1]) <= 2 and
        min(abs(counts[k] - counts[k - 1]), abs(counts[k] - counts[k + 1])) >= 5]
print("object count, one-frame dips or peaks of 5 or more: %d  %s" % (len(dips), " ".join(
    "%d(%d>%d>%d)" % (k, counts[k - 1], counts[k], counts[k + 1]) for k in dips[:30])))
if "--counts" in sys.argv:
    print(" ".join(map(str, counts)))
