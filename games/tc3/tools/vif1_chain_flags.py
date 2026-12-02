"""Which VU1 programs in dumped VIF1 chains read the MAC or status flags (FSEQ, FSAND, FSOR, FMEQ, FMAND, FMOR).
While any such instruction is anywhere in VU1 code memory the runtime runs every VU1 program on the slow, exact
interpreter (m_codeReadsMacStatus in ps2_vu1_core.cpp): no compiled code and no rebuilt path. Also follows VU1 code
memory through the chain to show for how many program starts such an instruction was resident.
   python -I tools/vif1_chain_flags.py <chain.bin> [more chains, in order]"""
import collections, hashlib, struct, sys

FLAG_OPS = {0x14: 'FSEQ', 0x16: 'FSAND', 0x17: 'FSOR', 0x18: 'FMEQ', 0x1A: 'FMAND', 0x1B: 'FMOR'}

def flag_reads(code, base=0):
    found = []
    for i in range(0, len(code) - 7, 8):
        lower, upper = struct.unpack_from('<II', code, i)
        if upper & 0x80000000: continue                     # I bit: the lower word is a float
        if (lower >> 25) in FLAG_OPS: found.append((base + i, FLAG_OPS[lower >> 25]))
    return found

memory = bytearray(0x4000)                                   # VU1 code memory, followed through the chains
for path in sys.argv[1:]:
    data = open(path, 'rb').read()
    pos, cycle = 0, 0x0101
    programs, starts, slow_starts = collections.OrderedDict(), 0, 0
    resident = bool(flag_reads(memory))
    while pos + 4 <= len(data):
        cmd, = struct.unpack_from('<I', data, pos); at = pos; pos += 4
        op, num, imm = (cmd >> 24) & 0x7F, (cmd >> 16) & 0xFF, cmd & 0xFFFF
        if op & 0x60 == 0x60:
            vn, vl = (op >> 2) & 3, op & 3
            bits = 16 if (vn, vl) == (3, 3) else (vn + 1) * (32, 16, 8, 16)[vl]
            n = num or 256; cl, wl = (cycle & 0xFF) or 1, (cycle >> 8) or 1
            source = n if cl >= wl else (n // wl) * cl + min(n % wl, cl)
            pos += (source * ((bits + 7) // 8) + 3) & ~3
        elif op == 0x20: pos += 4
        elif op in (0x30, 0x31): pos += 16
        elif op == 0x4A:
            n = (num or 256) * 8; body = data[pos:pos + n]; address = (imm * 8) & 0x3FFF
            memory[address:address + n] = body[:max(0, 0x4000 - address)]
            reads = flag_reads(body, address)
            key = (address, n // 8, hashlib.sha1(body).hexdigest()[:6])
            entry = programs.setdefault(key, [0, reads, at]); entry[0] += 1
            resident = bool(flag_reads(memory))
            pos += n
        elif op in (0x50, 0x51): pos += (imm or 65536) * 16
        else:
            if op == 1: cycle = imm
            if op in (0x14, 0x15, 0x17):
                starts += 1
                if resident: slow_starts += 1
    print(f'{path}: {len(data)} bytes, {starts} program starts, {slow_starts} with a flag-reading instruction in VU1 memory')
    for (address, pairs, sha), (count, reads, first) in programs.items():
        names = collections.Counter(name for _, name in reads)
        note = ('  READS FLAGS: ' + ', '.join(f'{k} x{v}' for k, v in names.items()) + f' (first at VU {reads[0][0]:#x})') if reads else ''
        print(f'   MPG {pairs:3d} pairs at {address:#06x}  sha {sha}  x{count}  first at {first:#x}{note}')
    left = flag_reads(memory)
    print('   VU1 memory when the chain ends:', f'{len(left)} flag-reading instructions, at ' + ', '.join(f'{a:#x} {n}' for a, n in left[:8]) if left else 'none')
