"""Frame budget from a TC3_VIF1_TRACE file, in a way that holds up while the PC is in use: for each frame the
processor time each thread actually used (thread cycles, so time pushed aside by other programs is not counted),
beside the clock time. The game thread's cycles include its spin before each VSync; that is logged and taken off.
   python -I tools/frame_budget.py <first second> <last second> <trace.txt> [more]
Rows: min, 1st percentile, median, 99th, 99.9th, max (ms). "processor" rows are what the thread needed; "clock"
rows are what it took on this machine at that moment. A late frame is one over 17.5 ms."""
import re, sys

def row(name, v):
    v = sorted(v); n = len(v)
    q = lambda p: v[min(n - 1, int(n * p))]
    print(f'  {name:36} {v[0]:6.2f} {q(0.01):6.2f} {q(0.5):6.2f} {q(0.99):6.2f} {q(0.999):6.2f} {v[-1]:6.2f}')

first, last = float(sys.argv[1]), float(sys.argv[2])
BUDGET, WORKER_START = 16.683, 1.3   # ms; the worker gets its chain about 1.3 ms into the frame (HANDOVER)
for path in sys.argv[3:]:
    t, frames, chain = 0.0, [], None
    for line in open(path, errors='replace'):
        m = re.match(r'chain (\d+) us (\d+) bytes cycles (\d+) lock (\d+) us', line)
        if m:
            chain = (int(m[1]), int(m[2]), int(m[3]))
            continue
        m = re.match(r'vsync (\d+) us .* ipu (\d+) us idle (\d+) us cycles (\d+)(?: spin (\d+) us)?', line)
        if m:
            t += int(m[1]) / 1e6
            if first <= t < last and chain:
                frames.append(dict(t=t, frame=int(m[1]), idle=int(m[3]), cycles=int(m[4]), spin=int(m[5] or 0),
                                   chain=chain[0], bytes=chain[1], chainCycles=chain[2]))
            chain = None
    if not frames:
        print(path, 'nothing in the window'); continue
    # cycles per microsecond when a thread runs uninterrupted: the top of the worker's ratios
    rates = sorted(f['chainCycles'] / f['chain'] for f in frames if f['chain'] > 2000)
    rate = rates[len(rates) * 95 // 100]
    for f in frames:
        f['workerCpu'] = f['chainCycles'] / rate / 1000
        f['gameCpu'] = max(0.0, f['cycles'] / rate - f['spin']) / 1000
        f['workerOff'] = max(0.0, f['chain'] / 1000 - f['workerCpu'])
    n = len(frames)
    late = [f for f in frames if f['frame'] > 17500]
    print(f'{path}: {n} frames, {first:g}-{last:g} s; {len(late)} late ({len(late) * 100 / n:.2f}%)')
    print(f'  {"":36}    min     1%    50%    99%  99.9%    max')
    row('frame (clock)', [f['frame'] / 1000 for f in frames])
    row('game thread, processor', [f['gameCpu'] for f in frames])
    row('game thread, clock (frame - idle)', [(f['frame'] - f['idle']) / 1000 for f in frames])
    row('worker chain, processor', [f['workerCpu'] for f in frames])
    row('worker chain, clock', [f['chain'] / 1000 for f in frames])
    row('worker held off the processor', [f['workerOff'] for f in frames])
    g = sorted(f['gameCpu'] for f in frames); w = sorted(f['workerCpu'] for f in frames)
    for name, p in (('median', 0.5), ('99th percentile', 0.99), ('99.9th', 0.999), ('worst', 1.0)):
        gi, wi = g[min(n - 1, int(n * p))], w[min(n - 1, int(n * p))]
        print(f'  headroom at the {name:16}: game thread {100 - gi * 100 / BUDGET:4.0f}% free ({BUDGET / gi:4.1f}x), '
              f'worker {100 - wi * 100 / (BUDGET - WORKER_START):4.0f}% free ({(BUDGET - WORKER_START) / wi:4.1f}x)')
    if late:
        port = [f for f in late if f['workerCpu'] > BUDGET - WORKER_START or f['gameCpu'] > BUDGET]
        print(f'  late frames whose processor time alone was over budget (the port\'s doing): {len(port)} of {len(late)}')
        for f in sorted(late, key=lambda f: -f['frame'])[:8]:
            print(f'    {f["t"]:7.2f} s  frame {f["frame"] / 1000:5.1f} | game thread {f["gameCpu"]:5.1f} processor | worker {f["workerCpu"]:5.1f} processor, '
                  f'{f["chain"] / 1000:5.1f} clock ({f["workerOff"]:4.1f} held off), {f["bytes"] / 1e6:.2f} MB')
