"""Summarise a PCSX2 .gs dump written by tc3_gs_dump.cpp: bytes and transfers per block of VSyncs.
   python -I tools/gs_dump_info.py <file.gs> [vsyncs per row]"""
import struct, sys
path = sys.argv[1]
step = int(sys.argv[2]) if len(sys.argv) > 2 else 100
with open(path, 'rb', buffering=8 << 20) as f:
    crc, hsize = struct.unpack('<II', f.read(8))
    head = f.read(hsize)
    version, state_size, _, serial_size = struct.unpack_from('<4I', head)
    print(f'marker={crc:#x} state_version={version} state_size={state_size} serial={head[36:36+serial_size].decode()}')
    f.seek(state_size + 8192, 1)
    vs = n = size = big = 0
    dispfb = set()
    print(' vsyncs   MB/vsync  transfers/vsync  largest KB  dispfb2 FBPs')
    while True:
        t = f.read(1)
        if not t:
            break
        t = t[0]
        if t == 0:
            _, length = struct.unpack('<BI', f.read(5))
            f.seek(length, 1)
            n += 1; size += length; big = max(big, length)
        elif t == 1:
            f.read(1); vs += 1
            if vs % step == 0:
                print(f'{vs:7d}  {size/step/1e6:9.3f}  {n/step:15.1f}  {big/1e3:10.1f}  {sorted(dispfb)}')
                n = size = big = 0; dispfb = set()
        elif t == 2:
            f.read(4)
        elif t == 3:
            regs = f.read(8192)
            dispfb.add(struct.unpack_from('<Q', regs, 0x90)[0] & 0x1FF)
        else:
            print('unknown packet', t, 'at', f.tell()); break
print('total vsyncs', vs)
