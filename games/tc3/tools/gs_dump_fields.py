"""How does the game draw its fields? Per VSync of a .gs dump: XYOFFSET and SCISSOR values, FRAME targets, and the
display registers (SMODE2, DISPFB, DISPLAY).   python -I tools/gs_dump_fields.py <file.gs> <first vsync> <last vsync>"""
import struct, sys, collections
path, first, last = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])

def walk(data, out):
    at, n = 0, len(data)
    while at + 16 <= n:
        lo, hi = struct.unpack_from('<QQ', data, at); at += 16
        nloop, flg, nreg = lo & 0x7FFF, (lo >> 58) & 3, ((lo >> 60) & 15) or 16
        if flg == 0:
            regs = [(hi >> (4 * i)) & 15 for i in range(nreg)]
            for i in range(nloop * nreg):
                if at + 16 > n: return
                if regs[i % nreg] == 0xE:
                    value, addr = struct.unpack_from('<QQ', data, at)
                    if (addr & 0xFF) in (0x18, 0x19, 0x40, 0x41, 0x4C, 0x4D): out[(addr & 0xFF, value)] += 1
                at += 16
        elif flg == 1: at += ((nloop * nreg + 1) // 2) * 16
        else: at += nloop * 16

with open(path, 'rb', buffering=8 << 20) as f:
    crc, hsize = struct.unpack('<II', f.read(8)); head = f.read(hsize)
    f.seek(struct.unpack_from('<I', head, 4)[0] + 8192, 1)
    vs = 0; frame = collections.Counter(); regs = b'\0' * 8192
    while vs <= last:
        t = f.read(1)
        if not t: break
        t = t[0]
        if t == 0:
            _, length = struct.unpack('<BI', f.read(5))
            if vs >= first: walk(f.read(length), frame)
            else: f.seek(length, 1)
        elif t == 1:
            field = f.read(1)[0]
            if vs >= first:
                q = lambda o: struct.unpack_from('<Q', regs, o)[0]
                smode2, dfb2, disp2, pmode = q(0x20), q(0x90), q(0xA0), q(0)
                print(f'vsync {vs} field={field} PMODE={pmode:#x} SMODE2={smode2:#x} (INT={smode2&1} FFMD={(smode2>>1)&1}) '
                      f'DISPFB2 fbp={dfb2&0x1FF} dbx={(dfb2>>32)&0x7FF} dby={(dfb2>>43)&0x7FF} '
                      f'DISPLAY2 dx={disp2&0xFFF} dy={(disp2>>12)&0x7FF} magh={(disp2>>23)&15} magv={(disp2>>27)&3} dw={(disp2>>32)&0xFFF} dh={(disp2>>44)&0x7FF}')
                for (reg, value), count in sorted(frame.items()):
                    if reg in (0x18, 0x19): print(f'    XYOFFSET_{reg-0x17} ofx={(value&0xFFFF)/16:.4f} ofy={((value>>32)&0xFFFF)/16:.4f} (raw ofy {(value>>32)&0xFFFF:#x}) x{count}')
                    elif reg in (0x40, 0x41): print(f'    SCISSOR_{reg-0x3F} x {value&0x7FF}..{(value>>16)&0x7FF} y {(value>>32)&0x7FF}..{(value>>48)&0x7FF} x{count}')
                    else: print(f'    FRAME_{reg-0x4B} fbp={value&0x1FF} fbw={(value>>16)&0x3F} psm={(value>>24)&0x3F} x{count}')
            frame = collections.Counter(); vs += 1
        elif t == 2: f.read(4)
        elif t == 3: regs = f.read(8192)
        else: break
