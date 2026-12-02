"""List the long frames of a TC3_VIF1_TRACE file with every per-frame probe on the line (worker chain, IPU,
MPEG demux and picture time), and the same probes' typical values in normal frames.
   python -I tools/vif1_trace_long.py <trace.txt> [first frame] [last frame]"""
import re, sys, statistics

first = int(sys.argv[2]) if len(sys.argv) > 2 else 0
final = int(sys.argv[3]) if len(sys.argv) > 3 else 1 << 60
frames, chain = [], 0
for line in open(sys.argv[1], errors='replace'):
    m = re.match(r'chain (\d+) us', line)
    if m:
        chain = int(m[1]); continue
    m = re.match(r'vsync (\d+) us \(EE beside (\d+), wait (\d+)\) ipu (\d+) us(?: demux (\d+) us (\d+) bytes picture (\d+) us)?', line)
    if m:
        frames.append(dict(interval=int(m[1]), chain=chain, ipu=int(m[4]), demux=int(m[5] or 0), bytes=int(m[6] or 0), picture=int(m[7] or 0)))
        chain = 0
frames = [dict(f, index=i) for i, f in enumerate(frames) if first <= i <= final]
long = [f for f in frames if f['interval'] > 20000]
normal = [f for f in frames if f['interval'] <= 20000]
print(f'{len(frames)} frames, {len(long)} over 20 ms')
print(' frame   interval  chain    ipu  demux  demux KB  picture   (ms)')
for f in long:
    print(f"{f['index']:6d} {f['interval'] / 1000:9.1f} {f['chain'] / 1000:6.1f} {f['ipu'] / 1000:6.1f} {f['demux'] / 1000:6.1f} {f['bytes'] / 1024:9.0f} {f['picture'] / 1000:8.1f}")
feeds = [f for f in frames if f['bytes']]
print(f'frames with demux input: {len(feeds)}; of the long frames: {sum(1 for f in long if f["bytes"])}')
if feeds:
    print(f'demux ms in those frames: median {statistics.median(f["demux"] for f in feeds) / 1000:.1f}, max {max(f["demux"] for f in feeds) / 1000:.1f}; '
          f'KB median {statistics.median(f["bytes"] for f in feeds) / 1024:.0f}')
    gaps = [b['index'] - a['index'] for a, b in zip(feeds, feeds[1:])]
    if gaps:
        print(f'frames between demux inputs: median {statistics.median(gaps)}, most common {statistics.mode(gaps)}')
if normal:
    print(f'normal frames: picture ms median {statistics.median(f["picture"] for f in normal) / 1000:.2f}, ipu ms median {statistics.median(f["ipu"] for f in normal) / 1000:.2f}')
