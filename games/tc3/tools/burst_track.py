"""Position of the picture in each capture of run_pcsx2_gs.ps1 -Burst against the first capture (whole pixels),
to tell a scroll that moves every frame from one that moves in steps.
   python -I tools/burst_track.py <burst folder> <columns> <rows> <px/s across> <px/s down>
The two speeds are the expected motion; the search stays within a few pixels of it."""
import os, struct, sys
d = sys.argv[1]; uw, uh = int(sys.argv[2]), int(sys.argv[3]); vx, vy = float(sys.argv[4]), float(sys.argv[5])
def load(p):
    b = open(p, 'rb').read()
    off, = struct.unpack_from('<I', b, 10); w, h = struct.unpack_from('<ii', b, 18)
    row = (w * 3 + 3) & ~3; flip = h > 0; h = abs(h)
    g = bytearray(w * h)
    for y in range(h):
        src = off + (h - 1 - y if flip else y) * row
        line = b[src:src + w * 3]
        g[y * w:(y + 1) * w] = bytes((line[i] + line[i + 1] * 2 + line[i + 2]) >> 2 for i in range(0, w * 3, 3))
    return w, h, bytes(g)
names = sorted(n for n in os.listdir(d) if n.endswith('.bmp'))
times = [int(n.split('_')[1].split('.')[0]) for n in names]
w, h, first = load(os.path.join(d, names[0]))
out = []
for n, t in zip(names[1:], times[1:]):
    _, _, img = load(os.path.join(d, n))
    px, py = vx * (t - times[0]) / 1000, vy * (t - times[0]) / 1000
    best = None
    for dy in range(int(py) - 5, int(py) + 6):
        for dx in range(int(px) - 5, int(px) + 6):
            s = 0; c = 0
            for yy in range(max(0, -dy), min(uh, h - dy), 2):
                ra = yy * w; rb = (yy + dy) * w + dx
                for xx in range(max(0, -dx), min(uw, w - dx), 2):
                    v = first[ra + xx] - img[rb + xx]; s += v if v >= 0 else -v; c += 1
            if c and (best is None or s / c < best[0]): best = (s / c, dx, dy)
    out.append((t - times[0], best[1], best[2]))
print('ms:x,y ', ' '.join(f'{t}:{x},{y}' for t, x, y in out))
ys = [y for _, _, y in out]; xs = [x for _, x, _ in out]
def steps(v):
    c = {}
    for a, b in zip(v, v[1:]):
        c[b - a] = c.get(b - a, 0) + 1
    return dict(sorted(c.items()))
print('frame-to-frame change across:', steps(xs)); print('frame-to-frame change down:  ', steps(ys))
