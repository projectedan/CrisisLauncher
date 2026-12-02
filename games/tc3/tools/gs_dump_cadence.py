"""When does the picture sent to the GS change? Per VSync of a .gs dump, the large image uploads (packets of
16 KB or more: a movie picture, a full-screen texture) are hashed; the timeline shows 'x' where that hash differs
from the VSync before, '.' where it is the same, '-' where there is no large upload. A 30-picture-a-second
movie reads x.x.x.x. ; a mistimed picture shows as xx or x..x.
   python -I tools/gs_dump_cadence.py <file.gs> [first vsync] [last vsync]"""
import hashlib, struct, sys

path = sys.argv[1]
first = int(sys.argv[2]) if len(sys.argv) > 2 else 0
last = int(sys.argv[3]) if len(sys.argv) > 3 else 1 << 30
marks = []
with open(path, 'rb', buffering=8 << 20) as f:
    crc, hsize = struct.unpack('<II', f.read(8)); head = f.read(hsize)
    f.seek(struct.unpack_from('<I', head, 4)[0] + 8192, 1)
    h, big = hashlib.sha1(), 0
    previous = None
    while True:
        t = f.read(1)
        if not t:
            break
        t = t[0]
        if t == 0:
            _, length = struct.unpack('<BI', f.read(5))
            data = f.read(length)
            if len(data) < length:
                break
            if length >= 16384:
                h.update(data); big += length
        elif t == 1:
            f.read(1)
            digest = h.hexdigest() if big else None
            marks.append('-' if digest is None else '.' if digest == previous else 'x')
            if digest is not None:
                previous = digest
            h, big = hashlib.sha1(), 0
        elif t == 2:
            f.read(4)
        elif t == 3:
            f.read(8192)
        else:
            break
print(f'{len(marks)} vsyncs')
for start in range(first - first % 60, min(len(marks), last + 1), 60):
    print(f'{start:6d}  {"".join(marks[start:start + 60])}')
changes = [i for i, m in enumerate(marks) if m == 'x' and first <= i <= last]
gaps = {}
for a, b in zip(changes, changes[1:]):
    gaps[b - a] = gaps.get(b - a, 0) + 1
print('vsyncs between picture changes:', ', '.join(f'{k}: {v}' for k, v in sorted(gaps.items())))
