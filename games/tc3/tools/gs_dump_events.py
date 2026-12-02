"""The order of texture uploads and textured draws in one frame of a .gs dump (as written by TC3_GS_DUMP): which
VRAM address each upload goes to and which texture each draw samples, in the order the GS receives them.
   python -I tools/gs_dump_events.py <dump.gs> <vsync index, negative = from the end> [dbp/tbp filter in hex]"""
import struct, sys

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
                path_id, length = struct.unpack('<BI', f.read(5))
                data = f.read(length)
                if len(data) < length: break
                cur.append((path_id, data))
            elif t == 1:
                f.read(1); out.append(cur); cur = []
            elif t == 2: f.read(4)
            elif t == 3: f.read(8192)
            else: break
    return out

fr = frames(sys.argv[1])
index = int(sys.argv[2])
only = int(sys.argv[3], 16) if len(sys.argv) > 3 else None
frame = fr[index]
print(f'{len(fr)} vsyncs; frame {index if index >= 0 else len(fr) + index}: {len(frame)} transfers, {sum(len(d) for _, d in frame)} bytes')
events, state = [], {'dbp': None, 'wh': None, 'tex': None}
def reg(r, v, path_id):
    if r == 0x50: state['dbp'] = ((v >> 32) & 0x3FFF, (v >> 56) & 63)
    elif r == 0x52: state['wh'] = (v & 4095, (v >> 32) & 4095)
    elif r in (0x06, 0x07): state['tex'] = (v & 0x3FFF, (v >> 20) & 63, (v >> 37) & 0x3FFF)
    elif r == 0x00: state['prim'] = v
for path_id, body in frame:
    at = 0
    while at + 16 <= len(body):
        lo, hi = struct.unpack_from('<QQ', body, at); at += 16
        nloop, eop, pre, prim, flg, nreg = lo & 0x7FFF, (lo >> 15) & 1, (lo >> 46) & 1, (lo >> 47) & 0x7FF, (lo >> 58) & 3, (lo >> 60) or 16
        regs = [(hi >> (4 * i)) & 15 for i in range(nreg)]
        if pre: state['prim'] = prim
        if flg == 0:
            kicks = 0
            for _ in range(nloop):
                for r in regs:
                    if at + 16 > len(body): break
                    a, b = struct.unpack_from('<QQ', body, at); at += 16
                    if r == 0x0E: reg(b & 0xFF, a, path_id)
                    elif r in (4, 5): kicks += 1
            if kicks and state.get('prim', 0) & 16 and state['tex']:
                events.append(('draw', path_id, state['tex'], kicks))
        elif flg == 1:
            for _ in range(nloop):
                for r in regs:
                    if at + 8 > len(body): break
                    v, = struct.unpack_from('<Q', body, at); at += 8
                    reg(r, v, path_id)
            at = (at + 15) & ~15
        else:
            events.append(('upload', path_id, state['dbp'], state['wh'], nloop))
            at += nloop * 16
# compress runs
last, run = None, 0
def flush():
    if last is None: return
    kind = last[0]
    if kind == 'upload':
        _, p, dbp, wh, n = last
        print(f'  path{p} upload to dbp={dbp[0]:#x} psm={dbp[1]:#x} {wh[0]}x{wh[1]} ({n} qwords)' + (f'   x{run}' if run > 1 else ''))
    else:
        _, p, tex, k = last
        print(f'  path{p} draw   tbp={tex[0]:#x} psm={tex[1]:#x} cbp={tex[2]:#x}, {k} vertices' + (f'   x{run}' if run > 1 else ''))
for e in events:
    key = e[2][0] if e[0] == 'upload' and e[2] else (e[2][0] if e[0] == 'draw' else None)
    if only is not None and key != only: continue
    if e == last: run += 1
    else:
        flush(); last, run = e, 1
flush()
