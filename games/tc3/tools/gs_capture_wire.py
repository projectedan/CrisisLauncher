#!/usr/bin/env python3
"""Draw one frame of a GS capture (logs/gs_capture*.bin, from src/game/tc3_gs_capture.cpp) as wireframe PNG.

    python -I tools/gs_capture_wire.py logs/gs_capture_demo.bin logs/wire.png [frame] [--zoom N]

Triangles, strips, fans and lines are drawn as outlines in their vertex colour, sprites as rectangles, onto a 640 x
448 canvas (the frame's FRAME buffer coordinates: vertex minus XYOFFSET). Analysis only.
"""
import struct
import sys
import zlib

W, H = 640, 448


def read_batches(path):
    d = open(path, "rb").read()
    ver, szb, szt, szc, szp, vram = struct.unpack_from("<6I", d, 8)
    pos = 8 + 24 + vram
    frames, cur = [], []
    while pos < len(d):
        t = d[pos]
        n = struct.unpack_from("<I", d, pos + 1)[0]
        p = pos + 5
        if t == 1:
            cur.append(d[p:p + n])
        elif t == 7:
            frames.append(cur)
            cur = []
        pos = p + n
    return frames


def vertices(b):
    out = []
    for i in range(b[120]):
        o = i * 40
        x, y = struct.unpack_from("<ff", b, o)
        r, g, bb, a = b[o + 16:o + 20]
        out.append((x, y, (r, g, bb)))
    return out


def main():
    src, dst = sys.argv[1], sys.argv[2]
    frame = int(sys.argv[3]) if len(sys.argv) > 3 and not sys.argv[3].startswith("--") else 0
    zoom = 1.0
    if "--zoom" in sys.argv:
        zoom = float(sys.argv[sys.argv.index("--zoom") + 1])
    img = bytearray(W * H * 3)

    def plot(x, y, c):
        if 0 <= x < W and 0 <= y < H:
            i = (y * W + x) * 3
            img[i:i + 3] = bytes(c)

    def line(x0, y0, x1, y1, c):
        n = int(max(abs(x1 - x0), abs(y1 - y0), 1))
        if n > 4000:
            return
        for k in range(n + 1):
            plot(int(x0 + (x1 - x0) * k / n), int(y0 + (y1 - y0) * k / n), c)

    batches = read_batches(src)[frame]
    for b in batches:
        ptype = b[128 + 112 + 0] if False else None  # prim type read below
        ofx, ofy = struct.unpack_from("<HH", b, 128 + 44)
        # GSDrawState: context (112 bytes) then GSPrimReg; type is its first byte.
        ptype = b[128 + 112]
        v = vertices(b)
        cx, cy = W / 2, H / 2

        def tr(p):
            x = (p[0] - ofx / 16.0)
            y = (p[1] - ofy / 16.0) * (2 if H == 448 else 1)
            return cx + (x - cx) * zoom, cy + (y - cy) * zoom

        pts = [tr(p) for p in v]
        col = v[-1][2] if v else (255, 255, 255)
        col = tuple(max(c, 40) for c in col)
        if ptype == 6 and len(pts) == 2:
            (x0, y0), (x1, y1) = pts
            for a, bq, c2, d2 in ((x0, y0, x1, y0), (x1, y0, x1, y1), (x1, y1, x0, y1), (x0, y1, x0, y0)):
                line(a, bq, c2, d2, (60, 60, 160))
        elif len(pts) == 3:
            for i in range(3):
                line(*pts[i], *pts[(i + 1) % 3], col)
        elif len(pts) == 2:
            line(*pts[0], *pts[1], col)

    raw = b"".join(b"\0" + bytes(img[y * W * 3:(y + 1) * W * 3]) for y in range(H))

    def chunk(t, data):
        c = struct.pack(">I", len(data)) + t + data
        return c + struct.pack(">I", zlib.crc32(t + data) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0)) + \
        chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")
    open(dst, "wb").write(png)
    print("wrote %s: %d primitives" % (dst, len(batches)))


if __name__ == "__main__":
    main()
