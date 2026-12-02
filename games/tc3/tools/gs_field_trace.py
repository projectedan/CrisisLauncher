"""Frame pacing from a TC3_GS_FIELD_TRACE file: how evenly fields reach the screen, and what adds the spread.
   python -I tools/gs_field_trace.py <first second> <last second> <fields.txt> [more]"""
import re, sys

def pct(v, p): return v[min(len(v) - 1, len(v) * p // 100)] / 1000

first, last = float(sys.argv[1]), float(sys.argv[2])
for path in sys.argv[3:]:
    rows = []
    for line in open(path, errors='replace'):
        m = re.match(r'([\d.]+) gap (\d+) game (\d+) lag (\d+) call (\d+)', line)
        if m and first <= float(m[1]) < last and int(m[3]):
            rows.append(tuple(int(m[i]) for i in range(2, 6)))
    if not rows:
        print(path, 'no fields in the window'); continue
    print(f'{path}: {len(rows)} fields, {first:g}-{last:g} s')
    print('            min    p1    p50    p99    max   (ms)')
    for name, col in (('shown gap', 0), ('game tick', 1), ('lag', 2), ('call', 3)):
        v = sorted(r[col] for r in rows)
        print(f'  {name:9} {v[0] / 1000:5.2f} {pct(v, 1):5.2f} {pct(v, 50):6.2f} {pct(v, 99):6.2f} {v[-1] / 1000:6.2f}')
    gaps = [r[0] for r in rows]
    n = len(gaps)
    for limit in (250, 500, 1000, 1800):
        print(f'  shown gap more than {limit / 1000:.2f} ms from 16.68: {sum(1 for g in gaps if abs(g - 16683) > limit) * 100 / n:5.1f}%')
    ticks = [r[1] for r in rows]
    print(f'  game tick more than 0.25 ms from 16.68: {sum(1 for g in ticks if abs(g - 16683) > 250) * 100 / n:5.1f}%')
