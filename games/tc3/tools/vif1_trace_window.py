"""One line per TC3_VIF1_TRACE file for a time window: worker chain time and late frames.
   python -I tools/vif1_trace_window.py <first second> <last second> <trace.txt> [more traces]"""
import re, sys

first, last = float(sys.argv[1]), float(sys.argv[2])
print(f'{"trace":28} frames  chain mean   p99    max   over 17.5  over 20  worst frame (ms)')
for path in sys.argv[3:]:
    t, chain, rows = 0.0, 0, []
    for line in open(path, errors='replace'):
        m = re.match(r'chain (\d+) us', line)
        if m:
            chain += int(m[1]); continue
        m = re.match(r'vsync (\d+) us', line)
        if m:
            t += int(m[1]) / 1e6
            if first <= t < last: rows.append((int(m[1]), chain))
            chain = 0
    if not rows:
        print(f'{path[-28:]:28} no frames in the window'); continue
    chains = sorted(c for _, c in rows)
    print(f'{path[-28:]:28} {len(rows):6d} {sum(chains) / len(chains) / 1000:10.2f} {chains[len(chains) * 99 // 100] / 1000:6.2f} {chains[-1] / 1000:6.2f}'
          f' {sum(1 for i, _ in rows if i > 17500):10d} {sum(1 for i, _ in rows if i > 20000):8d} {max(i for i, _ in rows) / 1000:8.1f}')
