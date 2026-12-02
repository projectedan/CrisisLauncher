r"""Places where the recompiled code would leave a function for an address the dispatch table cannot find. PS2Recomp
compiles each function over [start, end) and turns a branch or jump to an address outside that range into
'ctx->pc = target; return;', so the dispatcher must find the target in g_ps2RecompiledFunctionTable; and it drops the
delay slot of a branch that is a function's last instruction. An entry point placed in the middle of real code (not at
a true function start) creates both; so does a function Ghidra left in pieces (entry_ records), since the recompiler
does not register a branch target inside an entry_ piece. For every generated function this lists:
  cross: a branch or j to outside the function whose target is not registered (a missing target when taken);
  call:  a jal / bal to outside the function whose target is not registered (inside, it is compiled as a goto);
  slot:  the function's last instruction is a branch or jump, so its delay slot is lost;
  table: a switch table's target outside the jumping function that is not registered.
  nop slot: as slot, but the lost delay slot is a nop, so nothing is lost (listed apart).
All four should be 0 after every change to entry points (Time Crisis II, 2026-11-27: 0 of each). The fix for a target
in an entry_ piece is an entry point at that target; for a slot, take out the entry point that made it.
    python -I tools/split_check.py build/elf/SLUS_202.19 generated/ee/register_functions.cpp generated/ee
        [--code 0xSTART-0xEND[,...]]
Folders after the first supply files the first lacks (an older copy: pass the backup first, then the rest). --code
limits the check to functions inside the game's code, for an executable whose labels in data became functions
(Crisis Zone 0x100000-0x28DC00, Time Crisis 3 0x100000-0x2AC630)."""
import glob, os, re, struct, sys

argv = sys.argv[1:]
code_ranges = None
if '--code' in argv:
    i = argv.index('--code')
    code_ranges = [tuple(int(x, 16) for x in r.split('-')) for r in argv[i + 1].split(',')]
    del argv[i:i + 2]
if len(argv) < 3:
    sys.exit(__doc__)
elf, reg_path, folders = argv[0], argv[1], argv[2:]
data = open(elf, 'rb').read()
# Words are read through the loaded segments (program headers), so an executable without section names works too.
phoff, = struct.unpack_from('<I', data, 0x1C)
phentsize, phnum = struct.unpack_from('<HH', data, 0x2A)
segs = []
for i in range(phnum):
    p_type, p_off, p_va, p_pa, p_fsz = struct.unpack_from('<5I', data, phoff + i * phentsize)
    if p_type == 1 and p_fsz:
        segs.append((p_va, p_off, p_fsz))
def w(v):
    for va, off, size in segs:
        if va <= v <= va + size - 4:
            return struct.unpack_from('<I', data, off + v - va)[0]
    return None
def in_code(s):
    return code_ranges is None or any(a <= s < b for a, b in code_ranges)

reg_text = open(reg_path, encoding='latin-1').read()
registered = set(int(m, 16) for m in re.findall(r'// 0x([0-9a-f]+)', reg_text))
names = set(re.findall(r'= (\w+); // 0x', reg_text))

# Function ranges from the generated files' headers ("// Function: name" / "// Address: 0xS - 0xE").
ranges = {}
hdr = re.compile(r'// Function: (\w+)\s*\n// Address: 0x([0-9a-fA-F]+) - 0x([0-9a-fA-F]+)')
for folder in folders:
    for path in glob.glob(os.path.join(folder, '*.cpp')):
        base = os.path.basename(path)[:-4]
        if base in ranges or base not in names:
            continue
        with open(path, encoding='latin-1') as fh:
            head = fh.read(4096)
        m = hdr.search(head)
        if m:
            ranges[base] = (int(m.group(2), 16), int(m.group(3), 16))
missing = names - set(ranges)
outside = [n for n, (s, e) in ranges.items() if not in_code(s)]
for n in outside:
    del ranges[n]

