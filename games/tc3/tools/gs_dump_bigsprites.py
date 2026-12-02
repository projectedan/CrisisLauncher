"""Full-screen sprites in each field of a .gs dump: colour, alpha, whether textured or blended, and the ALPHA and TEST
registers at the time. For finding flashes, fades and screen clears.
   python -I tools/gs_dump_bigsprites.py <dump.gs> [min width px, default 600] [min height px, default 200]"""
import collections, struct, sys
path = sys.argv[1]; min_w = int(sys.argv[2]) if len(sys.argv) > 2 else 600; min_h = int(sys.argv[3]) if len(sys.argv) > 3 else 200
with open(path, 'rb', buffering=8 << 20) as f:
    crc, hsize = struct.unpack('<II', f.read(8)); head = f.read(hsize)
    f.seek(struct.unpack_from('<I', head, 4)[0] + 8192, 1)
    index = 0; found = collections.Counter(); order = []
    prim = 0; rgba = (0, 0, 0, 0); alpha = [0, 0]; test = [0, 0]; frame = [0, 0]; verts = []
    def vertex(x, y):
        global verts
        verts.append((x, y))
        if (prim & 7) == 6 and len(verts) == 2:
            (x0, y0), (x1, y1) = verts; verts = []
            w, h = abs(x1 - x0) / 16.0, abs(y1 - y0) / 16.0
            if w >= min_w and h >= min_h:
                ctx = (prim >> 9) & 1
                key = 'rgba %3d %3d %3d %3d  tme %d abe %d ctxt %d  ALPHA %x fix %x  TEST %x  fbp %x mask %08x  %dx%d' % (
                    rgba + ((prim >> 4) & 1, (prim >> 6) & 1, ctx, alpha[ctx] & 0xFF, alpha[ctx] >> 32, test[ctx] & 0x7FFFF, frame[ctx] & 0x1FF, frame[ctx] >> 32, w, h))
                if key not in found: order.append(key)
                found[key] += 1
        elif (prim & 7) != 6 and len(verts) > 3: verts = verts[-2:]
    def write(reg, a):
        global prim, rgba, verts
        if reg == 0: prim = a & 0x7FF; verts = []
        elif reg == 1: rgba = (a & 255, (a >> 8) & 255, (a >> 16) & 255, (a >> 24) & 255)
        elif reg in (4, 5, 0x0C, 0x0D): vertex(a & 0xFFFF, (a >> 16) & 0xFFFF)
        elif reg in (0x42, 0x43): alpha[reg - 0x42] = a
        elif reg in (0x47, 0x48): test[reg - 0x47] = a
        elif reg in (0x4C, 0x4D): frame[reg - 0x4C] = a
    while True:
        t = f.read(1)
        if not t: break
        t = t[0]
        if t == 0:
            _, length = struct.unpack('<BI', f.read(5)); body = f.read(length); at = 0
            while at + 16 <= len(body):
                l, h = struct.unpack_from('<QQ', body, at); at += 16
                nloop, pre, flg, nreg = l & 0x7FFF, (l >> 46) & 1, (l >> 58) & 3, (l >> 60) or 16
                if pre and flg != 2 and nloop: write(0, (l >> 47) & 0x7FF)
                rl = [(h >> (4 * i)) & 15 for i in range(nreg)]
                if flg == 0:
                    for _ in range(nloop):
                        for r in rl:
                            if at + 16 > len(body): break
                            a, b = struct.unpack_from('<QQ', body, at); at += 16
                            if r == 0x0E: write(b & 0xFF, a)
                            elif r == 1: rgba = (a & 255, (a >> 32) & 255, b & 255, (b >> 32) & 255)
                            elif r in (4, 5): vertex(a & 0xFFFF, (a >> 32) & 0xFFFF)
                            elif r == 0: write(0, a)
                elif flg == 1:
                    for _ in range(nloop):
                        for r in rl:
                            if at + 8 > len(body): break
                            a, = struct.unpack_from('<Q', body, at); at += 8
                            write(r if r != 0x0E else 0xFF, a)
                    if (nloop * nreg) & 1: at += 8
                else: at += nloop * 16
        elif t == 1:
            f.read(1)
            if found: print('field %3d:' % index); [print('    x%d  %s' % (found[k], k)) for k in order]
            index += 1; found = collections.Counter(); order = []
        elif t == 2: f.read(4)
        elif t == 3: f.read(8192)
        else: break
