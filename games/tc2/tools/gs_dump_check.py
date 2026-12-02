#!/usr/bin/env python3
"""Is a .gs dump a well-formed GIF stream? Parses it the way the GS does: one continuous stream, a tag's data
carried over from one transfer into the next (the other dump tools restart at every transfer, which turns an
IMAGE tag whose data arrives in the next transfer into garbage). Per VSync: tags, vertices, image qwords, and
the signs of a broken stream: A+D writes to registers that do not exist, and what the first of them followed.

    python -I tools/gs_dump_check.py <dump.gs> <first vsync> <last vsync> [-v]
"""
import struct
import sys

path, first, last = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
verbose = "-v" in sys.argv
VALID = set(range(0x00, 0x0B)) | {0x0C, 0x0D, 0x0E, 0x0F} | set(range(0x14, 0x1D)) | {0x22} | set(range(0x34, 0x38)) | \
    {0x3B, 0x3D, 0x3F} | set(range(0x40, 0x4B)) | set(range(0x4C, 0x55)) | {0x60, 0x61, 0x62}

state = {"left": 0, "flg": 0, "nreg": 1, "regs": [], "index": 0, "half": None}
stats = {}
last_good = "start"


def feed(data, vs):
    global last_good
    s = stats.setdefault(vs, {"tags": 0, "verts": 0, "image": 0, "bad": 0, "first_bad": None, "paths": set(), "log": []})
    at, n = 0, len(data)
    while at + 16 <= n:
        if state["left"] == 0:
            lo, hi = struct.unpack_from("<QQ", data, at)
            at += 16
            nloop, flg, nreg = lo & 0x7FFF, (lo >> 58) & 3, ((lo >> 60) & 15) or 16
            state.update(flg=flg, nreg=nreg, regs=[(hi >> (4 * i)) & 15 for i in range(nreg)], index=0)
            state["left"] = nloop * nreg if flg == 0 else ((nloop * nreg + 1) // 2 if flg == 1 else nloop)
            s["tags"] += 1
            if verbose and len(s["log"]) < 400:
                s["log"].append("tag flg=%d nloop=%d nreg=%d eop=%d pre=%d prim=%x" % (flg, nloop, nreg, (lo >> 15) & 1, (lo >> 46) & 1, (lo >> 47) & 0x7FF))
            continue
        if state["flg"] == 2:
            take = min(state["left"], (n - at) // 16)
            s["image"] += take
            state["left"] -= take
            at += take * 16
            continue
        d0, d1 = struct.unpack_from("<QQ", data, at)
        at += 16
        state["left"] -= 1
        if state["flg"] == 0:
            reg = state["regs"][state["index"] % state["nreg"]]
            state["index"] += 1
            if reg in (4, 5, 0xC, 0xD):
                s["verts"] += 1
            elif reg == 0xE:
                addr = d1 & 0xFF
                if addr not in VALID or (d1 >> 8):
                    s["bad"] += 1
                    if s["first_bad"] is None:
                        s["first_bad"] = "A+D to 0x%x (upper %x) after %s" % (addr, d1 >> 8, last_good)
                else:
                    last_good = "A+D 0x%02x=%x" % (addr, d0)
                    if verbose and addr in (0x50, 0x52, 0x06, 0x07, 0x4C, 0x4D, 0x00) and len(s["log"]) < 400:
                        s["log"].append("   A+D 0x%02x = %x" % (addr, d0))
        else:
            state["index"] += 2


with open(path, "rb", buffering=8 << 20) as f:
    crc, hsize = struct.unpack("<II", f.read(8))
    head = f.read(hsize)
    f.seek(struct.unpack_from("<I", head, 4)[0] + 8192, 1)
    vs = 0
    sizes = {}
    while vs <= last:
        t = f.read(1)
        if not t:
            break
        t = t[0]
        if t == 0:
            p, length = struct.unpack("<BI", f.read(5))
            data = f.read(length)
            feed(data, vs)
            stats[vs]["paths"].add(p)
            sizes.setdefault(vs, []).append(length // 16)
        elif t == 1:
            f.read(1)
            vs += 1
        elif t == 2:
            f.read(4)
        elif t == 3:
            f.read(8192)

total_bad = sum(s["bad"] for s in stats.values())
print("whole dump up to vsync %d: %d writes to registers that do not exist" % (last, total_bad))
for v in range(first, last + 1):
    s = stats.get(v)
    if not s:
        continue
    print("vsync %d: tags %d, vertices %d, image qw %d, paths %s, bad %d%s" % (
        v, s["tags"], s["verts"], s["image"], sorted(s["paths"]), s["bad"], ("  first: " + s["first_bad"]) if s["first_bad"] else ""))
    if verbose:
        print("   transfer sizes (qw):", sizes.get(v, [])[:40])
        for line in s["log"][:120]:
            print("   " + line)
