#!/usr/bin/env python3
r"""Game work on shot frames in runs of tools\shot_route.ps1.

    python -I tools/shot_cost.py <name> [<name> ...]      (logs\<name>\frames.txt)

A shot frame is found by its shape: the game thread's own work at least 1 ms above the median of the 40 frames
around it. Prints, per run, the median work of normal frames, of shot frames and of the frame after a shot (66 s to
the end of the route), so two builds or switches can be put side by side.
"""
import os
import statistics
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import session_report

root = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
for name in sys.argv[1:]:
    frames = session_report.read_frames(os.path.join(root, 'logs', name, 'frames.txt'))[0]
    frames = [f for f in frames if f['t'] >= 66]
    work = [f['ms'] - f['idle'] - f['wait'] for f in frames]
    base = [statistics.median(work[max(0, i - 20):i + 20]) for i in range(len(work))]
    shot = [i for i in range(len(work)) if work[i] - base[i] >= 1.0 and not (i and work[i - 1] - base[i - 1] >= 1.0)]
    after = [i + 1 for i in shot if i + 1 < len(work)]
    marked = set(shot) | set(after)
    rest = [work[i] for i in range(len(work)) if i not in marked]
    if not shot:
        print('%-10s no shot frames found (%d frames, median %.2f ms)' % (name, len(work), statistics.median(work)))
        continue
    s, a, r = statistics.median(work[i] for i in shot), statistics.median(work[i] for i in after), statistics.median(rest)
    print('%-10s %4d shots: normal frame %.2f ms, shot frame %.2f (+%.2f), frame after %.2f (+%.2f); worst frame %.2f ms'
          % (name, len(shot), r, s, s - r, a, a - r, max(work)))
