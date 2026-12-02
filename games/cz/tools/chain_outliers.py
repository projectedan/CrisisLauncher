#!/usr/bin/env python3
"""Find one-frame oddities in the size of the game's VIF1 chains (its display lists).

A frame the game builds from a different camera has a different amount of drawing in it, so its chain's size
jumps for one frame and comes back (Time Crisis II's one-frame flicker). Reads the recorder's incident files
(logs/incidents/*_field.txt, *_late.txt: 12 s of chains each) or a TC3_VIF1_TRACE file, and lists chains whose
size differs from both neighbours by more than <percent> while the neighbours agree within a third of that.

    python -I tools/chain_outliers.py <file or glob> [percent, default 1.0]
"""
import glob
import re
import sys

percent = float(sys.argv[2]) if len(sys.argv) > 2 else 1.0
total_chains = total_out = 0
for path in sorted(glob.glob(sys.argv[1])):
    sizes = []
    for line in open(path, errors="replace"):
        m = re.search(r"chain\s+[\d.]+\s+(\d+) bytes.*#(\d+)", line) or re.search(r"chain\s+\S+\s+us\s+(\d+)\s+bytes()", line)
        if m:
            sizes.append((int(m.group(1)), m.group(2)))
    out = []
    for i in range(1, len(sizes) - 1):
        a, b, c = sizes[i - 1][0], sizes[i][0], sizes[i + 1][0]
        if min(a, b, c) < 100000:
            continue
        d_prev, d_next, d_around = abs(b - a) / a * 100, abs(b - c) / c * 100, abs(a - c) / a * 100
        if d_prev > percent and d_next > percent and d_around < percent / 3:
            out.append((i, sizes[i][1], a, b, c))
    total_chains += len(sizes)
    total_out += len(out)
    print("%s: %d chains, %d one-frame size jumps" % (path.replace("\\", "/").split("/")[-1], len(sizes), len(out)))
    for i, number, a, b, c in out[:12]:
        print("    #%s (index %d): %d -> %d -> %d  (%+.1f%%)" % (number, i, a, b, c, (b - a) / a * 100))
print("total: %d chains, %d jumps (one per %.0f chains)" % (total_chains, total_out, total_chains / total_out if total_out else 0))