def target(v, x):
    op = x >> 26
    simm = (x & 0xFFFF) - 0x10000 if x & 0x8000 else x & 0xFFFF
    rel = v + 4 + 4 * simm
    if op in (4, 5, 6, 7, 0x14, 0x15, 0x16, 0x17):
        return 'branch', rel
    if op == 1:
        rt = (x >> 16) & 31
        if rt in (0, 1, 2, 3):
            return 'branch', rel
        if rt in (0x10, 0x11, 0x12, 0x13):
            return 'call', rel
        return None, None
    if op in (0x11, 0x12) and ((x >> 21) & 31) == 8:
        return 'branch', rel
    if op == 2:
        return 'branch', ((v + 4) & 0xF0000000) | ((x & 0x3FFFFFF) << 2)
    if op == 3:
        return 'call', ((v + 4) & 0xF0000000) | ((x & 0x3FFFFFF) << 2)
    if op == 0 and (x & 0x3F) in (8, 9):
        return 'register', None
    return None, None

problems = []
for name, (s, e) in sorted(ranges.items(), key=lambda kv: kv[1]):
    for v in range(s, e, 4):
        x = w(v)
        if x is None:
            continue
        kind, tgt = target(v, x)
        if kind == 'branch' and not (s <= tgt < e) and tgt not in registered:
            problems.append(('cross', name, v, tgt))
        elif kind == 'call' and not (s <= tgt < e) and tgt not in registered:
            problems.append(('call', name, v, tgt))      # a call inside the function is compiled as a local goto
        if v == e - 4 and kind is not None:
            # a lost nop changes nothing (Crisis Zone 0x19F584, padding after a jr ra): listed apart
            problems.append(('slot' if w(e) != 0 else 'nop slot', name, v, e))
# Switch tables (GCC's 'sltiu t, i, N / beq t, zero / lui+addiu base / sll / addu / lw r, off(p) / jr r'): the
# recompiler resolves the targets inside the jumping function as labels and sends the rest to the dispatch table.
def table_targets(j):
    rx = (w(j) >> 21) & 31
    lw_at = base = off = None
    for k in range(1, 13):
        x = w(j - 4 * k)
        if x is not None and (x >> 26) in (0x23, 0x27) and ((x >> 16) & 31) == rx:
            lw_at, base, off = j - 4 * k, (x >> 21) & 31, ((x & 0xFFFF) ^ 0x8000) - 0x8000
            break
    if lw_at is None:
        return None
    regs = {base}
    hi = {}
    table = count = None
    for k in range(1, 24):
        a = lw_at - 4 * k
        x = w(a)
        if x is None:
            break
        op, rs_, rt_, rd_ = x >> 26, (x >> 21) & 31, (x >> 16) & 31, (x >> 11) & 31
        if op == 0 and (x & 0x3F) in (0x21, 0x2D) and rd_ in regs:          # addu / daddu
            regs |= {rs_, rt_}
        elif op == 0x09 and rt_ in regs:                                     # addiu base, hi, lo
            lo = ((x & 0xFFFF) ^ 0x8000) - 0x8000
            hi[rs_] = hi.get(rs_, []) + [lo]
            regs.add(rs_)
        elif op == 0x0F and rt_ in hi and table is None:                    # lui
            table = (((x & 0xFFFF) << 16) + hi[rt_][0] + off) & 0xFFFFFFFF
        elif op == 0x0B and count is None:                                   # sltiu bound
            count = ((x & 0xFFFF) ^ 0x8000) - 0x8000
    if table is None or not count or count > 1024:
        return None
    out = [w(table + 4 * i) for i in range(count)]
    return table, [t for t in out if t is not None]

tables = 0
for name, (s, e) in sorted(ranges.items(), key=lambda kv: kv[1]):
    for v in range(s, e, 4):
        x = w(v)
        if x is None or (x >> 26) != 0 or (x & 0x3F) != 8 or ((x >> 21) & 31) == 31:
            continue
        found = table_targets(v)
        if not found:
            continue
        tables += 1
        table, targets = found
        for t in targets:
            if not (s <= t < e) and t not in registered:
                problems.append(('table', name, v, t))

print('functions: %d (no file found: %d, outside the code: %d), registered addresses: %d, switch tables read: %d' % (
    len(ranges), len(missing), len(outside), len(registered), tables))
for kind in ('cross', 'call', 'slot', 'table', 'nop slot'):
    sel = [p for p in problems if p[0] == kind]
    print('%s: %d' % (kind, len(sel)))
    for p in sel:
        print('  %-5s %-36s at 0x%06x -> 0x%06x' % p)
