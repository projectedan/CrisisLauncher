"""Which GS memory blocks a .gs dump touches inside a range: uploads (BITBLTBUF destination and size), textures
sampled (TEX0 TBP0 and CBP), frame and depth buffers. For finding memory the game leaves alone.
   python -I tools/gs_dump_vram_use.py <dump.gs> <first block hex> <last block hex>"""
import collections, struct, sys
path, lo, hi = sys.argv[1], int(sys.argv[2], 16), int(sys.argv[3], 16)
BPP = {0x00: 32, 0x01: 24, 0x02: 16, 0x0A: 16, 0x13: 8, 0x14: 4, 0x1B: 8, 0x24: 4, 0x2C: 4, 0x30: 32, 0x31: 24, 0x32: 16, 0x3A: 16}
seen = collections.Counter(); low_tex = 0xFFFF; high_fb = 0
def note(kind, start, blocks):
    global low_tex, high_fb
    if start + blocks > lo and start <= hi: seen[(kind, start, blocks)] += 1
dbp = dpsm = 0
with open(path, 'rb', buffering=8 << 20) as f:
    crc, hsize = struct.unpack('<II', f.read(8)); head = f.read(hsize)
    f.seek(struct.unpack_from('<I', head, 4)[0] + 8192, 1)
    while True:
        t = f.read(1)
        if not t: break
        t = t[0]
        if t == 0:
            _, length = struct.unpack('<BI', f.read(5)); body = f.read(length); at = 0
            while at + 16 <= len(body):
                l, h = struct.unpack_from('<QQ', body, at); at += 16
                nloop, flg, nreg = l & 0x7FFF, (l >> 58) & 3, (l >> 60) or 16
                if flg == 0:
                    rl = [(h >> (4 * i)) & 15 for i in range(nreg)]
                    for _ in range(nloop):
                        for r in rl:
                            if at + 16 > len(body): break
                            a, b = struct.unpack_from('<QQ', body, at); at += 16
                            reg = (b & 0xFF) if r == 0x0E else r
                            if reg in (6, 7):
                                psm = (a >> 20) & 63; w = 1 << ((a >> 26) & 15); hgt = 1 << ((a >> 30) & 15)
                                note('texture', a & 0x3FFF, max(1, w * hgt * BPP.get(psm, 32) // 8 // 256))
                                if psm in (0x13, 0x14, 0x1B, 0x24, 0x2C): note('palette', (a >> 37) & 0x3FFF, 4)
                            elif reg == 0x50: dbp = (a >> 32) & 0x3FFF; dpsm = (a >> 56) & 63
                            elif reg == 0x52: note('upload', dbp, max(1, (a & 0xFFF) * ((a >> 32) & 0xFFF) * BPP.get(dpsm, 32) // 8 // 256))
                            elif reg in (0x4C, 0x4D): note('frame', (a & 0x1FF) * 32, 0x46 * 32)
                            elif reg in (0x4E, 0x4F): note('depth', (a & 0x1FF) * 32, 0x46 * 32)
                elif flg == 1: at += nloop * nreg * 8; at = (at + 15) & ~15
                else: at += nloop * 16
        elif t == 1: f.read(1)
        elif t == 2: f.read(4)
        elif t == 3: f.read(8192)
        else: break
for (kind, start, blocks), n in sorted(seen.items(), key=lambda kv: (kv[0][1], kv[0][0])):
    print('%-8s blocks %04x..%04x  x%d' % (kind, start, start + blocks - 1, n))
print(len(seen), 'entries touching %04x..%04x' % (lo, hi))
