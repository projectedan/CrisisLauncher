"""Every primitive of one frame of a .gs dump (as written by TC3_GS_DUMP): its screen rectangle (after XYOFFSET), the
texture and blend state it draws with, and each vertex (position, ST/UV, colour, whether it kicks a drawing).
To match pieces of a picture to the draws that make them.
   python -I tools/gs_dump_draws.py <dump.gs> <vsync> [xyoffset x,y if the frame does not set it]"""
import struct
import sys

path, want = sys.argv[1], int(sys.argv[2])
ofs = [float(v) for v in sys.argv[3].split(',')] if len(sys.argv) > 3 else [0.0, 0.0]
state = {}
NAMES = {0x06: 'TEX0', 0x08: 'CLAMP', 0x14: 'TEX1', 0x42: 'ALPHA', 0x47: 'TEST', 0x4c: 'FRAME', 0x4e: 'ZBUF', 0x40: 'SCISSOR', 0x3b: 'TEXA'}


def f32(bits):
    return struct.unpack('<f', struct.pack('<I', bits & 0xFFFFFFFF))[0]


def tex0(v):
    return 'tbp %x tbw %d psm %x %dx%d tcc %d tfx %d cbp %x' % (v & 0x3FFF, (v >> 14) & 63, (v >> 20) & 63, 1 << ((v >> 26) & 15), 1 << ((v >> 30) & 15), (v >> 34) & 1, (v >> 35) & 3, (v >> 37) & 0x3FFF)


def alpha(v):
    return 'a%d b%d c%d d%d fix %x' % (v & 3, (v >> 2) & 3, (v >> 4) & 3, (v >> 6) & 3, (v >> 32) & 255)


def test(v):
    return 'ate %d atst %d aref %x zte %d ztst %d' % (v & 1, (v >> 1) & 7, (v >> 4) & 255, (v >> 16) & 1, (v >> 17) & 3)


prims = []
with open(path, 'rb') as f:
    crc, hsize = struct.unpack('<II', f.read(8)); head = f.read(hsize)
    f.seek(struct.unpack_from('<I', head, 4)[0] + 8192, 1)
    index = 0
    cur = None
    rgba = (0, 0, 0, 0); st = (0.0, 0.0, 1.0); uv = (0, 0)
    while True:
        t = f.read(1)
        if not t:
            break
        t = t[0]
        if t == 0:
            _, length = struct.unpack('<BI', f.read(5)); body = f.read(length)
            if index != want:
                continue
            at = 0
            while at + 16 <= len(body):
                l, h = struct.unpack_from('<QQ', body, at); at += 16
                nloop, pre, prim, flg, nreg = l & 0x7FFF, (l >> 46) & 1, (l >> 47) & 0x7FF, (l >> 58) & 3, (l >> 60) or 16
                rl = [(h >> (4 * i)) & 15 for i in range(nreg)]
                if flg != 0:
                    at += nloop * (16 if flg == 2 else nreg * 8)
                    continue
                if pre:
                    cur = {'prim': prim, 'state': dict(state), 'verts': []}
                    prims.append(cur)
                for _ in range(nloop):
                    for r in rl:
                        if at + 16 > len(body):
                            break
                        a, b = struct.unpack_from('<QQ', body, at); at += 16
                        if r == 1:
                            rgba = (a & 255, (a >> 32) & 255, b & 255, (b >> 32) & 255)
                        elif r == 2:
                            st = (f32(a), f32(a >> 32), f32(b))
                        elif r == 3:
                            uv = (a & 0x3FFF, (a >> 32) & 0x3FFF)
                        elif r in (4, 5, 0xc, 0xd):
                            x, y = (a & 0xFFFF) / 16 - ofs[0], ((a >> 32) & 0xFFFF) / 16 - ofs[1]
                            kick = not ((b >> 47) & 1)
                            if cur is not None:
                                cur['verts'].append((x, y, kick, st, uv, rgba))
                        elif r == 0xe:
                            reg = b & 0xFF
                            if reg == 0x18:
                                ofs = [(a & 0xFFFF) / 16, ((a >> 32) & 0xFFFF) / 16]
                            elif reg == 0x00:
                                cur = {'prim': a & 0x7FF, 'state': dict(state), 'verts': []}
                                prims.append(cur)
                            elif reg in NAMES:
                                state[NAMES[reg]] = a
        elif t == 1:
            f.read(1); index += 1
            if index > want:
                break
        elif t == 2:
            f.seek(4, 1)
        elif t == 3:
            f.seek(8192, 1)

print('XYOFFSET used: %g, %g' % tuple(ofs))
for n, p in enumerate(prims):
    v = p['verts']
    if not v:
        continue
    drawn = [q for q in v if q[2]]
    xs = [q[0] for q in v[-len(drawn) - 2:]] if drawn else [q[0] for q in v]
    ys = [q[1] for q in v[-len(drawn) - 2:]] if drawn else [q[1] for q in v]
    s = p['state']
    print('#%d prim %03x type %d abe %d: x %g..%g y %g..%g, %d vertices (%d kick) | %s | %s | %s' % (
        n, p['prim'], p['prim'] & 7, (p['prim'] >> 6) & 1, min(xs), max(xs), min(ys), max(ys), len(v), len(drawn),
        tex0(s.get('TEX0', 0)), alpha(s.get('ALPHA', 0)), test(s.get('TEST', 0))))
    for q in v:
        print('     %s x %7.2f y %7.2f  st %.4f %.4f q %.3f  uv %d %d  rgba %d %d %d %d' % (
            'K' if q[2] else '-', q[0], q[1], q[3][0], q[3][1], q[3][2], q[4][0], q[4][1], *q[5]))
