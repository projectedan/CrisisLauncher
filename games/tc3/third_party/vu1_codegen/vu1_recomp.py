# VU1 recompiler: the game's VU1 microprograms (the MPG uploads in SLUS_206.39's .vutext) -> C++
# (generated\vu1_compiled.cpp), which PS2Recomp's VU1 runs instead of interpreting while VU1 code memory holds exactly
# that code (PS2Recomp ps2xRuntime/include/runtime/ps2_vu1_compiled.h). Each instruction pair becomes straight C++ with
# its registers, lanes, latencies and branch targets as constants and its branches as jumps; the timing model is the
# interpreter's fast mode, unchanged (same stalls, same Q / clip / store / XGKICK pipelines, same cycle count). The
# decode below is a port of VU1Interpreter's decodeUpperUsage / decodeLowerUsage / decodeInstructionPair; what it
# assumed per pair is written out too and checked against the interpreter's own decode before a piece is used.
# VENDETTA_VU1_VERIFY=1 compares every program with the original model; VENDETTA_VU1_COMPILED=0 turns it off.
# The timing bookkeeping is kept cheap: the cycle lives in a local (written through at every advance, reloaded after a
# stall), a pair's ready-cycle reads are a test of "any read lane not ready" (one 256-bit compare per register row
# with AVX2; the interpreter's own stall loop still does the stalling), and its write marks are whole-row stores.
# The VU maths runs on all four lanes at once (vu1v:: in ps2_vu1_compiled.h: per lane the same operations as the
# scalar vu1fast:: rules, in the same order) and every register is written whole.
# The output is made from the game's code: it goes to generated\ (never committed).
# Usage: python tools\vu1_recomp.py [elf] [out.cpp]   (recomp.bat runs it)
import hashlib
import os
import struct
import sys

# TC3: SHA-1 of the bytes of program 31 (the main geometry program) that src/game/tc3_vu1_p31.cpp was written from.
P31_NATIVE_SHA1 = '2b716e717cd33a1af2ad84ac034319bbfd0cfe10'
# [tc2] Time Crisis II: SHA-1 of the bytes of program 30 (the main lit-vertex program, 71 pairs at VU 0) that
# src/game/tc2_vu1_p30.cpp was written from.
P30_NATIVE_SHA1 = 'cf0cb3d1e2fe7ecd02ac62b0f62c41f78de2bfea'

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ELF = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.environ.get('VENDETTA_DATA') or ROOT, 'game', 'SLUS_206.39')
OUT = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, 'generated', 'vu1_compiled.cpp')
CODE_SIZE = 0x4000       # VU1 code memory
CHUNK_PAIRS = 256        # pairs per C++ function (jumps between functions go back through the VU1 loop)


# ---------------------------------------------------------------------------------------------------------------------
# The programs: .vutext is a VIF packet stream; MPG (0x4A) uploads n (0 = 256) instruction pairs to VU address imm * 8.
# Uploads that continue each other's VU address form one program set (one piece).
def read_vutext(path):
    d = open(path, 'rb').read()
    e_shoff = struct.unpack_from('<I', d, 0x20)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from('<HHH', d, 0x2E)

    def sh(i):
        return struct.unpack_from('<10I', d, e_shoff + i * e_shentsize)

    strtab = sh(e_shstrndx)[4]

    def name(off):
        return d[strtab + off:d.index(b'\0', strtab + off)].decode('latin1')

    for i in range(e_shnum):
        s = sh(i)
        if name(s[0]) == '.vutext':
            return s[3], d[s[4]:s[4] + s[5]]
    sys.exit('vu1_recomp: no .vutext section in ' + path)


def read_vaddr_range(path, start, end):
    d = open(path, 'rb').read()
    e_phoff = struct.unpack_from('<I', d, 0x1C)[0]
    e_phnum = struct.unpack_from('<H', d, 0x2C)[0]
    for k in range(e_phnum):
        _, off, va, _, fs, _ = struct.unpack_from('<6I', d, e_phoff + k * 32)
        if va <= start and end <= va + fs:
            return d[off + start - va:off + end - va]
    sys.exit(f'vu1_recomp: range {start:#x}-{end:#x} not in a loadable segment')


