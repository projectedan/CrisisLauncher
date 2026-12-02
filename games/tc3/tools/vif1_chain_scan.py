"""Read a VIF1 chain as the worker receives it (TC3_VIF1_CHAIN_DUMP=<n>, logs/chain_<n>.bin) and show how the game
draws: the VIF codes that lead up to each VU1 program start, grouped by shape.
   python -I tools/vif1_chain_scan.py <chain.bin> [commands to list from the start]"""
import collections, hashlib, struct, sys

NAMES = {0: 'NOP', 1: 'STCYCL', 2: 'OFFSET', 3: 'BASE', 4: 'ITOP', 5: 'STMOD', 6: 'MSKPATH3', 7: 'MARK', 0x10: 'FLUSHE', 0x11: 'FLUSH',
         0x13: 'FLUSHA', 0x14: 'MSCAL', 0x15: 'MSCALF', 0x17: 'MSCNT', 0x20: 'STMASK', 0x30: 'STROW', 0x31: 'STCOL', 0x4A: 'MPG',
         0x50: 'DIRECT', 0x51: 'DIRECTHL'}
data = open(sys.argv[1], 'rb').read()
show = int(sys.argv[2]) if len(sys.argv) > 2 else 0
pos, listed, cycle = 0, 0, 0x0101
group, shapes, examples = [], collections.Counter(), {}
ops, vertices, unpackBytes, directBytes = collections.Counter(), collections.Counter(), 0, 0
masks = collections.Counter()
program, programBytes = '?', b''
while pos + 4 <= len(data):
    at = pos
    cmd, = struct.unpack_from('<I', data, pos); pos += 4
    op, num, imm = (cmd >> 24) & 0x7F, (cmd >> 16) & 0xFF, cmd & 0xFFFF
    text, key = None, None
    if op & 0x60 == 0x60:
        vn, vl = (op >> 2) & 3, op & 3
        bits = 16 if (vn, vl) == (3, 3) else (vn + 1) * (32, 16, 8, 16)[vl]
        n = num or 256
        cl, wl = (cycle & 0xFF) or 1, (cycle >> 8) or 1
        source = n if cl >= wl else (n // wl) * cl + min(n % wl, cl)
        size = (source * ((bits + 7) // 8) + 3) & ~3
        key = f'UNPACK v{vn + 1}-{(32, 16, 8, 5)[vl]}{"m" if op & 0x10 else ""}@{imm & 0x3FF:#x}{"+T" if imm & 0x8000 else ""}{"u" if imm & 0x4000 else ""}'
        text = f'{key} num={n} cycle={cycle:#06x}  {data[pos:pos + 16].hex(" ", 4)}'
        group.append((key, n, at)); pos += size; unpackBytes += size
    elif op == 0x20:
        key = 'STMASK'; value, = struct.unpack_from('<I', data, pos); text = f'STMASK {value:#010x}'; masks[value] += 1
        group.append((key, 0, at)); pos += 4
    elif op in (0x30, 0x31):
        key = NAMES[op]; text = f'{key} {data[pos:pos + 16].hex(" ", 4)}'; group.append((key, 0, at)); pos += 16
    elif op == 0x4A:
        key = 'MPG'; body = data[pos:pos + (num or 256) * 8]
        program = hashlib.sha1((b'' if imm == 0 else programBytes) + body); programBytes = (b'' if imm == 0 else programBytes) + body
        program = f'{len(programBytes) // 8}i-' + program.hexdigest()[:6]
        text = f'MPG num={num or 256} addr={imm * 8:#x} -> program {program}'; group.append((key, 0, at)); pos += (num or 256) * 8
    elif op in (0x50, 0x51):
        qw = imm or 65536
        key = NAMES[op]; text = f'{key} qw={qw}'; group.append((key, 0, at)); pos += qw * 16; directBytes += qw * 16
    else:
        key = NAMES.get(op, f'op{op:#x}')
        if op == 1: cycle = imm
        text = f'{key} imm={imm:#x} num={num}'
        if op in (0x14, 0x15, 0x17):
            start = f'{key}{"" if op == 0x17 else f" {imm * 8:#x}"}'
            shape = f'[{program}] ' + ' '.join(g[0] for g in group if g[0] not in ('NOP', 'FLUSH', 'DIRECT', 'MPG', 'BASE', 'OFFSET', 'STCYCL')) + ' -> ' + start
            shapes[shape] += 1
            examples.setdefault(shape, group[0][2] if group else at)
            for g in group:
                if g[0].startswith('UNPACK'): vertices[(shape, g[1])] += 1
            group = []
        elif op != 0: group.append((key, imm, at))
    ops[key.split('@')[0]] += 1
    if listed < show:
        print(f'{at:#08x}  {text}'); listed += 1
print(f'{len(data)} bytes; unpack data {unpackBytes}, DIRECT data {directBytes}')
print('codes:', ', '.join(f'{k} {n}' for k, n in ops.most_common()))
print('STMASK values:', ', '.join(f'{k:#010x} x{n}' for k, n in masks.most_common(12)))
print('shapes (codes before each program start):')
for shape, n in shapes.most_common(25):
    sizes = sorted((k[1], c) for k, c in vertices.items() if k[0] == shape)
    span = f'  unpack nums {sizes[0][0]}..{sizes[-1][0]}' if sizes else ''
    print(f'{n:7d}  {shape}   (first at {examples[shape]:#x}){span}')
print('program loaded when the chain ends (the next chain starts with it):', program)
