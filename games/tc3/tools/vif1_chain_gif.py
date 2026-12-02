"""The GIF packets a dumped VIF1 chain sends with DIRECT / DIRECTHL (menus and 2D draw this way, with no VU1
program): each packet's tags, register writes and vertices, readable.
   python -I tools/vif1_chain_gif.py <chain.bin> [first packet] [packets to list]"""
import struct, sys

REG = {0x00: 'PRIM', 0x01: 'RGBAQ', 0x02: 'ST', 0x03: 'UV', 0x04: 'XYZF2', 0x05: 'XYZ2', 0x06: 'TEX0_1', 0x07: 'TEX0_2', 0x08: 'CLAMP_1',
       0x09: 'CLAMP_2', 0x0A: 'FOG', 0x0C: 'XYZF3', 0x0D: 'XYZ3', 0x14: 'TEX1_1', 0x15: 'TEX1_2', 0x16: 'TEX2_1', 0x17: 'TEX2_2',
       0x18: 'XYOFFSET_1', 0x19: 'XYOFFSET_2', 0x1A: 'PRMODECONT', 0x1B: 'PRMODE', 0x1C: 'TEXCLUT', 0x22: 'SCANMSK', 0x34: 'MIPTBP1_1',
       0x3B: 'TEXA', 0x3D: 'FOGCOL', 0x3F: 'TEXFLUSH', 0x40: 'SCISSOR_1', 0x41: 'SCISSOR_2', 0x42: 'ALPHA_1', 0x43: 'ALPHA_2', 0x44: 'DIMX',
       0x45: 'DTHE', 0x46: 'COLCLAMP', 0x47: 'TEST_1', 0x48: 'TEST_2', 0x49: 'PABE', 0x4A: 'FBA_1', 0x4C: 'FRAME_1', 0x4D: 'FRAME_2',
       0x4E: 'ZBUF_1', 0x4F: 'ZBUF_2', 0x50: 'BITBLTBUF', 0x51: 'TRXPOS', 0x52: 'TRXREG', 0x53: 'TRXDIR', 0x54: 'HWREG'}
PRIMS = ('point', 'line', 'linestrip', 'tri', 'tristrip', 'trifan', 'sprite', '?')

def describe(reg, v):
    if reg == 0x00:
        return f'PRIM {PRIMS[v & 7]}{" tex" if v & 16 else ""}{" fog" if v & 32 else ""}{" blend" if v & 64 else ""}{" uv" if v & 256 else " st"}{" ctx2" if v & 512 else ""}'
    if reg in (0x06, 0x07):
        return (f'{REG[reg]} tbp={v & 0x3FFF:#x} tbw={(v >> 14) & 63} psm={(v >> 20) & 63:#x} {1 << ((v >> 26) & 15)}x{1 << ((v >> 30) & 15)}'
                f' tcc={(v >> 34) & 1} tfx={(v >> 35) & 3} cbp={(v >> 37) & 0x3FFF:#x}')
    if reg in (0x08, 0x09):
        return f'{REG[reg]} wms={v & 3} wmt={(v >> 2) & 3} minu={(v >> 4) & 1023} maxu={(v >> 14) & 1023} minv={(v >> 24) & 1023} maxv={(v >> 34) & 1023}'
    if reg == 0x03:
        return f'UV {(v & 0x3FFF) / 16:.2f},{((v >> 16) & 0x3FFF) / 16:.2f}'
    if reg == 0x02:
        s, t = struct.unpack('<ff', struct.pack('<Q', v))
        return f'ST {s:.5f},{t:.5f}'
    if reg == 0x01:
        q, = struct.unpack('<f', struct.pack('<I', v >> 32))
        return f'RGBAQ {v & 255},{(v >> 8) & 255},{(v >> 16) & 255},{(v >> 24) & 255} q={q:.5f}'
    if reg in (0x04, 0x05, 0x0C, 0x0D):
        return f'{REG[reg]} {(v & 0xFFFF) / 16:.1f},{((v >> 16) & 0xFFFF) / 16:.1f} z={(v >> 32) & 0xFFFFFFFF:#x}'
    if reg in (0x42, 0x43):
        return f'{REG[reg]} a={v & 3} b={(v >> 2) & 3} c={(v >> 4) & 3} d={(v >> 6) & 3} fix={(v >> 32) & 255}'
    if reg == 0x50:
        return f'BITBLTBUF dbp={(v >> 32) & 0x3FFF:#x} dbw={(v >> 46) & 63} dpsm={(v >> 56) & 63:#x}'
    if reg == 0x51:
        return f'TRXPOS dst {(v >> 32) & 2047},{(v >> 48) & 2047}'
    if reg == 0x52:
        return f'TRXREG {v & 4095}x{(v >> 32) & 4095}'
    return f'{REG.get(reg, hex(reg))} {v:#x}'

