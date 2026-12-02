"""Print the GIF tags of the packets around image uploads in one VSync of a .gs dump.
   python -I tools/gs_dump_packets.py <file.gs> <vsync> [context packets]"""
import struct, sys
path, want = sys.argv[1], int(sys.argv[2])
ctx = int(sys.argv[3]) if len(sys.argv) > 3 else 2
NAMES = {0x50: 'BITBLTBUF', 0x51: 'TRXPOS', 0x52: 'TRXREG', 0x53: 'TRXDIR', 0x3F: 'TEXFLUSH', 0x06: 'TEX0_1', 0x07: 'TEX0_2'}

def describe(data):
    out, at, n, image = [], 0, len(data), False
    while at + 16 <= n:
        lo, hi = struct.unpack_from('<QQ', data, at); at += 16
        nloop, eop, flg, nreg = lo & 0x7FFF, (lo >> 15) & 1, (lo >> 58) & 3, ((lo >> 60) & 15) or 16
        regs = [(hi >> (4 * i)) & 15 for i in range(nreg)]
        left = (n - at) // 16
        if flg == 0:
            need = nloop * nreg
            text = f'PACKED nloop={nloop} nreg={nreg} eop={eop} need={need}qw left={left}qw'
            for i in range(min(need, left)):
                if regs[i % nreg] == 0xE:
                    value, addr = struct.unpack_from('<QQ', data, at + 16 * i)
                    if (addr & 0xFF) in NAMES: text += f'\n        {NAMES[addr & 0xFF]}={value:#x}'
            at += need * 16
        elif flg == 1:
            need = (nloop * nreg + 1) // 2
            text = f'REGLIST nloop={nloop} nreg={nreg} eop={eop} need={need}qw left={left}qw'
            at += need * 16
        else:
            text = f'IMAGE nloop={nloop} eop={eop} left={left}qw' + ('  <-- more data in tag than in packet' if nloop > left else '')
            at += nloop * 16; image = True
        out.append(text)
    if at != n: out.append(f'(packet ends {"short of" if at > n else "past"} the last tag by {abs(at - n) // 16} qw)')
    return out, image

with open(path, 'rb', buffering=8 << 20) as f:
    crc, hsize = struct.unpack('<II', f.read(8)); head = f.read(hsize)
    f.seek(struct.unpack_from('<I', head, 4)[0] + 8192, 1)
    vs = 0; packets = []
    while vs <= want:
        t = f.read(1)
        if not t: break
        t = t[0]
        if t == 0:
            _, length = struct.unpack('<BI', f.read(5))
            if vs == want: packets.append(f.read(length))
            else: f.seek(length, 1)
        elif t == 1: f.read(1); vs += 1
        elif t == 2: f.read(4)
        elif t == 3: f.read(8192)
described = [describe(p) for p in packets]
show = set()
for i, (_, image) in enumerate(described):
    if image: show.update(range(max(0, i - ctx), min(len(packets), i + ctx + 1)))
print(f'vsync {want}: {len(packets)} packets; showing those around image data')
for i in sorted(show):
    print(f'  packet {i}: {len(packets[i]) // 16} qw')
    for line in described[i][0][:8]: print('      ' + line)
