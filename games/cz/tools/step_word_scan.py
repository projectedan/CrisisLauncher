#!/usr/bin/env python3
"""Find memory words a game sets to a given set of small constants (a state machine's step word): for every
`addiu rt, $zero, imm` followed within 4 instructions by `sw rt, off(base)`, collect imm per (base, off), and list
the words that receive at least <min> of the wanted values. gp-relative words are the interesting ones.

    python -I tools/step_word_scan.py build/elf/SLUS_209.27 10,11,12,0x63 [min=3]
"""
import struct
import sys
from collections import defaultdict

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])
import elfpeek  # noqa: E402

data, segs = elfpeek.load_segments(sys.argv[1])
wanted = {int(x, 0) for x in sys.argv[2].split(",")}
need = int(sys.argv[3]) if len(sys.argv) > 3 else 3
seen = defaultdict(lambda: defaultdict(list))
for vaddr, off, size in segs:
    if vaddr >= 0x2D0000:
        continue
    words = struct.unpack_from("<%dI" % (size // 4), data, off)
    for i, w in enumerate(words):
        if w >> 26 != 0x09 or (w >> 21) & 31 != 0:
            continue
        rt, imm = (w >> 16) & 31, w & 0xFFFF
        if imm not in wanted or rt == 0:
            continue
        for j in range(i + 1, min(i + 5, len(words))):
            u = words[j]
            if u >> 26 == 0x2B and (u >> 16) & 31 == rt:
                base, o = (u >> 21) & 31, u & 0xFFFF
                o = o - 0x10000 if o & 0x8000 else o
                seen[(base, o)][imm].append(vaddr + j * 4)
                break
            if (u >> 16) & 31 == rt and u >> 26 not in (0x2B, 0x28, 0x29, 0x3F):   # rt overwritten
                break
for (base, o), imms in sorted(seen.items(), key=lambda kv: -len(kv[1])):
    if len(imms) < need:
        continue
    where = "gp%+#x" % o if base == 28 else "r%d%+#x" % (base, o)
    print("%-14s %s" % (where, "  ".join("%#x@%s" % (k, ",".join("%x" % a for a in v[:3])) for k, v in sorted(imms.items()))))
