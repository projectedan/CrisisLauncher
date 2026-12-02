#!/usr/bin/env python3
"""List the places the game reads a clock: the COP0 Count register (mfc0 rt, $9) and the EE timers (lui rX, 0x1000
followed within 8 instructions by a load from that register at an offset under 0x2000).

    python -I tools/timer_reads.py build/elf/SLUS_209.27
"""
import struct
import sys

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])
import elfpeek  # noqa: E402

data, segs = elfpeek.load_segments(sys.argv[1])
text = [(v, o, s) for v, o, s in segs]
LOADS = {0x20: "lb", 0x21: "lh", 0x23: "lw", 0x24: "lbu", 0x25: "lhu", 0x27: "lwu", 0x37: "ld"}
TIMERS = {0x0000: "T0_COUNT", 0x0800: "T1_COUNT", 0x1000: "T2_COUNT", 0x1800: "T3_COUNT"}
for vaddr, off, size in text:
    words = struct.unpack_from("<%dI" % (size // 4), data, off)
    for i, w in enumerate(words):
        addr = vaddr + i * 4
        if w >> 26 == 0x10 and (w >> 21) & 31 == 0 and (w >> 11) & 31 == 9:
            print("%08x  mfc0 r%d, Count" % (addr, (w >> 16) & 31))
        if w >> 26 == 0x0F and w & 0xFFFF == 0x1000:
            reg = (w >> 16) & 31
            for j in range(i + 1, min(i + 9, len(words))):
                u = words[j]
                op = u >> 26
                # the register is changed before any load (addiu/ori/daddu ... into it): not a timer address
                if (0x08 <= op <= 0x0F or op == 0x18 or op == 0x19) and (u >> 16) & 31 == reg:
                    break
                if op == 0 and (u >> 11) & 31 == reg:
                    break
                if op in LOADS and (u >> 21) & 31 == reg:
                    imm = u & 0xFFFF
                    if imm < 0x2000:
                        print("%08x  %s from 0x1000%04x %s" % (vaddr + j * 4, LOADS[u >> 26], imm,
                                                              TIMERS.get(imm & 0x1830 if imm & 0xF == 0 else -1, "")))
                    break
