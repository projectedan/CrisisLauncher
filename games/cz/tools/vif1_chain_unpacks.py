#!/usr/bin/env python3
"""The UNPACK commands of a VIF1 chain dump with the settings that shape them: STCYCL (CL, WL), STMOD, the unpack's
format, address, flags (R = add TOPS, U = unsigned, M = masked) and count, grouped; and the first few in order.

    python -I tools/vif1_chain_unpacks.py <chain.bin> [how many to list in order, default 12]
"""
import collections
import struct
import sys

data = open(sys.argv[1], "rb").read()
show = int(sys.argv[2]) if len(sys.argv) > 2 else 12
pos, n = 0, len(data)
cl, wl, mode, listed = 1, 1, 0, 0
groups = collections.Counter()
order = []
while pos + 4 <= n:
    code, = struct.unpack_from("<I", data, pos)
    cmd, num, imm = (code >> 24) & 0x7F, (code >> 16) & 0xFF, code & 0xFFFF
    at = pos
    pos += 4
    if cmd == 0x01:
        cl, wl = imm & 0xFF, imm >> 8
        order.append("0x%06x STCYCL cl=%d wl=%d" % (at, cl, wl))
    elif cmd == 0x05:
        mode = imm & 3
        order.append("0x%06x STMOD %d" % (at, mode))
    elif cmd in (0x50, 0x51):
        pos += (imm or 65536) * 16
        order.append("0x%06x DIRECT%s qw=%d" % (at, "HL" if cmd == 0x51 else "", imm or 65536))
    elif cmd in (0x30, 0x31):
        order.append("0x%06x %s %s" % (at, "STROW" if cmd == 0x30 else "STCOL", data[pos:pos + 16].hex()))
        pos += 16
    elif cmd == 0x20:
        order.append("0x%06x STMASK %08x" % (at, struct.unpack_from("<I", data, pos)[0]))
        pos += 4
    elif cmd == 0x4A:
        pos += (num or 256) * 8
        order.append("0x%06x MPG addr=%d num=%d" % (at, imm, num or 256))
    elif cmd & 0x60 == 0x60:
        vn, vl = (cmd >> 2) & 3, cmd & 3
        count = num or 256
        elem = (32 >> vl) * (vn + 1) // 8 if vl != 3 else 2
        # with WL > CL only CL of every WL vectors are in the stream; the rest are filled from the row/col registers
        if wl <= cl or cl == 0:
            in_stream = count
        else:
            in_stream = cl * (count // wl) + min(count % wl, cl)
        size = (in_stream * elem + 3) & ~3
        name = "%s-%d" % ("sv234"[vn] if vn < 3 else "v4", 32 >> vl) if vl != 3 else "v4-5"
        name = "v%d-%d" % (vn + 1, 32 >> vl) if vl != 3 else "v4-5"
        desc = "UNPACK %s addr=%d%s%s%s num=%d cl=%d wl=%d mode=%d" % (
            name, imm & 0x3FF, "+TOPS" if imm & 0x8000 else "", " unsigned" if imm & 0x4000 else "", " masked" if cmd & 0x10 else "", count, cl, wl, mode)
        groups[desc] += 1
        order.append("0x%06x %s (%d bytes)" % (at, desc, size))
        pos += size
    else:
        names = {0: "NOP", 2: "OFFSET", 3: "BASE", 4: "ITOP", 6: "MSKPATH3", 7: "MARK", 0x10: "FLUSHE", 0x11: "FLUSH", 0x13: "FLUSHA", 0x14: "MSCAL", 0x15: "MSCALF", 0x17: "MSCNT"}
        if cmd not in (0, 0x11):
            order.append("0x%06x %s imm=0x%x" % (at, names.get(cmd, "cmd 0x%02x" % cmd), imm))
for g, c in groups.most_common():
    print("%5d  %s" % (c, g))
print("--- in order, from the first UNPACK")
start = next((i for i, o in enumerate(order) if "UNPACK" in o), 0)
for o in order[max(0, start - 6):start + show]:
    print(o)
