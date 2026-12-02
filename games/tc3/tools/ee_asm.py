"""The MIPS listing of recompiled EE functions, from the comments in generated/ee/<name>.cpp (address and
instruction only), to read a routine by.   python -I tools/ee_asm.py <FUN_xxxxxxxx_0x...> [more]"""
import re, sys
from pathlib import Path
root = Path(__file__).resolve().parents[1] / 'generated' / 'ee'
for name in sys.argv[1:]:
    print('==', name)
    for line in open(root / (name + '.cpp'), errors='replace'):
        m = re.match(r'\s*// 0x([0-9a-f]+): 0x[0-9a-f]+\s+(.*)$', line)
        if m:
            print(m[1], re.sub(r'\s+', ' ', m[2]).strip())