data = open(sys.argv[1], 'rb').read()
first = int(sys.argv[2]) if len(sys.argv) > 2 else 0
show = int(sys.argv[3]) if len(sys.argv) > 3 else 40
pos, packet = 0, 0
while pos + 4 <= len(data):
    cmd, = struct.unpack_from('<I', data, pos); pos += 4
    op, num, imm = (cmd >> 24) & 0x7F, (cmd >> 16) & 0xFF, cmd & 0xFFFF
    if op in (0x50, 0x51):
        size = (imm or 65536) * 16
        body = data[pos:pos + size]; pos += size
        if first <= packet < first + show:
            out, at = [], 0
            while at + 16 <= len(body):
                lo, hi = struct.unpack_from('<QQ', body, at); at += 16
                nloop, eop, pre, prim, flg, nreg = lo & 0x7FFF, (lo >> 15) & 1, (lo >> 46) & 1, (lo >> 47) & 0x7FF, (lo >> 58) & 3, (lo >> 60) or 16
                regs = [(hi >> (4 * i)) & 15 for i in range(nreg)]
                if pre: out.append(describe(0, prim))
                if flg == 0:
                    for _ in range(nloop):
                        for r in regs:
                            if at + 16 > len(body): break
                            a, b = struct.unpack_from('<QQ', body, at); at += 16
                            if r == 0x0E: out.append(describe(b & 0xFF, a))
                            elif r == 0x01:
                                q, = struct.unpack('<f', struct.pack('<I', b & 0xFFFFFFFF))
                                out.append(f'RGBA {a & 255},{(a >> 32) & 255},{b & 255},{(b >> 32) & 255}')
                            elif r == 0x02:
                                s, t, q = struct.unpack('<fff', struct.pack('<QI', a, b & 0xFFFFFFFF))
                                out.append(f'STQ {s:.5f},{t:.5f},{q:.5f}')
                            elif r == 0x03: out.append(f'UV {(a & 0x3FFF) / 16:.2f},{((a >> 32) & 0x3FFF) / 16:.2f}')
                            elif r in (0x04, 0x05): out.append(f'XYZ {(a & 0xFFFF) / 16:.1f},{((a >> 32) & 0xFFFF) / 16:.1f} z={b & 0xFFFFFFFF:#x}{" nokick" if (b >> 47) & 1 else ""}')
                            else: out.append(f'reg{r:x} {a:#x} {b:#x}')
                elif flg == 1:
                    for _ in range(nloop):
                        for r in regs:
                            if at + 8 > len(body): break
                            v, = struct.unpack_from('<Q', body, at); at += 8
                            out.append(describe(r, v))
                    at = (at + 15) & ~15
                else:
                    out.append(f'IMAGE {nloop} qwords'); at += nloop * 16
                if eop: break
            print(f'#{packet} ({size // 16} qw): ' + ' | '.join(out))
        packet += 1
    elif op & 0x60 == 0x60:
        pass  # not expected in a menu chain; sizes need the cycle, see vif1_chain_scan.py
    elif op == 0x20: pos += 4
    elif op in (0x30, 0x31): pos += 16
    elif op == 0x4A: pos += (num or 256) * 8
print(f'{packet} DIRECT packets')
