"""Scene cuts of two recordings of the same movie, lined up: how far apart in time the same cut is in each.
A steady difference means the pictures run at the same pace; a step means one of them paused or skipped there.
   python -I tools/clip_cuts.py <reference clip> <second clip> [scene threshold, default 0.30] [first difference guess]"""
import os, re, subprocess, sys

FFMPEG = os.environ.get('TC3_FFMPEG', r'E:\Download\Porting\tools\downloads\ffmpeg\ffmpeg-9.0.2-essentials_build\bin\ffmpeg.exe')
threshold = sys.argv[3] if len(sys.argv) > 3 else '0.30'


def cuts(clip):
    # 30 pictures a second and a small picture, so interlace shimmer and 60 Hz capture do not count as cuts
    out = subprocess.run([FFMPEG, '-hide_banner', '-i', clip, '-an', '-vf',
                          f"fps=30,scale=160:90,select='gt(scene,{threshold})',showinfo", '-f', 'null', '-'],
                         capture_output=True, text=True, errors='replace').stderr
    times = [float(m) for m in re.findall(r'pts_time:([0-9.]+)', out)]
    merged = []
    for t in times:
        if not merged or t - merged[-1] > 0.25:
            merged.append(t)
    return merged


a, b = cuts(sys.argv[1]), cuts(sys.argv[2])
print(f'first clip, {len(a)} cuts:  ' + ' '.join(f'{t:.2f}' for t in a))
print(f'second clip, {len(b)} cuts: ' + ' '.join(f'{t:.2f}' for t in b))
if len(sys.argv) > 4:
    offset = float(sys.argv[4])
else:
    # the difference most pairs of early cuts agree on
    votes = {}
    for t in a[:10]:
        for u in b[:10]:
            key = round((t - u) * 5) / 5
            votes[key] = votes.get(key, 0) + 1
    offset = max(votes, key=lambda k: (votes[k], -abs(k)))
print(f'starting difference {offset:+.2f} s')
print(' first s   second s   difference   change')
previous = None
used = set()
for t in a:
    candidates = [(abs((t - u) - offset), k) for k, u in enumerate(b) if k not in used and abs((t - u) - offset) < 1.5]
    if not candidates:
        continue
    _, k = min(candidates)
    used.add(k)
    d = t - b[k]
    change = '' if previous is None or abs(d - previous) < 0.12 else f'{d - previous:+.2f}'
    print(f'{t:8.2f} {b[k]:10.2f} {d:+12.2f}   {change}')
    previous = offset = d
