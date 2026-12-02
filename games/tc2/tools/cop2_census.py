#!/usr/bin/env python3
"""Census of the VU0 macro-mode (COP2) instructions in the game's code: each opcode and how often it appears, and
the control registers the game reads with CFC2 (16 status, 17 MAC, 18 clip, 20 R, 22 Q, ...). Each opcode's
translation in ps2xRecomp is checked against PCSX2's VU0 macro code from this list.

    python -I tools/cop2_census.py build/elf/SLUS_202.19
"""
import struct
import sys
from collections import Counter

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])
import elfpeek  # noqa: E402

BC = "xyzw"
S1 = {}
for i, n in enumerate(["VADD", "VSUB", "VMADD", "VMSUB", "VMAX", "VMINI", "VMUL"]):
    for b in range(4):
        S1[i * 4 + b] = n + BC[b]
S1.update({0x1C: "VMULq", 0x1D: "VMAXi", 0x1E: "VMULi", 0x1F: "VMINIi", 0x20: "VADDq", 0x21: "VMADDq", 0x22: "VADDi",
           0x23: "VMADDi", 0x24: "VSUBq", 0x25: "VMSUBq", 0x26: "VSUBi", 0x27: "VMSUBi", 0x28: "VADD", 0x29: "VMADD",
           0x2A: "VMUL", 0x2B: "VMAX", 0x2C: "VSUB", 0x2D: "VMSUB", 0x2E: "VOPMSUB", 0x2F: "VMINI", 0x30: "VIADD",
           0x31: "VISUB", 0x32: "VIADDI", 0x34: "VIAND", 0x35: "VIOR", 0x38: "VCALLMS", 0x39: "VCALLMSR"})
S2 = {}
for i, n in enumerate(["VADDA", "VSUBA", "VMADDA", "VMSUBA"]):
    for b in range(4):
        S2[i * 4 + b] = n + BC[b]
for b in range(4):
    S2[0x18 + b] = "VMULA" + BC[b]
S2.update({0x10: "VITOF0", 0x11: "VITOF4", 0x12: "VITOF12", 0x13: "VITOF15", 0x14: "VFTOI0", 0x15: "VFTOI4",
           0x16: "VFTOI12", 0x17: "VFTOI15", 0x1C: "VMULAq", 0x1D: "VABS", 0x1E: "VMULAi", 0x1F: "VCLIPw",
           0x20: "VADDAq", 0x21: "VMADDAq", 0x22: "VADDAi", 0x23: "VMADDAi", 0x24: "VSUBAq", 0x25: "VMSUBAq",
           0x26: "VSUBAi", 0x27: "VMSUBAi", 0x28: "VADDA", 0x29: "VMADDA", 0x2A: "VMULA", 0x2C: "VSUBA",
           0x2D: "VMSUBA", 0x2E: "VOPMULA", 0x2F: "VNOP", 0x30: "VMOVE", 0x31: "VMR32", 0x34: "VLQI", 0x35: "VSQI",
           0x36: "VLQD", 0x37: "VSQD", 0x38: "VDIV", 0x39: "VSQRT", 0x3A: "VRSQRT", 0x3B: "VWAITQ", 0x3C: "VMTIR",
           0x3D: "VMFIR", 0x3E: "VILWR", 0x3F: "VISWR", 0x40: "VRNEXT", 0x41: "VRGET", 0x42: "VRINIT", 0x43: "VRXOR"})
MOVES = {1: "QMFC2", 2: "CFC2", 5: "QMTC2", 6: "CTC2", 8: "BC2x"}

data, segs = elfpeek.load_segments(sys.argv[1])
ops, cfc2, ctc2 = Counter(), Counter(), Counter()
for vaddr, off, size in segs:
    if vaddr >= 0x2D0000:   # .text ends at 0x2CF894; the rest is VU code and data
        continue
    for w in struct.unpack_from("<%dI" % (size // 4), data, off):
        op = w >> 26
        if op == 0x36:
            ops["LQC2"] += 1
        elif op == 0x3E:
            ops["SQC2"] += 1
        elif op == 0x12:
            rs = (w >> 21) & 31
            if rs >= 0x10:
                fn = w & 63
                name = S2.get((fn & 3) | (((w >> 6) & 31) << 2), "?s2") if fn >= 0x3C else S1.get(fn, "?s1")
                ops[name] += 1
            else:
                ops[MOVES.get(rs, "?cop2 rs %d" % rs)] += 1
                if rs == 2:
                    cfc2[(w >> 11) & 31] += 1
                elif rs == 6:
                    ctc2[(w >> 11) & 31] += 1
print("%d COP2 instructions, %d distinct" % (sum(ops.values()), len(ops)))
for name, n in sorted(ops.items(), key=lambda kv: -kv[1]):
    print("  %-9s %6d" % (name, n))
print("CFC2 reads by control register: " + ", ".join("%d x%d" % kv for kv in sorted(cfc2.items())))
print("CTC2 writes by control register: " + ", ".join("%d x%d" % kv for kv in sorted(ctc2.items())))
