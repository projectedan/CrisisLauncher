"""The state changes of one frame of a .gs dump, in order: every register write that is not vertex data (PRIM, TEX0,
TEST, ALPHA, FRAME, ZBUF, XYOFFSET, SCISSOR, FBA, TEXA, ...) with the number of vertices kicked since the last line,
so two frames can be compared with a text diff.   python -I tools/gs_dump_state.py <dump.gs> <vsync index> [out.txt]"""
import struct, sys
path, want = sys.argv[1], int(sys.argv[2])
out = open(sys.argv[3], 'w') if len(sys.argv) > 3 else sys.stdout
NAMES = {0x00: 'PRIM', 0x06: 'TEX0_1', 0x07: 'TEX0_2', 0x08: 'CLAMP_1', 0x09: 'CLAMP_2', 0x0a: 'FOG', 0x14: 'TEX1_1', 0x15: 'TEX1_2',
         0x16: 'TEX2_1', 0x17: 'TEX2_2', 0x18: 'XYOFFSET_1', 0x19: 'XYOFFSET_2', 0x1a: 'PRMODECONT', 0x1b: 'PRMODE', 0x1c: 'TEXCLUT',
         0x22: 'SCANMSK', 0x34: 'MIPTBP1_1', 0x35: 'MIPTBP1_2', 0x36: 'MIPTBP2_1', 0x37: 'MIPTBP2_2', 0x3b: 'TEXA', 0x3d: 'FOGCOL',
         0x3f: 'TEXFLUSH', 0x40: 'SCISSOR_1', 0x41: 'SCISSOR_2', 0x42: 'ALPHA_1', 0x43: 'ALPHA_2', 0x44: 'DIMX', 0x45: 'DTHE',
         0x46: 'COLCLAMP', 0x47: 'TEST_1', 0x48: 'TEST_2', 0x49: 'PABE', 0x4a: 'FBA_1', 0x4b: 'FBA_2', 0x4c: 'FRAME_1', 0x4d: 'FRAME_2',
         0x4e: 'ZBUF_1', 0x4f: 'ZBUF_2', 0x50: 'BITBLTBUF', 0x51: 'TRXPOS', 0x52: 'TRXREG', 0x53: 'TRXDIR', 0x60: 'SIGNAL', 0x61: 'FINISH', 0x62: 'LABEL'}
VERTEX = {0x01, 0x02, 0x03, 0x04, 0x05, 0x0c, 0x0d, 0x0f}
def detail(reg, v):
    if reg in (0x06, 0x07): return 'tbp %x tbw %d psm %x tw %d th %d tcc %d tfx %d cbp %x cpsm %x' % (v & 0x3FFF, (v >> 14) & 63, (v >> 20) & 63, (v >> 26) & 15, (v >> 30) & 15, (v >> 34) & 1, (v >> 35) & 3, (v >> 37) & 0x3FFF, (v >> 51) & 15)
    if reg in (0x47, 0x48): return 'ate %d atst %d aref %x afail %d date %d datm %d zte %d ztst %d' % (v & 1, (v >> 1) & 7, (v >> 4) & 255, (v >> 12) & 3, (v >> 14) & 1, (v >> 15) & 1, (v >> 16) & 1, (v >> 17) & 3)
    if reg in (0x42, 0x43): return 'a %d b %d c %d d %d fix %x' % (v & 3, (v >> 2) & 3, (v >> 4) & 3, (v >> 6) & 3, (v >> 32) & 255)
    if reg in (0x4c, 0x4d): return 'fbp %x fbw %d psm %x mask %08x' % (v & 0x1FF, (v >> 16) & 63, (v >> 24) & 63, v >> 32)
    if reg in (0x4e, 0x4f): return 'zbp %x psm %x zmsk %d' % (v & 0x1FF, (v >> 24) & 15, (v >> 32) & 1)
    if reg in (0x18, 0x19): return '%g, %g' % ((v & 0xFFFF) / 16, ((v >> 32) & 0xFFFF) / 16)
    if reg in (0x40, 0x41): return 'x %d..%d y %d..%d' % (v & 0x7FF, (v >> 16) & 0x7FF, (v >> 32) & 0x7FF, (v >> 48) & 0x7FF)
    if reg == 0x00: return 'type %d iip %d tme %d fge %d abe %d aa1 %d fst %d ctxt %d fix %d' % (v & 7, (v >> 3) & 1, (v >> 4) & 1, (v >> 5) & 1, (v >> 6) & 1, (v >> 7) & 1, (v >> 8) & 1, (v >> 9) & 1, (v >> 10) & 1)
    if reg == 0x50: return 'sbp %x sbw %d spsm %x dbp %x dbw %d dpsm %x' % (v & 0x3FFF, (v >> 16) & 63, (v >> 24) & 63, (v >> 32) & 0x3FFF, (v >> 48) & 63, (v >> 56) & 63)
    return '%x' % v
