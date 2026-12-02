#!/usr/bin/env python3
"""Read a camera trace (TC3_CAMERA_TRACE=<file>, written by src/game/tc3_vif1_worker.cpp: one record per chain the
game sends) and list the frames where the camera went somewhere for one frame and came back, with what the
controller was doing around each.

    python -I tools/camera_trace.py logs/camera_trace.bin [--dump first count]

Per record: chain number, time, pad buttons (PS2 bits, shown as pressed names) and sticks, chain size, the 18-row
block (rows 0-3 view-projection, 8-9 light levels, 12-15 view) and the first GS register write of the chain.
A row "jumps" when it differs from the chain before and the chain after by more than 0.5 while those two are
within a quarter of that of each other.
"""
import struct
import sys

REC = struct.Struct("<QQH4s2xI4x72f16s")
NAMES = [(0x0010, "up"), (0x0040, "down"), (0x0080, "left"), (0x0020, "right"), (0x4000, "cross"), (0x2000, "circle"),
         (0x8000, "square"), (0x1000, "triangle"), (0x0400, "l1"), (0x0800, "r1"), (0x0100, "l2"), (0x0200, "r2"),
         (0x0008, "start"), (0x0001, "select"), (0x0002, "l3"), (0x0004, "r3")]


def pressed(word):
    down = [n for bit, n in NAMES if not word & bit]
    return "+".join(down) if down else "-"


def rows(block, which):
    return [block[r * 4:r * 4 + 4] for r in which]


def far(a, b, which):
    return max(abs(x - y) for r in which for x, y in zip(a[r * 4:r * 4 + 4], b[r * 4:r * 4 + 4]))


data = open(sys.argv[1], "rb").read()
recs = [REC.unpack_from(data, i) for i in range(0, len(data) - REC.size + 1, REC.size)]
recs = [(r[0], r[1], r[2], r[3], r[4], r[5:77], r[77]) for r in recs]
print("%d chains over %.1f s" % (len(recs), (recs[-1][1] - recs[0][1]) / 1e9 if recs else 0))
if "--dump" in sys.argv:
    a, n = int(sys.argv[sys.argv.index("--dump") + 1]), int(sys.argv[sys.argv.index("--dump") + 2])
    for chain, ns, buttons, sticks, size, block, direct in recs[a:a + n]:
        print("chain %d  %.3f s  %-22s sticks %s  %d bytes  vp row 3 %s  lights %s" % (
            chain, (ns - recs[0][1]) / 1e9, pressed(buttons), sticks.hex(), size,
            " ".join("%.2f" % v for v in block[12:16]), " ".join("%.1f" % v for v in block[32:35])))
    sys.exit()
GROUPS = (("view-projection (rows 0-3)", (0, 1, 2, 3)), ("view (rows 12-15)", (12, 13, 14, 15)), ("rows 16-17", (16, 17)))
total = 0
for name, which in GROUPS:
    hits = []
    for k in range(1, len(recs) - 1):
        a, b, c = recs[k - 1][5], recs[k][5], recs[k + 1][5]
        d_prev, d_next, d_around = far(b, a, which), far(b, c, which), far(a, c, which)
        if d_prev > 0.5 and d_next > 0.5 and d_around < 0.25 * min(d_prev, d_next):
            hits.append((k, d_prev))
    total += len(hits)
    print("%s: %d one-frame jumps" % (name, len(hits)))
    for k, d in hits[:40]:
        t = (recs[k][1] - recs[0][1]) / 1e9
        print("  chain %d at %.3f s, moved %.2f; pad before/at/after: %s / %s / %s; sticks %s %s %s" % (
            recs[k][0], t, d, pressed(recs[k - 1][2]), pressed(recs[k][2]), pressed(recs[k + 1][2]),
            recs[k - 1][3].hex(), recs[k][3].hex(), recs[k + 1][3].hex()))
        if name.startswith("view-projection") and k == hits[0][0]:
            for r in range(4):
                print("      row %d  before %s   this %s" % (r, " ".join("%11.3f" % v for v in recs[k - 1][5][r * 4:r * 4 + 4]),
                                                          " ".join("%11.3f" % v for v in recs[k][5][r * 4:r * 4 + 4])))
changes = sum(1 for k in range(1, len(recs)) if recs[k][2] != recs[k - 1][2])
blips = [k for k in range(1, len(recs) - 1) if recs[k][2] != recs[k - 1][2] and recs[k - 1][2] == recs[k + 1][2]]
print("pad word: %d changes, %d one-frame blips (a button state that lasted one chain)" % (changes, len(blips)))
for k in blips[:20]:
    print("  chain %d: %s / %s / %s" % (recs[k][0], pressed(recs[k - 1][2]), pressed(recs[k][2]), pressed(recs[k + 1][2])))
