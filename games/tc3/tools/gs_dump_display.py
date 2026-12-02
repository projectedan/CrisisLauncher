"""The display registers (what the two read-out circuits show, and how they are mixed) at a VSync of a .gs dump.
   python -I tools/gs_dump_display.py <dump.gs> [vsync index, negative = from the end; default -1]"""
import struct, sys

path = sys.argv[1]; want = int(sys.argv[2]) if len(sys.argv) > 2 else -1
regs, count = [], 0
with open(path, 'rb', buffering=8 << 20) as f:
    crc, hsize = struct.unpack('<II', f.read(8)); head = f.read(hsize)
    f.seek(struct.unpack_from('<I', head, 4)[0], 1)
    last = f.read(8192)          # the registers saved with the dump's start state
    while True:
        t = f.read(1)
        if not t: break
        t = t[0]
        if t == 0:
            _, length = struct.unpack('<BI', f.read(5)); f.seek(length, 1)
        elif t == 1:
            f.read(1); regs.append(last); count += 1
        elif t == 2: f.read(4)
        elif t == 3: last = f.read(8192)
        else: break
r = regs[want]
def q(off): return struct.unpack_from('<Q', r, off)[0]
pmode, smode2 = q(0x00), q(0x20)
print(f'{count} vsyncs; registers at vsync {want if want >= 0 else count + want}')
print(f'PMODE {pmode:#x}: circuit1 {"on" if pmode & 1 else "off"}, circuit2 {"on" if pmode & 2 else "off"}, MMOD={(pmode >> 5) & 1} (0 = alpha of circuit 1, 1 = ALP), '
      f'AMOD={(pmode >> 6) & 1}, SLBG={(pmode >> 7) & 1} (0 = mix with circuit 2, 1 = with background), ALP={(pmode >> 8) & 255}')
print(f'SMODE2 {smode2:#x}: interlace={smode2 & 1} field/frame={(smode2 >> 1) & 1} (1 = frame mode)')
for n, fb, disp in ((1, 0x70, 0x80), (2, 0x90, 0xA0)):
    a, b = q(fb), q(disp)
    print(f'DISPFB{n} {a:#x}: fbp={a & 0x1FF:#x} (block {(a & 0x1FF) * 32:#x}) fbw={(a >> 9) & 63} psm={(a >> 15) & 31:#x} dbx={(a >> 32) & 2047} dby={(a >> 43) & 2047}')
    print(f'DISPLAY{n} {b:#x}: dx={b & 4095} dy={(b >> 12) & 2047} magh={((b >> 23) & 15) + 1} magv={((b >> 27) & 3) + 1} dw={((b >> 32) & 4095) + 1} dh={((b >> 44) & 2047) + 1}')
print(f'BGCOLOR {q(0xE0):#x}')
