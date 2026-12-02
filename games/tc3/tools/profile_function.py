"""Where inside one function the samples of logs/profile.txt fall: its disassembly with a sample count per
instruction (only instructions near samples are printed).
   python -I tools/profile_function.py <symbol substring, e.g. tc3P31Batch> [llvm-objdump path]"""
import collections, re, subprocess, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
exe = root / 'out/game/ps2xRuntime/ps2EntryRunner.exe'
objdump = sys.argv[2] if len(sys.argv) > 2 else r'E:\Programs\VisualStudio\VC\Tools\Llvm\x64\bin\llvm-objdump.exe'
symbols = []
for line in open(exe.with_suffix('.map'), errors='replace'):
    m = re.match(r'\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{16})\s', line)
    if m:
        symbols.append((int(m[2], 16), m[1]))
symbols.sort()
start = end = None
for i, (address, name) in enumerate(symbols):
    if sys.argv[1] in name:
        start, end = address, symbols[i + 1][0]
        print(f'{name}: {start:x}..{end:x} ({end - start} bytes)')
        break
if start is None:
    sys.exit('symbol not found')
image = 0x140000000
base = None
counts = collections.Counter()
for line in open(root / 'logs/profile.txt'):
    parts = line.split()
    if parts[0] == 'base':
        base = int(parts[1], 16)
    elif parts[0] != 'thread' and len(parts) >= 3:
        address = int(parts[1], 16) - base + image
        if start <= address < end:
            counts[address] += int(parts[2])
total = sum(counts.values())
print(f'{total} samples')
text = subprocess.run([objdump, '-d', '--no-show-raw-insn', f'--start-address=0x{start:x}', f'--stop-address=0x{end:x}', str(exe)],
                      capture_output=True, text=True).stdout
lines = []
for line in text.splitlines():
    m = re.match(r'\s*([0-9a-f]+):\s+(.*)', line)
    if m:
        lines.append((int(m[1], 16), m[2]))
# a sample's address is the next instruction to run: charge it to the line at that address
hot = [i for i, (address, _) in enumerate(lines) if counts.get(address, 0) * 100 >= total]
show = set()
for i in hot:
    show.update(range(max(0, i - 3), min(len(lines), i + 2)))
previous = -2
for i in sorted(show):
    if i != previous + 1:
        print('   ...')
    address, body = lines[i]
    n = counts.get(address, 0)
    print(f'{n:5d} {n * 100 / total:5.1f}%  {address - start:5x}: {body}' if n else f'              {address - start:5x}: {body}')
    previous = i
