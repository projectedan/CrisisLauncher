r"""Compares the machine code of every function in two sets of assembly listings: the game code as the runtime build
compiles it into ps2EntryRunner.exe (asm_real.py) and as the game code DLL's build does (build_game_code.py --asm).
Per function, the instructions from .seh_proc to .seh_endproc, after normalising only what must differ:
  - a call or tail jump into the runtime: direct in the exe, through the import table in the DLL;
  - local label numbers (.LBB12_3: the function's place in its translation unit);
  - the VU1 code's namespace (anonymous in the exe, named in the DLL's parts);
  - comments.
Everything else (every instruction, register, constant, alignment, unwind directive) must match. Streams the
listings (a hash per function), so the gigabytes of text are never held at once.
    python -I compare_asm.py <exe listings> <dll listings> [report file]"""
import collections, hashlib, re, sys
from pathlib import Path

IMPORT_CALL = re.compile(r'^(call|jmp|rex64 jmp) qword ptr \[rip \+ (__imp_\S+)\]$')
LOCAL = re.compile(r'\.L[A-Za-z_]+\d+(?:_\d+)?')
LOCAL_STATIC = re.compile(r'\?(\w+)@\?\d+\?\?[^\s\]]+@4Q?[A-Z]+')
# The VU1 code's namespace: anonymous in the exe's two files (tc3_vu1_native, tc2_vu1_tracked), named after the
# generated file in the DLL's parts. Each becomes a token for its file, so the two files' functions stay apart.
ANON = re.compile(r'@\?A0x[0-9a-fA-F]+@@')
NAMED = re.compile(r'@vu1c_tc3_vu1_compiled(_tracked)?@@')


def file_token(listing):
    if listing.startswith('tc3_vu1_native') or (listing.startswith('vu1c_tc3_vu1_compiled_') and 'tracked' not in listing):
        return '@NS_main@@'
    if listing.startswith('tc2_vu1_tracked') or listing.startswith('vu1c_tc3_vu1_compiled_tracked'):
        return '@NS_tracked@@'
    return '@NS@@'


CURRENT = ['@NS@@']


def canon_name(name):
    name = ANON.sub(CURRENT[0], name)
    return NAMED.sub(lambda m: '@NS_tracked@@' if m.group(1) else '@NS_main@@', name)


class Normaliser:
    def __init__(self):
        self.labels = {}

    def line(self, raw):
        s = raw.split('#', 1)[0].strip()
        if not s:
            return None
        s = re.sub(r'\s+', ' ', s).replace('"', '')
        s = re.sub(r',unique,\d+$', '', s)  # a section's number in its translation unit
        m = IMPORT_CALL.match(s)
        if m:
            s = ('jmp' if 'jmp' in m.group(1) else 'call') + ' ' + m.group(2)[len('__imp_'):]
        s = LOCAL.sub(lambda m: self.labels.setdefault(m.group(0), 'L%d' % len(self.labels)), s)
        # a function-local constant (the VU1 code's `static const float vf0[4]`): the compiler keeps one copy of
        # identical constants per translation unit and every function reads the first one's, so which function's
        # copy is named depends on how the code is split into files; the bytes are the same (checked apart)
        s = LOCAL_STATIC.sub(r'?\1@LOCAL_STATIC', s)
        return canon_name(s)


# A function: from its label (`"?FUN_...@Z": # @"?FUN_...@Z"`, which LLVM writes only for functions) to LLVM's
# `# -- End function` (leaf functions have no .seh_proc, so those cannot mark it). Constants emitted just before a
# function (in whichever function of a file first uses them) are left out; its jump tables (after the code) are in.
FUNCTION_LABEL = re.compile(r'^("[^"]+"|[A-Za-z_?$][\w@$?]*):\s*# @')


def scan(folder, want=None):
    """{name: (file, hash, lines)}; with `want`, {name: [normalised lines]} for those names only."""
    found, dupes = {}, 0
    for path in sorted(Path(folder).glob('*.asm')):
        CURRENT[0] = file_token(path.name)
        with open(path, encoding='utf-8', errors='replace') as f:
            name, norm, digest, count, keep = None, None, None, 0, None
            for raw in f:
                if name is None:
                    m = FUNCTION_LABEL.match(raw)
                    if m:
                        name = canon_name(m.group(1).strip('"'))
                        norm, digest, count = Normaliser(), hashlib.sha1(), 0
                        keep = [] if want is not None and name in want else None
                    continue
                if '# -- End function' in raw:
                    if want is None:
                        dupes += name in found
                        found[name] = (path.name, digest.hexdigest(), count)
                    elif keep is not None:
                        found[name] = keep
                    name = None
                    continue
                s = norm.line(raw)
                if s is None:
                    continue
                count += 1
                if want is None:
                    digest.update(s.encode() + b'\n')
                elif keep is not None:
                    keep.append(s)
    return found, dupes


exe, exe_dupes = scan(sys.argv[1])
dll, dll_dupes = scan(sys.argv[2])
report = open(sys.argv[3], 'w', encoding='utf-8') if len(sys.argv) > 3 else None


def say(text):
    print(text, flush=True)
    if report:
        report.write(text + '\n')


both = sorted(set(exe) & set(dll))
differ = [n for n in both if exe[n][1] != dll[n][1]]
only_exe = sorted(set(exe) - set(dll))
only_dll = sorted(set(dll) - set(exe))
lines_both = sum(exe[n][2] for n in both)
say('functions: exe %d (%d repeated), dll %d (%d repeated); in both %d (%d instructions and directives): %d identical, %d differ' %
    (len(exe), exe_dupes, len(dll), dll_dupes, len(both), lines_both, len(both) - len(differ), len(differ)))
say('only in the exe listings: %d: %s' % (len(only_exe), ', '.join(only_exe[:12])))
say('only in the dll listings: %d: %s' % (len(only_dll), ', '.join(only_dll[:12])))
if differ:
    show = set(differ[:40])
    a_all, _ = scan(sys.argv[1], show)
    b_all, _ = scan(sys.argv[2], show)
    for name in differ[:40]:
        a, b = a_all.get(name, []), b_all.get(name, [])
        say('--- %s (%s / %s): %d / %d lines' % (name, exe[name][0], dll[name][0], len(a), len(b)))
        shown = 0
        for k in range(max(len(a), len(b))):
            x = a[k] if k < len(a) else '<end>'
            y = b[k] if k < len(b) else '<end>'
            if x != y:
                say('   exe: %s\n   dll: %s' % (x, y))
                shown += 1
                if shown >= 4:
                    break
