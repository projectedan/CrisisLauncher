#!/usr/bin/env python3
"""How the game uses rand() (0x2C0270, newlib's 31-bit generator: 0..0x7FFFFFFF): for each call, the first
instructions that touch its result ($v0) after the call, classified. The runtime's rand stub returns 0..0x7FFF, so a
use that scales by 1/2^31 or shifts right by 16 or more sees a range 65,536 times too small.

    python -I tools/rand_uses.py build/elf/SLUS_209.27
"""
import struct
import sys
from collections import Counter

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])
import elfpeek  # noqa: E402

data, segs = elfpeek.load_segments(sys.argv[1])
JAL = 0x0C000000 | (0x2C0270 >> 2)
kinds = Counter()
examples = {}
for vaddr, off, size in segs:
    words = struct.unpack_from("<%dI" % (size // 4), data, off)
    for i, w in enumerate(words):
        if w != JAL:
            continue
        kind = "other"
        for j in range(i + 2, min(i + 14, len(words))):
            u = words[j]
            op, rs, rt, rd, sa, fn = u >> 26, (u >> 21) & 31, (u >> 16) & 31, (u >> 11) & 31, (u >> 6) & 31, u & 63
            if op == 0x11 and rs == 4 and rt == 2:
                kind = "mtc1 (to float)"
            elif op == 0 and fn in (2, 3) and rt == 2:
                kind = "shift right %d" % sa
            elif op == 0 and fn in (0x1A, 0x1B) and rs == 2:
                kind = "divide (modulo)"
            elif op == 0x0C and rs == 2:
                kind = "andi 0x%x" % (u & 0xFFFF)
            elif op == 0 and fn in (0x18, 0x19) and 2 in (rs, rt):
                kind = "multiply"
            else:
                continue
            break
        kinds[kind] += 1
        examples.setdefault(kind, []).append(vaddr + i * 4)
for kind, n in kinds.most_common():
    print("%4d  %-18s e.g. %s" % (n, kind, " ".join("%x" % a for a in examples[kind][:6])))
