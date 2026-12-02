"""Compare two TC3_VIF1_TRACE files frame for frame (same benchmark input, so the same guest frames):
worker time per chain and frame intervals, overall and in 10-second buckets.
   python -I tools/vif1_trace_compare.py <a.txt> <b.txt> [frames to use, default all both have]"""
import re, sys, statistics


def load(path):
    frames, chain = [], 0
    for line in open(path, errors='replace'):
        m = re.match(r'chain (\d+) us', line)
        if m:
            chain = int(m[1]); continue
        m = re.match(r'vsync (\d+) us', line)
        if m:
            frames.append((int(m[1]), chain)); chain = 0
    return frames


a, b = load(sys.argv[1]), load(sys.argv[2])
n = min(len(a), len(b))
if len(sys.argv) > 3:
    n = min(n, int(sys.argv[3]))
a, b = a[:n], b[:n]
print(f'{n} frames each')


def summary(name, frames):
    intervals = [f[0] for f in frames]
    chains = [f[1] for f in frames if f[1]]
    chains.sort()
    print(f'{name}: interval median {statistics.median(intervals) / 1000:.2f} ms, over 20 ms: {sum(1 for i in intervals if i > 20000)}; '
          f'chain mean {statistics.mean(chains) / 1000:.2f} median {statistics.median(chains) / 1000:.2f} '
          f'p90 {chains[len(chains) * 9 // 10] / 1000:.2f} p99 {chains[len(chains) * 99 // 100] / 1000:.2f} max {chains[-1] / 1000:.2f} ms')


summary('A', a)
summary('B', b)
print('seconds   A chain ms  B chain ms   change   A>20ms  B>20ms')
for start in range(0, n, 600):
    sa, sb = a[start:start + 600], b[start:start + 600]
    ca = statistics.mean([f[1] for f in sa]) / 1000
    cb = statistics.mean([f[1] for f in sb]) / 1000
    change = f'{(cb - ca) / ca * 100:+.0f}%' if ca > 0.5 else ''
    print(f'{start // 60:4d}-{(start + len(sa)) // 60:<4d} {ca:9.2f} {cb:11.2f} {change:>8} {sum(1 for f in sa if f[0] > 20000):8d} {sum(1 for f in sb if f[0] > 20000):7d}')