verts = 0; first = None
def vertex(reg, lo):
    global verts, first
    if reg in (0x04, 0x05, 0x0c, 0x0d):
        verts += 1
        if first is None: first = ((lo & 0xFFFF) / 16, ((lo >> 16) & 0xFFFF) / 16, lo >> 32)
def line(text):
    global verts, first
    if verts: out.write('    %d vertices, first at %s\n' % (verts, first)); verts = 0; first = None
    out.write(text + '\n')
with open(path, 'rb', buffering=8 << 20) as f:
    crc, hsize = struct.unpack('<II', f.read(8)); head = f.read(hsize)
    f.seek(struct.unpack_from('<I', head, 4)[0] + 8192, 1)
    index = 0
    while True:
        t = f.read(1)
        if not t: break
        t = t[0]
        if t == 0:
            _, length = struct.unpack('<BI', f.read(5))
            if index != want: f.seek(length, 1); continue
            body = f.read(length); at = 0
            while at + 16 <= len(body):
                l, h = struct.unpack_from('<QQ', body, at); at += 16
                nloop, pre, flg, nreg = l & 0x7FFF, (l >> 46) & 1, (l >> 58) & 3, (l >> 60) or 16
                if flg == 0:
                    if pre and nloop: line('PRIM(tag) ' + detail(0, (l >> 47) & 0x7FF))
                    rl = [(h >> (4 * i)) & 15 for i in range(nreg)]
                    for _ in range(nloop):
                        for r in rl:
                            if at + 16 > len(body): break
                            a, b = struct.unpack_from('<QQ', body, at); at += 16
                            if r == 0x0e:
                                reg = b & 0xFF
                                if reg in VERTEX: vertex(reg, a)
                                elif reg in NAMES: line('%s %s' % (NAMES[reg], detail(reg, a)))
                            elif r in (4, 5): vertex(r, a | ((b & 0xFFFFFFFF) << 32) if r == 4 else a)
                            elif r in (6, 7, 8, 9): line('%s %s' % (NAMES.get(r, 'reg%02x' % r), detail(r, a)))
                elif flg == 1:
                    if pre and nloop: line('PRIM(tag) ' + detail(0, (l >> 47) & 0x7FF))
                    rl = [(h >> (4 * i)) & 15 for i in range(nreg)]
                    for _ in range(nloop):
                        for r in rl:
                            if at + 8 > len(body): break
                            a, = struct.unpack_from('<Q', body, at); at += 8
                            if r in (4, 5, 0x0c, 0x0d): vertex(r, a)
                            elif r in (0, 6, 7, 8, 9): line('%s %s' % (NAMES.get(r, 'reg%02x' % r), detail(r, a)))
                    if (nloop * nreg) & 1: at += 8
                else:
                    line('IMAGE %d qwords' % nloop); at += nloop * 16
        elif t == 1:
            f.read(1); index += 1
            if index > want: break
        elif t == 2: f.seek(4, 1)
        elif t == 3: f.seek(8192, 1)
    line('end')
