"""List the image-transfer register writes (BITBLTBUF/TRXPOS/TRXREG/TRXDIR) and FRAME/ZBUF values in a range of
VSyncs of a .gs dump.   python -I tools/gs_dump_transfers.py <file.gs> <first vsync> <last vsync>"""
import struct, sys, collections
path, first, last = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
NAMES = {0x50: 'BITBLTBUF', 0x51: 'TRXPOS', 0x52: 'TRXREG', 0x53: 'TRXDIR', 0x4C: 'FRAME_1', 0x4D: 'FRAME_2', 0x4E: 'ZBUF_1', 0x4F: 'ZBUF_2'}

def walk(data, out):
    at, n = 0, len(data)
    while at + 16 <= n:
        lo, hi = struct.unpack_from('<QQ', data, at); at += 16
        nloop, flg, nreg = lo & 0x7FFF, (lo >> 58) & 3, ((lo >> 60) & 15) or 16
        regs = [(hi >> (4 * i)) & 15 for i in range(nreg)]
        if flg == 0:
            for _ in range(nloop):
                for r in regs:
                    if at + 16 > n: return
                    if r == 0xE:
                        value, addr = struct.unpack_from('<QQ', data, at)
                        out.append((addr & 0xFF, value))
                    at += 16
        elif flg == 1:
            count = nloop * nreg
            for i in range(count):
                if at + 8 > n: return
                at += 8
            if count & 1: at += 8
        else:
            out.append(('IMAGE', nloop))
            at += nloop * 16

with open(path, 'rb', buffering=8 << 20) as f:
    crc, hsize = struct.unpack('<II', f.read(8)); head = f.read(hsize)
    f.seek(struct.unpack_from('<I', head, 4)[0] + 8192, 1)
    vs = 0; frame = []
    while vs <= last:
        t = f.read(1)
        if not t: break
        t = t[0]
        if t == 0:
            _, length = struct.unpack('<BI', f.read(5))
            if vs >= first: walk(f.read(length), frame)
            else: f.seek(length, 1)
        elif t == 1:
            f.read(1)
            if vs >= first:
                counts = collections.Counter(); detail = []
                state = {}
                for item in frame:
                    if item[0] == 'IMAGE': counts['IMAGE qw'] += item[1]; continue
                    addr, value = item
                    if addr in NAMES:
                        counts[NAMES[addr]] += 1; state[addr] = value
                        if addr == 0x53:
                            bb, pos, reg = state.get(0x50, 0), state.get(0x51, 0), state.get(0x52, 0)
                            detail.append((value & 3, bb & 0x3FFF, (bb >> 16) & 0x3F, (bb >> 24) & 0x3F, (bb >> 32) & 0x3FFF, (bb >> 48) & 0x3F, (bb >> 56) & 0x3F,
                                           reg & 0xFFF, (reg >> 32) & 0xFFF, pos))
                frames = sorted({(v & 0x1FF, (v >> 16) & 0x3F, (v >> 24) & 0x3F) for a, v in [i for i in frame if i[0] in (0x4C, 0x4D)]})
                zbufs = sorted({(v & 0x1FF, (v >> 24) & 0xF) for a, v in [i for i in frame if i[0] in (0x4E, 0x4F)]})
                print(f'vsync {vs}: {dict(counts)} FRAME(fbp,fbw,psm)={frames} ZBUF(zbp,psm)={zbufs}')
                shown = collections.Counter(detail)
                for d, c in shown.most_common(6):
                    print(f'    x{c} dir={d[0]} src bp={d[1]:#x} bw={d[2]} psm={d[3]:#x} -> dst bp={d[4]:#x} bw={d[5]} psm={d[6]:#x} size={d[7]}x{d[8]} pos={d[9]:#x}')
            frame = []; vs += 1
        elif t == 2: f.read(4)
        elif t == 3: f.read(8192)
        else: break
