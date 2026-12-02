#!/usr/bin/env python3
"""Mean level (DC offset) per channel of a capture (48 kHz stereo 16-bit), per window, with the highest and lowest
sample: a channel riding on an offset reaches full scale on one side long before the other.

    python -I tools/audio_dc.py logs/audio_out.raw [seconds per row, default 3]
"""
import array
import sys

a = array.array("h")
data = open(sys.argv[1], "rb").read()
a.frombytes(data[:len(data) & ~3])
step = int(48000 * (float(sys.argv[2]) if len(sys.argv) > 2 else 3.0))
n = len(a) // 2
print("  time    L mean   L min   L max |   R mean   R min   R max")
for s in range(0, n, step):
    e = min(n, s + step)
    L, R = a[2 * s:2 * e:2], a[2 * s + 1:2 * e:2]
    if not L:
        continue
    print("%6.1f  %7.0f %7d %7d |  %7.0f %7d %7d" % (s / 48000.0, sum(L) / len(L), min(L), max(L), sum(R) / len(R), min(R), max(R)))
