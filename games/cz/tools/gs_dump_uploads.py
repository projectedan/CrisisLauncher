#!/usr/bin/env python3
"""Every image upload (host -> GS memory) per VSync of a .gs dump, parsed as one continuous stream: destination
block, format and size, with the range of blocks it covers, plus the FRAME / ZBUF pages drawn to in that VSync.
To find what overwrites a texture.

    python -I tools/gs_dump_uploads.py <dump.gs> <first vsync> <last vsync>
"""
import struct
import sys

path, first, last = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
state = {"left": 0, "flg": 0, "nreg": 1, "regs": [], "index": 0}
bitblt = trxreg = trxpos = 0
per = {}
BPP = {0: 32, 1: 24, 2: 16, 0xA: 16, 0x13: 8, 0x14: 4, 0x1B: 8, 0x24: 4, 0x2C: 4, 0x30: 32, 0x31: 24, 0x32: 16, 0x3A: 16}


def note(vs, kind, text):
    per.setdefault(vs, {}).setdefault(kind, [])
    if text not in per[vs][kind]:
        per[vs][kind].append(text)


def feed(data, vs):
    global bitblt, trxreg, trxpos
    at, n = 0, len(data)
    while at + 16 <= n:
        if state["left"] == 0:
            lo, hi = struct.unpack_from("<QQ", data, at)
            at += 16
            nloop, flg, nreg = lo & 0x7FFF, (lo >> 58) & 3, ((lo >> 60) & 15) or 16
            state.update(flg=flg, nreg=nreg, regs=[(hi >> (4 * i)) & 15 for i in range(nreg)], index=0)
            state["left"] = nloop * nreg if flg == 0 else ((nloop * nreg + 1) // 2 if flg == 1 else nloop)
            if flg == 2 and nloop:
                dbp, dbw, dpsm = (bitblt >> 32) & 0x3FFF, (bitblt >> 48) & 0x3F, (bitblt >> 56) & 0x3F
                w, h = trxreg & 0xFFF, (trxreg >> 32) & 0xFFF
                dx, dy = (trxpos >> 32) & 0x7FF, (trxpos >> 48) & 0x7FF
                blocks = (max(dbw, 1) * 64 * (dy + h) * BPP.get(dpsm, 32) // 8 + 255) // 256
                note(vs, "up", "dbp %04x-%04x psm %02x %dx%d at %d,%d" % (dbp, dbp + blocks, dpsm, w, h, dx, dy))
            continue
        if state["flg"] == 2:
            take = min(state["left"], (n - at) // 16)
            state["left"] -= take
            at += take * 16
            continue
        d0, d1 = struct.unpack_from("<QQ", data, at)
        at += 16
        state["left"] -= 1
        if state["flg"] == 0:
            reg = state["regs"][state["index"] % state["nreg"]]
            state["index"] += 1
            if reg == 0xE:
                a = d1 & 0xFF
                if a == 0x50: bitblt = d0
                elif a == 0x51: trxpos = d0
                elif a == 0x52: trxreg = d0
                elif a in (0x4C, 0x4D): note(vs, "frame", "fbp %03x w %d" % (d0 & 0x1FF, ((d0 >> 16) & 0x3F) * 64))
                elif a in (0x4E, 0x4F): note(vs, "z", "zbp %03x%s" % (d0 & 0x1FF, " masked" if (d0 >> 32) & 1 else ""))
        else:
            state["index"] += 2


with open(path, "rb", buffering=8 << 20) as f:
    crc, hsize = struct.unpack("<II", f.read(8))
    head = f.read(hsize)
    f.seek(struct.unpack_from("<I", head, 4)[0] + 8192, 1)
    vs = 0
    while vs <= last:
        t = f.read(1)
        if not t:
            break
        t = t[0]
        if t == 0:
            p, length = struct.unpack("<BI", f.read(5))
            feed(f.read(length), vs)
        elif t == 1:
            f.read(1)
            vs += 1
        elif t == 2:
            f.read(4)
        elif t == 3:
            f.read(8192)
prev = None
for v in range(first, last + 1):
    d = per.get(v, {})
    text = "up: %s | frame: %s | z: %s" % ("; ".join(d.get("up", [])) or "-", ", ".join(d.get("frame", [])) or "-", ", ".join(d.get("z", [])) or "-")
    if text != prev:
        print("vsync %d: %s" % (v, text))
        prev = text
