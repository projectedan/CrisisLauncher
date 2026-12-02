#!/usr/bin/env python3
"""Find short dips in the size of the game's drawing lists, in a camera trace (TC3_CAMERA_TRACE, launcher word
camtrace): stretches of 1-10 frames where a chain is under <fraction> of the chains just before and after.
Time Crisis II's popping is such a stretch: for 4-6 frames the game draws about 125 objects instead of about 290
(F8 ring captures of 2026-11-16, tools/ring_objects.py --counts).

    python -I tools/chain_dips.py logs/camera_trace.bin [fraction, default 0.75]
"""
import struct
import sys

REC = struct.Struct("<QQH4s2xI4x72f16s")
data = open(sys.argv[1], "rb").read()
fraction = float(sys.argv[2]) if len(sys.argv) > 2 else 0.75
recs = [REC.unpack_from(data, i) for i in range(0, len(data) - REC.size + 1, REC.size)]
t0 = recs[0][1]
size = [r[4] for r in recs]
dips, k = [], 1
while k < len(size) - 1:
    before = size[k - 1]
    if before > 500000 and size[k] < fraction * before:
        end = k
        while end < len(size) and end - k < 12 and size[end] < fraction * before:
            end += 1
        if end < len(size) and end - k <= 10 and size[end] >= fraction * before:
            dips.append((k, end - k, before, min(size[k:end]), size[end]))
        k = end
    k += 1
print("%d chains over %.1f s; %d dips (1-10 frames under %.0f%% of the chain before)" % (
    len(recs), (recs[-1][1] - t0) / 1e9, len(dips), fraction * 100))
NAMES = [(0x0010, "up"), (0x0040, "down"), (0x0080, "left"), (0x0020, "right"), (0x4000, "cross"), (0x2000, "circle"),
         (0x8000, "square"), (0x1000, "triangle"), (0x0400, "l1"), (0x0800, "r1"), (0x0100, "l2"), (0x0200, "r2"),
         (0x0008, "start"), (0x0001, "select")]


def pressed(word):
    return "+".join(n for bit, n in NAMES if not word & bit) or "-"


for k, n, before, low, after in dips:
    # the controller over the 12 frames before the dip and during it: when each button state began
    seq, last = [], None
    for j in range(max(0, k - 12), k + n):
        p = pressed(recs[j][2])
        if p != last:
            seq.append("%+d:%s" % (j - k, p))
            last = p
    print("  at %7.2f s (chain %d): %d frames, %d -> %d -> %d bytes   pad %s" % (
        (recs[k][1] - t0) / 1e9, recs[k][0], n, before, low, after, " ".join(seq)))
if dips:
    gaps = [(recs[b[0]][1] - recs[a[0]][1]) / 1e9 for a, b in zip(dips, dips[1:])]
    print("seconds between dips: " + " ".join("%.2f" % g for g in gaps))
