"""Time from a scripted pad press to the picture changing, from a bench run with TC3_BENCH_PRESS and -Burst.
The burst patch must sit on something that changes with the press and is otherwise still (the selected panel's
magenta border on the main menu). For each capture the patch's mean red minus green is taken; a press is answered
by the first capture after it where that value has moved by more than a third of its whole range.
   python -I tools/press_latency.py <err.log> <burst folder>
A capture's time is when its PrintWindow call returned; the picture in it is up to one capture interval older."""
import os, re, struct, sys
log, d = sys.argv[1], sys.argv[2]
presses = [(int(m[1]), m[2], int(m[3])) for m in re.finditer(r'\[bench-pad\] press (\d+) (\w+) at (\d+) ms', open(log, errors='replace').read())]
start = int(open(os.path.join(d, 'start_unix_ms.txt')).read().strip())
caps = []
for n in sorted(x for x in os.listdir(d) if x.endswith('.bmp')):
    b = open(os.path.join(d, n), 'rb').read()
    off, = struct.unpack_from('<I', b, 10); w, h = struct.unpack_from('<ii', b, 18); h = abs(h)
    row = (w * 3 + 3) & ~3; r = g = 0
    for y in range(h):
        line = b[off + y * row: off + y * row + w * 3]
        g += sum(line[1::3]); r += sum(line[2::3])
    caps.append((start + int(n.split('_')[1].split('.')[0]), (r - g) / (w * h)))
vals = [v for _, v in caps]; lo, hi = min(vals), max(vals)
print(f'{len(caps)} captures, {(caps[-1][0] - caps[0][0]) / (len(caps) - 1):.1f} ms apart; red-green from {lo:.1f} to {hi:.1f}; {len(presses)} presses')
out = []
for n, name, at in presses:
    before = [v for t, v in caps if t <= at]
    if not before: continue
    base = before[-1]
    hit = next((t for t, v in caps if t > at and abs(v - base) > (hi - lo) / 3), None)
    if hit is None: print(f'press {n} {name}: no change seen'); continue
    out.append(hit - at); print(f'press {n} {name}: picture changed {hit - at} ms after the press')
if out:
    out.sort(); print(f'median {out[len(out) // 2]} ms, fastest {out[0]} ms, slowest {out[-1]} ms ({len(out)} presses)')
