"""Which buffer each frame of a .gs dump draws into and which one is on display at the VSync that ends it:
if the VSync shows the buffer just drawn, the picture reaches the screen at once; if it shows the other one, a
frame later.   python -I tools/gs_dump_latency.py <dump.gs> <first vsync> <count>"""
import struct, sys, collections
path, first, count = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
with open(path, 'rb', buffering=8 << 20) as f:
    crc, hsize = struct.unpack('<II', f.read(8)); head = f.read(hsize)
    f.seek(struct.unpack_from('<I', head, 4)[0], 1)
    regs = f.read(8192)
    index = 0; drawn = collections.Counter(); prims = 0
    while True:
        t = f.read(1)
        if not t: break
        t = t[0]
        if t == 0:
            _, length = struct.unpack('<BI', f.read(5)); body = f.read(length)
            if first <= index < first + count:
                at = 0
                while at + 16 <= len(body):
                    l, h = struct.unpack_from('<QQ', body, at); at += 16
                    nloop, flg, nreg = l & 0x7FFF, (l >> 58) & 3, (l >> 60) or 16
                    if flg == 0:
                        rl = [(h >> (4 * i)) & 15 for i in range(nreg)]
                        for _ in range(nloop):
                            for r in rl:
                                if at + 16 > len(body): break
                                a, b = struct.unpack_from('<QQ', body, at); at += 16
                                if r == 0x0E and (b & 0xFF) in (0x4C, 0x4D): cur = a & 0x1FF; drawn[cur] += 0
                                elif r in (4, 5, 0x0D) or (r == 0x0E and (b & 0xFF) in (4, 5, 0x0D)): prims += 1
                    elif flg == 1: at += nloop * nreg * 8; at = (at + 15) & ~15
                    else: at += nloop * 16
        elif t == 1:
            f.read(1)
            if first <= index < first + count:
                d1 = struct.unpack_from('<Q', regs, 0x70)[0] & 0x1FF; d2 = struct.unpack_from('<Q', regs, 0x90)[0] & 0x1FF
                print(f'vsync {index}: frame buffers set while drawing {sorted(hex(k) for k in drawn)}, vertices {prims}; on display DISPFB1 {d1:#x} DISPFB2 {d2:#x}')
            index += 1; drawn = collections.Counter(); prims = 0
            if index >= first + count: break
        elif t == 2: f.read(4)
        elif t == 3: regs = f.read(8192)
        else: break
