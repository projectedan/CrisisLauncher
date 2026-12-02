r"""SHA-256 of each section of PE files, side by side (the link time stamp in the header differs between links; the
sections hold the code and data).
    python -I pe_sections.py <a.dll> <b.dll> [...]"""
import hashlib, struct, sys


def sections(path):
    data = open(path, 'rb').read()
    pe = struct.unpack_from('<I', data, 0x3C)[0]
    n = struct.unpack_from('<H', data, pe + 6)[0]
    opt = struct.unpack_from('<H', data, pe + 20)[0]
    out = {}
    for i in range(n):
        s = pe + 24 + opt + 40 * i
        name = data[s:s + 8].rstrip(b'\0').decode()
        vsize, vaddr, rsize, rptr = struct.unpack_from('<IIII', data, s + 8)
        out[name] = (vsize, hashlib.sha256(data[rptr:rptr + min(rsize, vsize)]).hexdigest()[:16])
    return out


all_s = [sections(p) for p in sys.argv[1:]]
names = sorted(set().union(*all_s))
for name in names:
    row = [s.get(name, (0, '-')) for s in all_s]
    same = len(set(r[1] for r in row)) == 1
    print('%-8s %s  %s' % (name, '  '.join('%10d %s' % r for r in row), 'same' if same else 'DIFFERENT'))
