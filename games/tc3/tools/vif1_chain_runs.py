"""How the rebuilt path's batches sit in a dumped VIF1 chain (logs/chain_<n>.bin): lengths of uninterrupted runs of
the four-stream batch shape, and what interrupts them. Decides whether the batches can be spread over threads.
   python -I tools/vif1_chain_runs.py <chain.bin> [more]"""
import collections, struct, sys

HARMLESS = {0, 1, 2, 3, 4, 5, 7, 0x10, 0x11, 0x13, 0x20, 0x30, 0x31}   # change VIF registers only
NAMES = {0x14: 'MSCAL', 0x15: 'MSCALF', 0x17: 'MSCNT', 0x4A: 'MPG', 0x50: 'DIRECT', 0x51: 'DIRECTHL', 6: 'MSKPATH3'}
for path in sys.argv[1:]:
    data = open(path, 'rb').read()
    pos, cycle = 0, 0x0101
    pending = []          # non-harmless codes since the last program start
    runs, run, vertsInRun = [], 0, 0
    breakers = collections.Counter()
    verts = 0
    while pos + 4 <= len(data):
        cmd, = struct.unpack_from('<I', data, pos); pos += 4
        op, num, imm = (cmd >> 24) & 0x7F, (cmd >> 16) & 0xFF, cmd & 0xFFFF
        if op & 0x60 == 0x60:
            vn, vl = (op >> 2) & 3, op & 3
            bits = 16 if (vn, vl) == (3, 3) else (vn + 1) * (32, 16, 8, 16)[vl]
            n = num or 256
            cl, wl = (cycle & 0xFF) or 1, (cycle >> 8) or 1
            source = n if cl >= wl else (n // wl) * cl + min(n % wl, cl)
            pending.append((op & 0x7F, imm, n, cycle)); pos += (source * ((bits + 7) // 8) + 3) & ~3
        elif op == 0x20: pos += 4
        elif op in (0x30, 0x31): pos += 16
        elif op == 0x4A: pending.append(('MPG',)); pos += (num or 256) * 8
        elif op in (0x50, 0x51): pending.append((NAMES[op],)); pos += (imm or 65536) * 16
        elif op == 1: cycle = imm
        elif op in (0x14, 0x15, 0x17):
            p = pending; pending = []
            batch = (op == 0x17 and len(p) == 4 and all(len(x) == 4 and x[3] == 0x0103 for x in p)
                     and p[0][0] == 0x6C and p[0][1] & 0xBFFF == 0x8000 and p[0][2] == 1
                     and p[1][0] == 0x78 and p[1][1] & 0xBFFF == 0x8001
                     and p[2][0] == 0x74 and p[2][1] & 0xBFFF == 0x8002 and p[2][2] == p[1][2]
                     and p[3][0] == 0x6E and p[3][1] == 0xC003 and p[3][2] == p[1][2] and 2 <= p[1][2] <= 80)
            if batch:
                run += 1; vertsInRun += p[1][2]; verts += p[1][2]
            else:
                if run: runs.append((run, vertsInRun))
                run = vertsInRun = 0
                kinds = [x[0] if isinstance(x[0], str) else 'UNPACK' for x in p]
                breakers[NAMES[op] + (' after ' + '+'.join(sorted(set(kinds))) if kinds else ' alone')] += 1
        elif op not in HARMLESS: pending.append((NAMES.get(op, hex(op)),))
    if run: runs.append((run, vertsInRun))
    total = sum(r for r, _ in runs)
    print(f'{path}: {total} batches ({verts} vertices) in {len(runs)} runs; mean run {total / max(1, len(runs)):.1f} batches')
    for limit in (1, 2, 4, 8, 16, 32, 64, 128, 256):
        inside = sum(r for r, _ in runs if r >= limit)
        print(f'  in runs of {limit:3d} or more: {inside * 100 / max(1, total):5.1f}% of batches ({sum(1 for r, _ in runs if r >= limit)} runs)')
    print('  what ends a run:', ', '.join(f'{k} x{n}' for k, n in breakers.most_common(8)))
