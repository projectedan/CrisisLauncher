r"""Functions the game can reach only through a pointer, which the recompiled function table does not register (a call
there is "[guest-branch:missing-target]" and that game thread stops). Two sources of pointers:
  data: every 4-aligned word in the data sections whose value is an unregistered 4-aligned .text address, except the
        words of the switch tables the recompiler already resolves inside their function ([[jump_tables.table]]);
  code: 'lui rX, hi' then 'addiu/ori rY, rX, lo' within 8 instructions giving such an address.
Each target is decoded forward (R5900 primary opcodes; at most 256 instructions) to its first return or jump: a target
that reaches none, or meets an invalid opcode first, is not code. Each data reference is judged by its neighbours (two
words either side): a table of function pointers has other code addresses beside it, an isolated number has not.
A function start must follow an unconditional jump and its delay slot (with up to three nops of padding), and must not
read an undefined register first. Classes: A = a function start, built in code or held in a pointer table (the
entries to add); B = a lone reference, or not a function start; X = not code. Prints the classes and, with --entries,
overrides.toml lines for class A. Check the entries with tools/split_check.py after recompiling: an entry anywhere but
a true function start splits real code (Time Crisis II, 2026-11-27).
    python -I tools/pointer_sweep.py build/elf/SLUS_202.19 generated/ee/register_functions.cpp config/functions.csv
        config/tc2.toml --generated generated/ee [--entries PREFIX] [--all] [--code 0xSTART-0xEND]"""
import bisect, re, struct, sys

if len([a for a in sys.argv[1:] if not a.startswith('--')]) < 4:
    sys.exit(__doc__)
args = [a for a in sys.argv[1:] if not a.startswith('--')]
elf_path, reg_path, csv_path, toml_path = args[:4]
want_entries = '--entries' in sys.argv
prefix = sys.argv[sys.argv.index('--entries') + 1] if want_entries else ''
show_all = '--all' in sys.argv

data = open(elf_path, 'rb').read()
# Words are read through the loaded segments (program headers). The code is the '.text' section, or with --code
# 0xSTART-0xEND the given range, for an executable without section names (Crisis Zone 0x100000-0x28DC00, Time
# Crisis 3 0x100000-0x2AC630; their one section holds code and data together).
phoff, = struct.unpack_from('<I', data, 0x1C)
phentsize, phnum = struct.unpack_from('<HH', data, 0x2A)
segs = []
for i in range(phnum):
    p_type, p_off, p_va, p_pa, p_fsz = struct.unpack_from('<5I', data, phoff + i * phentsize)
    if p_type == 1 and p_fsz:
        segs.append((p_va, p_off, p_fsz))
def seg_word(v):
    for va, off, size in segs:
        if va <= v <= va + size - 4:
            return struct.unpack_from('<I', data, off + v - va)[0]
    return None
secs = None
if '--code' in sys.argv:
    t0, t1 = (int(x, 16) for x in sys.argv[sys.argv.index('--code') + 1].split('-'))
