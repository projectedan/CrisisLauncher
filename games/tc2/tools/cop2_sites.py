#!/usr/bin/env python3
"""Show the VU0 macro code around chosen kinds of COP2 instruction: each CFC2 of the status (16), MAC (17) or clip
(18) flags, each VRSQRT, VDIV, VSQRT, VCLIPw, VFTOI4, VCALLMSR and BC2x, with the 10 COP2-relevant instructions
before it (and 3 after), decoded by tools/cop2_census.py's tables.

    python -I tools/cop2_sites.py build/elf/SLUS_202.19 [kind ...]
"""
import struct
import sys

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])
import elfpeek  # noqa: E402
import importlib.util  # noqa: E402

spec = importlib.util.spec_from_file_location("census", __file__.replace("cop2_sites", "cop2_census"))
census_src = open(spec.origin).read().split("data, segs = ")[0]   # the tables only, not the census run
census = {"__file__": spec.origin}
exec(compile(census_src, spec.origin, "exec"), census)
S1, S2, MOVES = census["S1"], census["S2"], census["MOVES"]
FIELDS = "xyzw"


def name(w):
    op = w >> 26
    if op == 0x36:
        return "lqc2 vf%d, 0x%x(r%d)" % ((w >> 16) & 31, w & 0xFFFF, (w >> 21) & 31)
    if op == 0x3E:
        return "sqc2 vf%d, 0x%x(r%d)" % ((w >> 16) & 31, w & 0xFFFF, (w >> 21) & 31)
    if op != 0x12:
        return None
    rs = (w >> 21) & 31
    ft, fs, fd = (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
    dest = "".join(c for c, bit in zip(FIELDS, (8, 4, 2, 1)) if (w >> 21) & bit)
    if rs >= 0x10:
        fn = w & 63
        if fn >= 0x3C:
            n = S2.get((fn & 3) | (fd << 2), "?")
            if n in ("VDIV", "VRSQRT"):
                return "%s Q, vf%d%s, vf%d%s" % (n, fs, FIELDS[(w >> 21) & 3], ft, FIELDS[(w >> 23) & 3])
            if n == "VSQRT":
                return "VSQRT Q, vf%d%s" % (ft, FIELDS[(w >> 23) & 3])
            return "%s.%s vf%d, vf%d" % (n, dest, ft, fs)
        n = S1.get(fn, "?")
        return "%s.%s vf%d, vf%d, vf%d" % (n, dest, fd, fs, ft)
    if rs == 8:
        return "BC2%s%s" % ("FT"[(w >> 16) & 1], "L" if (w >> 17) & 1 else "")
    return "%s r%d, $%d" % (MOVES.get(rs, "?"), ft, fs)


def wanted(w, kinds):
    n = name(w) or ""
    if (w >> 26) == 0x12 and (w >> 21) & 31 == 2:
        reg = (w >> 11) & 31
        return {16: "status", 17: "mac", 18: "clip"}.get(reg) in kinds
    return any(n.startswith(k) for k in kinds)


kinds = sys.argv[2:] or ["status", "mac", "clip", "VRSQRT", "VDIV", "VSQRT", "VCLIPw", "VFTOI4", "VCALLMSR", "BC2"]
data, segs = elfpeek.load_segments(sys.argv[1])
for vaddr, off, size in segs:
    if vaddr >= 0x2D0000:
        continue
    words = struct.unpack_from("<%dI" % (size // 4), data, off)
    for i, w in enumerate(words):
        if not wanted(w, kinds):
            continue
        print("--- %08x  %s" % (vaddr + i * 4, name(w)))
        for j in range(max(0, i - 10), min(len(words), i + 4)):
            n = name(words[j])
            mark = ">>" if j == i else "  "
            print("  %s %08x  %s" % (mark, vaddr + j * 4, n if n else "(EE %08x)" % words[j]))
