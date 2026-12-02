"""Summarise one or more TC3_VIF1_TRACE files: the game's VSync intervals (its frame clock), the intervals at
which VSyncs reach the renderer ("present" lines, what the screen gets) and the worker's chains, overall and in
30-second buckets.   python -I tools/vif1_trace_present.py <trace.txt> [more traces]"""
import re, sys, statistics

for path in sys.argv[1:]:
    vsync, present, chains = [], [], []
    for line in open(path, errors='replace'):
        m = re.match(r'(vsync|present|chain) (\d+) us', line)
        if not m:
            continue
        {'vsync': vsync, 'present': present, 'chain': chains}[m[1]].append(int(m[2]))
    print(f'== {path}')
    for name, values in (('game VSync', vsync), ('present', present)):
        if values:
            print(f'  {name}: {len(values)} intervals, median {statistics.median(values) / 1000:.2f} ms, over 20 ms: '
                  f'{sum(1 for v in values if v > 20000)}, over 30 ms: {sum(1 for v in values if v > 30000)}, longest {max(values) / 1000:.1f} ms')
    if chains:
        ordered = sorted(chains)
        print(f'  chains: mean {statistics.mean(chains) / 1000:.2f}, p99 {ordered[len(ordered) * 99 // 100] / 1000:.2f}, max {ordered[-1] / 1000:.2f} ms; '
              f'over 16.7 ms: {sum(1 for c in chains if c > 16700)}')
    if vsync:
        print('  30 s buckets, long game VSyncs / long presents:', end='')
        ratio = len(present) / len(vsync) if present else 0
        for start in range(0, len(vsync), 1800):
            a = sum(1 for v in vsync[start:start + 1800] if v > 20000)
            ps, pe = int(start * ratio), int((start + 1800) * ratio)
            b = sum(1 for v in present[ps:pe] if v > 20000)
            print(f' {a}/{b}', end='')
        print()
