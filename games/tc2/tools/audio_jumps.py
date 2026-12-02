#!/usr/bin/env python3
"""Where do the big sample-to-sample jumps in a capture (logs/audio_out.raw, 48 kHz stereo 16-bit) fall?
Prints, per channel, the count of jumps over a threshold, their spacing, and the samples around the first few.

    python -I tools/audio_jumps.py logs/audio_out.raw [threshold, default 16000]
"""
import array
import collections
import sys

a = array.array("h")
data = open(sys.argv[1], "rb").read()
a.frombytes(data[:len(data) & ~3])
thr = int(sys.argv[2]) if len(sys.argv) > 2 else 16000
for ch, name in ((0, "left"), (1, "right")):
    x = a[ch::2]
    at = [i for i in range(1, len(x)) if abs(x[i] - x[i - 1]) > thr]
    gaps = collections.Counter(b - a_ for a_, b in zip(at, at[1:]))
    print("%s: %d jumps over %d" % (name, len(at), thr))
    print("  most common spacings (samples: count):", ", ".join("%d: %d" % g for g in gaps.most_common(8)))
    for mod in (256, 512, 1024):
        c = collections.Counter(i % mod for i in at)
        top = c.most_common(3)
        print("  position within %4d: top %s (even spread would be %.1f each)" % (mod, top, len(at) / mod))
    for i in at[:4]:
        print("  at %.4f s: %s" % (i / 48000.0, " ".join(str(v) for v in x[max(0, i - 4):i + 5])))
