"""The clip rectangles (SCISSOR), drawing offsets (XYOFFSET) and frame buffers a .gs dump sets in each frame, with
how many times each was written.   python -I tools/gs_dump_scissor.py <dump.gs> <first vsync> <count>"""
import struct, sys, collections
path, first, count = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
with open(path, 'rb', buffering=8 << 20) as f:
    crc, hsize = struct.unpack('<II', f.read(8)); head = f.read(hsize)
    f.seek(struct.unpack_from('<I', head, 4)[0] + 8192, 1)
    index = 0; seen = collections.OrderedDict()
    while True:
        t = f.read(1)
        if not t: break
        t = t[0]
        if t == 0:
            _, length = struct.unpack('<BI', f.read(5))
            if not (first <= index < first + count): f.seek(length, 1); continue
            body = f.read(length); at = 0
            while at + 16 <= len(body):
                l, h = struct.unpack_from('<QQ', body, at); at += 16
                nloop, flg, nreg = l & 0x7FFF, (l >> 58) & 3, (l >> 60) or 16
                if flg == 0:
                    rl = [(h >> (4 * i)) & 15 for i in range(nreg)]
                    for _ in range(nloop):
                        for r in rl:
                            if at + 16 > len(body): break
                            a, b = struct.unpack_from('<QQ', body, at); at += 16
                            if r != 0x0E: continue
                            reg = b & 0xFF
                            if reg in (0x40, 0x41):
                                k = f'SCISSOR_{reg - 0x3F} x {a & 0x7FF}..{(a >> 16) & 0x7FF} y {(a >> 32) & 0x7FF}..{(a >> 48) & 0x7FF}'
                            elif reg in (0x18, 0x19):
                                k = f'XYOFFSET_{reg - 0x17} {(a & 0xFFFF) / 16:g}, {((a >> 32) & 0xFFFF) / 16:g}'
                            elif reg in (0x4C, 0x4D):
                                k = f'FRAME_{reg - 0x4B} fbp {a & 0x1FF:#x} fbw {(a >> 16) & 0x3F} mask {(a >> 32) & 0xFFFFFFFF:#x}'
                            else: continue
                            seen[k] = seen.get(k, 0) + 1
                elif flg == 1: at += nloop * nreg * 8; at = (at + 15) & ~15
                else: at += nloop * 16
        elif t == 1:
            f.read(1)
            if first <= index < first + count:
                print(f'vsync {index}:'); [print(f'   {v:5d}  {k}') for k, v in seen.items()]
            index += 1; seen = collections.OrderedDict()
            if index >= first + count: break
        elif t == 2: f.read(4)
        elif t == 3: f.read(8192)
        else: break
