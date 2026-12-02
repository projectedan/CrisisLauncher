#!/usr/bin/env python3
"""Find single-frame flicker in a recording of the game: frames that differ a lot from both neighbours while the
neighbours are alike (something vanished for one frame and came back).

    python -I tools/clip_flicker.py <ffmpeg.exe> <clip> <start s> <seconds> [crop=w:h:x:y]

Decodes the stretch at 160x120 grey through ffmpeg (no other dependency) and prints, per frame, the mean absolute
difference to the frame before (d1) and between its two neighbours (d2); a frame is flagged when d1 and the next
frame's d1 are both well above d2.
"""
import subprocess
import sys

ffmpeg, clip, start, seconds = sys.argv[1], sys.argv[2], float(sys.argv[3]), float(sys.argv[4])
crop = (sys.argv[5] + ",") if len(sys.argv) > 5 and sys.argv[5].startswith("crop") else ""
LEVEL = float(sys.argv[-1].split("=")[1]) if sys.argv[-1].startswith("level=") else 4.0   # dark pictures: level=0.3
W, H = 160, 120
raw = subprocess.run([ffmpeg, "-v", "error", "-ss", str(start), "-t", str(seconds), "-i", clip,
                      "-vf", crop + "scale=%d:%d,format=gray" % (W, H), "-f", "rawvideo", "-"],
                     capture_output=True).stdout
frames = [raw[i:i + W * H] for i in range(0, len(raw) - W * H + 1, W * H)]


def diff(a, b):
    return sum(abs(x - y) for x, y in zip(a[::3], b[::3])) / (len(a) / 3)


flagged = []
for i in range(1, len(frames) - 1):
    d_prev, d_next, d_around = diff(frames[i], frames[i - 1]), diff(frames[i], frames[i + 1]), diff(frames[i - 1], frames[i + 1])
    if d_prev > LEVEL and d_next > LEVEL and d_around < 0.5 * min(d_prev, d_next):
        flagged.append((i, d_prev, d_next, d_around))
print("%d frames; %d single-frame changes" % (len(frames), len(flagged)))
for i, a, b, c in flagged:
    print("  frame %4d  t=%.3f  to-prev %.1f  to-next %.1f  neighbours %.1f" % (i, start + i / 60.0, a, b, c))
if flagged:
    gaps = [b[0] - a[0] for a, b in zip(flagged, flagged[1:])]
    print("gaps between them (frames):", " ".join(map(str, gaps)))
