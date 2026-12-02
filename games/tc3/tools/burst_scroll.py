"""Motion between the captures of run_pcsx2_gs.ps1 -Burst (BMP patches named <index>_<ms>.bmp): for each capture,
the whole-pixel shift against the one before that matches best, and how the vertical steps are distributed.
   python -I tools/burst_scroll.py <burst folder> [columns rows [lag]]"""
import os, struct, sys, collections
d = sys.argv[1]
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
imgs = [load(os.path.join(d, n)) for n in names]
times = [int(n.split('_')[1].split('.')[0]) for n in names]
w, h = imgs[0][0], imgs[0][1]
uw = int(sys.argv[2]) if len(sys.argv) > 2 else w      # use only the left <uw> columns and top <uh> rows
uh = int(sys.argv[3]) if len(sys.argv) > 3 else h
lag = int(sys.argv[4]) if len(sys.argv) > 4 else 1    # compare with the capture <lag> before (grain hides one-frame moves)
RX, RY = 16, 12
def best(a, b):
    out = None
    for dy in range(-RY, RY + 1):
        for dx in range(-RX, RX + 1):
            s = 0
            for yy in range(RY, uh - RY, 2):
                ra = yy * w; rb = (yy + dy) * w + dx
                for xx in range(RX, uw - RX, 2):
                    v = a[ra + xx] - b[rb + xx]
                    s += v if v >= 0 else -v
            if out is None or s < out[0]: out = (s, dx, dy)
    return out[1], out[2]
steps = collections.Counter(); total = [0, 0]
for i in range(lag, len(imgs)):
    dx, dy = best(imgs[i - lag][2], imgs[i][2])
    total[0] += dx; total[1] += dy
    if dy: steps[dy] += 1
    print(f'{times[i]:6d} ms  dx {dx:3d}  dy {dy:3d}')
span = (times[-1] - times[0]) / 1000
print(f'{len(imgs)} captures over {span:.2f} s; total dx {total[0]} dy {total[1]} px ({total[0] / span:.1f}, {total[1] / span:.1f} px/s)')
print('vertical step sizes (px: times):', dict(sorted(steps.items())))
