"""Generate the opt-in native TC3 VU0 programs from locally captured code images. A run with TC3_VU0_PROFILE=1
writes logs/vu0_code_<entry>.bin at each entry point's 2000th call (the game loads different VU0 microcode at
different times, so each entry point has its own image) and logs/vu0_entry_profile.txt (calls and time per entry).
A run with TC3_VU0_MISS=1 writes logs/vu0_miss_<entry>_<hash>.bin for every entry point and code image that still
runs in the interpreter (other entry points, and other microcode loaded at the same entry point later in the game).
One function per entry point and image; each is guarded at run time by a hash of its own code bytes, so it only
runs while that exact code is loaded. Measured: 0x000 is called about 4000 times a frame; 0x080, 0x100 and 0x180
come in bursts of thousands on some frames and made those frames take twice as long while interpreted."""
from pathlib import Path
import importlib.util, re
root=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('vu0gen',root/'third_party/vu0_codegen/vu0native.py')
m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
ENTRIES=(0x000,0x080,0x100,0x180)
jobs=[]   # (entry, image path)
for entry in ENTRIES:
    image=root/f'logs/vu0_code_{entry:04x}.bin'
    if not image.exists():
        image=root/'logs/vu0_profile_code.bin'    # the first prototype's single image (entry 0)
        if entry!=0 or not image.exists():
            print(f'entry {entry:#05x}: no captured image (run once with TC3_VU0_PROFILE=1)');continue
    jobs.append((entry,image))
for image in sorted((root/'logs').glob('vu0_miss_*.bin')):
    match=re.fullmatch(r'vu0_miss_([0-9a-f]{4})_([0-9a-f]{8})\.bin',image.name)
    if match:jobs.append((int(match[1],16),image))
out=['// Generated from player microcode. Never commit.'];table=[];seen=set()
for index,(entry,image) in enumerate(jobs):
    code=image.read_bytes()
    try:
        c=m.Compiler(code,entry);name,lo,length,h,fn=c.run()
    except Exception as error:  # an instruction the generator does not handle: that entry stays interpreted
        print(f'entry {entry:#05x} ({image.name}): left to the interpreter ({error})');continue
    if (entry,h) in seen:
        print(f'entry {entry:#05x} ({image.name}): same code as an earlier image');continue
    seen.add((entry,h))
    unique=f'{name}_i{index}'
    fn=[re.sub(rf'\b{re.escape(name)}\b',unique,line) for line in fn]
    # A branching program has no single cycle count; the budget guard then uses a bound far above any path here
    # (these routines are a few dozen pairs with no loops) and far below the caller's 4096-cycle budget.
    cycles=256 if c.branched else c.total
    out+=fn+['']
    table.append(f'    {{{entry}u, {lo}u, {length}u, {cycles}u, {h}ull, &{unique}}},')
    print(f'entry {entry:#05x}: {len(c.pcs)} pairs, '+('branches' if c.branched else f'{c.total} cycles')+f', guarded {length} bytes from {lo:#x}, image {image.name}')
if not table:raise SystemExit('no VU0 entry could be generated')
out+=['struct HotProgram {uint32_t pc,start,length,cycles;uint64_t hash;void (*fn)(VU1State&,uint8_t*);};',
      'const HotProgram kHotPrograms[]={']+table+['};']
p=root/'generated/vu0/tc3_vu0_hot.inc';p.parent.mkdir(exist_ok=True);p.write_text('\n'.join(out)+'\n')
