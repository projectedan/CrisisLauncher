"""One-off repair of generated/ee after the recompiler's sqrt.s fix (2026-11-14): the R5900's SQRT.S takes its
operand from the ft field, and the generated code read fs. Rewrites `ctx->f[fd] = FPU_SQRT_S(ctx->f[fs]);` to
use ft wherever the two fields differ; the originals are copied to logs/before-sqrt/ first. A regeneration with
the fixed recompiler makes this unnecessary.   python -I tools/patch_sqrt_ft.py"""
import re, shutil
from pathlib import Path
root = Path(__file__).resolve().parents[1]
backup = root / 'logs' / 'before-sqrt'; backup.mkdir(parents=True, exist_ok=True)
head = re.compile(r'\s*// 0x([0-9a-f]+): 0x(46[0-9a-f]{6})\s')
body = re.compile(r'(ctx->f\[(\d+)\] = FPU_SQRT_S\(ctx->f\[)(\d+)(\]\);)')
changed = 0
for path in sorted((root / 'generated' / 'ee').glob('*.cpp')):
    raw = path.read_bytes().decode('utf-8', errors='surrogateescape')
    lines = raw.split('\n'); dirty = False
    for i, line in enumerate(lines):
        m = head.match(line)
        if not m: continue
        word = int(m[2], 16)
        if (word >> 21) & 31 != 0x10 or word & 63 != 4: continue          # COP1, format S, function SQRT
        ft, fs, fd = (word >> 16) & 31, (word >> 11) & 31, (word >> 6) & 31
        if ft == fs: continue
        for j in range(i + 1, min(i + 4, len(lines))):
            b = body.search(lines[j])
            if b and int(b[2]) == fd and int(b[3]) == fs:
                lines[j] = lines[j][:b.start()] + b[1] + str(ft) + b[4] + lines[j][b.end():]
                dirty = True; changed += 1
                print(f'{path.name} 0x{m[1]}: sqrt.s f{fd}, f{ft} (was f{fs})')
                break
        else:
            print(f'{path.name} 0x{m[1]}: NOT PATCHED (line not as expected)')
    if dirty:
        shutil.copy(path, backup / path.name)
        path.write_bytes('\n'.join(lines).encode('utf-8', errors='surrogateescape'))
print(changed, 'instructions patched')
