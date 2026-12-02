"""One example of how the recompiler translated each EE instruction mnemonic, with the count of uses, to review
translations by eye.   python -I tools/ee_op_examples.py [mnemonic ...]   (no arguments: every mnemonic)"""
import re, sys
from pathlib import Path
root = Path(__file__).resolve().parents[1] / 'generated' / 'ee'
want = set(sys.argv[1:])
pat = re.compile(r'\s*// 0x[0-9a-f]+: 0x[0-9a-f]+\s+(\S+)\s*(.*)$')
count, example = {}, {}
for path in sorted(root.glob('*.cpp')):
    lines = path.read_text(errors='replace').splitlines()
    for i, line in enumerate(lines):
        m = pat.match(line)
        if not m: continue
        op = m[1]
        if want and op not in want: continue
        count[op] = count.get(op, 0) + 1
        if op in example: continue
        code = ''
        for nxt in lines[i + 1:i + 6]:
            s = nxt.strip()
            if not s or s.startswith('//') or s.startswith('ctx->pc ='): continue
            code = s; break
        example[op] = (line.strip().split(None, 3)[-1], code)
for op in sorted(count, key=lambda k: -count[k]):
    print(f'{count[op]:7d} {example[op][0]}\n        {example[op][1][:230]}')
