#!/usr/bin/env python3
"""Line up disc reads (logs/cdread.txt, launcher word cdtrace) with the popping dips in a camera trace (camtrace):
for each dip, the reads in the second before it and during it; and how often any frame has a read that close, for
comparison. Both files carry steady_clock nanoseconds (cdread.txt as clock=).

    python -I tools/cd_vs_dips.py logs/camera_trace.bin logs/cdread.txt
"""
import bisect
import re
import struct
import sys

REC = struct.Struct("<QQH4s2xI4x72f16s")
data = open(sys.argv[1], "rb").read()
recs = [REC.unpack_from(data, i) for i in range(0, len(data) - REC.size + 1, REC.size)]
t0 = recs[0][1]
size = [r[4] for r in recs]
reads = []
for line in open(sys.argv[2]):
    m = re.search(r"lbn=0x([0-9a-f]+) sectors=0x([0-9a-f]+).* ra=0x([0-9a-f]+).*clock=(\d+)", line)
    if m:
        reads.append((int(m.group(4)), int(m.group(1), 16), int(m.group(2), 16), int(m.group(3), 16)))
reads.sort()
clocks = [r[0] for r in reads]
inside = [r for r in reads if t0 <= r[0] <= recs[-1][1]]
print("%d frames over %.1f s, %d disc reads in that time" % (len(recs), (recs[-1][1] - t0) / 1e9, len(inside)))

dips, k = [], 1
while k < len(size) - 1:
    before = size[k - 1]
    if before > 500000 and size[k] < 0.75 * before:
        end = k
        while end < len(size) and end - k < 12 and size[end] < 0.75 * before:
            end += 1
        if end < len(size) and end - k <= 10 and size[end] >= 0.75 * before:
            dips.append((k, end))
        k = end
    k += 1


def reads_between(a, b):
    return reads[bisect.bisect_left(clocks, a):bisect.bisect_right(clocks, b)]


WINDOW = 1_000_000_000
hit = 0
for k, end in dips:
    near = reads_between(recs[k][1] - WINDOW, recs[end][1])
    hit += bool(near)
    print("dip at %7.2f s, %d frames: %s" % ((recs[k][1] - t0) / 1e9, end - k, " ".join(
        "%+.0fms(lbn %x, %d sectors, ra %x)" % ((r[0] - recs[k][1]) / 1e6, r[1], r[2], r[3]) for r in near) or "no reads"))
outdoor = [j for j in range(len(recs)) if size[j] > 1500000]
base = sum(1 for j in outdoor if reads_between(recs[j][1] - WINDOW, recs[j][1])) / max(1, len(outdoor))
print("dips with a read in the second before or during: %d of %d; any outdoor frame: %.0f%%" % (
    hit, len(dips), base * 100))
