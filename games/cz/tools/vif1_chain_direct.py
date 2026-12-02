#!/usr/bin/env python3
"""Decode the GS packets a VIF1 chain dump sends with DIRECT / DIRECTHL (the ones the EE builds itself: state,
uploads, sprites), one line per register write, vertices with their coordinates. Image data is skipped.
Two chains can then be compared with a text diff.

    python -I tools/vif1_chain_direct.py <chain.bin> [out.txt]
"""
import struct
import sys

NAMES = {0x00: "PRIM", 0x01: "RGBAQ", 0x02: "ST", 0x03: "UV", 0x04: "XYZF2", 0x05: "XYZ2", 0x06: "TEX0_1", 0x07: "TEX0_2",
         0x08: "CLAMP_1", 0x09: "CLAMP_2", 0x0A: "FOG", 0x0C: "XYZF3", 0x0D: "XYZ3", 0x14: "TEX1_1", 0x15: "TEX1_2",
         0x18: "XYOFFSET_1", 0x19: "XYOFFSET_2", 0x1A: "PRMODECONT", 0x1B: "PRMODE", 0x1C: "TEXCLUT", 0x3B: "TEXA",
         0x3F: "TEXFLUSH", 0x40: "SCISSOR_1", 0x41: "SCISSOR_2", 0x42: "ALPHA_1", 0x43: "ALPHA_2", 0x44: "DIMX",
         0x45: "DTHE", 0x46: "COLCLAMP", 0x47: "TEST_1", 0x48: "TEST_2", 0x49: "PABE", 0x4A: "FBA_1", 0x4B: "FBA_2",
         0x4C: "FRAME_1", 0x4D: "FRAME_2", 0x4E: "ZBUF_1", 0x4F: "ZBUF_2", 0x50: "BITBLTBUF", 0x51: "TRXPOS",
         0x52: "TRXREG", 0x53: "TRXDIR"}
data = open(sys.argv[1], "rb").read()
out = open(sys.argv[2], "w") if len(sys.argv) > 2 else sys.stdout
pos, n = 0, len(data)
image_left = 0


def reg_line(reg, d0, d1):
    if reg in (4, 5, 0xC, 0xD):
        return "%-6s x %8.2f y %8.2f z %08x" % (NAMES[reg], (d0 & 0xFFFF) / 16.0, ((d0 >> 16) & 0xFFFF) / 16.0, (d0 >> 32) & 0xFFFFFFFF)
    if reg == 2:
        return "ST     s %g t %g" % struct.unpack("<ff", struct.pack("<Q", d0))
    if reg == 3:
        return "UV     u %.2f v %.2f" % ((d0 & 0x3FFF) / 16.0, ((d0 >> 16) & 0x3FFF) / 16.0)
    return "%-6s %016x" % (NAMES.get(reg, "reg%02x" % reg), d0)


while pos + 4 <= n:
    code, = struct.unpack_from("<I", data, pos)
    cmd, num, imm = (code >> 24) & 0x7F, (code >> 16) & 0xFF, code & 0xFFFF
    at = pos
    pos += 4
    if cmd in (0x50, 0x51):
        qw = imm or 65536
        body = data[pos:pos + qw * 16]
        pos += qw * 16
        out.write("DIRECT%s %d qw at 0x%x\n" % ("HL" if cmd == 0x51 else "", qw, at))
        p = 0
        while p + 16 <= len(body):
            if image_left:
                take = min(image_left, (len(body) - p) // 16)
                image_left -= take
                p += take * 16
                continue
            lo, hi = struct.unpack_from("<QQ", body, p)
            p += 16
            nloop, eop, pre, prim, flg, nreg = lo & 0x7FFF, (lo >> 15) & 1, (lo >> 46) & 1, (lo >> 47) & 0x7FF, (lo >> 58) & 3, ((lo >> 60) & 15) or 16
            regs = [(hi >> (4 * i)) & 15 for i in range(nreg)]
            out.write("  tag nloop %d eop %d flg %d nreg %d%s\n" % (nloop, eop, flg, nreg, (" prim %03x" % prim) if pre else ""))
            if flg == 2:
                image_left = nloop
                out.write("    image %d qw\n" % nloop)
                continue
            if flg == 1:
                p += ((nloop * nreg + 1) // 2) * 16
                continue
            for i in range(nloop * nreg):
                if p + 16 > len(body):
                    break
                d0, d1 = struct.unpack_from("<QQ", body, p)
                p += 16
                reg = regs[i % nreg]
                if reg == 0xE:
                    out.write("    " + reg_line(d1 & 0xFF, d0, d1) + "\n")
                elif reg in (4, 5, 0xC, 0xD):   # packed XYZ: x 0-15, y 32-47, z in the upper qword
                    out.write("    %-6s x %8.2f y %8.2f z %08x\n" % (NAMES[reg], (d0 & 0xFFFF) / 16.0, ((d0 >> 32) & 0xFFFF) / 16.0, d1 & 0xFFFFFFFF))
                elif reg == 1:
                    out.write("    RGBAQ  %02x %02x %02x %02x\n" % (d0 & 0xFF, (d0 >> 32) & 0xFF, d1 & 0xFF, (d1 >> 32) & 0xFF))
                elif reg == 2:
                    out.write("    ST     s %g t %g q %g\n" % struct.unpack("<fff", struct.pack("<QI", d0, d1 & 0xFFFFFFFF)))
                elif reg == 3:
                    out.write("    UV     u %.2f v %.2f\n" % ((d0 & 0x3FFF) / 16.0, ((d0 >> 32) & 0x3FFF) / 16.0))
                else:
                    out.write("    %-6s %016x\n" % (NAMES.get(reg, "reg%x" % reg), d0))
    elif cmd in (0x30, 0x31):
        pos += 16
    elif cmd == 0x20:
        pos += 4
    elif cmd == 0x4A:
        pos += (num or 256) * 8
    elif cmd & 0x60 == 0x60:
        vn, vl = (cmd >> 2) & 3, cmd & 3
        c = num or 256
        pos += ((c * ((32 >> vl) * (vn + 1)) // 8) + 3) & ~3 if vl != 3 else ((c * 2) + 3) & ~3
        out.write("UNPACK %d\n" % c)
    elif cmd in (0x14, 0x15, 0x17):
        out.write({0x14: "MSCAL", 0x15: "MSCALF", 0x17: "MSCNT"}[cmd] + "\n")
