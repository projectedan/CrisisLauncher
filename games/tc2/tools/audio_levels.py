#!/usr/bin/env python3
"""Levels of the port's captured audio output (TC3_AUDIO_CAPTURE=1 -> logs/audio_out.raw, 48 kHz stereo 16-bit),
per channel and per second: peak, RMS (dBFS), samples at full scale, and the biggest jump between neighbouring
samples (a wrapped overflow shows as jumps near 65535; plain clipping as runs at +-32767).

    python -I tools/audio_levels.py logs/audio_out.raw [seconds per row, default 2]
"""
import array
import math
import sys


def db(x):
    return 20 * math.log10(x / 32768.0) if x > 0 else -99.9


def main(path, step):
    a = array.array("h")
    data = open(path, "rb").read()
    a.frombytes(data[:len(data) & ~3])
    n = len(a) // 2
    print("%.1f s captured" % (n / 48000.0))
    print("  time     L peak  L rms   L full  L jump |  R peak  R rms   R full  R jump")
    block = int(48000 * step)
    tot = [[0, 0.0, 0, 0], [0, 0.0, 0, 0]]
    for s in range(0, n, block):
        e = min(n, s + block)
        row = []
        for ch in (0, 1):
            x = a[2 * s + ch:2 * e:2]
            if not x:
                continue
            peak = max(max(x), -min(x))
            rms = math.sqrt(sum(v * v for v in x) / len(x))
            full = sum(1 for v in x if v >= 32767 or v <= -32768)
            jump = max(abs(x[i] - x[i - 1]) for i in range(1, len(x))) if len(x) > 1 else 0
            row.append((peak, rms, full, jump))
            t = tot[ch]
            t[0] = max(t[0], peak); t[1] += rms * rms * len(x); t[2] += full; t[3] = max(t[3], jump)
        if len(row) == 2:
            print("%6.1f   %6.1f %6.1f %7d %7d | %6.1f %6.1f %7d %7d" % (
                s / 48000.0, db(row[0][0]), db(row[0][1]), row[0][2], row[0][3],
                db(row[1][0]), db(row[1][1]), row[1][2], row[1][3]))
    for ch, name in ((0, "left"), (1, "right")):
        t = tot[ch]
        print("%s: peak %.1f dBFS, rms %.1f dBFS, %d samples at full scale, largest jump %d" % (
            name, db(t[0]), db(math.sqrt(t[1] / max(n, 1))), t[2], t[3]))


if __name__ == "__main__":
    main(sys.argv[1], float(sys.argv[2]) if len(sys.argv) > 2 else 2.0)
