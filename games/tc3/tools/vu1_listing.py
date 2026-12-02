"""Print one generated VU1 function from generated/vu1/tc3_vu1_compiled.cpp without its bookkeeping lines, as a
compact listing to read a program by.   python -I tools/vu1_listing.py <function name, e.g. vu1c_p31_c0_lean>"""
import re, sys
from pathlib import Path
name = sys.argv[1]
path = Path(__file__).resolve().parents[1] / 'generated/vu1/tc3_vu1_compiled.cpp'
skip = re.compile(r'cyc >= limit|bkValid = false;|VU1[CL]_(ADVANCE|LIMIT|SYNC)\(\)|^\s*cycle = cyc;|^\s*[{}]\s*$|^\s*case 0x|^\s*bool taken;')
inside = False
with open(path, encoding='utf-8') as f:
    for line in f:
        if not inside:
            if line.startswith(f'static Vu1CompiledResult {name}('):
                inside = True
            continue
        if line.startswith('static ') or line.startswith('const uint32_t'):
            break
        if line.startswith('dispatch:'):
            started = True
        if skip.search(line):
            continue
        text = line.rstrip()
        text = text.replace('vu1v::', '').replace('vu1fast::', '').replace('Vu1Compiled::', '').replace('static_cast<uint32_t>', 'u32')
        text = text.replace('static_cast<uint16_t>', 'u16').replace('static_cast<int16_t>', 'i16').replace('static_cast<int32_t>', 'i32')
        if text.strip():
            print(text)
