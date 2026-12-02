# Lists what a dumped VIF1 chain (logs\ring_*.bin, logs\chain_*.bin) is made of: the commands between program
# starts, as patterns with counts, so the frame's structure (objects, batches, state uploads) can be read.
# Usage: python -I tools\chain_structure.py <chain.bin> [--dump first[:count]]
import struct
import sys
from collections import Counter

NAMES = {0x00: 'NOP', 0x01: 'STCYCL', 0x02: 'OFFSET', 0x03: 'BASE', 0x04: 'ITOP', 0x05: 'STMOD', 0x06: 'MSKPATH3',
         0x07: 'MARK', 0x10: 'FLUSHE', 0x11: 'FLUSH', 0x13: 'FLUSHA', 0x14: 'MSCAL', 0x15: 'MSCALF', 0x17: 'MSCNT',
         0x20: 'STMASK', 0x30: 'STROW', 0x31: 'STCOL', 0x4A: 'MPG', 0x50: 'DIRECT', 0x51: 'DIRECTHL'}


def parse(data):
    """Yields (offset, text, kind) per VIF code, following the runtime's reader (ps2_vif1_interpreter.cpp)."""
    pos, n, cl, wl = 0, len(data), 1, 1
    while pos + 4 <= n:
        at = pos
        code, = struct.unpack_from('<I', data, pos)
        pos += 4
        cmd, num, imm = (code >> 24) & 0x7F, (code >> 16) & 0xFF, code & 0xFFFF
        if cmd == 0x01:
            cl, wl = imm & 0xFF, imm >> 8
            yield at, 'STCYCL cl=%d wl=%d' % (cl, wl), 'state'
        elif cmd in (0x50, 0x51):
            qw = imm or 65536
            qw = min(qw, (n - pos) // 16)
            yield at, '%s %d qw' % (NAMES[cmd], qw), 'direct'
            pos += qw * 16
        elif cmd in (0x30, 0x31):
            yield at, NAMES[cmd], 'state'
            pos += 16
        elif cmd == 0x20:
            yield at, 'STMASK %08x' % struct.unpack_from('<I', data, pos)[0], 'state'
            pos += 4
        elif cmd == 0x4A:
            count = num or 256
            yield at, 'MPG at 0x%x, %d' % (imm * 8, count), 'mpg'
            pos += count * 8
        elif cmd in (0x14, 0x15):
            yield at, '%s 0x%x' % (NAMES[cmd], imm * 8), 'run'
        elif cmd == 0x17:
            yield at, 'MSCNT', 'run'
        elif (cmd & 0x60) == 0x60:
            vn, vl, count = (cmd >> 2) & 3, cmd & 3, num or 256
            c, w = cl or 1, wl or 1
            in_stream = count if c >= w else c * (count // w) + min(count % w, c)
            bits = 16 if (vl == 3 and vn == 3) else (vn + 1) * (32 >> vl if vl != 3 else 16)
            size = (in_stream * ((bits + 7) // 8) + 3) & ~3
            name = 'V%d-%d' % (vn + 1, 5 if (vl == 3 and vn == 3) else 32 >> vl)
            text = 'UNPACK %s%s to %s0x%x%s' % (name, ' mask' if cmd & 0x10 else '', 'tops+' if imm & 0x8000 else '',
                                             imm & 0x3FF, ' unsigned' if imm & 0x4000 else '')
            yield at, text + ' x%d' % count, 'unpack'
            pos += size
        elif cmd in NAMES:
            yield at, '%s 0x%x' % (NAMES[cmd], imm), 'state' if cmd != 0 else 'nop'
        else:
            yield at, 'unknown %02x' % cmd, 'nop'


def main():
    path = sys.argv[1]
    data = open(path, 'rb').read()
    codes = list(parse(data))
    if '--dump' in sys.argv:
        spec = sys.argv[sys.argv.index('--dump') + 1].split(':')
        first, count = int(spec[0]), int(spec[1]) if len(spec) > 1 else 60
        for at, text, kind in codes[first:first + count]:
            print('%8x  %s' % (at, text))
        return
    if '--at' in sys.argv:   # --at <offset>[:count]: the codes from that byte offset on (a little before it too)
        spec = sys.argv[sys.argv.index('--at') + 1].split(':')
        offset, count = int(spec[0], 0), int(spec[1]) if len(spec) > 1 else 40
        first = next(i for i, c in enumerate(codes) if c[0] >= offset)
        for at, text, kind in codes[max(first - 12, 0):first + count]:
            print('%s%8x  %s' % ('>' if at == offset else ' ', at, text))
        return
    print('%s: %d bytes, %d VIF codes' % (path, len(data), len(codes)))
    # one "batch" = everything up to and including a program start; its pattern drops the counts of unpacks
    patterns, runs, batch, kinds = Counter(), Counter(), [], Counter()
    first_seen = {}
    index = 0
    for number, (at, text, kind) in enumerate(codes):
        kinds[kind] += 1
        if kind == 'nop':
            continue
        if kind == 'unpack':
            text = text.rsplit(' x', 1)[0] + (' x' + text.rsplit(' x', 1)[1] if int(text.rsplit(' x', 1)[1]) in (18,) else ' xN')
        if kind == 'direct':
            text = text.split(' ')[0]
        batch.append(text)
        if kind == 'run':
            key = ' | '.join(batch)
            patterns[key] += 1
            first_seen.setdefault(key, (index, number))
            runs[text] += 1
            batch = []
            index += 1
    print('codes by kind:', dict(kinds))
    print('program starts:', index)
    for text, count in runs.most_common():
        print('  %6d  %s' % (count, text))
    print('batch patterns (commands since the previous program start), most frequent first:')
    for key, count in patterns.most_common(40):
        print('  %6d  first batch %d (code %d)  %s' % (count, first_seen[key][0], first_seen[key][1], key))
    print('  ... %d patterns in all' % len(patterns))
    if batch:
        print('after the last program start:', ' | '.join(batch))


main()