else:
    (shoff,) = struct.unpack_from('<I', data, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', data, 0x2E)
    raw = [struct.unpack_from('<IIIIII', data, shoff + i * shentsize) for i in range(shnum)]
    strtab = raw[shstrndx]
    def nm(n):
        s = data[strtab[4] + n:]
        return s[:s.index(b'\0')].decode()
    secs = [(nm(s[0]),) + s[1:] for s in raw]
    text = next((s for s in secs if s[0] == '.text'), None)
    if text is None:
        sys.exit('no .text section: give the code range with --code 0xSTART-0xEND')
    t0, t1 = text[3], text[3] + text[5]
words = [seg_word(t0 + 4 * k) or 0 for k in range((t1 - t0) // 4)]
def w_at(v):
    return words[(v - t0) // 4] if t0 <= v < t1 and v % 4 == 0 else None
def data_word(v):
    return seg_word(v)

registered = set(int(m, 16) for m in re.findall(r'// 0x([0-9a-f]+)', open(reg_path, encoding='latin-1').read()))
funcs = []
for line in open(csv_path, encoding='latin-1'):
    p = line.strip().split(',')
    if len(p) >= 3 and p[1].startswith('0x'):
        funcs.append((int(p[1], 16), int(p[2], 16), p[0]))
funcs.sort()
fstarts = [f[0] for f in funcs]
fstart_set = set(fstarts)
# Jump targets the recompiler already resolves inside a function (the cases of a 'switch (jumpTarget)', emitted for
# a jr through a jump table): a jump there never reaches the dispatch table. Only those: the 'switch (ctx->pc)' at a
# function's top lists its resume points, which the table registers anyway. --generated <folder>[,<folder>...] reads
# them from the generated files of the functions the given table names (the first folder holding a file wins, so an
# older state is a backup folder followed by the current one).
handled = set()
if '--generated' in sys.argv:
    import glob, os
    reg_names = set(re.findall(r'= (\w+); // 0x', open(reg_path, encoding='latin-1').read()))
    seen = set()
    case = re.compile(r'case 0x([0-9A-Fa-f]+)u: goto label_')
    for gen in sys.argv[sys.argv.index('--generated') + 1].split(','):
        for path in glob.glob(os.path.join(gen, '*.cpp')):
            base = os.path.basename(path)[:-4]
            if base in seen or base not in reg_names:
                continue
            seen.add(base)
            with open(path, encoding='latin-1') as fh:
                text_src = fh.read()
            for block in text_src.split('switch (jumpTarget) {')[1:]:
                for line in block.splitlines():
                    m = case.search(line)
                    if m:
                        handled.add(int(m.group(1), 16))
                    elif 'default:' in line or line.strip() == '}':
                        break
toml = open(toml_path, encoding='latin-1').read()
jt_words = set()
for m in re.finditer(r'\[\[jump_tables\.table\]\]\s*address\s*=\s*"0x([0-9a-fA-F]+)"\s*entries\s*=\s*\[(.*?)\]', toml, re.S):
    base = int(m.group(1), 16)
    for e in re.finditer(r'index\s*=\s*(\d+)', m.group(2)):
        jt_words.add(base + 4 * int(e.group(1)))

def where(v):
    i = bisect.bisect_right(fstarts, v) - 1
    if i >= 0 and funcs[i][0] <= v < funcs[i][1]:
        return 'inside', funcs[i]
    return 'gap', None

VALID = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11,
         0x12, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25,
         0x26, 0x27, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F, 0x31, 0x33, 0x36, 0x37, 0x39, 0x3E, 0x3F}
def reads_undefined(v, count=6):
    """True when the first instructions read v0/v1, a temporary (t4-t9) or a saved register (s0-s7) before writing it:
    at a function's entry those hold nothing meaningful, so such code is the middle of a function, not a start.
    t0-t3 are not among them: the PS2's calling convention (EABI) passes arguments 5 to 8 there."""
    undefined = {2, 3} | set(range(12, 16)) | set(range(16, 24)) | {24, 25}
    written = set()
    for k in range(count):
        w = w_at(v + 4 * k)
        if w is None:
            return False
        op, rs, rt, rd = w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
        reads, writes = set(), set()
        if op == 0x00:                                   # SPECIAL
            fn = w & 0x3F
            if fn in (0x00, 0x02, 0x03):                   # sll/srl/sra rd, rt
                reads, writes = {rt}, {rd}
            elif fn == 0x08:                               # jr rs
                reads = {rs}
            elif fn == 0x09:                               # jalr rd, rs
                reads, writes = {rs}, {rd}
            elif fn in (0x0C, 0x0D, 0x0F):                 # syscall, break, sync
                pass
            elif fn in (0x10, 0x12):                       # mfhi/mflo
                writes = {rd}
            else:
                reads, writes = {rs, rt}, {rd}
        elif op in (0x02, 0x03):                          # j / jal
            writes = {31} if op == 0x03 else set()
        elif op in (0x04, 0x05, 0x14, 0x15):              # beq/bne(l)
            reads = {rs, rt}
        elif op in (0x01, 0x06, 0x07, 0x16, 0x17):        # regimm, blez/bgtz(l)
            reads = {rs}
        elif op == 0x0F:                                  # lui
            writes = {rt}
        elif 0x08 <= op <= 0x0E or op in (0x18, 0x19):    # immediates
            reads, writes = {rs}, {rt}
        elif op in (0x1A, 0x1B, 0x1E, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x37):   # loads
            reads, writes = {rs}, {rt}
        elif op in (0x1F, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x3F):                   # stores
            # saving a callee-saved register (s0-s7, fp) or ra is what a prologue does: not a read of garbage
            reads = {rs} | ({rt} if rt not in set(range(16, 24)) | {30, 31} else set())
        elif op in (0x31, 0x39, 0x36, 0x3E, 0x33, 0x2F):  # FPU/VU loads and stores, pref, cache: base only
            reads = {rs}
        if (reads - written - {0}) & undefined:
            return True
        written |= writes
        if op in (0x02, 0x03, 0x04, 0x05, 0x14, 0x15, 0x01, 0x06, 0x07, 0x16, 0x17) or (op == 0 and (w & 0x3F) in (0x08, 0x09)):
            return False                                   # stop at the first branch or jump
    return False

def after_jump(v, padding=3):
    """True when v follows an unconditional jump and its delay slot, with up to `padding` nops between: the end of a
    function (jr ra), a tail call (j, jr rX) or alignment after either. A function the game reaches only through a
    pointer often sits right there, merged by Ghidra into the function before it (0x1b0480 follows 'j 0x116870')."""
    for k in range(2, 3 + padding):
        x = w_at(v - 4 * k)
        if x is None:
            return False
        if x == 0x03E00008 or (x >> 26) == 0x02 or ((x >> 26) == 0 and (x & 0x3F) == 0x08):
            return all(w_at(v - 4 * j) == 0 for j in range(1, k - 1))
    return False

def decode_end(v):
    """Instructions to the first return/jump (jr, j), or None if an invalid opcode or nothing within 256."""
    for k in range(256):
        w = w_at(v + 4 * k)
        if w is None or (w >> 26) not in VALID:
            return None
        if w == 0x03E00008 or (w >> 26) == 0x02 or ((w >> 26) == 0 and (w & 0x3F) == 0x08):
            return k
    return None

# Where pointers can be held: the data sections, or with --code everything loaded outside the code range.
regions = []
if secs is not None:
    regions = [(addr, off, size) for name, typ, flags, addr, off, size in secs
               if typ == 1 and (flags & 2) and not (flags & 4) and name not in ('.vutext', '.vudata')]
else:
    for va, off, size in segs:
        if va < t0:
            regions.append((va, off, min(size, t0 - va)))
        if va + size > t1:
            start = max(va, t1)
            regions.append((start, off + start - va, va + size - start))
data_refs = {}
for addr, off, size in regions:
    for o in range(0, size - 3, 4):
        v = struct.unpack_from('<I', data, off + o)[0]
        if t0 <= v < t1 and v % 4 == 0 and v not in registered and (addr + o) not in jt_words:
            data_refs.setdefault(v, []).append(addr + o)

code_refs = {}
for k, w in enumerate(words):
    if (w >> 26) != 0x0F:
        continue
    rt, hi = (w >> 16) & 31, (w & 0xFFFF) << 16
    for j in range(k + 1, min(k + 9, len(words))):
        x = words[j]; op = x >> 26
        if op in (0x09, 0x0D) and ((x >> 21) & 31) == rt:
            imm = x & 0xFFFF
            v = ((hi + ((imm ^ 0x8000) - 0x8000)) & 0xFFFFFFFF) if op == 0x09 else (hi | imm)
            if t0 <= v < t1 and v % 4 == 0 and v not in registered:
                code_refs.setdefault(v, []).append(t0 + 4 * k)
            break
        if ((x >> 16) & 31) == rt and op not in (0x2B, 0x29, 0x28, 0x3F, 0x1F, 0x2C, 0x2D, 0x2E):
            break

def table_like(ref):
    """Neighbouring words (two either side) that are code addresses, and how many of them are known function starts."""
    code = starts = 0
    for d in (-8, -4, 4, 8):
        n = data_word(ref + d)
        if n is not None and t0 <= n < t1 and n % 4 == 0:
            code += 1
            starts += n in fstart_set or n in registered
    return code, starts

rows = []
print('jump targets resolved inside their function (from the generated code): %d' % len(handled))
for v in sorted((set(data_refs) | set(code_refs)) - handled):
    end = decode_end(v)
    loc, f = where(v)
    after_ret = after_jump(v)
    d = data_refs.get(v, []); c = code_refs.get(v, [])
    best_code = best_starts = 0
    for r in d:
        cc, ss = table_like(r)
        best_code, best_starts = max(best_code, cc), max(best_starts, ss)
    first = w_at(v)
    shape = []
    if first is not None and (first >> 16) == 0x27BD: shape.append('prologue')
    if after_ret: shape.append('after a return or jump')
    if loc == 'gap': shape.append('in a gap')
    if end is not None and end <= 3: shape.append('short (%d)' % end)
    # A function can start only where the code before it cannot run into it: after an unconditional jump (jr ra, a
    # tail call j / jr) and its delay slot, with at most a few nops of padding. Anywhere else the instruction before
    # falls through (or v is a delay slot), so v is the middle of a function and the value is a number; an entry
    # point there splits real code, and ps2_recomp then drops delay slots and strands branches across the split
    # (2026-11-27: 14 such entries, from sizes in sound and file records, made 19 branches land nowhere).
    # A nop there is padding before the function, not its start (Crisis Zone 0x180004-0x18000c, Time Crisis 3
    # 0x1ba048: halfword pairs and sizes that happened to point at padding).
    function_like = after_ret and first != 0
    if after_ret and first == 0:
        shape.append('padding nop')
    if reads_undefined(v):
        function_like = False
        shape.append('reads an undefined register first')
    if end is None:
        cls = 'X'
    elif function_like and (c or best_code >= 1 or loc == 'gap'):
        cls = 'A'
    else:
        cls = 'B'
    where_text = ('inside %s+%x' % (f[2], v - f[0])) if f else 'gap'
    rows.append((cls, v, where_text, len(d), d[:3], c[:3], best_code, best_starts, end, ', '.join(shape)))

for cls in 'ABX':
    sel = [r for r in rows if r[0] == cls]
    print('class %s: %d' % (cls, len(sel)))
    if cls == 'X' and not show_all:
        continue
    for r in sel:
        print('  0x%06x  %-34s data %3d %-22s code %-14s neighbours %d/%d  ends after %s  %s' % (
            r[1], r[2][:34], r[3], ','.join('%x' % x for x in r[4]), ','.join('%x' % x for x in r[5]),
            r[6], r[7], r[8], r[9]))
if want_entries:
    print('--- overrides.toml entry_points for class A:')
    for r in rows:
        if r[0] == 'A':
            print('  "%s_%06x@0x%08X",' % (prefix, r[1], r[1]))
