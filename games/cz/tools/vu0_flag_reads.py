#!/usr/bin/env python3
"""Where the game's EE code reads the VU0 flag registers in macro mode (cfc2 from vi16 status, vi17 MAC, vi18 clip),
and which VU0 instruction came last before each read. The recompiler only emulates flags for the instructions it
has been taught; this lists what a game relies on.

    python -I tools/vu0_flag_reads.py generated/ee
"""
import collections
import os
import re
import sys

LINE = re.compile(r"// 0x([0-9a-f]+): 0x[0-9a-f]+\s+(\S+)\s*(.*)$")
folder = sys.argv[1]
reads, setters, files = 0, collections.Counter(), collections.Counter()
for n in sorted(os.listdir(folder)):
    if not n.endswith(".cpp"):
        continue
    ops = []
    for line in open(os.path.join(folder, n), errors="replace"):
        m = LINE.search(line)
        if m and "(Delay Slot)" not in line or (m and not ops) or (m and ops[-1][0] != m[1]):
            if m and (not ops or ops[-1][0] != m[1]):
                ops.append((m[1], m[2], re.sub(r"\s+", " ", m[3]).strip()))
    for i, (addr, op, args) in enumerate(ops):
        m = re.match(r"cfc2", op)
        if not m or not re.search(r"\$vi(16|17|18)\b", args):
            continue
        reads += 1
        files[n] += 1
        j = i - 1
        while j >= 0 and (not ops[j][1].startswith("v") or ops[j][1] in ("vnop", "vwaitq")):
            j -= 1
        which = re.search(r"\$vi(16|17|18)", args)[1]
        prev = "%s %s" % (ops[j][1], re.sub(r"\$vf[1-9]\d*\w*", "vfN", ops[j][2])) if j >= 0 else "(none)"
        setters["vi%s after %s" % (which, prev)] += 1
print("%d flag reads in %d functions" % (reads, len(files)))
for k, v in setters.most_common():
    print("%4d  %s" % (v, k))
print("functions:", ", ".join("%s (%d)" % (k.split("_0x")[0], v) for k, v in files.most_common()))