def program_sets(vaddr, v):
    blocks, o = [], 0
    while o + 4 <= len(v):
        imm, num, cmd = struct.unpack_from('<HBB', v, o)
        c = cmd & 0x7F
        o += 4
        if c == 0x4A:
            n = num or 256
            blocks.append((vaddr + o, imm * 8, v[o:o + n * 8]))
            o += n * 8
        elif c in (0x50, 0x51):
            o += (imm or 65536) * 16
        elif c == 0x20:
            o += 4
        elif c in (0x30, 0x31):
            o += 16
        elif c >= 0x60:
            vn, vl, cnt = (c >> 2) & 3, c & 3, num or 256
            o += ((cnt * (vn + 1) * (32 >> vl) // 8) + 3) & ~3
    sets = []
    for source, vu, code in blocks:
        if sets and sets[-1]['vu'] + len(sets[-1]['code']) == vu:
            sets[-1]['code'] += code
        else:
            sets.append({'source': source, 'vu': vu, 'code': code})
    return sets


# ---------------------------------------------------------------------------------------------------------------------
# The decode (VU1Interpreter's, ported line for line)
NONE, FMAC, LSU, FDIV, EFU, IALU, BRANCH, XGKICK = range(8)
FMAC_LATENCY = 4


def lane(c):
    return 1 << (3 - c)


def DEST(i): return (i >> 21) & 0xF
def FT(i): return (i >> 16) & 0x1F
def FS(i): return (i >> 11) & 0x1F
def FD(i): return (i >> 6) & 0x1F
def VIT(i): return (i >> 16) & 0xF
def VIS(i): return (i >> 11) & 0xF
def VID(i): return (i >> 6) & 0xF


def IMM11(i):
    v = i & 0x7FF
    return v - 0x800 if v & 0x400 else v


class Usage:
    def __init__(self):
        self.vf_read = []        # [reg, lanes], at most 2
        self.vf_write = [0, 0]
        self.vi_read = self.vi_write = 0
        self.acc_read = self.acc_write = 0
        self.latency = self.vf_latency = self.vi_latency = 0
        self.pipeline = NONE
        self.wait_q = self.wait_p = self.delays_branch = self.reserved = False


def add_vf_read(u, reg, lanes):
    if lanes == 0:
        return
    for r in u.vf_read:
        if r[0] == reg:
            r[1] |= lanes
            return
    if len(u.vf_read) < 2:
        u.vf_read.append([reg, lanes])


def add_vf_write(u, reg, lanes):
    if reg == 0 or lanes == 0:
        return
    if u.vf_write[0] == 0:
        u.vf_write = [reg, lanes]
    elif u.vf_write[0] == reg:
        u.vf_write[1] |= lanes


def vf_read_lanes(u, reg):
    for r in u.vf_read:
        if r[0] == reg:
            return r[1]
    return 0


def upper_special(i):
    return (i & 3) | ((i >> 4) & 0x7C)


def decode_upper(upper):
    u = Usage()
    u.pipeline, u.latency = FMAC, FMAC_LATENCY
    op, dest, fs, ft, fd = upper & 0x3F, DEST(upper), FS(upper), FT(upper), FD(upper)
    if op <= 0x2F:
        add_vf_read(u, fs, dest)
        add_vf_write(u, fd, dest)
        if op <= 0x1B:
            add_vf_read(u, ft, lane(op & 3))
        elif op >= 0x28:
            add_vf_read(u, ft, 0xE if op == 0x2E else dest)
        if op in (0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x21, 0x23, 0x25, 0x27, 0x29, 0x2D, 0x2E):
            u.acc_read = dest
        return u
    if op >= 0x3C:
        sp = upper_special(upper)
        writes_acc = sp <= 0x0F or 0x18 <= sp <= 0x1C or sp == 0x1E or 0x20 <= sp <= 0x2A or 0x2C <= sp <= 0x2E
        if writes_acc:
            add_vf_read(u, fs, dest)
            if sp <= 0x1B:
                add_vf_read(u, ft, lane(sp & 3))
            elif 0x28 <= sp <= 0x2E:
                add_vf_read(u, ft, 0xE if sp == 0x2E else dest)
            u.acc_write = dest
            if 0x08 <= sp <= 0x0F or sp in (0x21, 0x23, 0x25, 0x27, 0x29, 0x2D):
                u.acc_read = dest
        elif 0x10 <= sp <= 0x17 or sp == 0x1D:
            add_vf_read(u, fs, dest)
            add_vf_write(u, ft, dest)
        elif sp == 0x1F:
            add_vf_read(u, fs, 0xE)
            add_vf_read(u, ft, 0x1)
        elif sp not in (0x2F, 0x30):
            u.reserved = True
        return u
    u.reserved = True
    return u


def lower_special(i):
    return (i & 3) | ((i >> 4) & 0x7C)


def decode_lower(lower):
    u = Usage()
    if lower in (0, 0x8000033C):
        return u
    op = (lower >> 25) & 0x7F
    vft, vfs, vit, vis, vid, dest = FT(lower), FS(lower), VIT(lower), VIS(lower), VID(lower), DEST(lower)

    def rvi(r):
        if r:
            u.vi_read |= 1 << r

    def wvi(r):
        if r:
            u.vi_write |= 1 << r

    def set_(pipe, lat=0):
        u.pipeline, u.latency = pipe, lat

    if op == 0x00:
        set_(LSU, 4); rvi(vis); add_vf_write(u, vft, dest)
    elif op == 0x01:
        set_(LSU, 1); rvi(vit); add_vf_read(u, vfs, dest)
    elif op == 0x04:
        set_(LSU, 4); rvi(vis); wvi(vit)
    elif op == 0x05:
        set_(LSU, 1); rvi(vis); rvi(vit)
    elif op in (0x08, 0x09):
        set_(IALU, 1); u.delays_branch = True; rvi(vis); wvi(vit)
    elif op in (0x10, 0x12, 0x13):
        set_(IALU, 1); wvi(1)
    elif op == 0x11:
        set_(FMAC, FMAC_LATENCY)
    elif op in (0x14, 0x16, 0x17):
        set_(IALU, 1); wvi(vit)
    elif op == 0x15:
        set_(FMAC, FMAC_LATENCY)
    elif op in (0x18, 0x1A, 0x1B):
        set_(IALU, 1); rvi(vis); wvi(vit)
    elif op == 0x1C:
        set_(IALU, 1); wvi(vit)
    elif op == 0x20:
        set_(BRANCH)
    elif op == 0x21:
        set_(BRANCH, 1); wvi(vit)
    elif op == 0x24:
        set_(BRANCH); rvi(vis)
    elif op == 0x25:
        set_(BRANCH, 1); rvi(vis); wvi(vit)
    elif op in (0x28, 0x29):
        set_(BRANCH); rvi(vis); rvi(vit)
    elif op in (0x2C, 0x2D, 0x2E, 0x2F):
        set_(BRANCH); rvi(vis)
    elif op != 0x40:
        u.reserved = True
    else:
        direct = lower & 0x3F
        if direct in (0x30, 0x31, 0x34, 0x35):
            set_(IALU, 1); u.delays_branch = True; rvi(vis); rvi(vit); wvi(vid)
        elif direct == 0x32:
            set_(IALU, 1); u.delays_branch = True; rvi(vis); wvi(vit)
        elif direct < 0x3C:
            u.reserved = True
        else:
            sp = lower_special(lower)
            if sp in (0x30, 0x31):
                set_(FMAC, 4); add_vf_read(u, vfs, 0xF if sp == 0x31 else dest); add_vf_write(u, vft, dest)
            elif sp in (0x34, 0x36):
                set_(LSU, 4); u.vi_latency = 1; u.delays_branch = True; rvi(vis); wvi(vis); add_vf_write(u, vft, dest)
            elif sp in (0x35, 0x37):
                set_(LSU, 1); u.delays_branch = True; rvi(vit); wvi(vit); add_vf_read(u, vfs, dest)
            elif sp == 0x38:
                set_(FDIV, 7); add_vf_read(u, vfs, lane((lower >> 21) & 3)); add_vf_read(u, vft, lane((lower >> 23) & 3))
            elif sp == 0x39:
                set_(FDIV, 7); add_vf_read(u, vft, lane((lower >> 23) & 3))
            elif sp == 0x3A:
                set_(FDIV, 13); add_vf_read(u, vfs, lane((lower >> 21) & 3)); add_vf_read(u, vft, lane((lower >> 23) & 3))
            elif sp == 0x3B:
                set_(FDIV); u.wait_q = True
            elif sp == 0x3C:
                set_(IALU, 1); u.delays_branch = True; add_vf_read(u, vfs, lane((lower >> 21) & 3)); wvi(vit)
            elif sp == 0x3D:
                set_(FMAC, 4); rvi(vis); add_vf_write(u, vft, dest)
            elif sp == 0x3E:
                set_(LSU, 4); rvi(vis); wvi(vit)
            elif sp == 0x3F:
                set_(LSU, 1); rvi(vis); rvi(vit)
            elif sp in (0x40, 0x41, 0x64):
                set_(FMAC, 4); add_vf_write(u, vft, dest)
            elif sp in (0x42, 0x43):
                set_(IALU, 1); add_vf_read(u, vfs, lane((lower >> 21) & 3))
            elif sp in (0x68, 0x69):
                set_(IALU, 1); wvi(vit)
            elif sp == 0x6C:
                set_(XGKICK, 2); rvi(vis)
            elif 0x70 <= sp <= 0x7D and sp != 0x7B:
                lat = {0x70: 11, 0x71: 18, 0x72: 18, 0x77: 18, 0x73: 24, 0x74: 54, 0x75: 54, 0x7C: 54,
                       0x76: 12, 0x78: 12, 0x7A: 12, 0x79: 29, 0x7D: 44}[sp]
                set_(EFU, lat)
                if sp <= 0x73:
                    add_vf_read(u, vfs, 0xE)
                elif sp == 0x74:
                    add_vf_read(u, vfs, 0xC)
                elif sp == 0x75:
                    add_vf_read(u, vfs, 0xA)
                elif sp == 0x76:
                    add_vf_read(u, vfs, 0xF)
                else:
                    add_vf_read(u, vfs, lane((lower >> 21) & 3))
            elif sp == 0x7B:
                set_(EFU); u.wait_p = True
            else:
                u.reserved = True
    return u


class Pair:
    def __init__(self, address, lower, upper):
        self.address, self.index, self.lower, self.upper = address, address // 8, lower, upper
        self.i_bit, self.e_bit = bool(upper >> 31 & 1), bool(upper >> 30 & 1)
        self.d_bit, self.t_bit = bool(upper >> 28 & 1), bool(upper >> 27 & 1)
        self.up = decode_upper(upper)
        self.lo = decode_lower(lower) if not self.i_bit else Usage()
        self.lower_vi_write = next((r for r in range(1, 16) if self.lo.vi_write & (1 << r)), 0)
        w = self.up.vf_write[0]
        self.shadow = self.suppressed = 0
        if w and (vf_read_lanes(self.lo, w) or self.lo.vf_write[0] == w):
            self.shadow = w
            if self.lo.vf_write[0] == w:
                self.suppressed = w
        self.stall_vf = [tuple(r) for u in (self.up, self.lo) for r in u.vf_read if r[0] and r[1]][:4]
        self.stall_vi = (self.up.vi_read | self.lo.vi_read) & 0xFFFE
        self.stall_acc = self.up.acc_read | self.lo.acc_read
        lw = self.lo.vf_write
        self.mark_lower = (lw[0], lw[1]) if lw[0] and self.suppressed != lw[0] else (0, 0)
        self.mark_lower_lat = (self.lo.vf_latency or self.lo.latency) if self.mark_lower[0] else 0
        self.mark_upper = tuple(self.up.vf_write) if self.up.vf_write[0] else (0, 0)
        self.mark_upper_lat = (self.up.vf_latency or self.up.latency) if self.mark_upper[0] else 0
        self.mark_vi = self.lo.vi_write & 0xFFFE
        self.mark_vi_lat = self.lo.vi_latency or self.lo.latency
        self.mark_acc = self.up.acc_write
        # fast mode: when this pair's register writes would have landed (markPairWrites' settle cycle)
        settle = []
        if self.mark_lower[0]:
            settle.append(self.mark_lower_lat)
        if self.mark_upper[0]:
            settle.append(self.mark_upper_lat)
        if self.lower_vi_write:
            settle.append(self.mark_vi_lat)
        if self.mark_acc:
            settle.append(1)
        self.settle = max(settle) if settle else None
        self.reserved = self.up.reserved or self.lo.reserved
        self.branch = not self.i_bit and self.lo.pipeline == BRANCH

    def shape(self):
        reads = list(self.stall_vf) + [(0, 0)] * (4 - len(self.stall_vf))
        flags = ((1 if self.lo.wait_q else 0) | (2 if self.lo.wait_p else 0) | (4 if self.i_bit else 0) |
                 (8 if self.e_bit else 0) | (16 if self.d_bit else 0) | (32 if self.t_bit else 0) |
                 (64 if self.reserved else 0) | (128 if self.lo.delays_branch else 0))
        return ('{{' + ', '.join('{%d, %d}' % r for r in reads) + '}, %d, 0x%x, 0x%x, %d, 0x%x, {%d, %d}, %d, {%d, %d}, %d, '
                '0x%x, %d, 0x%x, %d, %d, %d}') % (
            len(self.stall_vf), self.stall_vi, self.stall_acc, self.lo.pipeline, flags,
            self.mark_lower[0], self.mark_lower[1], self.mark_lower_lat, self.mark_upper[0], self.mark_upper[1],
            self.mark_upper_lat, self.mark_vi, self.mark_vi_lat, self.mark_acc, self.lower_vi_write, self.shadow,
            self.suppressed)


# ---------------------------------------------------------------------------------------------------------------------
# Instruction names for the comments
UPPER_NAMES = {0x1C: 'MULq', 0x1D: 'MAXi', 0x1E: 'MULi', 0x1F: 'MINIi', 0x20: 'ADDq', 0x21: 'MADDq', 0x22: 'ADDi',
               0x23: 'MADDi', 0x24: 'SUBq', 0x25: 'MSUBq', 0x26: 'SUBi', 0x27: 'MSUBi', 0x28: 'ADD', 0x29: 'MADD',
               0x2A: 'MUL', 0x2B: 'MAX', 0x2C: 'SUB', 0x2D: 'MSUB', 0x2E: 'OPMSUB', 0x2F: 'MINI'}
UPPER_SPECIAL_NAMES = {0x10: 'ITOF0', 0x11: 'ITOF4', 0x12: 'ITOF12', 0x13: 'ITOF15', 0x14: 'FTOI0', 0x15: 'FTOI4',
                       0x16: 'FTOI12', 0x17: 'FTOI15', 0x1C: 'MULAq', 0x1D: 'ABS', 0x1E: 'MULAi', 0x1F: 'CLIP',
                       0x20: 'ADDAq', 0x21: 'MADDAq', 0x22: 'ADDAi', 0x23: 'MADDAi', 0x24: 'SUBAq', 0x25: 'MSUBAq',
                       0x26: 'SUBAi', 0x27: 'MSUBAi', 0x28: 'ADDA', 0x29: 'MADDA', 0x2A: 'MULA', 0x2C: 'SUBA',
                       0x2D: 'MSUBA', 0x2E: 'OPMULA', 0x2F: 'NOP', 0x30: 'NOP'}
LOWER_NAMES = {0x00: 'LQ', 0x01: 'SQ', 0x04: 'ILW', 0x05: 'ISW', 0x08: 'IADDIU', 0x09: 'ISUBIU', 0x10: 'FCEQ',
               0x11: 'FCSET', 0x12: 'FCAND', 0x13: 'FCOR', 0x14: 'FSEQ', 0x15: 'FSSET', 0x16: 'FSAND', 0x17: 'FSOR',
               0x18: 'FMEQ', 0x1A: 'FMAND', 0x1B: 'FMOR', 0x1C: 'FCGET', 0x20: 'B', 0x21: 'BAL', 0x24: 'JR',
               0x25: 'JALR', 0x28: 'IBEQ', 0x29: 'IBNE', 0x2C: 'IBLTZ', 0x2D: 'IBGTZ', 0x2E: 'IBLEZ', 0x2F: 'IBGEZ'}
LOWER_DIRECT_NAMES = {0x30: 'IADD', 0x31: 'ISUB', 0x32: 'IADDI', 0x34: 'IAND', 0x35: 'IOR'}
LOWER_SPECIAL_NAMES = {0x30: 'MOVE', 0x31: 'MR32', 0x34: 'LQI', 0x35: 'SQI', 0x36: 'LQD', 0x37: 'SQD', 0x38: 'DIV',
                       0x39: 'SQRT', 0x3A: 'RSQRT', 0x3B: 'WAITQ', 0x3C: 'MTIR', 0x3D: 'MFIR', 0x3E: 'ILWR',
                       0x3F: 'ISWR', 0x40: 'RNEXT', 0x41: 'RGET', 0x42: 'RINIT', 0x43: 'RXOR', 0x64: 'MFP',
                       0x68: 'XTOP', 0x69: 'XITOP', 0x6C: 'XGKICK', 0x70: 'ESADD', 0x71: 'ERSADD', 0x72: 'ELENG',
                       0x73: 'ERLENG', 0x74: 'EATANxy', 0x75: 'EATANxz', 0x76: 'ESUM', 0x77: 'ERSQRT', 0x78: 'ESQRT',
                       0x79: 'ESIN', 0x7A: 'ERCPR', 0x7B: 'WAITP', 0x7C: 'EATAN', 0x7D: 'EEXP'}
BC = 'xyzw'


def upper_name(i):
    op = i & 0x3F
    if op < 0x1C:
        return ['ADD', 'SUB', 'MADD', 'MSUB', 'MAX', 'MINI', 'MUL'][op >> 2] + BC[op & 3]
    if op < 0x3C:
        return UPPER_NAMES.get(op, 'reserved')
    sp = upper_special(i)
    if sp <= 0x0F:
        return ['ADDA', 'SUBA', 'MADDA', 'MSUBA'][sp >> 2] + BC[sp & 3]
    if 0x18 <= sp <= 0x1B:
        return 'MULA' + BC[sp & 3]
    return UPPER_SPECIAL_NAMES.get(sp, 'reserved')


def lower_name(i):
    if i in (0, 0x8000033C):
        return 'NOP'
    op = (i >> 25) & 0x7F
    if op != 0x40:
        return LOWER_NAMES.get(op, 'reserved')
    direct = i & 0x3F
    if direct < 0x3C:
        return LOWER_DIRECT_NAMES.get(direct, 'reserved')
    return LOWER_SPECIAL_NAMES.get(lower_special(i), 'reserved')


# ---------------------------------------------------------------------------------------------------------------------
# Code for the instructions (exactly what VU1Interpreter does in fast mode with no MAC / status flag readers:
# execUpperFast, else execUpper; execLower)
def lanes_of(dest):
    return [c for c in range(4) if dest & lane(c)]


def f32_normalised_bits(bits):
    exponent = bits & 0x7F800000
    if exponent == 0:
        return bits & 0x80000000
    if exponent == 0x7F800000:
        return (bits & 0x80000000) | 0x7F7FFFFF
    return bits


class Emitted:
    def __init__(self):
        self.lines = []
        self.writes_vf0 = self.writes_vi0 = False
        self.generic = None        # the instruction left to the interpreter, if any
        self.branch = None         # None, ('always', target), ('if', target), ('jump',)


FAST_UPPER = {0x1C: ('mul', 'q'), 0x1D: ('max', 'i'), 0x1E: ('mul', 'i'), 0x1F: ('mini', 'i'), 0x20: ('add', 'q'),
              0x21: ('madd', 'q'), 0x22: ('add', 'i'), 0x23: ('madd', 'i'), 0x24: ('sub', 'q'),
              0x25: ('msub', 'q'), 0x26: ('sub', 'i'), 0x27: ('msub', 'i'), 0x28: ('add', 'lane'),
              0x29: ('madd', 'lane'), 0x2A: ('mul', 'lane'), 0x2B: ('max', 'lane'), 0x2C: ('sub', 'lane'),
              0x2D: ('msub', 'lane'), 0x2F: ('mini', 'lane')}
FAST_UPPER_ACC = {0x1C: ('mul', 'q'), 0x1E: ('mul', 'i'), 0x20: ('add', 'q'), 0x21: ('madd', 'q'),
                  0x22: ('add', 'i'), 0x23: ('madd', 'i'), 0x24: ('sub', 'q'), 0x25: ('msub', 'q'),
                  0x26: ('sub', 'i'), 0x27: ('msub', 'i'), 0x28: ('add', 'lane'), 0x29: ('madd', 'lane'),
                  0x2A: ('mul', 'lane'), 0x2C: ('sub', 'lane'), 0x2D: ('msub', 'lane')}


THROUGHPUT = False   # HCTP_VU1_FAST variant: no vf/vi/acc stall/ready/settle bookkeeping, plain float MADD/MSUB
FAST_MADD = False    # TC3: the throughput variant drops the timing bookkeeping only; MADD/MSUB keep the exact helper
# [tc2-recomp] TC2_VU1_TRY=<word>[,<word>...] at generation: TIMING EXPERIMENTS ONLY, the code they make is wrong
# (the bench then reports different packets). Each takes one ingredient of the lean code out, to see on the bench
# what that ingredient costs:  noclamp = operands are not clamped (vu1v::operand / vu1fast::operand become the value
# itself);  fastmadd = MADD / MSUB as a plain multiply and add;  nolimit = no cycle-limit check before each pair.
TRY = set(filter(None, os.environ.get('TC2_VU1_TRY', '').split(',')))
if 'fastmadd' in TRY:
    FAST_MADD = True
# TC3 '_lean' variant (TC3_VU1_THROUGHPUT=2, needs TC3_VU1_XGKICK_IMMEDIATE=1 so no XGKICK transfer is ever in
# flight): the throughput variant with the per-pair bookkeeping folded into one compare. The cycle is kept in a
# local and written back before any helper call and at every exit; the commit, budget and stop checks run only
# when the cycle reaches `limit` (= the earlier of the budget end and the next pipeline commit), which is
# recomputed after every pair that calls a helper. Commits therefore happen at the same cycles as before.
# Stores are written straight to VU memory (what the fast model's queueStore does), without the call.
LEAN = False
# [tc2-recomp] TC2_VU1_TRACKED_FILE=1 when generating (tools/generate_vu1.py does it as its second run): the lean
# variant only, with notes of which lanes of VU memory it reads and writes and what its clip-flag tests assume
# (VU1Interpreter::Tc2Track), as a file of its own (tc3_vu1_compiled_tracked.cpp, src/game/tc2_vu1_tracked.cpp)
# whose pieces go in a second list that only the helper threads' units use (TC3_VIF1_THREADS). The notes cost about
# 0.5 ms on a heavy frame, so the main file (and the one-thread path) has none. The runtime asks
# vu1CompiledTracksMemory() whether the tracked pieces are there.
TRACK = os.environ.get('TC2_VU1_TRACKED_FILE') == '1'
OPM = os.environ.get('TC2_VU1_OPM', '1') != '0'      # OPMULA / OPMSUB compiled (emit_upper)
EFU_NATIVE = os.environ.get('TC2_VU1_EFU', '1') != '0'   # MFP, E(R)SADD, E(R)LENG, WAITP, FMEQ / FMAND / FMOR (emit_lower)


def store_lines(dest):
    """SQ / SQI / SQD / ISW / ISWR: the store of w[] to data + addr, lanes `dest` (x = 8 ... w = 1)."""
    if not LEAN:
        return [f'    Vu1Compiled::queueStore(vu, addr, w, {dest});']
    note = [f'    vu.tc2Wrote(addr, {dest}u);'] if TRACK else []   # [tc2-recomp] VU1Interpreter::Tc2Track
    if dest == 15:
        return note + ['    std::memcpy(data + addr, w, 16);']
    return note + [f'    std::memcpy(data + addr + {c * 4}, &w[{c}], 4);' for c in lanes_of(dest)]


# [tc2-recomp] Programs that test the MAC flags (FMEQ / FMAND / FMOR). The runtime kept such a program wholly on
# the exact interpreter, because the compiled code computes no flags: Time Crisis II's worst frames were that
# (260,000 interpreted pairs a frame for one FMAND). flag_plan() finds, for every flag test, the instruction whose
# flags it sees, and those alone are emitted as a call to the interpreter's exact upper instruction (which queues
# its flags as the interpreter does); the piece is marked keepsFlags and the runtime then lets it run compiled.
#
# Which flags a test at P sees: those of the last flag-writing upper instruction issued at least 4 cycles before
# it. A pair takes at least one cycle, so a writer 4 or more pairs back along the path has landed, and the nearest
# such one is the one seen - whatever the stalls - PROVIDED none of the 1..3 pairs just before P writes flags (one
# of those could land or not, depending on stalls the lean code does not model). So: walk back from P along every
# path; a writer at distance 1..3 = not supported; the first writer at distance >= 4 on a path = a source, stop
# there; a path that reaches the program's start, a point the code can be entered at from elsewhere (the pair
# after a call's delay slot, or an address another piece of the ELF branches to), or leaves the piece = not
# supported. Status flags (FSEQ / FSAND / FSOR / FSSET) are not supported: they gather over every instruction.
#
# [cz-recomp] 2026-11-21: a writer 1..3 pairs before the test is allowed when both timings agree on it: near_plan()
# works out, on every path to the test, the cycles from that writer to the test, both as the interpreter counts them
# (its stalls: calculatePairReadyCycle) and as the lean / fast code does (FDIV, EFU and XGKICK waits only). Fewer
# than 4 in both: not landed, the walk goes on past it; 4 or more in both: landed, it is a source as well (and the
# walk still goes on, for the paths where it has not). Anything else: not supported. Crisis Zone's programs test a
# MUL 4 pairs back with a SUB 3 back (80 of its 81 flag-testing programs were turned down for that, and while one of
# them was loaded every VU1 program ran on the interpreter: frames of 70 ms).
FLAG_SOURCES = set()       # of the program being emitted: addresses whose upper instruction is run exactly
MAC_TESTS = (0x18, 0x1A, 0x1B)
STATUS_OPS = (0x14, 0x15, 0x16, 0x17)


def writes_mac(upper):
    """Does this upper instruction set the MAC flags? Anything not known to leave them alone counts as yes."""
    op = upper & 0x3F
    if op < 0x3C:
        if op <= 0x1B:
            return (op >> 2) not in (4, 5)                              # MAXbc / MINIbc leave them
        return op not in (0x1D, 0x1F, 0x2B, 0x2F)                       # MAXi, MINIi, MAX, MINI
    sp = upper_special(upper)
    if sp in (0x2F, 0x30) or 0x10 <= sp <= 0x17 or sp in (0x1D, 0x1F):  # NOP, ITOF / FTOI, ABS, CLIP
        return False
    return True


_BRANCHES = {}


def pair_branch(p):
    if p.i_bit:
        return None
    key = (p.address, p.lower)
    if key not in _BRANCHES:
        e = Emitted()
        emit_lower(e, p.address, p.lower, p.upper)
        _BRANCHES[key] = e.branch
    return _BRANCHES[key]


class Joined:
    """Two pieces of code that are in VU memory together, as one program (for now_plan and flag_plan)."""
    def __init__(self, a, b):
        self.pairs = dict(a.pairs)
        self.pairs.update(b.pairs)
        self.starts = {min(a.pairs), min(b.pairs)}     # either can be where a run begins


FLAG_HISTORY = 16          # pairs looked at before the near writers (a DIV's wait reaches 12 cycles back, an EFU's 53)
_UNBOUNDED = 1 << 20


def pair_gaps(path, lean):
    """For path[1:], (lo, hi): the cycles from the pair before to this one, with nothing known about what ran before
    path[0]. lean = False: the interpreter's stalls (calculatePairReadyCycle: VF / VI / ACC lanes not ready, a DIV in
    flight, the EFU busy, a kick in progress); True: the lean and fast code's (the same without VF / VI / ACC)."""
    gaps = [None]
    for i in range(1, len(path)):
        p = path[i]

        def since(k):                       # t[i-1] - t[k]
            return (sum(g[0] for g in gaps[k + 1:i]), min(sum(g[1] for g in gaps[k + 1:i]), _UNBOUNDED))
        lo = hi = 1

        def ready(at, latency):             # a result issued at path[at] with that latency
            nonlocal lo, hi
            s_lo, s_hi = since(at)
            lo, hi = max(lo, latency - s_hi), max(hi, latency - s_lo)

        def ready_before(latency):          # issued before path[0], at most that latency
            nonlocal hi
            hi = max(hi, latency - 1 - since(0)[0])
        reads = [] if lean else (
            [('vf', reg, c) for reg, mask in p.stall_vf for c in range(4) if mask & lane(c)]
            + [('vi', r, 0) for r in range(1, 16) if p.stall_vi & (1 << r)]
            + [('acc', 0, c) for c in range(4) if p.stall_acc & lane(c)])
        for kind, reg, c in reads:
            for k in range(i - 1, -1, -1):  # the latest mark of that lane on the path (marks replace, not add)
                q = path[k]
                if kind == 'vf':
                    marks = [lat for (r, m), lat in ((q.mark_lower, q.mark_lower_lat), (q.mark_upper, q.mark_upper_lat))
                             if r == reg and m & lane(c)]
                elif kind == 'vi':
                    marks = [q.mark_vi_lat] if q.mark_vi & (1 << reg) else []
                else:
                    marks = [1] if q.mark_acc & lane(c) else []
                if marks:
                    ready(k, marks[-1])
                    break
            else:
                ready_before(4)
        pipe = None if p.i_bit else p.lo.pipeline
        if pipe == FDIV:                    # DIV / SQRT / RSQRT / WAITQ: the DIV in flight (one at a time)
            k = next((k for k in range(i - 1, -1, -1) if not path[k].i_bit and path[k].lo.pipeline == FDIV
                      and not path[k].lo.wait_q), None)
            if k is not None:
                ready(k, path[k].lo.latency)
            else:
                ready_before(13)
        if pipe == EFU:                     # busy until latency - 1 after the last EFU op; WAITP until it lands
            extra = 0 if p.lo.wait_p else -1
            k = next((k for k in range(i - 1, -1, -1) if not path[k].i_bit and path[k].lo.pipeline == EFU
                      and not path[k].lo.wait_p), None)
            if k is not None:
                ready(k, path[k].lo.latency + extra)
            else:
                ready_before(54 + extra)
        if pipe == XGKICK:                  # a kick in progress: how long depends on the packet
            hi = _UNBOUNDED
        gaps.append((max(1, lo), min(max(1, hi), _UNBOUNDED)))
    return gaps


def near_plan(prog, test, preds, stops):
    """The flag writers 1..3 pairs before the test, on every path to it, timed in the interpreter's cycles and in the
    lean / fast code's (see flag_plan): a writer has landed (4 cycles) when the test reads in both, or in neither.
    None if one can be either; else the set of those that have landed (the nearest on its path: run exactly, they
    are sources too). Crisis Zone, 2026-11-21: an RSQRT waiting for a DIV in flight between the writer and the test
    (both count that wait the same way)."""
    if test in stops:                       # entered there from elsewhere: what ran before is not known
        return None
    paths = []

    def walk(a, after):
        if len(paths) > 512:
            return
        after = [a] + after
        if len(after) >= 4 + FLAG_HISTORY or a in stops or not preds[a]:
            paths.append(after)             # a stop is an entry: it runs, what came before it is not known
            return
        for b in sorted(preds[a]):
            walk(b, after)
    walk(test, [])
    if len(paths) > 512:
        return None
    landed = set()
    for path in paths:
        n = len(path) - 1
        for i in range(n - 2, -1, -1):      # past a program end (the E bit's delay slot) nothing is known
            if prog.pairs[path[i]].e_bit:
                if i >= n - 4:
                    return None
                path = path[i + 2:]
                n = len(path) - 1
                break
        pairs = [prog.pairs[a] for a in path]
        timings = [pair_gaps(pairs, lean) for lean in (False, True)]
        for d in range(1, 4):
            w = n - d
            if w < 0:
                break
            if not writes_mac(pairs[w].upper):
                continue
            cycles = [(sum(g[0] for g in gaps[w + 1:]), sum(g[1] for g in gaps[w + 1:])) for gaps in timings]
            if all(hi < 4 for lo, hi in cycles):
                continue                    # not landed: the test sees an older writer
            if all(lo >= 4 for lo, hi in cycles):
                landed.add(path[w])         # landed: the test sees this one on this path
                break
            return None
    return landed


def flag_plan(prog, outside_targets, lo=0, hi=0x4000):
    """(sources, None) if every flag test of the program (those at lo..hi: a Joined is planned for one piece's tests)
    can be served by exact sources, else (None, why). The sources can be in either piece of a Joined."""
    tests = [a for a, p in prog.pairs.items() if lo <= a < hi and not p.i_bit and ((p.lower >> 25) & 0x7F) in MAC_TESTS]
    if not tests:
        return set(), None
    if any(lo <= a < hi and not p.i_bit and ((p.lower >> 25) & 0x7F) in STATUS_OPS for a, p in prog.pairs.items()):
        return None, 'it uses the status flags'
    starts = getattr(prog, 'starts', {min(prog.pairs)})
    returns = {a + 16 for a, p in prog.pairs.items() if not p.i_bit and ((p.lower >> 25) & 0x7F) in (0x21, 0x25)}
    preds = {a: set() for a in prog.pairs}
    for a, p in prog.pairs.items():
        before = prog.pairs.get(a - 8)
        nexts = {a + 8}                                                 # reached as an ordinary pair
        branch = pair_branch(before) if before is not None and before.branch else None
        if branch:                                                      # reached as that branch's delay slot
            if branch[0] == 'jump':
                nexts |= returns
            else:
                nexts.add(branch[1])
        for n in nexts:
            if n in preds:
                preds[n].add(a)
    sources = set()
    stops = returns | set(outside_targets) | starts
    for test in tests:
        seen, work = set(), [(a, 1) for a in preds[test]]
        if not work:
            return None, f'nothing leads to the test at 0x{test:04x}'
        if test in stops:   # [cz-recomp] entered right at the test: its flags are whatever ran before
            return None, f'the test at 0x{test:04x} is entered from elsewhere'
        near = False                                                    # near_plan(), when first needed
        while work:
            a, d = work.pop()
            if (a, d) in seen:
                continue
            seen.add((a, d))
            p = prog.pairs[a]
            if writes_mac(p.upper):
                if d >= 4:
                    sources.add(a)
                    continue
                if near is False:
                    near = near_plan(prog, test, preds, stops)
                    if near is not None:
                        sources |= near
                if near is None:
                    return None, f'a flag writer {d} pair(s) before the test at 0x{test:04x} can have landed or not'
            if a in returns or a in outside_targets or a in starts or not preds[a]:
                return None, f'the test at 0x{test:04x} can be reached from outside (0x{a:04x}) before any flag writer'
            work += [(b, min(d + 1, 4)) for b in preds[a]]
    return sources, None


# [tc2-recomp] Results stored at once (the lean variant only). The clip flags (CLIP, FCSET) and Q (DIV, SQRT,
# RSQRT) land some cycles after their instruction; the runtime queues them and commits them cycle by cycle, which was
# about a tenth of the drawing thread (commitReadyPipelines, queueClip, queueQ ...). If no instruction of the program
# can read one before it has landed, storing it at once gives the same values everywhere.
# now_plan(): from every reader, walk back along every path. A writer nearer than its latency (in pairs: a pair is
# at least a cycle, and whether it has landed would depend on stalls) = not safe, the program keeps the queue. The
# walk stops at the program's start and at a point just after a program end (the unit lets everything land when a
# program ends), and gives up at an entry from another piece of code (its writers are not known here).
CLIP_NOW = Q_NOW = False   # of the program being emitted
NOW_WHY = []               # why now_plan said no, latest last
Q_UPPER = (0x1C, 0x20, 0x21, 0x24, 0x25)    # MULq, ADDq, MADDq, SUBq, MSUBq and the same numbers among the ACC forms


def reads_q(p):
    op = p.upper & 0x3F
    return (upper_special(p.upper) if op >= 0x3C else op) in Q_UPPER


def writes_q(p):
    """The latency of the pair's DIV / SQRT / RSQRT, or 0."""
    if p.i_bit or ((p.lower >> 25) & 0x7F) != 0x40 or (p.lower & 0x3F) < 0x3C:
        return 0
    return {0x38: 7, 0x39: 7, 0x3A: 13}.get(lower_special(p.lower), 0)


def reads_clip(p):
    return not p.i_bit and ((p.lower >> 25) & 0x7F) in (0x10, 0x12, 0x13, 0x1C)


def writes_clip(p):
    if (p.upper & 0x3F) >= 0x3C and upper_special(p.upper) == 0x1F:
        return 4
    return 4 if not p.i_bit and ((p.lower >> 25) & 0x7F) == 0x11 else 0


def now_plan(prog, outside_targets, reads, writes, upper_writer_beside_reader):
    """True if no reader of the program can come before a writer's result has landed."""
    readers = [a for a, p in prog.pairs.items() if reads(p)]
    if not readers:
        return True
    returns = {a + 16 for a, p in prog.pairs.items() if not p.i_bit and ((p.lower >> 25) & 0x7F) in (0x21, 0x25)}
    # Every JR / JALR goes through a register that nothing but a BAL / JALR ever writes: it can only hold a return
    # address, so such a jump goes to the pair after some call's delay slot and nowhere else.
    jump_regs = {VIS(p.lower) for p in prog.pairs.values() if not p.i_bit and ((p.lower >> 25) & 0x7F) in (0x24, 0x25)}
    # Also allowed: the register reloaded from memory (ILW / ILWR) in a program that also saves it there (ISW /
    # ISWR): a nested call keeping its return address. That it is the saved address that comes back is taken on
    # trust, with a check when it runs: the compiled jump looks whether it lands after a call (Vu1Compiled::
    # checkReturn) and the log says so if it ever does not.
    def link_write(p, r):
        op = (p.lower >> 25) & 0x7F
        if op in (0x21, 0x25):
            return True
        restore = op == 0x04 or (op == 0x40 and (p.lower & 0x3F) >= 0x3C and lower_special(p.lower) == 0x3E)
        return restore and any(not q.i_bit and VIT(q.lower) == r and (((q.lower >> 25) & 0x7F) == 0x05 or (
            ((q.lower >> 25) & 0x7F) == 0x40 and (q.lower & 0x3F) >= 0x3C and lower_special(q.lower) == 0x3F))
            for q in prog.pairs.values())
    only_returns = bool(returns) and 0 not in jump_regs and not any(
        not p.i_bit and (p.mark_vi & (1 << r)) and not link_write(p, r)
        for p in prog.pairs.values() for r in jump_regs)
    preds = {a: set() for a in prog.pairs}
    succ = {a: set() for a in prog.pairs}
    leaves = set()                          # pairs after which control can go somewhere this does not see
    for a, p in prog.pairs.items():
        before = prog.pairs.get(a - 8)
        nexts = {a + 8}
        branch = pair_branch(before) if before is not None and before.branch else None
        if branch:
            if branch[0] == 'jump':
                nexts |= returns
                if not only_returns:
                    leaves.add(a)           # a jump through a register that could hold anything
            else:
                nexts.add(branch[1])
        for n in nexts:
            if n in preds:
                preds[n].add(a)
                succ[a].add(n)
            else:
                leaves.add(a)               # out of this piece
    longest = 13
    first = min(prog.pairs)
    # a writer's result must have landed before control leaves this piece of code (what runs next may read it)
    for writer, p in prog.pairs.items():
        latency = writes(p)
        if not latency:
            continue
        seen, work = set(), [(writer, 0)]
        while work:
            a, d = work.pop()
            if (a, d) in seen:
                continue
            seen.add((a, d))
            ender = prog.pairs.get(a - 8)
            if ender is not None and ender.e_bit:
                continue                    # the program ends after this pair: everything lands
            if a in leaves:
                NOW_WHY.append(f'control leaves at 0x{a:04x}, {d} after the writer at 0x{writer:04x}'); return False
            if d + 1 < latency:
                work += [(n, d + 1) for n in succ[a]]
    for reader in readers:
        if upper_writer_beside_reader and writes(prog.pairs[reader]):
            NOW_WHY.append(f'writer beside the reader at 0x{reader:04x}'); return False
        seen, work = set(), [(reader, 0)]
        while work:
            a, d = work.pop()
            if (a, d) in seen:
                continue
            seen.add((a, d))
            if d >= longest:
                continue
            if d and ((a in returns and not only_returns) or a in outside_targets):
                NOW_WHY.append(f'entry from elsewhere at 0x{a:04x}, {d} before the reader at 0x{reader:04x}'); return False
            if a == first:
                continue                    # the program's start: the program before it has ended
            for b in preds[a]:
                ender = prog.pairs.get(b - 8)
                if ender is not None and ender.e_bit:
                    continue                # b is the pair after an E bit: the program ended there
                latency = writes(prog.pairs[b])
                if latency and d + 1 < latency:
                    NOW_WHY.append(f'writer at 0x{b:04x} {d + 1} pair(s) before the reader at 0x{reader:04x}'); return False
                work.append((b, d + 1))
    return True


def emit_upper(e, address, upper):
    op, dest, fs, ft, fd = upper & 0x3F, DEST(upper), FS(upper), FT(upper), FD(upper)
    kind = None
    if address in FLAG_SOURCES:                                         # exactly, with its flags (see flag_plan)
        e.lines.append(f's.pc = 0x{address:04x}u;')
        e.lines.append(f'Vu1Compiled::runUpper(vu, 0x{upper:08x}u); // {upper_name(upper)}, flags kept for a test')
        e.writes_vf0 = True
        return
    if op < 0x3C:
        if op <= 0x1B:
            kind, source, bc, to_acc = ['add', 'sub', 'madd', 'msub', 'max', 'mini', 'mul'][op >> 2], 'bc', op & 3, False
        elif op in FAST_UPPER:
            (kind, source), bc, to_acc = FAST_UPPER[op], 0, False
    else:
        sp = upper_special(upper)
        if sp in (0x2F, 0x30):
            return                                                      # NOP
        if 0x14 <= sp <= 0x17:                                          # FTOI0 / 4 / 12 / 15 -> vt
            scale = ['1.0f', '16.0f', '4096.0f', '32768.0f'][sp & 3]
            if not lanes_of(dest):
                return
            e.lines.append(f'vu1v::store<0x{components(dest):x}u>(s.vf[{ft}], vu1v::floatToInt(vu1v::operand(vu1v::load(s.vf[{fs}])), {scale}));')
            e.writes_vf0 |= ft == 0
            return
        if 0x10 <= sp <= 0x13:                                          # ITOF0 / 4 / 12 / 15 -> vt (execUpper)
            div = ['', ', 16.0f', ', 4096.0f', ', 32768.0f'][sp & 3]
            if not lanes_of(dest):
                return
            e.lines.append(f'vu1v::store<0x{components(dest):x}u>(s.vf[{ft}], vu1v::intToFloat(vu1v::load(s.vf[{fs}]){div}));')
            e.writes_vf0 |= ft == 0
            return
        if sp == 0x1D:                                                  # ABS -> vt (execUpper)
            if not lanes_of(dest):
                return
            e.lines.append(f'vu1v::store<0x{components(dest):x}u>(s.vf[{ft}], vu1v::abs(vu1v::operand(vu1v::load(s.vf[{fs}]))));')
            e.writes_vf0 |= ft == 0
            return
        if sp == 0x1F:                                                  # CLIP (execUpper)
            if LEAN and CLIP_NOW:
                e.lines.append(f'vu.tc2ClipNow(vu1fast::clipFlags(s.vf[{fs}], s.vf[{ft}]));')
            else:
                e.lines.append(f'Vu1Compiled::queueClip(vu, vu1fast::clipFlags(s.vf[{fs}], s.vf[{ft}]));')
            return
        if sp <= 0x0F:
            kind, source, bc, to_acc = ['add', 'sub', 'madd', 'msub'][sp >> 2], 'bc', sp & 3, True
        elif 0x18 <= sp <= 0x1B:
            kind, source, bc, to_acc = 'mul', 'bc', sp & 3, True
        elif sp in FAST_UPPER_ACC:
            (kind, source), bc, to_acc = FAST_UPPER_ACC[sp], 0, True
    # [tc2-recomp] OPMULA (acc = vs.yzx * vt.zxy) and OPMSUB (vd = acc - vs.yzx * vt.zxy), x / y / z only: the
    # interpreter's results (calculateFmacExactResult's 0x2E cases: the same rules as MULA and MSUB on shuffled
    # operands) without its flag work, as every other compiled instruction (TC2_VU1_OPM=0 at generation: as before)
    outer = op == 0x2E or (op >= 0x3C and upper_special(upper) == 0x2E)
    if kind is None and outer and OPM and not (dest & 1):
        if not lanes_of(dest):
            return
        mask = components(dest)
        e.lines.append('{')
        e.lines.append(f'    const vu1v::V a = vu1v::yzx(vu1v::operand(vu1v::load(s.vf[{fs}])));')
        e.lines.append(f'    const vu1v::V b = vu1v::zxy(vu1v::operand(vu1v::load(s.vf[{ft}])));')
        if op >= 0x3C:
            e.lines.append(f'    vu1v::store<0x{mask:x}u>(s.acc, vu1v::operand(vu1v::mul(a, b)));')
        else:
            e.lines.append(f'    vu1v::store<0x{mask:x}u>(s.vf[{fd}], vu1v::fused<0x{mask:x}u, true>(vu1v::operand(vu1v::load(s.acc)), a, b));')
            e.writes_vf0 |= fd == 0
        e.lines.append('}')
        return
    if kind is None:                                                    # the rest: the interpreter
        e.lines.append(f's.pc = 0x{address:04x}u;')
        e.lines.append(f'Vu1Compiled::runUpper(vu, 0x{upper:08x}u); // {upper_name(upper)}')
        e.generic = upper_name(upper)
        e.writes_vf0 = True
        return
    if not lanes_of(dest):
        return
    mask = components(dest)
    e.lines.append('{')
    e.lines.append(f'    const vu1v::V a = vu1v::operand(vu1v::load(s.vf[{fs}]));')
    if source == 'bc':
        e.lines.append(f'    const vu1v::V b = vu1v::splat(vu1fast::operand(s.vf[{ft}][{bc}]));')
    elif source == 'q':
        e.lines.append('    const vu1v::V b = vu1v::splat(vu1fast::operand(s.q));')
    elif source == 'i':
        e.lines.append('    const vu1v::V b = vu1v::splat(vu1fast::operand(s.i));')
    else:
        e.lines.append(f'    const vu1v::V b = vu1v::operand(vu1v::load(s.vf[{ft}]));')
    if kind in ('add', 'sub', 'mul'):
        result = f'vu1v::operand(vu1v::{kind}(a, b))'
    elif kind in ('max', 'mini'):
        result = f'vu1v::{"max" if kind == "max" else "min"}(a, b)'
    elif THROUGHPUT and FAST_MADD:
        result = f'vu1v::operand(vu1v::{"add" if kind == "madd" else "sub"}(vu1v::operand(vu1v::load(s.acc)), vu1v::mul(a, b)))'
    else:
        result = (f'vu1v::fused<0x{mask:x}u, {"false" if kind == "madd" else "true"}>'
                  f'(vu1v::operand(vu1v::load(s.acc)), a, b)')
    target = 's.acc' if to_acc else f's.vf[{fd}]'
    e.lines.append(f'    vu1v::store<0x{mask:x}u>({target}, {result});')
    e.lines.append('}')
    if not to_acc:
        e.writes_vf0 |= fd == 0


def load_lanes(e, reg, dest, src):
    ls = lanes_of(dest)
    if ls and TRACK:
        e.lines.append(f'    vu.tc2Read(addr, {dest}u);')   # [tc2-recomp] VU1Interpreter::Tc2Track
    if ls == [0, 1, 2, 3]:
        e.lines.append(f'    std::memcpy(s.vf[{reg}], {src}, 16);')
    elif ls:
        e.lines.append(f'    vu1v::store<0x{components(dest):x}u>(s.vf[{reg}], vu1v::loadBytes({src}));')
    e.writes_vf0 |= reg == 0 and bool(ls)


def branch_vi(reg):
    if reg == 0:
        return '0'
    return f'(bkValid && bkReg == {reg} ? bkValue : s.vi[{reg}])'


def emit_lower(e, address, lower, upper):
    if lower in (0, 0x8000033C):
        return
    op = (lower >> 25) & 0x7F
    vft, vfs, vit, vis, vid, dest = FT(lower), FS(lower), VIT(lower), VIS(lower), VID(lower), DEST(lower)
    imm = IMM11(lower)
    L = e.lines

    def first_lane():
        return 0 if dest & 8 else 1 if dest & 4 else 2 if dest & 2 else 3

    def generic():
        L.append(f's.pc = 0x{address:04x}u;')
        L.append(f'Vu1Compiled::execLower(vu, 0x{lower:08x}u, 0x{upper:08x}u); // {lower_name(lower)}')
        e.generic = lower_name(lower)
        e.writes_vf0 = e.writes_vi0 = True

    target = (address + 8 + imm * 8) & 0x3FFF
    if op == 0x00:                                                      # LQ
        L.append('{')
        L.append(f'    const uint32_t addr = (static_cast<uint32_t>(s.vi[{vis}] + ({imm})) * 16u) & 0x3FFFu;')
        load_lanes(e, vft, dest, 'data + addr')
        L.append('}')
    elif op == 0x01:                                                    # SQ
        L.append('{')
        L.append(f'    const uint32_t addr = (static_cast<uint32_t>(s.vi[{vit}] + ({imm})) * 16u) & 0x3FFFu;')
        L.append(f'    uint32_t w[4]; std::memcpy(w, s.vf[{vfs}], 16);')
        L += store_lines(dest)
        L.append('}')
    elif op == 0x04:                                                    # ILW
        if vit:
            L.append('{')
            L.append(f'    const uint32_t addr = (static_cast<uint32_t>(s.vi[{vis}] + ({imm})) * 16u) & 0x3FFFu;')
            if TRACK:
                L.append(f'    vu.tc2Read(addr, {8 >> first_lane()}u);')
            L.append(f'    uint32_t v; std::memcpy(&v, data + addr + {first_lane() * 4}, 4);')
            L.append(f'    s.vi[{vit}] = static_cast<int32_t>(static_cast<int16_t>(v & 0xFFFFu));')
            L.append('}')
    elif op == 0x05:                                                    # ISW
        L.append('{')
        L.append(f'    const uint32_t addr = (static_cast<uint32_t>(s.vi[{vis}] + ({imm})) * 16u) & 0x3FFFu;')
        L.append(f'    const uint32_t v = static_cast<uint32_t>(static_cast<uint16_t>(s.vi[{vit}] & 0xFFFF));')
        L.append('    const uint32_t w[4] = {v, v, v, v};')
        L += store_lines(dest)
        L.append('}')
    elif op in (0x08, 0x09):                                            # IADDIU / ISUBIU
        imm15 = (lower & 0x7FF) | ((lower >> 10) & 0x7800)
        if vit:
            sym = '+' if op == 0x08 else '-'
            L.append(f's.vi[{vit}] = static_cast<int16_t>(s.vi[{vis}] {sym} {imm15});')
    elif op == 0x10:                                                    # FCEQ
        if TRACK:
            L.append('vu.tc2ClipWhole();')
        L.append(f's.vi[1] = ((s.clip & 0xFFFFFFu) == 0x{lower & 0xFFFFFF:x}u) ? 1 : 0;')
    elif op == 0x11:                                                    # FCSET
        if LEAN and CLIP_NOW:
            L.append(f'vu.tc2ClipSetNow(0x{lower & 0xFFFFFF:x}u);')
        else:
            L.append(f'Vu1Compiled::queueFcset(vu, 0x{lower & 0xFFFFFF:x}u);')
    elif op == 0x12:                                                    # FCAND
        if TRACK:
            L.append(f's.vi[1] = vu.tc2Fcand(0x{lower & 0xFFFFFF:x}u) ? 1 : 0;')   # (s.clip & mask) != 0, noted
        else:
            L.append(f's.vi[1] = ((s.clip & 0x{lower & 0xFFFFFF:x}u) != 0u) ? 1 : 0;')
    elif op == 0x13:                                                    # FCOR
        if TRACK:
            L.append('vu.tc2ClipWhole();')
        L.append(f's.vi[1] = ((s.clip | 0x{lower & 0xFFFFFF:x}u) == 0xFFFFFFu) ? 1 : 0;')
    elif op in (0x18, 0x1A, 0x1B) and EFU_NATIVE:                       # FMEQ / FMAND / FMOR (execLower's lines)
        if vit:
            other = f'static_cast<uint32_t>(static_cast<uint16_t>(s.vi[{vis}]))'
            if op == 0x18:
                L.append(f's.vi[{vit}] = ((s.mac & 0xFFFFu) == {other}) ? 1 : 0;')
            else:
                L.append(f's.vi[{vit}] = static_cast<int32_t>(s.mac {"&" if op == 0x1A else "|"} {other});')
    elif op == 0x1C:                                                    # FCGET
        if TRACK:
            L.append('vu.tc2ClipWhole();')
        if vit:
            L.append(f's.vi[{vit}] = static_cast<int32_t>(s.clip & 0x0FFFu);')
    elif op == 0x20:                                                    # B
        e.branch = ('always', target)
    elif op == 0x21:                                                    # BAL
        if vit:
            L.append(f's.vi[{vit}] = {(address + 16) // 8};')
        e.branch = ('always', target)
    elif op in (0x24, 0x25):                                            # JR / JALR
        # JR / JALR read the current VI (no branch VI-delay backup; PCSX2 _vuJR / mVUanalyzeJump)
        L.append(f'jumpTarget = (static_cast<uint32_t>(static_cast<uint16_t>({"0" if vis == 0 else f"s.vi[{vis}]"})) * 8u) & 0x3FFFu;')
        if LEAN and (CLIP_NOW or Q_NOW):                                # now_plan counted on this being a return
            L.append('Vu1Compiled::checkReturn(vu, jumpTarget);')
        if op == 0x25 and vit:
            L.append(f's.vi[{vit}] = {(address + 16) // 8};')
        e.branch = ('jump',)
    elif op in (0x28, 0x29):                                            # IBEQ / IBNE
        sym = '==' if op == 0x28 else '!='
        L.append(f'taken = static_cast<int16_t>({branch_vi(vis)}) {sym} static_cast<int16_t>({branch_vi(vit)});')
        e.branch = ('if', target)
    elif op in (0x2C, 0x2D, 0x2E, 0x2F):                                # IBLTZ / IBGTZ / IBLEZ / IBGEZ
        sym = {0x2C: '<', 0x2D: '>', 0x2E: '<=', 0x2F: '>='}[op]
        L.append(f'taken = static_cast<int16_t>({branch_vi(vis)}) {sym} 0;')
        e.branch = ('if', target)
    elif op == 0x40 and (lower & 0x3F) in (0x30, 0x31, 0x32, 0x34, 0x35):
        direct = lower & 0x3F
        if direct == 0x32:                                              # IADDI
            imm5 = (lower >> 6) & 0x1F
            imm5 = imm5 - 32 if imm5 & 0x10 else imm5
            if vit:
                L.append(f's.vi[{vit}] = static_cast<int16_t>(s.vi[{vis}] + ({imm5}));')
        elif vid:
            if direct == 0x30:
                L.append(f's.vi[{vid}] = static_cast<int16_t>(s.vi[{vis}] + s.vi[{vit}]);')
            elif direct == 0x31:
                L.append(f's.vi[{vid}] = static_cast<int16_t>(s.vi[{vis}] - s.vi[{vit}]);')
            elif direct == 0x34:
                L.append(f's.vi[{vid}] = s.vi[{vis}] & s.vi[{vit}];')
            else:
                L.append(f's.vi[{vid}] = s.vi[{vis}] | s.vi[{vit}];')
    elif op == 0x40 and (lower & 0x3F) >= 0x3C:
        sp = lower_special(lower)
        now = 'Now' if LEAN and Q_NOW else ''                           # Q stored at once (now_plan)
        if sp == 0x30:                                                  # MOVE
            if lanes_of(dest):
                L.append(f'vu1v::store<0x{components(dest):x}u>(s.vf[{vft}], vu1v::load(s.vf[{vfs}]));')
                e.writes_vf0 |= vft == 0
        elif sp == 0x31:                                                # MR32
            if lanes_of(dest):
                L.append(f'vu1v::store<0x{components(dest):x}u>(s.vf[{vft}], vu1v::rotate(vu1v::load(s.vf[{vfs}])));')
                e.writes_vf0 |= vft == 0
        elif sp in (0x34, 0x36):                                        # LQI / LQD
            L.append('{')
            if sp == 0x36 and vis:
                L.append(f'    s.vi[{vis}] = static_cast<int16_t>(s.vi[{vis}] - 1);')
            L.append(f'    const uint32_t addr = (static_cast<uint32_t>(static_cast<uint16_t>(s.vi[{vis}])) * 16u) & 0x3FFFu;')
            load_lanes(e, vft, dest, 'data + addr')
            if sp == 0x34 and vis:
                L.append(f'    s.vi[{vis}] = static_cast<int16_t>(s.vi[{vis}] + 1);')
            L.append('}')
        elif sp in (0x35, 0x37):                                        # SQI / SQD
            L.append('{')
            if sp == 0x37 and vit:
                L.append(f'    s.vi[{vit}] = static_cast<int16_t>(s.vi[{vit}] - 1);')
            L.append(f'    const uint32_t addr = (static_cast<uint32_t>(static_cast<uint16_t>(s.vi[{vit}])) * 16u) & 0x3FFFu;')
            L.append(f'    uint32_t w[4]; std::memcpy(w, s.vf[{vfs}], 16);')
            L += store_lines(dest)
            if sp == 0x35 and vit:
                L.append(f'    s.vi[{vit}] = static_cast<int16_t>(s.vi[{vit}] + 1);')
            L.append('}')
        elif sp == 0x38:                                                # DIV
            L.append(f'Vu1Compiled::div{now}(vu, s.vf[{vfs}][{(lower >> 21) & 3}], s.vf[{vft}][{(lower >> 23) & 3}]);')
        elif sp == 0x39:                                                # SQRT
            L.append(f'Vu1Compiled::sqrt{now}(vu, s.vf[{vft}][{(lower >> 23) & 3}]);')
        elif sp == 0x3A:                                                # RSQRT
            L.append(f'Vu1Compiled::rsqrt{now}(vu, s.vf[{vfs}][{(lower >> 21) & 3}], s.vf[{vft}][{(lower >> 23) & 3}]);')
        elif sp == 0x3B:                                                # WAITQ (the stall check waits)
            pass
        elif sp == 0x3C:                                                # MTIR
            if vit:
                L.append('{')
                L.append(f'    uint32_t f; std::memcpy(&f, &s.vf[{vfs}][{(lower >> 21) & 3}], 4);')
                L.append(f'    s.vi[{vit}] = static_cast<int32_t>(static_cast<int16_t>(f & 0xFFFFu));')
                L.append('}')
        elif sp == 0x3D:                                                # MFIR
            if lanes_of(dest):
                L.append(f'vu1v::store<0x{components(dest):x}u>(s.vf[{vft}], '
                         f'vu1v::splatBits(static_cast<int32_t>(static_cast<int16_t>(s.vi[{vis}] & 0xFFFF))));')
                e.writes_vf0 |= vft == 0
        elif sp == 0x3E:                                                # ILWR
            if vit:
                L.append('{')
                L.append(f'    const uint32_t addr = (static_cast<uint32_t>(static_cast<uint16_t>(s.vi[{vis}])) * 16u) & 0x3FFFu;')
                if TRACK:
                    L.append(f'    vu.tc2Read(addr, {8 >> first_lane()}u);')
                L.append(f'    uint32_t v; std::memcpy(&v, data + addr + {first_lane() * 4}, 4);')
                L.append(f'    s.vi[{vit}] = static_cast<int32_t>(static_cast<int16_t>(v & 0xFFFFu));')
                L.append('}')
        elif sp == 0x3F:                                                # ISWR
            L.append('{')
            L.append(f'    const uint32_t addr = (static_cast<uint32_t>(static_cast<uint16_t>(s.vi[{vis}])) * 16u) & 0x3FFFu;')
            L.append(f'    const uint32_t v = static_cast<uint32_t>(static_cast<uint16_t>(s.vi[{vit}] & 0xFFFF));')
            L.append('    const uint32_t w[4] = {v, v, v, v};')
            L += store_lines(dest)
            L.append('}')
        elif sp in (0x68, 0x69):                                        # XTOP / XITOP
            if vit:
                L.append(f's.vi[{vit}] = static_cast<int32_t>(s.{"top" if sp == 0x68 else "itop"} & 0x3FFu);')
        elif sp == 0x6C:                                                # XGKICK
            L.append(f'Vu1Compiled::startXgkick(vu, static_cast<uint32_t>(static_cast<uint16_t>(s.vi[{vis}])));')
        # [tc2-recomp] the lighting's instructions (TC2_VU1_EFU=0 at generation: left to the interpreter as before)
        elif sp == 0x64 and EFU_NATIVE:                                 # MFP: P as it is now (no wait)
            if lanes_of(dest):
                L.append(f'vu1v::store<0x{components(dest):x}u>(s.vf[{vft}], vu1v::splat(s.p));')
                e.writes_vf0 |= vft == 0
        elif 0x70 <= sp <= 0x73 and EFU_NATIVE:                         # ESADD / ERSADD / ELENG / ERLENG
            L.append(f'Vu1Compiled::efu(vu, 0x{sp:02x}u, s.vf[{vfs}]);')
        elif sp == 0x7B and EFU_NATIVE:                                 # WAITP (the stall check waits)
            pass
        else:
            generic()
    else:
        generic()


# ---------------------------------------------------------------------------------------------------------------------
# The pairs: a pair's work, then the copies of it (as a normal pair, as a branch's delay slot, as the E-bit delay slot)
class Program:
    def __init__(self, number, vu, code):
        self.number, self.vu, self.code = number, vu, code
        self.pairs = {}
        for k in range(len(code) // 8):
            lower, upper = struct.unpack_from('<II', code, k * 8)
            self.pairs[vu + k * 8] = Pair(vu + k * 8, lower, upper)
        self.generic = {}

    def plain(self, address):
        """Can run as a delay slot here: no branch, no E / D / T bit, not reserved."""
        p = self.pairs.get(address)
        return p is not None and not (p.branch or p.e_bit or p.d_bit or p.t_bit or p.reserved)

    def compiled(self, address):
        """Gets a normal (enterable) copy."""
        p = self.pairs.get(address)
        return p is not None and not (p.reserved or p.d_bit or p.t_bit or (p.e_bit and p.branch))


def next_pc(address):
    return (address + 8) % CODE_SIZE


def components(lanes):
    """VU dest lanes (x = 8 ... w = 1) -> a component mask (bit c = component c, x = bit 0)."""
    return sum(1 << c for c in lanes_of(lanes))


def pair_work(prog, p, exit_stmt, ready=None):
    """The pair from its budget check to its write marks (the interpreter's loop body up to the pc update)."""
    out = []
    if LEAN:
        out.append(f'if (cyc >= limit) {{ cycle = cyc; if (cyc >= nextCommit) Vu1Compiled::commit(vu); '
                   f'if (cyc >= budgetEnd || stop) {exit_stmt} VU1L_LIMIT(); }}')
    else:
        out.append(f'if (cyc >= budgetEnd || stop) {exit_stmt}')
    # stall test: any read lane not ready at cyc (= calculatePairReadyCycle(...) > cycle); the stall itself is the
    # interpreter's loop (Vu1Compiled::stall), which advances the cycle — reloaded after it
    late = []
    for reg, lanes in ([] if THROUGHPUT else p.stall_vf):
        if ready is not None:
            lanes=sum(lane(c) for c in range(4) if lanes&lane(c) and ready[reg*4+c]!=0)
        if not lanes:continue
        late.append(f'vu1fast::lanesAfter<0x{components(lanes):x}u>(vfReady + {reg * 4}, cyc)')
    for r in range(1, 16):
        if p.stall_vi & (1 << r) and not THROUGHPUT and (ready is None or ready[128+r]!=0):
            late.append(f'static_cast<unsigned>(viReady[{r}] > cyc)')
    acc=p.stall_acc if ready is None else sum(lane(c) for c in range(4) if p.stall_acc&lane(c) and ready[144+c]!=0)
    if acc and not THROUGHPUT:
        late.append(f'vu1fast::lanesAfter<0x{components(acc):x}u>(accReady, cyc)')
    if p.lo.pipeline == FDIV or p.lo.wait_q:
        late.append('static_cast<unsigned>(fdiv.valid && fdiv.readyCycle > cyc)')
    if p.lo.pipeline == EFU:
        late.append('static_cast<unsigned>(efuReady > cyc)')
    if p.lo.wait_p:
        late.append('static_cast<unsigned>((efu[0].valid && efu[0].readyCycle > cyc) || (efu[1].valid && efu[1].readyCycle > cyc))')
    if p.lo.pipeline == XGKICK:
        late.append('static_cast<unsigned>(kickActive)')
    if late:
        out.append(f'if (({" | ".join(late)}) != 0u)')
        out.append('{')
        if LEAN:    # the stall advanced the real cycle; the exit writes the local back, so reload it first
            out.append(f'    if (!Vu1Compiled::stall(vu, dec[{p.index}], budgetEnd)) {{ cyc = cycle; {exit_stmt} }}')
        else:
            out.append(f'    if (!Vu1Compiled::stall(vu, dec[{p.index}], budgetEnd)) {exit_stmt}')
        out.append('    cyc = cycle;')
        out.append('}')

    e_up, e_lo = Emitted(), Emitted()
    emit_upper(e_up, p.address, p.upper)
    if not p.i_bit:
        emit_lower(e_lo, p.address, p.lower, p.upper)
    for e in (e_up, e_lo):
        if e.generic:
            prog.generic[e.generic] = prog.generic.get(e.generic, 0) + 1
    backup = p.lower_vi_write and p.lo.delays_branch
    if backup:
        out.append(f'const int32_t oldVi = s.vi[{p.lower_vi_write}];')
    if p.i_bit:
        out += e_up.lines
        out.append(f's.i = vu1fast::fromBits(0x{f32_normalised_bits(p.lower):08x}u);')
    elif p.shadow:
        out.append(f'float shadowOld[4]; std::memcpy(shadowOld, s.vf[{p.shadow}], 16);')
        out += e_up.lines
        out.append(f'float shadowNew[4]; std::memcpy(shadowNew, s.vf[{p.shadow}], 16);')
        out.append(f'std::memcpy(s.vf[{p.shadow}], shadowOld, 16);')
        out += e_lo.lines
        out.append(f'std::memcpy(s.vf[{p.shadow}], shadowNew, 16);')
    else:
        out += e_up.lines + e_lo.lines
    out.append('bkValid = false;')
    for reg, lanes, lat in ((p.mark_lower[0], p.mark_lower[1], p.mark_lower_lat),
                            (p.mark_upper[0], p.mark_upper[1], p.mark_upper_lat)):
        if reg and lanes and not THROUGHPUT:
            out.append(f'vu1fast::markReady<0x{components(lanes):x}u>(vfReady + {reg * 4}, cyc + {lat}u);')
    for r in range(1, 16):
        if p.mark_vi & (1 << r) and not THROUGHPUT:
            out.append(f'viReady[{r}] = cyc + {p.mark_vi_lat}u;')
    if p.mark_acc and not THROUGHPUT:
        out.append(f'vu1fast::markReady<0x{components(p.mark_acc):x}u>(accReady, cyc + 1u);')
    if p.settle is not None and not THROUGHPUT:
        out.append(f'settle = std::max(settle, cyc + {p.settle}u);')
    if backup:
        out.append(f'bkValue = oldVi; bkReg = {p.lower_vi_write}; bkValid = true;')
    if e_up.writes_vf0 or e_lo.writes_vf0:
        out.append('{ static const float vf0[4] = {0.0f, 0.0f, 0.0f, 1.0f}; std::memcpy(s.vf[0], vf0, 16); }')
    if e_up.writes_vi0 or e_lo.writes_vi0:
        out.append('s.vi[0] = 0;')
    if LEAN and any('Vu1Compiled::' in x and 'Now(' not in x for x in out[1:]):
        # a pair that calls a helper: the helper reads the real cycle, and may queue a commit or ask to stop
        out.insert(1, 'cycle = cyc;')
        out.append('VU1L_LIMIT();')
    branch = e_lo.branch
    comment = (f'// 0x{p.address:04x}: {upper_name(p.upper)}{"[E]" if p.e_bit else ""}{"[I]" if p.i_bit else ""} | '
               + (f'LOI 0x{p.lower:08x}' if p.i_bit else lower_name(p.lower)))
    return comment, out, branch


def emit_chunk(prog, start, end, fn_name, analysis=None):
    """One C++ function: the normal copies of the pairs in [start, end) plus their delay-slot / end copies."""
    inside = [a for a in sorted(prog.pairs) if start <= a < end and prog.compiled(a)]
    labels = set(inside)
    body, tails = [], []

    def goto(target):
        return f'goto P_{target:04x};' if target in labels else f'VU1C_EXIT(0x{target:04x}u);'

    for a in inside:
        p = prog.pairs[a]
        comment, work, branch = pair_work(prog, p, f'VU1C_EXIT(0x{a:04x}u);',analysis.get(('P',a)) if analysis else None)
        body.append(f'P_{a:04x}: {comment}')
        body.append('{')
        if branch and branch[0] == 'if':
            body.append('    bool taken;')
        body += ['    ' + x for x in work]
        nxt = next_pc(a)
        if p.e_bit:
            body.append('    s.ebit = true;')
            body.append('    VU1C_ADVANCE();')
            body.append(f'    goto E_{a:04x};')
            # the E-bit delay slot: runs, then the program is over
            tails.append(f'E_{a:04x}: // the E-bit delay slot')
            if prog.plain(nxt):
                comment2, work2, _ = pair_work(prog, prog.pairs[nxt], f'VU1C_EXIT(0x{nxt:04x}u);',analysis.get(('E',a)) if analysis else None)
                tails.append('{ ' + comment2)
                tails += ['    ' + x for x in work2]
                tails.append(f'    s.pc = 0x{next_pc(nxt):04x}u;')
                tails.append('    VU1C_ADVANCE();')
                if LEAN:
                    tails.append('    VU1L_SYNC();')
                tails.append('    pairsRun += pairs;')
                tails.append('    return Vu1CompiledResult::ProgramEnded;')
                tails.append('}')
            else:
                tails.append(f'VU1C_EXIT(0x{nxt:04x}u);')
        elif branch:
            body.append('    VU1C_ADVANCE();')
            if branch[0] == 'if':
                body.append(f'    if (taken) goto D_{a:04x};')
                if nxt != end or nxt in labels:
                    body.append('    ' + goto(nxt))
                else:
                    body.append(f'    VU1C_EXIT(0x{nxt:04x}u);')
            else:
                body.append(f'    goto D_{a:04x};')
            # the delay slot, then the branch target
            dynamic = branch[0] == 'jump'
            tgt = 'jumpTarget' if dynamic else f'0x{branch[1]:04x}u'
            tails.append(f'D_{a:04x}: // the delay slot of the branch at 0x{a:04x}')
            if prog.plain(nxt):
                comment2, work2, _ = pair_work(prog, prog.pairs[nxt], f'VU1C_EXIT_DELAY(0x{nxt:04x}u, {tgt});',analysis.get(('D',a)) if analysis else None)
                tails.append('{ ' + comment2)
                tails += ['    ' + x for x in work2]
                tails.append('    VU1C_ADVANCE();')
                if dynamic:
                    tails.append('    s.pc = jumpTarget;')
                    tails.append('    goto dispatch;')
                else:
                    tails.append('    ' + goto(branch[1]))
                tails.append('}')
            else:
                tails.append(f'VU1C_EXIT_DELAY(0x{nxt:04x}u, {tgt});')
        else:
            body.append('    VU1C_ADVANCE();')
            if nxt not in labels or nxt != (a + 8):
                body.append('    ' + goto(nxt))
        body.append('}')

    out = [f'static Vu1CompiledResult {fn_name}(VU1Interpreter &vu, uint64_t budgetEnd, uint64_t &pairsRun)', '{']
    out += ['    ' + x for x in [
        'VU1State &s = Vu1Compiled::state(vu);',
        'uint64_t &cycle = Vu1Compiled::cycle(vu);',
        'uint64_t cyc = cycle; // in a register: written through at every advance, reloaded after a stall',
        'const uint64_t &nextCommit = Vu1Compiled::nextCommitCycle(vu);',
        'const bool &kickActive = Vu1Compiled::xgkickActive(vu);',
        'const bool &stop = Vu1Compiled::stopRequested(vu);',
        'uint64_t *const vfReady = Vu1Compiled::vfReadyData(vu);',
        'uint64_t *const viReady = Vu1Compiled::viReadyData(vu);',
        'uint64_t *const accReady = Vu1Compiled::accReadyData(vu);',
        'uint64_t &settle = Vu1Compiled::settleCycle(vu);',
        'bool &bkValid = Vu1Compiled::branchBackupValid(vu);',
        'int32_t &bkValue = Vu1Compiled::branchBackupValue(vu);',
        'uint8_t &bkReg = Vu1Compiled::branchBackupReg(vu);',
        'const auto &fdiv = Vu1Compiled::fdiv(vu);',
        'const auto &efu = Vu1Compiled::efu(vu);',
        'const uint64_t &efuReady = Vu1Compiled::efuResourceReady(vu);',
        'uint8_t *const data = Vu1Compiled::vuData(vu);',
        'const auto *const dec = Vu1Compiled::decodedPairs(vu);',
        'uint64_t pairs = 0u;',
        'uint32_t jumpTarget = 0u;',
        '(void)fdiv; (void)efu; (void)efuReady; (void)data; (void)jumpTarget; (void)kickActive;']]
    out.append('dispatch:')
    out.append('    switch (s.pc)')
    out.append('    {')
    for a in inside:
        out.append(f'    case 0x{a:04x}u: goto P_{a:04x};')
    out.append('    default: VU1C_EXIT(s.pc);')
    out.append('    }')
    out += body + tails
    out.append('}')
    if LEAN:
        at = out.index('dispatch:')
        out.insert(at, '    uint64_t limit = stop ? 0u : std::min<uint64_t>(budgetEnd, nextCommit);')
        out = [x.replace('VU1C_', 'VU1L_') for x in out]
    if LEAN and BKLOCAL:
        renamed = []
        for x in out:
            stripped = x.strip()
            if stripped == 'bool &bkValid = Vu1Compiled::branchBackupValid(vu);':
                renamed += ['    bool &bkValidRef = Vu1Compiled::branchBackupValid(vu);', '    bool bkValid = bkValidRef;']
            elif stripped == 'int32_t &bkValue = Vu1Compiled::branchBackupValue(vu);':
                renamed += ['    int32_t &bkValueRef = Vu1Compiled::branchBackupValue(vu);', '    int32_t bkValue = bkValueRef;']
            elif stripped == 'uint8_t &bkReg = Vu1Compiled::branchBackupReg(vu);':
                renamed += ['    uint8_t &bkRegRef = Vu1Compiled::branchBackupReg(vu);', '    uint8_t bkReg = bkRegRef;']
            elif stripped == 'return Vu1CompiledResult::ProgramEnded;':
                indent = x[:len(x) - len(x.lstrip())]
                renamed += [indent + 'VU1L_BKSAVE();', x]
            else:
                renamed.append(x)
        if sum(1 for x in renamed if x.strip().startswith(('bool bkValid =', 'int32_t bkValue =', 'uint8_t bkReg ='))) != 3:
            raise SystemExit(f'BKLOCAL: the branch backup declarations of {fn_name} were not found')
        out = renamed
    if LEAN and SHADOW:
        out = shadow(out)
    else:   # this variant writes VF / ACC without keeping the clamped copies
        out.insert(out.index('dispatch:'), '    Vu1Compiled::clampDirty(vu) |= 0x1FFFFFFFFull | (1ull << 44);')
    if LEAN and LOCAL:
        out = localise(out)
    if LEAN and FOLD and not TRY:
        out = fold_tests(out, fn_name)
    if LEAN and 'noclamp' in TRY:
        out = [x.replace('vu1v::operand(', '(').replace('vu1fast::operand(', '(') for x in out]
    if LEAN and 'nolimit' in TRY:
        out = [x for x in out if not x.lstrip().startswith('if (cyc >= limit)')]
    if LEAN and 'fewlimit' in TRY:
        # the budget test only in pairs a branch or jump lands on (loops still reach one, so programs end)
        import re
        targets = set(re.findall(r'goto (P_[0-9a-f]{4});', '\n'.join(x for x in out if not x.lstrip().startswith('case '))))
        kept, label = [], None
        for x in out:
            m = re.match(r'^(P_[0-9a-f]{4}):', x)
            if m:
                label = m.group(1)
            elif re.match(r'^[A-Z]_[0-9a-f]{4}:', x):
                label = None
            if x.lstrip().startswith('if (cyc >= limit)') and label is not None and label not in targets:
                continue
            kept.append(x)
        out = kept
    return out, inside


# [tc2-recomp] TC2_VU1_LOCAL=1 at generation (trial, 2026-11-17): a lean function works on a copy of the unit's
# registers of its own (`s`, a local VU1State; `real` is the unit's) and writes it back wherever it returns. The
# unit's registers are reached through a pointer, and every store to VU memory (bytes) may alias them as far as the
# C++ compiler can tell, so each instruction loaded its operands from memory and stored its result back; a local
# whose address goes nowhere can live in the processor's registers.
# What still touches the unit's own registers, and how the two are kept in step:
#   commit / stall (queued clip flags, Q, P, MAC, status land in `real`): those five pushed before, pulled after;
#   the "now" forms of DIV / SQRT / RSQRT and CLIP / FCSET (they write `real`): the same;
#   an instruction left to the interpreter (runUpper, execLower): everything written out before, read back after;
#   every return: `real = s` (after the last commit).
# Not with TC2_VU1_TRACK (its clip-flag notes read the unit's own register).
LOCAL = os.environ.get('TC2_VU1_LOCAL') == '1' and not TRACK
_STALL = None

# [tc2-recomp] Clamped copies (2026-11-17; TC2_VU1_SHADOW=0 at generation turns it off). Every operand of the VU's
# arithmetic is clamped first (denormals -> signed zero, Inf / NaN -> signed max), and so is every result. Timed with
# TC2_VU1_TRY=noclamp, the operand clamps were 16-19% of a chain. A result is already clamped when it is written, so
# only what comes from memory or is copied raw can differ: the unit keeps a clamped copy of VF0..31 and ACC
# (VU1Interpreter::m_clamped, row 32 = ACC), the lean code writes it with the register (`storeClean` when the value
# is a clamped result: the same value twice; `storeRaw` when not: one clamp at the write) and reads it wherever an
# operand was clamped. Code that does not keep the copies marks rows dirty (m_clampDirty) and the lean code refreshes
# them where it starts, after a commit, a stall and an instruction left to the interpreter.
# TC2_VU1_CLAMP_CHECK=1 at generation: every pair first checks every copy against its register (slow; for testing).
SHADOW = os.environ.get('TC2_VU1_SHADOW', '1') != '0' and not LOCAL
CLAMP_CHECK = os.environ.get('TC2_VU1_CLAMP_CHECK') == '1'
# The unit runs with flush-to-zero on and rounding toward zero (ps2_vu1_core.cpp, kVuFloatMode): the sum, difference
# or product of two clamped operands is then never a denormal, an infinity or a NaN, so its result clamp is dropped
# (TC2_VU1_FTZ=0 at generation keeps it). The runtime checks at start that the processor behaves so.
FTZ = os.environ.get('TC2_VU1_FTZ', '1') != '0'
# [tc2-recomp] 2026-11-18: the lean code keeps the branch backup (bkValid / bkValue / bkReg: the VI value a branch reads
# when the pair before it wrote that VI) in locals, read at entry and written back at every return (VU1L_EXIT,
# VU1L_BKSAVE before a program end). They were references into the unit, so every pair stored `bkValid = false`
# to memory, among the stores to VU memory (bytes, which may alias anything). Only the interpreter's own pairs
# and these functions touch them; no helper the lean code calls does. TC2_VU1_BKLOCAL=0 at generation: as before.
BKLOCAL = os.environ.get('TC2_VU1_BKLOCAL', '1') != '0' and not LOCAL
# [tc2-recomp] 2026-11-18: straight runs without the per-pair budget test (TC2_VU1_FOLD=0 at generation: as before).
# Every pair of the lean code starts with `if (cyc >= limit) {...}` (a commit is due, the budget is used up, or a stop
# was asked for). Timed with TC2_VU1_TRY=fewlimit, those tests were 6-12% of a chain on one thread. Within a run of
# pairs that follow each other with no helper call (which may move `limit`), no stall (which moves `cyc` by more than
# one), no branch and no other way in, pair k of the run sees cyc = cyc0 + k and the same limit, so none of the run's
# tests can fire when cyc0 + n <= limit. fold_tests() keeps every pair as it was and adds a second copy of each such
# run without the tests (F_xxxx), entered from the run's first pair when that one check passes; the copy ends where
# the run does and goes on to the next pair's normal copy (another run's head). Entries from the dispatch switch and
# a failed check take the normal copies, so the code does exactly what it did; it is only larger.
FOLD = os.environ.get('TC2_VU1_FOLD', '1') != '0' and not LOCAL
FOLD_STATS = {'runs': 0, 'pairs': 0, 'lines': 0}
# TC2_VU1_FOLD_CHECK=1 at generation (testing only): the copies keep their tests, and a test that fires in one
# (which the head check says cannot happen) prints a line on stderr; the code then behaves as the normal copy.
FOLD_CHECK = os.environ.get('TC2_VU1_FOLD_CHECK') == '1'
_CLEAN =('vu1v::operand(', 'vu1v::fused<', 'vu1v::max(', 'vu1v::min(', 'vu1v::abs(', 'vu1v::intToFloat(')


def shadow(lines):
    import re
    read_v = re.compile(r'vu1v::operand\(vu1v::load\(s\.vf\[(\d+)\]\)\)')
    read_s = re.compile(r'vu1fast::operand\(s\.vf\[(\d+)\]\[(\d)\]\)')
    store = re.compile(r'^(\s*)vu1v::store<(0x[0-9a-f]+)u>\((s\.vf\[(\d+)\]|s\.acc), (.*)\);$')
    writes = (re.compile(r'memcpy\(s\.vf\[(\d+)\]'), re.compile(r's\.vf\[(\d+)\]\[\d\]\s*=(?!=)'),
              re.compile(r'storeu_ps\(s\.vf\[(\d+)\]'), re.compile(r'vu1v::store<0x[0-9a-f]+u>\(s\.vf\[(\d+)\]'))
    acc_writes = (re.compile(r'memcpy\(s\.acc\b'), re.compile(r's\.acc\[\d\]\s*=(?!=)'), re.compile(r'storeu_ps\(s\.acc\b'),
                  re.compile(r'vu1v::store<0x[0-9a-f]+u>\(s\.acc\b'))
    out = []
    for x in lines:
        indent = x[:len(x) - len(x.lstrip())]
        if re.search(r's\.vf\[[^0-9]', x):
            raise SystemExit(f'shadow(): a register picked at run time: {x.strip()}')
        if x.strip() == 'dispatch:':
            out.append('    float (*const clampedVf)[4] = Vu1Compiled::clamped(vu);')
            out.append('    Vu1Compiled::refreshClamps(vu);')
            out.append(x)
            continue
        x = read_v.sub(r'vu1v::load(clampedVf[\1])', x)
        x = x.replace('vu1v::operand(vu1v::load(s.acc))', 'vu1v::load(clampedVf[32])')
        x = read_s.sub(r'clampedVf[\1][\2]', x)
        x = x.replace('Vu1Compiled::commit(vu)', 'Vu1Compiled::commitLean(vu)')
        x = x.replace('Vu1Compiled::runUpper(', 'Vu1Compiled::runUpperLean(').replace('Vu1Compiled::execLower(', 'Vu1Compiled::execLowerLean(')
        m = store.match(x)
        if m:
            row = '32' if m.group(3) == 's.acc' else m.group(4)
            value = m.group(5)
            how = 'storeClean' if value.startswith(_CLEAN) else 'storeRaw'
            plain = re.fullmatch(r'vu1v::operand\((vu1v::(?:add|sub|mul)\(a, b\))\)', value)
            if FTZ and plain:   # clamped operands, flush-to-zero, rounding toward zero: the result is clamped as it is
                value = plain.group(1)
            out.append(f'{m.group(1)}vu1v::{how}<{m.group(2)}u>({m.group(3)}, clampedVf[{row}], {value});')
            continue
        out.append(x)
        if x.strip() == 'cyc = cycle;':     # after a stall
            out.append(f'{indent}Vu1Compiled::refreshClamps(vu);')
        rows = {g.group(1) for w in writes for g in w.finditer(x)}
        for row in sorted(rows, key=int):
            out.append(f'{indent}vu1v::store<0xfu>(clampedVf[{row}], vu1v::operand(vu1v::load(s.vf[{row}])));')
        if any(w.search(x) for w in acc_writes):
            out.append(f'{indent}vu1v::store<0xfu>(clampedVf[32], vu1v::operand(vu1v::load(s.acc)));')
        if CLAMP_CHECK and re.match(r'^P_[0-9a-f]{4}: ', x):
            out.append('Vu1Compiled::checkClamps(vu, "pair");')
    return out


def fold_tests(lines, fn_name):
    """See FOLD. Works on the finished text of one lean function."""
    import re
    label = re.compile(r'^P_([0-9a-f]{4}):')
    targets = set(re.findall(r'goto P_([0-9a-f]{4});', '\n'.join(x for x in lines if not x.lstrip().startswith('case '))))
    blocks = []     # [address, label line index, '{' line index, '}' line index]
    i = 0
    while i < len(lines):
        m = label.match(lines[i])
        if not m:
            i += 1
            continue
        open_at = next(j for j in range(i + 1, len(lines)) if lines[j] == '{')
        close_at = next(j for j in range(open_at + 1, len(lines)) if lines[j] == '}')
        blocks.append([int(m.group(1), 16), i, open_at, close_at])
        i = close_at + 1

    def test_at(b):
        found = [j for j in range(b[2] + 1, b[3]) if lines[j].lstrip().startswith('if (cyc >= limit)')]
        return found[0] if len(found) == 1 else None

    def ends_run(b):
        body = [lines[j].strip() for j in range(b[2] + 1, b[3])]
        # a helper call (VU1L_LIMIT after it: limit may have moved; a stall is one too), or the pair does not just
        # fall through to the next one (a branch, the E bit, a jump or an exit)
        return 'VU1L_LIMIT();' in body or not body or body[-1] != 'VU1L_ADVANCE();'

    runs, k = [], 0
    while k < len(blocks):
        run = [blocks[k]]
        while (not ends_run(run[-1]) and k + len(run) < len(blocks)):
            nxt = blocks[k + len(run)]
            if (nxt[0] != run[-1][0] + 8 or nxt[1] != run[-1][3] + 1 or f'{nxt[0]:04x}' in targets
                    or test_at(nxt) is None):
                break
            run.append(nxt)
        k += len(run)
        if len(run) >= 2 and all(test_at(b) is not None for b in run):
            runs.append(run)

    heads, copies = {}, []
    for run in runs:
        head, last = run[0], run[-1]
        n = len(run)
        heads[test_at(head)] = f'    if (cyc + {n}u <= limit) goto F_{head[0]:04x}; // the next {n} pairs without the budget test'
        copies.append(f'F_{head[0]:04x}: // 0x{head[0]:04x} .. 0x{last[0]:04x} without the budget test (cyc + {n} <= limit at 0x{head[0]:04x})')
        for b in run:
            t = test_at(b)
            copies.append('{ ' + lines[b[1]].split(':', 1)[1].strip())
            copies += ['    ' + lines[j] for j in range(b[1] + 1, b[2])]   # (TC2_VU1_CLAMP_CHECK's line, if any)
            if FOLD_CHECK:
                said = (f'{{ static bool said = false; if (!said) {{ said = true; std::fprintf(stderr, "[tc2:fold-check] '
                        f'a budget test fired in a straight run: {fn_name} 0x{b[0]:04x} (run from 0x{head[0]:04x})\\n"); }} }}')
                copies += [lines[j].replace('if (cyc >= limit) { ', 'if (cyc >= limit) { ' + said + ' ', 1) if j == t else lines[j]
                           for j in range(b[2] + 1, b[3])]
            else:
                copies += [lines[j] for j in range(b[2] + 1, b[3]) if j != t]
            copies.append('}')
        if lines[last[3] - 1].strip() == 'VU1L_ADVANCE();':   # it falls through to the next pair
            after = last[0] + 8
            following = [b for b in blocks if b[1] == last[3] + 1]
            if not following or following[0][0] != after:
                raise SystemExit(f'fold_tests: {fn_name} 0x{last[0]:04x} falls through to no pair')
            copies.append(f'goto P_{after:04x};')
        FOLD_STATS['runs'] += 1
        FOLD_STATS['pairs'] += n
    out = []
    for j, x in enumerate(lines):
        if j in heads:
            out.append(heads[j])
        out.append(x)
    if not copies:
        return out
    if out[-1] != '}':
        raise SystemExit(f'fold_tests: {fn_name} does not end with its closing brace')
    FOLD_STATS['lines'] += len(copies)
    return out[:-1] + copies + ['}']


def localise(lines):
    import re
    out = []
    for x in lines:
        indent = x[:len(x) - len(x.lstrip())]
        if x.strip() == 'VU1State &s = Vu1Compiled::state(vu);':
            out += [indent + 'VU1State &real = Vu1Compiled::state(vu);', indent + 'VU1State s = real;']
            continue
        x = x.replace('Vu1Compiled::commit(vu);', '{ VU1L_PUSH5(); Vu1Compiled::commit(vu); VU1L_PULL5(); }')
        m = re.search(r'if \(!Vu1Compiled::stall\(vu, dec\[(\d+)\], budgetEnd\)\)', x)
        if m:
            x = x.replace(m.group(0), f'VU1L_PUSH5(); const bool stallOk = Vu1Compiled::stall(vu, dec[{m.group(1)}], budgetEnd); '
                                      f'VU1L_PULL5(); if (!stallOk)')
        if 'Vu1Compiled::runUpper(' in x or 'Vu1Compiled::execLower(' in x:
            out += [indent + 'real = s;', x, indent + 's = real;']
            continue
        if any(k in x for k in ('Vu1Compiled::divNow(', 'Vu1Compiled::sqrtNow(', 'Vu1Compiled::rsqrtNow(', 'vu.tc2ClipNow(', 'vu.tc2ClipSetNow(')):
            out += [indent + 'VU1L_PUSH5();', x, indent + 'VU1L_PULL5();']
            continue
        out.append(x.replace('return Vu1CompiledResult::ProgramEnded;', 'goto vu1l_ended;'))
    # one place a function leaves by (each return writing every register back made the code several times larger)
    assert out[-1] == '}'
    out[-1:] = ['vu1l_leave:', '    VU1L_SYNC(); real = s; pairsRun += pairs; return Vu1CompiledResult::Continue;',
                'vu1l_ended:', '    real = s; return Vu1CompiledResult::ProgramEnded;', '}']
    return out


def tc3_ready_analysis(prog,start,end,roots):
    inside={a for a in prog.pairs if start<=a<end and prog.compiled(a)}
    nodes={};succ={}
    for a in sorted(inside):
        p=prog.pairs[a];nxt=next_pc(a);key=('P',a);nodes[key]=p;edges=[]
        e=Emitted()
        if not p.i_bit:emit_lower(e,a,p.lower,p.upper)
        branch=e.branch
        if p.branch and branch is None:return {}
        if p.e_bit:
            if prog.plain(nxt):nodes[('E',a)]=prog.pairs[nxt];succ[('E',a)]=[];edges=[('E',a)]
        elif branch:
            if prog.plain(nxt):
                dk=('D',a);nodes[dk]=prog.pairs[nxt];edges.append(dk)
                succ[dk]=[('P',x) for x in inside] if branch[0]=='jump' else ([('P',branch[1])] if branch[1] in inside else [])
            if branch[0]=='if' and nxt in inside:edges.append(('P',nxt))
        elif nxt in inside:edges=[('P',nxt)]
        succ[key]=edges
    # Upper bounds on lane-ready delay at this context. INF is unbounded, never decremented.
    # Each successful read check proves that lane ready before the pair issues. A write
    # replaces that fact with its exact latency. Stalls can only improve other bounds.
    INF=1000000
    def transfer(p,old):
        eu=Emitted();el=Emitted();emit_upper(eu,p.address,p.upper)
        if not p.i_bit:emit_lower(el,p.address,p.lower,p.upper)
        if eu.generic or el.generic:return (INF,)*148
        out=list(old)
        for reg,mask in p.stall_vf:
            for c in range(4):
                if mask&lane(c):out[reg*4+c]=0
        for r in range(1,16):
            if p.stall_vi&(1<<r):out[128+r]=0
        for c in range(4):
            if p.stall_acc&lane(c):out[144+c]=0
        for (reg,mask),lat in ((p.mark_lower,p.mark_lower_lat),(p.mark_upper,p.mark_upper_lat)):
            if reg:
                for c in range(4):
                    if mask&lane(c):out[reg*4+c]=lat
        for r in range(1,16):
            if p.mark_vi&(1<<r):out[128+r]=p.mark_vi_lat
        for c in range(4):
            if p.mark_acc&lane(c):out[144+c]=1
        return tuple(v if v==INF else max(0,v-1) for v in out)
    states={};work=[];unknown=(INF,)*148
    for root in roots:
        k=('P',root)
        if k in nodes:states[k]=unknown;work.append(k)
    while work:
        k=work.pop();out=transfer(nodes[k],states[k])
        for dest in succ.get(k,[]):
            prev=states.get(dest);merged=out if prev is None else tuple(max(a,b) for a,b in zip(prev,out))
            if merged!=prev:states[dest]=merged;work.append(dest)
    return states


def main():
    if not os.path.exists(ELF):
        sys.exit(f'vu1_recomp: {ELF} not found (python tools\\prepare_disc.py "<your disc>" first)')
    ranges = os.environ.get('HCTP_VU1_RANGES')
    if not ranges and os.path.basename(ELF).upper().startswith('SLUS_207.87'):
        # HCTP: every VU1 MPG packet in the ELF (20 programs incl. the 9 overlays at VU 0x2a00), see hctp_vu1_ranges.txt
        ranges = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'hctp_vu1_ranges.txt')).read().strip()
    if ranges:
        # HCTP (Metrowerks ELF, no .vutext): the VIF MPG packets sit inside the main section; take them by vaddr range
        # ("start:end,..."; HCTP SLUS_207.87 = 0x44c6e4:0x44eb70,0x4526a4:0x452d08 - 11 programs, found from VENDETTA_VULOG)
        sets = []
        for r in ranges.split(','):
            start, end = (int(x, 16) for x in r.split(':'))
            sets += program_sets(start, read_vaddr_range(ELF, start, end))
    else:
        vaddr, vutext = read_vutext(ELF)
        sets = program_sets(vaddr, vutext)
    lines = ['// Generated by tools/vu1_recomp.py from the player-supplied TC3 ELF (the game\'s VU1 microprograms) - do not edit, do not commit.',
             '// See PS2Recomp ps2xRuntime/include/runtime/ps2_vu1_compiled.h.',
             '#include "runtime/ps2_vu1_compiled.h"',
             '',
             '#include <algorithm>',
             '#include <cmath>',
             '#include <cstdint>',
             '#include <cstdlib>',
             '#include <cstring>',
             '',
             '#if defined(_MSC_VER)',
             '#pragma float_control(precise, on, push) // the VU maths must not be reordered or fused',
             '#endif',
             '',
             '#define VU1C_EXIT(pcValue) do { s.pc = (pcValue); pairsRun += pairs; return Vu1CompiledResult::Continue; } while (0)',
             '#define VU1C_EXIT_DELAY(pcValue, target) do { s.branchPending = true; s.branchTarget = (target); s.branchDelay = 0u; VU1C_EXIT(pcValue); } while (0)',
             '#define VU1C_ADVANCE() do { cycle = ++cyc; if (cyc >= nextCommit) Vu1Compiled::commit(vu); if (kickActive) Vu1Compiled::progressXgkick(vu); ++pairs; } while (0)',
             '// the _lean variant (see LEAN in vu1_recomp.py)',
             '#define VU1L_LIMIT() (limit = stop ? 0u : std::min<uint64_t>(budgetEnd, nextCommit))',
             ] + ([
             # TC2_VU1_LOCAL (see localise): `s` is the function's own copy, `real` the unit's registers
             '#define VU1L_PUSH5() do { real.q = s.q; real.p = s.p; real.clip = s.clip; real.mac = s.mac; real.status = s.status; } while (0)',
             '#define VU1L_PULL5() do { s.q = real.q; s.p = real.p; s.clip = real.clip; s.mac = real.mac; s.status = real.status; } while (0)',
             '#define VU1L_SYNC() do { cycle = cyc; if (cyc >= nextCommit) { VU1L_PUSH5(); Vu1Compiled::commit(vu); VU1L_PULL5(); } } while (0)',
             '#define VU1L_EXIT(pcValue) do { s.pc = (pcValue); goto vu1l_leave; } while (0)',
             ] if LOCAL else [
             '#define VU1L_SYNC() do { cycle = cyc; if (cyc >= nextCommit) Vu1Compiled::commit(vu); } while (0)',
             ('#define VU1L_BKSAVE() do { bkValidRef = bkValid; bkValueRef = bkValue; bkRegRef = bkReg; } while (0)' if BKLOCAL
              else '#define VU1L_BKSAVE() do { } while (0)'),
             '#define VU1L_EXIT(pcValue) do { VU1L_SYNC(); VU1L_BKSAVE(); s.pc = (pcValue); pairsRun += pairs; return Vu1CompiledResult::Continue; } while (0)',
             ]) + [
             '#define VU1L_EXIT_DELAY(pcValue, target) do { s.branchPending = true; s.branchTarget = (target); s.branchDelay = 0u; VU1L_EXIT(pcValue); } while (0)',
             '#define VU1L_ADVANCE() do { ++cyc; ++pairs; } while (0)',
             '',
             'bool tc3P31Batch(VU1Interpreter &vu, uint64_t budgetEnd, uint64_t &pairsRun); // src/game/tc3_vu1_p31.cpp',
             'int tc2P30Batch(VU1Interpreter &vu, uint64_t budgetEnd, uint64_t &pairsRun); // src/game/tc2_vu1_p30.cpp',
             'bool tc2P30Direct(VU1Interpreter &vu, uint64_t budgetEnd, uint64_t &pairsRun);',
             'extern PS2_HOST_DATA Vu1CompiledFn g_tc3Vu1DirectWrapper; // ps2_vu1_core.cpp (TC3_VU1_DIRECT); PS2_HOST_DATA: ps2_host_api.h',
             'extern PS2_HOST_DATA bool (*g_tc3Vu1DirectFn)(VU1Interpreter &, uint64_t, uint64_t &);',
             '',
             'namespace',
             '{']
    global THROUGHPUT
    # TC3: '' keeps the interpreter's cycle timing; '_fast' (TC3_VU1_THROUGHPUT=1) drops the VF/VI/ACC ready
    # bookkeeping. FDIV/EFU/XGKICK waits, flags and arithmetic are the same in both.
    global LEAN
    # [tc2-recomp] flag_plan: per program, where another piece of the ELF (one that can be in memory beside it)
    # branches to; and the plan itself
    global FLAG_SOURCES
    # TC2_VU1_LIST=<program>[:<from>:<to>] (hex addresses): list that program's pairs and stop (for reading a plan's
    # reasons): python -I tools\generate_vu1.py with it set.
    if os.environ.get('TC2_VU1_LIST'):
        spec = os.environ['TC2_VU1_LIST'].split(':')
        number = int(spec[0])
        low, high = (int(spec[1], 16), int(spec[2], 16)) if len(spec) > 2 else (0, 0x4000)
        st = sets[number]
        prog = Program(number, st['vu'], st['code'])
        print(f'program {number}: VU 0x{st["vu"]:04x}..0x{st["vu"] + len(st["code"]):04x}, {len(prog.pairs)} pairs')
        for a in sorted(prog.pairs):
            if low <= a <= high:
                p = prog.pairs[a]
                branch = pair_branch(p) if p.branch else None
                where = ''
                if branch:
                    where = '  -> through a register' if branch[0] == 'jump' else f'  -> 0x{branch[1]:04x}' + ('' if branch[1] in prog.pairs else ' (outside this piece)')
                print(f'{a:04x}  {upper_name(p.upper):<10} {"LOI" if p.i_bit else lower_name(p.lower):<10}{" [E]" if p.e_bit else ""}{where}'
                      + (f'   upper fd{FD(p.upper)} fs{FS(p.upper)} ft{FT(p.upper)} dest {DEST(p.upper):x} | lower ft{FT(p.lower)} fs{FS(p.lower)} dest {DEST(p.lower):x}'
                         if os.environ.get('TC2_VU1_LIST_REGS') else ''))
        for reg in sorted({VIS(p.lower) for p in prog.pairs.values() if not p.i_bit and ((p.lower >> 25) & 0x7F) in (0x24, 0x25)}):
            writers = [f'0x{a:04x} {lower_name(p.lower)}' for a, p in sorted(prog.pairs.items()) if not p.i_bit and p.mark_vi & (1 << reg)]
            print(f'jumps go through vi{reg}; written in this piece at: ' + (', '.join(writers) or 'nowhere'))
        for m, other in enumerate(sets):
            if other['vu'] >= st['vu'] + len(st['code']) or other['vu'] + len(other['code']) <= st['vu']:
                calls = [f'0x{a:04x}' for a, p in sorted(Program(m, other['vu'], other['code']).pairs.items())
                         if p.branch and ((pair_branch(p) or ('', -1)) + (-1,))[1] in prog.pairs]
                if calls:
                    print(f'program {m} (VU 0x{other["vu"]:04x}) branches into this piece from ' + ', '.join(calls))
        sys.exit(0)
    all_targets = []
    progs = []
    for n, st in enumerate(sets):
        prog = Program(n, st['vu'], st['code'])
        progs.append(prog)
        targets = {b[1] for b in (pair_branch(p) for p in prog.pairs.values() if p.branch) if b and b[0] != 'jump'}
        all_targets.append((st['vu'], st['vu'] + len(st['code']), targets))
    flag_plans = []
    flag_kept = []          # [cz-recomp] the piece has flag tests and they are served (Vu1CompiledPiece::keepsFlags)
    partner_sources = {}    # [cz-recomp] piece -> sources found in it for another piece's tests (flag_plan joined)
    now_plans = []
    global CLIP_NOW, Q_NOW
    for n, st in enumerate(sets):
        prog = Program(n, st['vu'], st['code'])
        lo, hi = st['vu'], st['vu'] + len(st['code'])
        outside = set()
        for other_lo, other_hi, targets in all_targets:
            if other_hi <= lo or other_lo >= hi:
                outside |= {t for t in targets if lo <= t < hi}
        # A program in two pieces (a main part at 0 and an extension at 0x800 that branch into each other) is planned
        # joined with every piece it could be in memory with and is linked to by a branch; it qualifies if every
        # such joining does. (Which extension goes with which main is not known here: all of them are tried.)
        # A partner must hold every address this piece branches to outside itself, and the other way round: a main
        # part whose branch lands past the end of an extension was not built to run with that extension.
        def fits(a, b):
            return all(t in progs[a].pairs or t in progs[b].pairs for t in all_targets[a][2])
        partners = [m for m, (olo, ohi, otargets) in enumerate(all_targets)
                    if (ohi <= lo or olo >= hi) and (any(lo <= t < hi for t in otargets) or any(olo <= t < ohi for t in all_targets[n][2]))
                    and fits(n, m) and fits(m, n)]

        def others_with(m):     # where pieces that can be in memory with both this one and partner m branch to
            mlo, mhi = all_targets[m][0], all_targets[m][1]
            others = set()
            for k, (klo, khi, ktargets) in enumerate(all_targets):
                if k not in (n, m) and (khi <= lo or klo >= hi) and (khi <= mlo or klo >= mhi):
                    others |= {t for t in ktargets if lo <= t < hi or mlo <= t < mhi}
            return others

        # [cz-recomp] The flag tests too, 2026-11-21: Crisis Zone's extensions branch back into the main part right at
        # its tests, so the flags a test sees can come from the extension's code; a source found there is run exactly
        # in that piece as well (partner_sources), whatever main it is loaded with.
        if partners:
            sources, why, found = set(), None, {}
            for m in partners:
                s, why = flag_plan(Joined(prog, progs[m]), others_with(m), lo, hi)
                if why:
                    why, sources = f'{why} (joined with program {m})', None
                    break
                sources |= {a for a in s if lo <= a < hi}
                found[m] = {a for a in s if not lo <= a < hi}
            if sources is not None:
                for m, s in found.items():
                    partner_sources.setdefault(m, set()).update(s)
        else:
            sources, why = flag_plan(prog, outside)
        flag_plans.append(sources)
        flag_kept.append(why is None and any(not p.i_bit and ((p.lower >> 25) & 0x7F) in MAC_TESTS for p in prog.pairs.values()))

        def joined_plan(reads, writes, beside):
            if not partners:
                return now_plan(prog, outside, reads, writes, beside)
            for m in partners:
                if not now_plan(Joined(prog, progs[m]), others_with(m), reads, writes, beside):
                    NOW_WHY.append(f'{NOW_WHY[-1] if NOW_WHY else "?"} (joined with program {m})')
                    return False
            return True

        del NOW_WHY[:]
        clip_now = joined_plan(reads_clip, writes_clip, True)
        clip_why = NOW_WHY[-1] if not clip_now and NOW_WHY else ''
        del NOW_WHY[:]
        q_now = joined_plan(reads_q, writes_q, False)
        q_why = NOW_WHY[-1] if not q_now and NOW_WHY else ''
        now_plans.append((clip_now, q_now))
        if os.environ.get('TC2_VU1_NOW_WHY') and (clip_why or q_why):
            print(f'  program {n}: keeps the queue: ' + '; '.join(x for x in (clip_why and 'clip: ' + clip_why, q_why and 'Q: ' + q_why) if x))
        if why:
            print(f'  program {n}: MAC flag tests stay on the interpreter: {why}')
        elif flag_kept[n]:
            print(f'  program {n}: MAC flag tests served by exact instructions at ' + ', '.join(f'0x{a:04x}' for a in sorted(sources))
                  + (f' (and in programs {", ".join(str(m) for m in sorted(found) if found[m])})' if partners and any(found.values()) else ''))
    for m, s in sorted(partner_sources.items()):
        if s:
            print(f'  program {m}: exact for other programs\' flag tests at ' + ', '.join(f'0x{a:04x}' for a in sorted(s)))
    print(f'  results stored at once (lean variant): clip flags in {sum(1 for c, q in now_plans if c)} of {len(sets)} programs, '
          f'Q in {sum(1 for c, q in now_plans if q)}; not: clip ' + ' '.join(str(n) for n, (c, q) in enumerate(now_plans) if not c)
          + '; Q ' + ' '.join(str(n) for n, (c, q) in enumerate(now_plans) if not q))
    for THROUGHPUT, LEAN, sfx in (((True, True, '_leantr'),) if TRACK else ((False, False, ''), (True, False, '_fast'), (True, True, '_lean'))):
      pieces = []
      total_pairs = total_compiled = 0
      for n, st in enumerate(sets):
          prog = Program(n, st['vu'], st['code'])
          FLAG_SOURCES = (flag_plans[n] or set()) | partner_sources.get(n, set())
          CLIP_NOW, Q_NOW = now_plans[n] if os.environ.get('TC2_VU1_NOW', '1') != '0' else (False, False)
          fns = {}
          start = st['vu']
          end_all = st['vu'] + len(st['code'])
          chunk = 0
          while start < end_all:
              end = min(start + CHUNK_PAIRS * 8, end_all)
              name = f'vu1c_p{n}_c{chunk}{sfx}'
              code, inside = emit_chunk(prog, start, end, name)
              lines += code + ['']
              for a in inside:
                  fns[a] = name
              if n==31 and chunk==0 and not THROUGHPUT:
                  roots={0x168,0x1b8};facts=tc3_ready_analysis(prog,start,end,roots)
                  fastname=name+'_ready';fastcode,_=emit_chunk(prog,start,end,fastname,facts)
                  # Calls at other entries must begin with unknown ready cycles in the original function.
                  fastcode.insert(2,f'    if(Vu1Compiled::state(vu).pc!=0x168u && Vu1Compiled::state(vu).pc!=0x1b8u) return {name}(vu,budgetEnd,pairsRun);')
                  lines += fastcode+['']
                  selector=name+'_select'
                  lines += [f'static Vu1CompiledResult {selector}(VU1Interpreter& vu,uint64_t budgetEnd,uint64_t& pairsRun) {{',
                    '    static const bool proof=[] {const char* p=std::getenv("TC3_VU1_READY_PROOF");return p&&p[0]==\'1\';}();',
                    '    static bool announced=false;if(proof&&!announced){std::fprintf(stderr,"[tc3:vu1-proof] program31 geometry entries enabled\\n");announced=true;}',
                    '    static const bool fuzz=std::getenv("TC3_VU1_READY_PROOF_TEST")!=nullptr;static unsigned tested=0;static bool passed=true;',
                    f'    const unsigned bit=Vu1Compiled::state(vu).pc==0x168u?1u:2u;if(proof&&fuzz&&!(tested&bit)){{tested|=bit;passed&=Vu1Compiled::testSchedulingSpecialisation(vu,{name},{fastname});}}',
                    f'    return proof&&passed?{fastname}(vu,budgetEnd,pairsRun):{name}(vu,budgetEnd,pairsRun);','}','']
                  lines += [f'static Vu1CompiledFn {selector}_choose() {{',
                    '    const char* p=std::getenv("TC3_VU1_READY_PROOF");const bool on=p&&p[0]==\'1\';',
                    f'    return on?(std::getenv("TC3_VU1_READY_PROOF_TEST")?{selector}:{fastname}):{name};','}','']
                  for a in roots:
                      if a in inside:fns[a]=selector+'_choose()'
                  before='\n'.join(code).count('::lanesAfter<');after='\n'.join(fastcode).count('::lanesAfter<')
                  print(f'  TC3 program31 readiness proof: {len(facts)} contexts, {before-after} readiness checks removed')
              if n==31 and chunk==0 and LEAN:
                  # TC3_VU1_P31_NATIVE=1: the hand-written batch of src/game/tc3_vu1_p31.cpp runs the whole batch
                  # to the program's end, or touches nothing and this function runs it. Only for the exact
                  # program that file was written against.
                  digest=hashlib.sha1(st['code']).hexdigest()
                  if digest==P31_NATIVE_SHA1 and {0x168,0x1b8}<=set(inside):
                      native=name+'_native'
                      lines += [f'static Vu1CompiledResult {native}(VU1Interpreter& vu,uint64_t budgetEnd,uint64_t& pairsRun) {{',
                        '    if(tc3P31Batch(vu,budgetEnd,pairsRun)) return Vu1CompiledResult::ProgramEnded; // whole batch done',
                        f'    return {name}(vu,budgetEnd,pairsRun);','}',
                        f'static Vu1CompiledFn {native}_choose() {{',
                        '    const char* p=std::getenv("TC3_VU1_P31_NATIVE");const bool on=p&&p[0]==\'1\';',
                        '    if(on) std::fprintf(stderr,"[tc3:vu1] program 31 native batch loop enabled\\n");',
                        '' if TRACK else f'    if(on) {{ g_tc3Vu1DirectWrapper={native}; g_tc3Vu1DirectFn=tc3P31Batch; }} // TC3_VU1_DIRECT',
                        f'    return on?{native}:{name};','}','']
                      for a in (0x168,0x1b8):fns[a]=native+'_choose()'
                      print('  TC3 program31 native batch loop wired in (TC3_VU1_P31_NATIVE=1)')
                  else:
                      print(f'  TC3 program31 native batch loop NOT wired in: code sha1 {digest}, expected {P31_NATIVE_SHA1}')
              if chunk==0 and LEAN and hashlib.sha1(st['code']).hexdigest()==P30_NATIVE_SHA1 and {0x228,0x1e0}<=set(inside):
                  # [tc2] TC3_VU1_P30_NATIVE=1: src/game/tc2_vu1_p30.cpp runs a batch up to the head of its last pass
                  # (or touches nothing), then this function runs the rest. TC3_VU1_P30_VERIFY=1 also runs this
                  # function alone on a copy of the unit for every batch and compares everything with the result.
                  native=name+'_p30'
                  lines += [f'static Vu1CompiledResult {native}(VU1Interpreter& vu,uint64_t budgetEnd,uint64_t& pairsRun) {{',
                    '    if(tc2P30Batch(vu,budgetEnd,pairsRun)==2) return Vu1CompiledResult::ProgramEnded; // whole batch done',
                    f'    return {name}(vu,budgetEnd,pairsRun);','}',
                    f'static Vu1CompiledResult {native}_checked(VU1Interpreter& vu,uint64_t budgetEnd,uint64_t& pairsRun) {{',
                    '    static uint64_t runs=0,differed=0;',
                    f'    if(!Vu1Compiled::sameAsBaseline(vu,budgetEnd,{name},{native})) ++differed;',
                    '    if((++runs&0xFFFFu)==0u) std::fprintf(stderr,"[tc2:p30-verify] %llu batches compared, %llu differed\\n",(unsigned long long)runs,(unsigned long long)differed);',
                    f'    return {native}(vu,budgetEnd,pairsRun);','}',
                    f'static Vu1CompiledFn {native}_choose() {{',
                    '    const char* p=std::getenv("TC3_VU1_P30_NATIVE");const bool on=p&&(p[0]==\'1\'||p[0]==\'2\');',
                    '    const bool check=std::getenv("TC3_VU1_P30_VERIFY")!=nullptr;',
                    # the whole-batch mode can be entered without the VU1 loop (VU1Interpreter::tc3RunDirect, TC3_VU1_DIRECT)
                    # (not from the tracked file: the one-thread path recognises its own entry by that wrapper)
                    '' if TRACK else f'    if(p&&p[0]==\'2\'&&!check) {{ g_tc3Vu1DirectWrapper={native}; g_tc3Vu1DirectFn=tc2P30Direct; }}',
                    f'    return on?(check?{native}_checked:{native}):{name};','}','']
                  for a in (0x228,0x1e0):fns[a]=native+'_choose()'
                  print('  TC2 program30 native batch loop wired in (TC3_VU1_P30_NATIVE=1)')
              start, chunk = end, chunk + 1
          words = struct.unpack_from(f'<{len(st["code"]) // 4}I', st['code'])
          lines.append(f'const uint32_t vu1c_p{n}{sfx}_code[] = {{')
          for k in range(0, len(words), 8):
              lines.append('    ' + ', '.join(f'0x{w:08x}u' for w in words[k:k + 8]) + ',')
          lines.append('};')
          lines.append(f'const Vu1CompiledFn vu1c_p{n}{sfx}_fns[] = {{')
          addrs = sorted(prog.pairs)
          for k in range(0, len(addrs), 8):
              lines.append('    ' + ', '.join(fns.get(a, 'nullptr') for a in addrs[k:k + 8]) + ',')
          lines.append('};')
          lines.append(f'const Vu1PairShape vu1c_p{n}{sfx}_shapes[] = {{')
          for a in addrs:
              lines.append('    ' + prog.pairs[a].shape() + ',')
          lines.append('};')
          lines.append('')
          name = f'VU1 program {n} (.vutext 0x{st["source"] - 4:06x})'
          keeps = ', true' if flag_kept[n] else ''                      # Vu1CompiledPiece::keepsFlags
          pieces.append(f'{{0x{st["vu"]:04x}u, {len(addrs)}u, vu1c_p{n}{sfx}_code, vu1c_p{n}{sfx}_fns, vu1c_p{n}{sfx}_shapes, "{name}"{keeps}}}')
          total_pairs += len(addrs)
          total_compiled += len(fns)
          generic = ', '.join(f'{k} x{v}' for k, v in sorted(prog.generic.items())) or 'none'
          print(f'  program {n}: VU 0x{st["vu"]:04x}..0x{end_all:04x}, {len(addrs)} pairs, {len(fns)} compiled, '
                f'left to the interpreter: {generic}')
      lines.append(f'const Vu1CompiledPiece vu1c_pieces{sfx}[] = {{')
      lines += ['    ' + p + ',' for p in pieces]
      lines.append('};')
      lines.append('')
    if TRACK:
        lines.append('bool vu1c_tracked_registered = false;')
        lines.append('struct Vu1CompiledRegistrarTracked')
        lines.append('{')
        lines += ['    Vu1CompiledRegistrarTracked()',
                  '    {',
                  '        const char* throughput=std::getenv("TC3_VU1_THROUGHPUT");',
                  '        const char* immediate=std::getenv("TC3_VU1_XGKICK_IMMEDIATE");',
                  '        const bool lean=throughput&&throughput[0]==\'2\'&&immediate&&immediate[0]==\'1\';',
                  f'        const char* extended=std::getenv("TC3_VU1_EXTENDED");',
                  f'        const size_t count=extended&&extended[0]==\'1\'?sizeof(vu1c_pieces_leantr)/sizeof(vu1c_pieces_leantr[0]):{int(os.environ.get("TC3_VU1_BASE_PIECES",len(sets)))}u;',
                  '        if(lean) { vu1RegisterCompiledPiecesTracked(vu1c_pieces_leantr, count); vu1c_tracked_registered=true; }',
                  '    }']
        lines.append('} vu1c_registrar_tracked;')
        lines.append('}')
        lines.append('')
        lines.append('bool vu1CompiledTracksMemory() { return vu1c_tracked_registered; } // the lean variant with its notes is registered')
        lines.append('')
    lines.append('struct Vu1CompiledRegistrar' if not TRACK else '#if 0')
    lines.append('{')
    lines += ['    Vu1CompiledRegistrar()',
              '    {',
              f'        const char* extended=std::getenv("TC3_VU1_EXTENDED");',
              f'        const size_t count=extended&&extended[0]==\'1\'?sizeof(vu1c_pieces)/sizeof(vu1c_pieces[0]):{int(os.environ.get("TC3_VU1_BASE_PIECES",len(sets)))}u;',
              '        const char* throughput=std::getenv("TC3_VU1_THROUGHPUT");',
              '        const bool fast=throughput&&(throughput[0]==\'1\'||throughput[0]==\'2\');',
              '        const char* immediate=std::getenv("TC3_VU1_XGKICK_IMMEDIATE");',
              '        const bool lean=throughput&&throughput[0]==\'2\'&&immediate&&immediate[0]==\'1\';',
              '        if(throughput&&throughput[0]==\'2\'&&!lean) std::fprintf(stderr,"[tc3:vu1] the lean variant needs TC3_VU1_XGKICK_IMMEDIATE=1; using the throughput variant\\n");',
              '        if(lean) std::fprintf(stderr,"[tc3:vu1] lean variant registered (throughput + folded per-pair checks, direct stores)\\n");',
              '        else if(fast) std::fprintf(stderr,"[tc3:vu1] throughput variant registered (no VF/VI/ACC ready bookkeeping)\\n");',
              '        vu1RegisterCompiledPieces(lean?vu1c_pieces_lean:fast?vu1c_pieces_fast:vu1c_pieces, count);',
              '    }']
    lines.append('} vu1c_registrar;')
    lines.append('}' if not TRACK else '#endif')
    lines.append('')
    lines.append('#undef VU1C_EXIT')
    lines.append('#undef VU1C_EXIT_DELAY')
    lines.append('#undef VU1C_ADVANCE')
    lines.append('#if defined(_MSC_VER)')
    lines.append('#pragma float_control(pop)')
    lines.append('#endif')
    text = '\n'.join(lines) + '\n'
    if FOLD_STATS['runs']:
        print(f'vu1_recomp: lean code: {FOLD_STATS["runs"]} straight runs ({FOLD_STATS["pairs"]} pairs) also without the '
              f'budget test, {FOLD_STATS["lines"]} lines (TC2_VU1_FOLD)')
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    if os.path.exists(OUT) and open(OUT, encoding='utf-8').read() == text:
        print(f'vu1_recomp: {len(sets)} programs, {total_pairs} pairs ({total_compiled} compiled) - {OUT} unchanged')
        return
    with open(OUT, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    print(f'vu1_recomp: {len(sets)} programs, {total_pairs} pairs ({total_compiled} compiled) -> {OUT} ({len(lines)} lines)')


if __name__ == '__main__':
    main()
