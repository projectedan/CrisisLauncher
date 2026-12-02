#!/usr/bin/env python3
"""Find one-frame jumps in the vertex data of consecutive VIF1 chain dumps (logs/chain_<n>.bin, written with
TC3_VIF1_CHAIN_DUMP=<first>:<count>).

Each chain's 32-bit float UNPACKs are taken in order. For chain i, an UNPACK "jumps" when its data is further
from the same UNPACK in chains i-1 and i+1 than <level> (largest absolute difference of any value) while those
two neighbours are within a quarter of that of each other: data that changed for one frame and came back.
Chains whose UNPACK layout differs from a neighbour's are reported as such and skipped.

    python -I tools/chain_jumps.py logs <first> <count> [level, default 1.0]
"""
import os
import struct
import sys

folder, first, count = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
level = float(sys.argv[4]) if len(sys.argv) > 4 and not sys.argv[4].startswith("--") else 1.0


def unpacks(path):
    """[(vif code, offset, float tuple)] for the 32-bit UNPACKs of a chain, with the MSCAL/MSCNT count before each."""
    data = open(path, "rb").read()
    pos, n, cl, wl, out, starts = 0, len(data), 1, 1, [], 0
    while pos + 4 <= n:
        code, = struct.unpack_from("<I", data, pos)
        cmd, num, imm = (code >> 24) & 0x7F, (code >> 16) & 0xFF, code & 0xFFFF
        at = pos
        pos += 4
        if cmd == 0x01:
            cl, wl = imm & 0xFF, imm >> 8
        elif cmd in (0x50, 0x51):
            pos += (imm or 65536) * 16
        elif cmd in (0x30, 0x31):
            pos += 16
        elif cmd == 0x20:
            pos += 4
        elif cmd == 0x4A:
            pos += (num or 256) * 8
        elif cmd in (0x14, 0x15, 0x17):
            starts += 1
        elif cmd & 0x60 == 0x60:
            vn, vl = (cmd >> 2) & 3, cmd & 3
            cnt = num or 256
            elem = (32 >> vl) * (vn + 1) // 8 if vl != 3 else 2
            in_stream = cnt if (wl <= cl or cl == 0) else cl * (cnt // wl) + min(cnt % wl, cl)
            size = (in_stream * elem + 3) & ~3
            if vl == 0 and pos + size <= n:
                out.append((code, at, starts, struct.unpack_from("<%df" % (size // 4), data, pos)))
            pos += size
    return out


def distance(a, b):
    worst = 0.0
    for x, y in zip(a, b):
        d = abs(x - y)
        if d == d and d > worst:   # skip NaN
            worst = d
    return worst


chains = []
# --ring <mark>: read logs/ring_<mark>_<nnnn>.bin (an F8 capture) instead; first/count are then frame numbers in it
ring = sys.argv[sys.argv.index("--ring") + 1] if "--ring" in sys.argv else None
for i in range(first, first + count):
    path = os.path.join(folder, ("ring_%s_%04d.bin" % (ring, i)) if ring else ("chain_%d.bin" % i))
    chains.append(unpacks(path) if os.path.exists(path) else None)
found = 0
for k in range(1, len(chains) - 1):
    a, b, c = chains[k - 1], chains[k], chains[k + 1]
    if not a or not b or not c:
        continue
    if not ([u[0] for u in a] == [u[0] for u in b] == [u[0] for u in c]):
        print("chain %d: layout differs from a neighbour (%d / %d / %d float unpacks)" % (first + k, len(a), len(b), len(c)))
        continue
    jumps = []
    for j in range(len(b)):
        if b[j][3] == a[j][3] and b[j][3] == c[j][3]:
            continue
        d_prev, d_next = distance(b[j][3], a[j][3]), distance(b[j][3], c[j][3])
        if d_prev > level and d_next > level and distance(a[j][3], c[j][3]) < 0.25 * min(d_prev, d_next):
            jumps.append((j, d_prev, d_next))
    if jumps:
        found += 1
        print("chain %d: %d of %d float unpacks jump for this frame; first at unpack %d (file offset 0x%x, after %d program "
              "starts), last at unpack %d (after %d starts); largest jump %.1f" % (
                  first + k, len(jumps), len(b), jumps[0][0], b[jumps[0][0]][1], b[jumps[0][0]][2],
                  jumps[-1][0], b[jumps[-1][0]][2], max(j[1] for j in jumps)))
print("%d chains read, %d with one-frame jumps" % (sum(1 for c in chains if c), found))
