"""Where two .gs dumps differ inside their 3D frames: per differing frame the number of differing 32-bit words, and
for the first few differences the qword around each (byte offset in the frame's GIF data, both versions).
   python -I tools/gs_dump_diff.py <a.gs> <b.gs> [frames to detail] [heavy bytes threshold]"""
import collections, struct, sys

def frames(path):
    with open(path, 'rb', buffering=8 << 20) as f:
        crc, hsize = struct.unpack('<II', f.read(8)); head = f.read(hsize)
        f.seek(struct.unpack_from('<I', head, 4)[0] + 8192, 1)
        parts = []
        while True:
            t = f.read(1)
            if not t: break
            t = t[0]
            if t == 0:
                _, length = struct.unpack('<BI', f.read(5))
                data = f.read(length)
                if len(data) < length: break
                parts.append(data)
            elif t == 1:
                f.read(1); yield b''.join(parts); parts = []
            elif t == 2: f.read(4)
            elif t == 3: f.read(8192)
            else: break

detail = int(sys.argv[3]) if len(sys.argv) > 3 else 2
threshold = int(sys.argv[4]) if len(sys.argv) > 4 else 1_000_000
ga, gb = frames(sys.argv[1]), frames(sys.argv[2])
fa = next(x for x in ga if len(x) > threshold); fb = next(x for x in gb if len(x) > threshold)
index, shown, lanes, total = 0, 0, collections.Counter(), 0
while fa is not None and fb is not None:
    if fa != fb:
        if len(fa) != len(fb):
            print(f'frame {index}: sizes {len(fa)} vs {len(fb)}')
        else:
            wa = struct.unpack(f'<{len(fa) // 4}I', fa[:len(fa) & ~3]); wb = struct.unpack(f'<{len(fb) // 4}I', fb[:len(fb) & ~3])
            diffs = [i for i in range(len(wa)) if wa[i] != wb[i]]
            total += len(diffs)
            for i in diffs: lanes[i & 3] += 1
            if shown < detail:
                shown += 1
                print(f'frame {index}: {len(diffs)} words differ, first at byte {diffs[0] * 4:#x}')
                for i in diffs[:6]:
                    q = (i // 4) * 4
                    print(f'   {q * 4:#09x} a: ' + ' '.join(f'{w:08x}' for w in wa[q - 4:q + 8]))
                    print(f'   {"":9} b: ' + ' '.join(f'{w:08x}' for w in wb[q - 4:q + 8]))
    index += 1
    fa, fb = next(ga, None), next(gb, None)
print(f'{index} frames; {total} differing words; by lane of the qword: {dict(sorted(lanes.items()))}')
