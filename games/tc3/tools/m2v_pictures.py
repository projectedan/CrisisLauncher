"""List the headers of an MPEG-2 video elementary stream: sequence and GOP headers (closed_gop / broken_link)
and every picture's type and display number, in coded order.
   python -I tools/m2v_pictures.py <file.m2v> [more files]"""
import sys

for path in sys.argv[1:]:
    data = open(path, 'rb').read()
    out, counts = [], {'I': 0, 'P': 0, 'B': 0}
    i = data.find(b'\x00\x00\x01')
    while i >= 0 and i + 8 <= len(data):
        code = data[i + 3]
        if code == 0xB3:
            rate = data[i + 7] & 0x0F
            width = (data[i + 4] << 4) | (data[i + 5] >> 4)
            height = ((data[i + 5] & 0x0F) << 8) | data[i + 6]
            out.append(f'SEQ {width}x{height} rate_code {rate}')
        elif code == 0xB8:
            bits = int.from_bytes(data[i + 4:i + 8], 'big')
            closed, broken = (bits >> 6) & 1, (bits >> 5) & 1
            out.append(f'GOP closed={closed} broken_link={broken}')
        elif code == 0x00:
            temporal = (data[i + 4] << 2) | (data[i + 5] >> 6)
            kind = {1: 'I', 2: 'P', 3: 'B'}.get((data[i + 5] >> 3) & 7, '?')
            counts[kind] = counts.get(kind, 0) + 1
            out.append(f'{kind}{temporal}')
        elif code == 0xB7:
            out.append('END')
        i = data.find(b'\x00\x00\x01', i + 3)
    print(f'{path}: {len(data)} bytes, pictures {sum(counts.values())} ({counts})')
    print('  ' + ' '.join(out))
