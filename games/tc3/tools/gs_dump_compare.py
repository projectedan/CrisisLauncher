"""Compare two .gs dumps frame by frame, from the first heavy (3D) frame of each: per-VSync hash of all GIF bytes.
   python -I tools/gs_dump_compare.py <a.gs> <b.gs> [heavy bytes threshold]"""
import hashlib, struct, sys

def frames(path):
    out = []
    with open(path, 'rb', buffering=8 << 20) as f:
        crc, hsize = struct.unpack('<II', f.read(8)); head = f.read(hsize)
        f.seek(struct.unpack_from('<I', head, 4)[0] + 8192, 1)
        h = hashlib.sha1(); size = 0
        while True:
            t = f.read(1)
            if not t: break
            t = t[0]
            if t == 0:
                _, length = struct.unpack('<BI', f.read(5))
                data = f.read(length)
                if len(data) < length: break
                h.update(data); size += length
            elif t == 1:
                f.read(1); out.append((h.hexdigest(), size)); h = hashlib.sha1(); size = 0
            elif t == 2: f.read(4)
            elif t == 3: f.read(8192)
            else: break
    return out

a, b = frames(sys.argv[1]), frames(sys.argv[2])
threshold = int(sys.argv[3]) if len(sys.argv) > 3 else 1_000_000
start_a = next(i for i, (_, s) in enumerate(a) if s > threshold)
start_b = next(i for i, (_, s) in enumerate(b) if s > threshold)
n = min(len(a) - start_a, len(b) - start_b)
same = sum(1 for i in range(n) if a[start_a + i] == b[start_b + i])
first = next((i for i in range(n) if a[start_a + i] != b[start_b + i]), None)
print(f'a: {len(a)} vsyncs, 3D from {start_a}; b: {len(b)} vsyncs, 3D from {start_b}; compared {n} frames: {same} identical')
if first is not None:
    print(f'first difference at 3D frame {first}: sizes {a[start_a + first][1]} vs {b[start_b + first][1]}')
    sizes_equal = sum(1 for i in range(n) if a[start_a + i][1] == b[start_b + i][1])
    print(f'frames with equal byte counts: {sizes_equal} of {n}')
    # Two runs can drift apart by a frame or two at a scripted button press (seen with the PC in use): the same
    # pictures then sit at shifted positions. Count each run's heavy frames that occur anywhere in the other.
    in_b, in_a = {h for h, _ in b}, {h for h, _ in a}
    heavy_a = [x for x in a[start_a:start_a + n] if x[1] > threshold]
    heavy_b = [x for x in b[start_b:start_b + n] if x[1] > threshold]
    print(f'ignoring position: {sum(1 for h, _ in heavy_a if h in in_b)} of {len(heavy_a)} heavy frames of a occur in b, '
          f'{sum(1 for h, _ in heavy_b if h in in_a)} of {len(heavy_b)} of b occur in a')
