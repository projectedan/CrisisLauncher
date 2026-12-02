#!/usr/bin/env python3
"""Find state words by comparing RAM dumps (TC2_RAMDUMP_AT) taken in pairs at known screens: 32-bit words that are
the same within each pair, differ from one pair to the next, and stay small (a state number, not a pointer or a
float). Pairs are given as a,b a,b ...; the newest pair can be the screen after the last step.

    python -I tools/ram_steps.py logs/ram_12.bin,logs/ram_14.bin logs/ram_20.bin,logs/ram_22.bin logs/ram_32.bin,logs/ram_36.bin
"""
import array
import sys

pairs = []
for arg in sys.argv[1:]:
    a, b = arg.split(",")
    pairs.append((array.array("I", open(a, "rb").read()), array.array("I", open(b, "rb").read())))
limit = 0x10000
hits = []
words = len(pairs[0][0])
for i in range(0x100000 // 4, words):            # skip the kernel area below 1 MB
    values = []
    ok = True
    for a, b in pairs:
        if a[i] != b[i] or a[i] >= limit:
            ok = False
            break
        values.append(a[i])
    if not ok:
        continue
    if values[0] != values[1]:                     # the first two steps differ; later pairs only reported
        hits.append((i * 4, values))
print("%d words" % len(hits))
for addr, values in hits[:200]:
    print("  %08x  %s" % (addr, " -> ".join("%d" % v for v in values)))
