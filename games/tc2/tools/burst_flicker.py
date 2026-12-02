#!/usr/bin/env python3
"""Find one-frame picture jumps in a -Burst capture (tools\\run_pcsx2_gs.ps1 -Burst 'second,count,x,y,w,h', which
writes logs\\pcsx2_shots\\<name>-burst\\NNN_MMMMM.bmp, about 60 a second).

A capture is flagged when it differs from the captures before and after it by more than <level> (mean absolute
difference of every 7th byte) while those two differ by less than half as much: something changed for one frame
and came back. Captures repeat or skip frames, so the count is a lower bound; compare runs of the same length.

    python -I tools/burst_flicker.py logs/pcsx2_shots/<name>-burst [level, default 3.0]
"""
import glob
import os
import sys

level = float(sys.argv[2]) if len(sys.argv) > 2 else 3.0
files = sorted(glob.glob(os.path.join(sys.argv[1], "*.bmp")))
frames, kept = [], []
for f in files:   # captures of the same game frame (the capture is faster than the game, more so at 30 a second) count once
    data = open(f, "rb").read()[54::7]
    if not frames or data != frames[-1]:
        frames.append(data)
        kept.append(f)
captures, files = len(files), kept


def diff(a, b):
    return sum(abs(x - y) for x, y in zip(a, b)) / len(a)


flagged, typical = [], []
for i in range(1, len(frames) - 1):
    d_prev, d_next, d_around = diff(frames[i], frames[i - 1]), diff(frames[i], frames[i + 1]), diff(frames[i - 1], frames[i + 1])
    typical.append(d_prev)
    if d_prev > level and d_next > level and d_around < 0.5 * min(d_prev, d_next):
        flagged.append((i, d_prev, d_next, d_around))
# An old picture shown again: capture k+1 is exactly capture k-1 with a different one between (A, B, A). In a moving
# scene that only happens when a stale frame buffer page is displayed.
aba = [i for i in range(1, len(frames) - 1) if frames[i + 1] == frames[i - 1] and frames[i] != frames[i - 1]]
print("A-B-A repeats (an old picture shown again): %d%s" % (len(aba), "  at " + " ".join(os.path.basename(files[i])[:3] for i in aba[:30]) if aba else ""))
typical.sort()
span = int(os.path.basename(files[-1])[4:9]) / 1000.0
print("%d captures, %d different, over %.1f s; frame-to-frame difference median %.2f, 95%% %.2f; %d one-frame jumps (%.1f a minute)" % (
    captures, len(files), span, typical[len(typical) // 2], typical[int(len(typical) * 0.95)], len(flagged), len(flagged) / span * 60))
for i, a, b, c in flagged[:25]:
    print("  %s  to-prev %.1f  to-next %.1f  neighbours %.1f" % (os.path.basename(files[i]), a, b, c))
