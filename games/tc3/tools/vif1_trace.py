"""Summarise a TC3_VIF1_TRACE file: long frames, what preceded them, and how chain time relates to chain size.
   python -I tools/vif1_trace.py <trace.txt> [skip first N vsyncs]"""
import re, sys, statistics
skip = int(sys.argv[2]) if len(sys.argv) > 2 else 0
frames = []          # (interval us, EE beside us, wait us, chain us, chain bytes)
chain = (0, 0)
for line in open(sys.argv[1], errors='replace'):
    m = re.match(r'chain (\d+) us (\d+) bytes', line)
    if m:
        chain = (int(m[1]), int(m[2])); continue
    m = re.match(r'vsync (\d+) us \(EE beside (\d+), wait (\d+)\)(?: ipu (\d+) us)?', line)
    if m:
        frames.append((int(m[1]), int(m[2]), int(m[3]), chain[0], chain[1], int(m[4] or 0))); chain = (0, 0)
frames = frames[skip:]
n = len(frames)
if not n:
    sys.exit('no frames')
iv = [f[0] for f in frames]
print(f'{n} frames; interval median {statistics.median(iv)/1000:.2f} ms, mean {statistics.mean(iv)/1000:.2f} ms '
      f'({1e6/statistics.mean(iv):.1f} /s); over 20 ms: {sum(1 for x in iv if x > 20000)}')
ch = [f[3] for f in frames if f[3]]
print(f'chain median {statistics.median(ch)/1000:.2f} ms, 95th {sorted(ch)[int(len(ch)*0.95)]/1000:.2f} ms, max {max(ch)/1000:.2f} ms')
long_idx = [i for i, f in enumerate(frames) if f[0] > 20000]
gaps = [b - a for a, b in zip(long_idx, long_idx[1:])]
print('gaps between long frames (in frames):', gaps[:40])
print('long frames: interval ms | EE beside | wait | chain ms | chain KB | IPU ms')
for i in long_idx[:14]:
    f = frames[i]
    print(f'  #{i:5d}  {f[0]/1000:6.1f} | {f[1]/1000:5.1f} | {f[2]/1000:5.1f} | {f[3]/1000:5.1f} | {f[4]/1024:6.0f} | {f[5]/1000:5.1f}')
ipu_long = [f[5] for f in frames if f[0] > 20000]; ipu_norm = [f[5] for f in frames if f[0] <= 20000]
if ipu_long and ipu_norm:
    print(f'IPU host time per frame: long frames median {statistics.median(ipu_long)/1000:.2f} ms, '
          f'normal frames median {statistics.median(ipu_norm)/1000:.2f} ms, all frames mean {statistics.mean(ipu_long + ipu_norm)/1000:.2f} ms')
norm = [f for f in frames if f[0] <= 20000 and f[3]]
if norm:
    print(f'normal frames: EE beside median {statistics.median([f[1] for f in norm])/1000:.2f} ms, '
          f'chain us per KB median {statistics.median([f[3]*1024/f[4] for f in norm if f[4]]):.1f}')
