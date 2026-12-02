#!/usr/bin/env python3
"""Turn a captured SPU2 core-input stream (16-bit PCM, left/right alternating in 512-byte blocks, 48 kHz) into a
normal stereo WAV.

    python -I tools/spu_stream_wav.py logs/spu_stream.raw logs/spu_stream.wav
"""
import struct
import sys
import wave

BLOCK = 512  # bytes per channel block (256 samples)


def main(src, dst):
    d = open(src, "rb").read()
    pairs = len(d) // (2 * BLOCK)
    out = bytearray()
    for k in range(pairs):
        left = d[(2 * k) * BLOCK:(2 * k + 1) * BLOCK]
        right = d[(2 * k + 1) * BLOCK:(2 * k + 2) * BLOCK]
        for i in range(0, BLOCK, 2):
            out += left[i:i + 2] + right[i:i + 2]
    with wave.open(dst, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(48000)
        w.writeframes(bytes(out))
    print("wrote %s: %.1f s" % (dst, len(out) / 4 / 48000.0))


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
