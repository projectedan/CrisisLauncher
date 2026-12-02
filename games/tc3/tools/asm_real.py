r"""Assembly of the game code as the runtime build compiles it into ps2EntryRunner.exe: each unity batch of generated
EE files, the two VU1 files and the VU0 file (tc3_vu0_native.cpp, with Time Crisis II/3's programs), with their exact commands from out\game\compile_commands.json, except the
precompiled header is not used (its force-included header is: /FI kept, /Yu and /Fp dropped; the same headers in
the same order, only not from the cache) and the output is an assembly listing beside a throwaway object.
    python -I asm_real.py <out\game> <asm folder> [jobs]"""
import concurrent.futures, json, os, re, shlex, subprocess, sys, time
from pathlib import Path

build, asm = Path(sys.argv[1]), Path(sys.argv[2])
jobs = int(sys.argv[3]) if len(sys.argv) > 3 else os.cpu_count()
asm.mkdir(parents=True, exist_ok=True)
tmp = asm / 'obj'
tmp.mkdir(exist_ok=True)
entries = json.loads((build / 'compile_commands.json').read_text(encoding='utf-8'))
want = [e for e in entries if re.search(r'unity_\d+_cxx\.cxx$', e['file']) and 'ps2EntryRunner.dir' in e['file']
        or e['file'].endswith(('tc3_vu1_native.cpp', 'tc2_vu1_tracked.cpp', 'tc3_vu0_native.cpp'))]


def run(e):
    name = Path(e['file']).stem
    args = shlex.split(e['command'], posix=False)
    out = []
    for a in args:
        if a.startswith(('/Yu', '/Fp', '/Fo', '/Fd')):
            continue
        out.append(a)
    i = out.index('-c')
    out[i:i] = ['/FA', '/Fa' + str(asm / (name + '.asm')), '/Fo' + str(tmp / (name + '.obj'))]
    t0 = time.perf_counter()
    r = subprocess.run(out, cwd=e['directory'], capture_output=True, text=True)
    return name, r.returncode, time.perf_counter() - t0, (r.stdout + r.stderr)


# the two big VU1 files first: they take minutes on one core each
want.sort(key=lambda e: 0 if 'vu1' in e['file'] else 1)
start = time.perf_counter()
failed = []
with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
    for n, (name, code, secs, text) in enumerate(pool.map(run, want), 1):
        if code:
            failed.append((name, text))
        if n % 20 == 0 or secs > 60:
            print('  %d / %d (%s %.0f s), %.0f s' % (n, len(want), name, secs, time.perf_counter() - start), flush=True)
print('%d compiled, %d failed, %.0f s' % (len(want), len(failed), time.perf_counter() - start))
for name, text in failed[:3]:
    print(name, '\n'.join(l for l in text.splitlines() if 'error' in l)[:1500])
