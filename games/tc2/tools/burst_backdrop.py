#!/usr/bin/env python3
"""Score a burst of window captures (run_pcsx2_gs.ps1 -Burst, 24-bit BMPs) from Time Crisis II's main menu: how many
frames show the menu's backdrop (grey panels), how many only the items on black, how many are black.

    python -I tools/burst_backdrop.py logs/pcsx2_shots/<name>-burst

A capture is classed by the mean brightness of two patches: the left margin (grey panel when the backdrop is drawn)
and the "main menu" title area. A steady menu gives one class for every capture.
"""
import glob
import os
import struct
import sys


def mean(path, x0, y0, x1, y1):
    d = open(path, "rb").read()
    off, = struct.unpack_from("<I", d, 10)
    w, h = struct.unpack_from("<ii", d, 18)
    row = (w * 3 + 3) & ~3
    flip = h > 0
    h = abs(h)
    total = n = 0
    for y in range(max(0, y0), min(h, y1), 2):
        yy = (h - 1 - y) if flip else y
        base = off + yy * row
        for x in range(max(0, x0), min(w, x1), 2):
            total += d[base + x * 3] + d[base + x * 3 + 1] + d[base + x * 3 + 2]
            n += 3
    return total / max(n, 1)


def main(folder):
    files = sorted(glob.glob(os.path.join(folder, "*.bmp")))
    classes, line = {}, []
    for f in files:
        d = open(f, "rb").read(26)
        w, h = struct.unpack_from("<ii", d, 18)
        h = abs(h)
        margin = mean(f, int(w * 0.30), int(h * 0.45), int(w * 0.36), int(h * 0.75))   # grey panel left of the items
        whole = mean(f, int(w * 0.10), int(h * 0.15), int(w * 0.90), int(h * 0.95))
        c = "B" if margin > 40 else ("m" if whole > 4 else ".")
        classes[c] = classes.get(c, 0) + 1
        line.append(c)
    print("%d captures: backdrop %d, items only %d, black %d" % (len(files), classes.get("B", 0), classes.get("m", 0), classes.get(".", 0)))
    print("".join(line))


if __name__ == "__main__":
    main(sys.argv[1])
