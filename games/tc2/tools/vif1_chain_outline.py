#!/usr/bin/env python3
"""Outline of a VIF1 chain dump: the GS state its DIRECT packets set (FRAME, ZBUF, SCISSOR, XYOFFSET, TEST), in
order, with the number of vertex-program starts (MSCAL / MSCALF / MSCNT, by address) and program uploads (MPG)
between one state change and the next. Shows how a frame is put together: which buffer and which part of the
screen each run of batches is drawn into.

    python -I tools/vif1_chain_outline.py <chain.bin> [--all]     --all: every A+D register, not only the five
"""
import collections
import struct
import sys

WATCH = {0x4C: "FRAME", 0x4E: "ZBUF", 0x40: "SCISSOR", 0x18: "XYOFFSET", 0x47: "TEST",
         0x4D: "FRAME2", 0x4F: "ZBUF2", 0x41: "SCISSOR2", 0x19: "XYOFFSET2", 0x48: "TEST2"}
data = open(sys.argv[1], "rb").read()
show_all = "--all" in sys.argv


def describe(reg, v):
    if reg in (0x4C, 0x4D):
        return "FRAME fbp=0x%x fbw=%d psm=%d mask=%08x" % (v & 0x1FF, (v >> 16) & 0x3F, (v >> 24) & 0x3F, v >> 32)
    if reg in (0x4E, 0x4F):
        return "ZBUF zbp=0x%x psm=%d zmsk=%d" % (v & 0x1FF, (v >> 24) & 0xF, (v >> 32) & 1)
    if reg in (0x40, 0x41):
        return "SCISSOR x %d..%d y %d..%d" % (v & 0x7FF, (v >> 16) & 0x7FF, (v >> 32) & 0x7FF, (v >> 48) & 0x7FF)
    if reg in (0x18, 0x19):
        return "XYOFFSET %.2f %.2f" % ((v & 0xFFFF) / 16.0, ((v >> 32) & 0xFFFF) / 16.0)
    if reg in (0x47, 0x48):
        return "TEST %05x" % (v & 0x7FFFF)
    return "reg 0x%02x %016x" % (reg, v)


def gs_writes(payload):
    """A+D register writes of a DIRECT payload (PACKED tags; other formats are skipped over), and its sprite count."""
    out, pos, n, prims = [], 0, len(payload), 0
    while pos + 16 <= n:
        lo, hi = struct.unpack_from("<QQ", payload, pos)
        pos += 16
        nloop, flg, nreg = lo & 0x7FFF, (lo >> 58) & 3, ((lo >> 60) & 0xF) or 16
        regs = [(hi >> (4 * i)) & 0xF for i in range(nreg)]
        if flg == 0:
            for _ in range(nloop):
                for r in regs:
                    if pos + 16 > n:
                        return out, prims
                    a, b = struct.unpack_from("<QQ", payload, pos)
                    pos += 16
                    if r == 0xE:
                        out.append((b & 0xFF, a))
                    elif r in (4, 5, 0xC, 0xD):
                        prims += 1
        elif flg == 1:
            pos += ((nloop * nreg + 1) // 2) * 16
        else:
            pos += nloop * 16
    return out, prims


pos, n = 0, len(data)
cl, wl = 1, 1
runs = collections.Counter()
lines = []
total = collections.Counter()


def flush():
    if runs:
        lines.append("        " + "  ".join("%s x%d" % kv for kv in sorted(runs.items())))
        runs.clear()


while pos + 4 <= n:
    code, = struct.unpack_from("<I", data, pos)
    cmd, num, imm = (code >> 24) & 0x7F, (code >> 16) & 0xFF, code & 0xFFFF
    at = pos
    pos += 4
    if cmd == 0x01:
        cl, wl = imm & 0xFF, imm >> 8
    elif cmd in (0x50, 0x51):
        size = (imm or 65536) * 16
        writes, verts = gs_writes(data[pos:pos + size])
        pos += size
        keep = [w for w in writes if show_all or w[0] in WATCH]
        if keep:
            flush()
            lines.append("0x%06x  " % at + "; ".join(describe(r, v) for r, v in keep))
        if verts:
            runs["direct-vertices"] += verts
    elif cmd in (0x30, 0x31):
        pos += 16
    elif cmd == 0x20:
        pos += 4
    elif cmd == 0x4A:
        pos += (num or 256) * 8
        runs["MPG@%d" % imm] += 1
        total["MPG"] += 1
    elif cmd & 0x60 == 0x60:
        vn, vl = (cmd >> 2) & 3, cmd & 3
        count = num or 256
        elem = (32 >> vl) * (vn + 1) // 8 if vl != 3 else 2
        in_stream = count if (wl <= cl or cl == 0) else cl * (count // wl) + min(count % wl, cl)
        pos += (in_stream * elem + 3) & ~3
    elif cmd in (0x14, 0x15):
        runs["MSCAL@%d" % imm] += 1
        total["starts"] += 1
    elif cmd == 0x17:
        runs["MSCNT"] += 1
        total["starts"] += 1
flush()
print("\n".join(lines))
print("total: %d program starts, %d MPG, %d bytes" % (total["starts"], total["MPG"], n))
