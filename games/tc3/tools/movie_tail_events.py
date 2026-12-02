"""The movie's clip hand-overs, clip ends and sound-source changes on one VSync timeline, from a run with
TC3_MPEG_TIMING=1 and TC3_DUMP_SPU_STREAM=1 (logs/<name>.err.log and logs/spu_stream_refills.txt).
   python -I tools/movie_tail_events.py <err.log> <refills.txt> [first vsync] [last vsync]"""
import re, sys

events = []
for line in open(sys.argv[1], errors='replace'):
    m = re.search(r'\[tc3:mpeg-clip\] vsync=(\d+) src=(\w+) bytes=(\d+) pictures=(\d+) sequences=(\d+) gops=(\d+) closed=(\d+) leading=(\d+)', line)
    if m:
        events.append((int(m[1]), 1, f'clip handed over: {m[4]} pictures (+{m[8]} leading), {m[5]} sequences, {m[7]} closed GOPs, {int(m[3]) // 1024} KB at {m[2]}'))
    m = re.search(r'\[tc3:mpeg-chunk\] vsync=(\d+) mpeg=\w+ served=(\d+)', line)
    if m:
        events.append((int(m[1]), 0, f'clip ended: {m[2]} pictures shown'))
prev, start, count = None, None, 0
for line in open(sys.argv[2]):
    f = line.split()
    ms, src, vs = int(f[0]), int(f[1], 16), int(f[4])
    if prev is None or src - prev != 0x4000:
        if start is not None:
            events.append((start[0], 2, f'sound from {start[1]:08x}: {count} refills ({count * 4096 / 48000:.3f} s)' + (start[2] if start[2] else '')))
        note = ''
        if prev is not None and src and abs(src - prev) < 0x100000:
            note = f'   <-- same buffer, {"forward" if src > prev else "back"} {abs(src - prev - 0x4000) / 192000:.3f} s'
        start, count = (vs, src, note), 0
    count += 1
    prev = src
if start is not None:
    events.append((start[0], 2, f'sound from {start[1]:08x}: {count} refills ({count * 4096 / 48000:.3f} s)' + start[2]))
events.sort()
first = int(sys.argv[3]) if len(sys.argv) > 3 else 0
last = int(sys.argv[4]) if len(sys.argv) > 4 else 1 << 60
t0 = None
for vs, kind, text in events:
    if first <= vs <= last:
        if t0 is None: t0 = vs
        print(f'{vs:6d} {(vs - t0) / 60:7.2f} s  {"  " * (2 - kind) if kind != 2 else "        "}{text}')
