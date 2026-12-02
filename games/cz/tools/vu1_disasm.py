"""Disassemble a VU1 code image (16 KB, as saved to logs/vu_misses/ by TC3_VU_INTERPRETED_PROFILE), with the
execution counts from logs/vu_interpreted_profile.txt beside each pair when given. Names come from
third_party/vu1_codegen/vu1_recomp.py (the same decoder the native generator uses).
   python -I tools/vu1_disasm.py <image.bin> [from hex] [to hex] [profile.txt]"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'third_party' / 'vu1_codegen'))
import vu1_recomp as v  # noqa: E402

image = open(sys.argv[1], 'rb').read()
lo = int(sys.argv[2], 16) if len(sys.argv) > 2 else 0
hi = int(sys.argv[3], 16) if len(sys.argv) > 3 else len(image)
counts = {}
if len(sys.argv) > 4:
    for line in open(sys.argv[4]):
        f = line.split()
        if f[0] == '1':
            counts[int(f[1], 16)] = counts.get(int(f[1], 16), 0) + int(f[6])


def dest(i):
    d = v.DEST(i)
    return ''.join(c for n, c in zip((8, 4, 2, 1), 'xyzw') if d & n)


def s11(i):
    x = i & 0x7FF
    return x - 0x800 if x & 0x400 else x


def upper_text(u):
    name = v.upper_name(u)
    op = u & 0x3F
    fd, fs, ft = v.FD(u), v.FS(u), v.FT(u)
    if name == 'NOP':
        return 'NOP'
    if op < 0x3C:
        if op < 0x1C:
            return f'{name}.{dest(u)} vf{fd}, vf{fs}, vf{ft}{"xyzw"[op & 3]}'
        if name.endswith('q') or name.endswith('i'):
            return f'{name}.{dest(u)} vf{fd}, vf{fs}, {name[-1].upper()}'
        return f'{name}.{dest(u)} vf{fd}, vf{fs}, vf{ft}'
    sp = v.upper_special(u)
    if sp == 0x2F or sp == 0x30:
        return name
    if sp == 0x1F:
        return f'{name} vf{fs}xyz, vf{ft}w'
    if 0x10 <= sp <= 0x17 or sp == 0x1D:
        return f'{name}.{dest(u)} vf{ft}, vf{fs}'
    if sp <= 0x0F or 0x18 <= sp <= 0x1B:
        return f'{name}.{dest(u)} ACC, vf{fs}, vf{ft}{"xyzw"[sp & 3]}'
    return f'{name}.{dest(u)} ACC, vf{fs}, vf{ft}'


def lower_text(l, pc):
    name = v.lower_name(l)
    if name == 'NOP':
        return 'NOP'
    op = (l >> 25) & 0x7F
    it, is_, id_ = v.VIT(l), v.VIS(l), v.VID(l)
    ft, fs = v.FT(l), v.FS(l)
    target = lambda: '0x%04x' % ((pc + 8 + s11(l) * 8) & 0x3FFF)
    if name in ('LQ',):
        return f'LQ.{dest(l)} vf{ft}, {s11(l)}(vi{is_})'
    if name in ('SQ',):
        return f'SQ.{dest(l)} vf{fs}, {s11(l)}(vi{it})'
    if name in ('ILW', 'ISW'):
        return f'{name}.{dest(l)} vi{it}, {s11(l)}(vi{is_})'
    if name in ('IADDIU', 'ISUBIU'):
        imm = ((l >> 10) & 0x7800) | (l & 0x7FF)
        return f'{name} vi{it}, vi{is_}, 0x{imm:x}'
    if 0x10 <= op <= 0x1C:
        if name in ('FSAND', 'FSOR', 'FSEQ', 'FSSET'):
            imm = ((l >> 10) & 0x800) | (l & 0x7FF)
        else:
            imm = l & 0xFFFFFF
        return f'{name} vi{it}, 0x{imm:x}' if name not in ('FCSET', 'FSSET') else f'{name} 0x{imm:x}'
    if name in ('B',):
        return f'B {target()}'
    if name in ('BAL',):
        return f'BAL vi{it}, {target()}'
    if name in ('JR',):
        return f'JR vi{is_}'
    if name in ('JALR',):
        return f'JALR vi{it}, vi{is_}'
    if name.startswith('IB'):
        if name in ('IBEQ', 'IBNE'):
            return f'{name} vi{it}, vi{is_}, {target()}'
        return f'{name} vi{is_}, {target()}'
    if name in ('IADD', 'ISUB', 'IAND', 'IOR'):
        return f'{name} vi{id_}, vi{is_}, vi{it}'
    if name == 'IADDI':
        imm = (l >> 6) & 0x1F
        imm = imm - 32 if imm & 0x10 else imm
        return f'IADDI vi{it}, vi{is_}, {imm}'
    if name in ('MOVE', 'MR32'):
        return f'{name}.{dest(l)} vf{ft}, vf{fs}'
    if name in ('LQI', 'LQD'):
        return f'{name}.{dest(l)} vf{ft}, (vi{is_}{"++" if name == "LQI" else "--"})'
    if name in ('SQI', 'SQD'):
        return f'{name}.{dest(l)} vf{fs}, (vi{it}{"++" if name == "SQI" else "--"})'
    if name in ('DIV', 'RSQRT'):
        fsf, ftf = 'xyzw'[(l >> 21) & 3], 'xyzw'[(l >> 23) & 3]
        return f'{name} Q, vf{fs}{fsf}, vf{ft}{ftf}'
    if name == 'SQRT':
        return f'SQRT Q, vf{ft}{"xyzw"[(l >> 23) & 3]}'
    if name == 'MTIR':
        return f'MTIR vi{it}, vf{fs}{"xyzw"[(l >> 21) & 3]}'
    if name == 'MFIR':
        return f'MFIR.{dest(l)} vf{ft}, vi{is_}'
    if name in ('ILWR', 'ISWR'):
        return f'{name}.{dest(l)} vi{it}, (vi{is_})'
    if name in ('XGKICK',):
        return f'XGKICK vi{is_}'
    if name in ('XTOP', 'XITOP'):
        return f'{name} vi{it}'
    if name == 'MFP':
        return f'MFP.{dest(l)} vf{ft}, P'
    if name.startswith('E'):
        return f'{name} P, vf{fs}'
    return name


for pc in range(lo, min(hi, len(image)), 8):
    l, u = struct.unpack_from('<II', image, pc)
    flags = ''.join(c for bit, c in ((31, 'I'), (30, 'E'), (29, 'M'), (28, 'D'), (27, 'T')) if u >> bit & 1)
    upper = upper_text(u & 0x07FFFFFF)
    lower = ('LOI 0x%08x (%g)' % (l, struct.unpack('<f', struct.pack('<I', l))[0])) if u >> 31 & 1 else lower_text(l, pc)
    count = counts.get(pc)
    print('%04x %-3s %-34s %-34s %s' % (pc, flags, upper, lower, '' if count is None else 'x%d' % count))
