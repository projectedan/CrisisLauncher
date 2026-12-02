"""Name the host code addresses in logs/watch.txt (src/game/tc3_watch.cpp) with the linker map: which recompiled
function wrote (or, with TC3_WATCH_READS=1, read) each watched address.   python -I tools/watch_names.py [watch.txt]"""
import bisect, collections, os, re, sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
syms = []
for line in open(os.path.join(ROOT, 'out', 'game', 'ps2xRuntime', 'ps2EntryRunner.map'), errors='replace'):
    m = re.match(r'\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{16})\s', line)
    if m:
        syms.append((int(m[2], 16) - 0x140000000, m[1]))
syms.sort()
keys = [s[0] for s in syms]
by = collections.OrderedDict()
for line in open(sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'logs', 'watch.txt'), errors='replace'):
    # "read"/"write" after the host address since 2026-11-27 (TC3_WATCH_READS); older reports have neither (writes)
    m = re.match(r'#\d+ tid \d+ host exe\+([0-9a-f]+) (?:(read|write) )?count (\d+) guest ([0-9a-f]+)\.\.([0-9a-f]+)', line)
    if not m: continue
    off = int(m[1], 16)
    i = bisect.bisect_right(keys, off) - 1
    name = syms[i][1] if i >= 0 else '?'
    e = by.setdefault((name, m[2] or 'write'), [0, 0xFFFFFFFF, 0])
    e[0] += int(m[3]); e[1] = min(e[1], int(m[4], 16)); e[2] = max(e[2], int(m[5], 16))
for (name, kind), (count, lo, hi) in by.items():
    print(f'{count:8d} {kind + "s":6s}  {lo:08x}..{hi:08x}  {name}')
# call chains (first hit of each writing instruction), innermost first; identical chains once
def short(name):
    m = re.match(r'\?(FUN_[0-9a-f]+)_0x', name)
    return m[1] if m else re.sub(r'@.*', '', name.lstrip('?'))
seen = collections.OrderedDict()
for line in open(sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'logs', 'watch.txt'), errors='replace'):
    if not line.startswith('stack #'): continue
    chain = []
    for off in re.findall(r'exe\+([0-9a-f]+)', line):
        i = bisect.bisect_right(keys, int(off, 16)) - 1
        name = short(syms[i][1]) if i >= 0 else '?'
        if not chain or chain[-1] != name: chain.append(name)
    key = ' <- '.join(chain)
    seen[key] = seen.get(key, 0) + 1
print('call chains (writer <- caller <- ...), with the number of writing instructions that share each:')
for chain, count in seen.items():
    print(f'{count:5d}  {chain}')
