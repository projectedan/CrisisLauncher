"""Write the textures uploaded in a range of frames of a .gs dump as PNG files: 4-bit and 8-bit ones through the
palette whose upload has the address given by --clut tbp=cbp pairs (or grey if none), 32-bit ones as they are.
   python -I tools/gs_dump_textures.py <dump.gs> <first vsync> <last vsync> <out folder> [tbp=cbp ...] (hex)"""
import os, struct, sys, zlib

def frames(path):
    out, cur = [], []
    with open(path, 'rb', buffering=8 << 20) as f:
        crc, hsize = struct.unpack('<II', f.read(8)); head = f.read(hsize)
        f.seek(struct.unpack_from('<I', head, 4)[0] + 8192, 1)
        while True:
            t = f.read(1)
            if not t: break
            t = t[0]
            if t == 0:
                path_id, length = struct.unpack('<BI', f.read(5)); data = f.read(length)
                if len(data) < length: break
                cur.append(data)
            elif t == 1: f.read(1); out.append(cur); cur = []
            elif t == 2: f.read(4)
            elif t == 3: f.read(8192)
            else: break
    return out

def png(path, w, h, rgba):
    def chunk(kind, body): return struct.pack('>I', len(body)) + kind + body + struct.pack('>I', zlib.crc32(kind + body) & 0xFFFFFFFF)
    raw = b''.join(b'\0' + rgba[y * w * 4:(y + 1) * w * 4] for y in range(h))
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))

fr = frames(sys.argv[1]); first, last, out = int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
pairs = dict((int(a, 16), int(b, 16)) for a, b in (p.split('=') for p in sys.argv[5:]))
os.makedirs(out, exist_ok=True)
uploads = {}
for index in range(first, min(last + 1, len(fr))):
    dbp = wh = None
    for body in fr[index]:
        at = 0
        while at + 16 <= len(body):
            l, h = struct.unpack_from('<QQ', body, at); at += 16
            nloop, flg, nreg = l & 0x7FFF, (l >> 58) & 3, (l >> 60) or 16
            regs = [(h >> (4 * i)) & 15 for i in range(nreg)]
            if flg == 0:
                for _ in range(nloop):
                    for r in regs:
                        if at + 16 > len(body): break
                        a, b = struct.unpack_from('<QQ', body, at); at += 16
                        if r == 0x0E:
                            if b & 0xFF == 0x50: dbp = ((a >> 32) & 0x3FFF, (a >> 56) & 63)
                            elif b & 0xFF == 0x52: wh = (a & 4095, (a >> 32) & 4095)
            elif flg == 1:
                at += nloop * nreg * 8; at = (at + 15) & ~15
            else:
                if dbp and wh: uploads[dbp[0]] = (dbp[1], wh[0], wh[1], body[at:at + nloop * 16])
                at += nloop * 16
print(f'{len(uploads)} uploads in frames {first}..{last}')
def palette(cbp):
    if cbp not in uploads: return None
    psm, w, h, data = uploads[cbp]
    if psm != 0: return None
    return [data[i * 4:i * 4 + 4] for i in range(w * h)]
for tbp, (psm, w, h, data) in sorted(uploads.items()):
    pal = palette(pairs.get(tbp, -1))
    if psm == 0x14:
        idx = bytearray(w * h)
        for i in range(w * h):
            byte = data[i >> 1] if (i >> 1) < len(data) else 0
            idx[i] = (byte >> 4) if i & 1 else (byte & 15)
    elif psm == 0x13:
        idx = data[:w * h].ljust(w * h, b'\0')
    elif psm == 0:
        idx = None
    else:
        continue
    if idx is None:
        rgba = bytearray(data[:w * h * 4].ljust(w * h * 4, b'\0'))
        for i in range(3, len(rgba), 4): rgba[i] = min(255, rgba[i] * 2)
    else:
        rgba = bytearray(w * h * 4)
        for i, v in enumerate(idx):
            if pal and psm == 0x13:   # 8-bit palettes are stored with entries 8-15 and 16-23 of each 32 swapped
                v = (v & 0xE7) | ((v & 8) << 1) | ((v & 16) >> 1)
            c = pal[v] if pal and v < len(pal) else bytes((v * 17 if psm == 0x14 else v,) * 3 + (128,))
            rgba[i * 4:i * 4 + 4] = bytes((c[0], c[1], c[2], 255))   # opaque, to see the picture itself
    name = os.path.join(out, f'tex_{tbp:04x}_psm{psm:02x}_{w}x{h}.png')
    png(name, w, h, bytes(rgba))
    print(os.path.basename(name), 'palette' if pal else 'no palette' if idx is not None else '')
