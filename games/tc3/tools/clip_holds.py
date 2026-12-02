"""Picture holds in a 60-a-second recording of a 30-picture-a-second movie, in a way that works for interlaced
console output too: every frame is compared with the frame two before it (the same field). While the movie runs,
that always differs; a '.' is a 60th where it does not, i.e. the picture was held longer than two 60ths.
   python -I tools/clip_holds.py <clip> <start s> <seconds>"""
import os, statistics, subprocess, sys

FFMPEG = os.environ.get('TC3_FFMPEG', r'E:\Download\Porting\tools\downloads\ffmpeg\ffmpeg-9.0.2-essentials_build\bin\ffmpeg.exe')
clip, start, seconds = sys.argv[1], float(sys.argv[2]), float(sys.argv[3])
W, H = 64, 24      # few lines: interlace shimmer averages out
raw = subprocess.run([FFMPEG, '-v', 'error', '-ss', str(start), '-t', str(seconds), '-i', clip, '-an', '-vf',
                      f'fps=60,scale={W}:{H}:flags=area,format=gray', '-f', 'rawvideo', '-'], capture_output=True).stdout
size = W * H
count = len(raw) // size
diffs = []
for i in range(2, count):
    a, b = raw[i * size:(i + 1) * size], raw[(i - 2) * size:(i - 1) * size]
    diffs.append(sum(abs(x - y) for x, y in zip(a, b)) / size)
ordered = sorted(diffs)
floor, typical = ordered[len(ordered) // 20], ordered[len(ordered) // 2]
threshold = floor + 0.25 * (typical - floor)
marks = ['x' if d >= threshold else '.' for d in diffs]
print(f'{count} frames; difference floor {floor:.2f}, typical {typical:.2f}, threshold {threshold:.2f}')
for row in range(0, len(marks), 60):
    print(f'{start + (row + 2) / 60:7.2f}  {"".join(marks[row:row + 60])}')
holds, run = [], None
for i, m in enumerate(marks + ['x']):
    if m == '.' and run is None:
        run = i
    elif m == 'x' and run is not None:
        holds.append((run, i - run)); run = None
lengths = {}
for _, n in holds:
    lengths[n] = lengths.get(n, 0) + 1
print(f'holds: {len(holds)}; extra 60ths per hold: ' + ', '.join(f'{k}: {v}' for k, v in sorted(lengths.items())))
short = [h for h in holds if h[1] <= 12]
if len(short) > 2:
    gaps = [(b[0] - a[0]) for a, b in zip(short, short[1:])]
    print(f'60ths between holds (of 12 or fewer): median {statistics.median(gaps)}; ' + ' '.join(str(g) for g in gaps[:60]))
    print(f'extra 60ths in those holds: {sum(h[1] for h in short)} over {len(marks)} ({100 * sum(h[1] for h in short) / len(marks):.1f}%)')
