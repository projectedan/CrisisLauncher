import re, sys
rows = []
for line in open(sys.argv[1], errors='replace'):
    m = re.search(r'\[run:tc3\] vsync=(\d+) hostSeconds=([\d.]+).*?idleMs=(\d+).*?pictures=(\d+) state=0x([0-9a-f]+) gifStarts=(\d+) vif1Starts=(\d+)', line)
    if m:
        rows.append((int(m[1]), float(m[2]), int(m[3]), int(m[4]), m[5], int(m[6]), int(m[7])))
print('rows', len(rows))
print(' host s  state  vsync/s  vif/s  vif/vsync  gif/s  idle%  pics')
step = int(sys.argv[2]) if len(sys.argv) > 2 else 10
for a, b in zip(rows[::step], rows[step::step]):
    dt = b[1] - a[1]
    dv = b[0] - a[0]
    dvif = b[6] - a[6]
    print(f'{b[1]:7.1f}  {b[4]:>5}  {dv/dt:7.2f}  {dvif/dt:5.1f}  {dvif/dv if dv else 0:9.3f}  {(b[5]-a[5])/dt:5.1f}  {100*(b[2]-a[2])/1000/dt:5.1f}  {b[3]}')
lo = next(r for r in rows if r[6] >= 1200)
hi = next((r for r in rows if r[6] >= 1500), rows[-1])
dt = hi[1] - lo[1]
print(f'bench window ~{lo[6]}..{hi[6]}: {dt:.2f}s, guest vsync/s {(hi[0]-lo[0])/dt:.2f}, vif/s {(hi[6]-lo[6])/dt:.2f}, vif per vsync {(hi[6]-lo[6])/(hi[0]-lo[0]):.3f}')
