#!/usr/bin/env python3
"""Count the instruction mnemonics in a port's generated code (from the disassembly comments), and list those that
another port's generated code never uses. Instructions this game uses and the reference port does not have never
been exercised by a playable game: check their translation first.

    python -I tools/ee_op_census.py generated/ee [other port's generated/ee]
"""
import collections
import os
import re
import sys

PAT = re.compile(rb"// 0x[0-9a-f]+: 0x[0-9a-f]+\s+([a-z0-9_.]+)")


def census(folder):
    c = collections.Counter()
    for n in os.listdir(folder):
        if n.endswith(".cpp"):
            for m in PAT.finditer(open(os.path.join(folder, n), "rb").read()):
                c[m[1].decode()] += 1
    return c


ours = census(sys.argv[1])
print("%d mnemonics, %d instructions" % (len(ours), sum(ours.values())))
if len(sys.argv) > 2:
    theirs = census(sys.argv[2])
    only = sorted(((n, k) for k, n in ours.items() if k not in theirs), reverse=True)
    print("used here and not there (%d):" % len(only))
    for n, k in only:
        print("  %-12s %d" % (k, n))
