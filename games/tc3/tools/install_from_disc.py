r"""Builds the game code on the player's PC from their own disc image: the whole install after unpacking the kit
(tools\make_kit.ps1). Nothing is downloaded and nothing from Visual Studio, Ghidra or a system Python is used: the
kit carries Python (embedded), the recompiler (ps2_recomp.exe), clang-cl and lld-link (LLVM) and the scripts. The
same script in all three ports (Crisis Zone, Time Crisis II, Time Crisis 3): the game's own files tell them apart.

[cz-recomp] 2026-11-26 (build from disc). Steps, in the kit folder (the same layout as the development tree):
  1. disc     tools\extract_disc.py: the game's files into build\disc (the runtime reads them there), the
              executable into build\elf; only the supported release (its SHA-1) is accepted
  2. recomp   bin\ps2_recomp.exe config\<game>.toml: the EE code into generated\ee
  3. vu1      tools\generate_vu1.py: the VU1 programs into generated\vu1
  4. vu0      tools\vu0_from_disc.py (only a game with config\vu0_programs.json: Time Crisis II and 3): the VU0
              programs into generated\vu0, compiled with src\game\tc3_vu0_native.cpp
  5. compile  ps2xRuntime\guest\tools\build_game_code.py: game\game_code.dll beside game\ps2EntryRunner.exe
Then the generated code and the objects are removed (build\disc stays: the game reads it).

    python\python.exe -I tools\install_from_disc.py "<disc image>" [--keep] [--jobs N]

Progress goes to the standard output, one line at a time: `step <n> <name>`, `progress <done> <total>` (the
compile), `done <seconds>`; a failure ends with `failed <reason>` and exit code 1.
"""
import argparse, os, shutil, subprocess, sys, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def run_step(number, name, command, cwd=ROOT):
    print('step %d %s' % (number, name), flush=True)
    t0 = time.perf_counter()
    proc = subprocess.Popen(command, cwd=str(cwd), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                            bufsize=1)
    tail = []
    for line in proc.stdout:
        line = line.rstrip()
        if line.startswith(('progress ', 'step ', 'note ')):
            print(line if line.startswith('progress ') else '  ' + line, flush=True)
        else:
            tail = (tail + [line])[-20:]
    if proc.wait() != 0:
        print('\n'.join(tail), flush=True)
        print('failed %s' % name, flush=True)
        sys.exit(1)
    print('  %s took %.1f s' % (name, time.perf_counter() - t0), flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('image')
    ap.add_argument('--keep', action='store_true', help='keep the generated code and the objects')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    args = ap.parse_args()
    start = time.perf_counter()
    py = sys.executable
    # The compiler: this kit's own, or the one a launcher's games share (2026-11-30: <launcher>\shared\llvm beside
    # <launcher>\games\<this game>, so three games carry one 183 MB compiler between them, not three).
    llvm = next((d for d in (ROOT / 'llvm' / 'bin', ROOT.parent.parent / 'shared' / 'llvm' / 'bin') if d.is_dir()),
                ROOT / 'llvm' / 'bin')
    rt = ROOT / 'ps2xRuntime'
    toml = next((p for p in sorted((ROOT / 'config').glob('*.toml')) if p.name != 'overrides.toml'), None)
    for need in (ROOT / 'bin' / 'ps2_recomp.exe', llvm / 'clang-cl.exe', llvm / 'lld-link.exe',
                 ROOT / 'game' / 'ps2EntryRunner.exe', toml, ROOT / 'config' / 'functions.csv'):
        if need is None or not need.is_file():
            print('failed the kit is incomplete: no %s' % (need.name if need else 'config\\<game>.toml'), flush=True)
            sys.exit(1)
    vu0 = (ROOT / 'config' / 'vu0_programs.json').is_file()

    run_step(1, 'disc', [py, '-I', str(ROOT / 'tools' / 'extract_disc.py'), str(Path(args.image).resolve())])
    shutil.rmtree(ROOT / 'generated', ignore_errors=True)
    run_step(2, 'recomp', [str(ROOT / 'bin' / 'ps2_recomp.exe'), 'config/' + toml.name])
    run_step(3, 'vu1', [py, '-I', str(ROOT / 'tools' / 'generate_vu1.py')])
    if vu0:
        run_step(4, 'vu0', [py, '-I', str(ROOT / 'tools' / 'vu0_from_disc.py')])
    defs = ('/DAGRESSIVE_LOGS=1 /DGRAPHICS_API_OPENGL_33 /DPLATFORM_DESKTOP /DPS2X_ENABLE_DEBUG_UI=1 '
            '/DPS2X_ENABLE_IOP_RPC_TRACE=1 /DPS2_RUNTIME_LOGS=1')
    command = [py, '-I', str(rt / 'guest' / 'tools' / 'build_game_code.py'),
               '--exe', str(ROOT / 'game' / 'ps2EntryRunner.exe'), '--guest', str(rt / 'guest'),
               '--include', str(rt / 'include'), '--ee', str(ROOT / 'generated' / 'ee'),
               '--vu1=%s=/clang:-ffp-contract=off' % (ROOT / 'generated' / 'vu1' / 'tc3_vu1_compiled.cpp'),
               '--vu1=%s' % (ROOT / 'generated' / 'vu1' / 'tc3_vu1_compiled_tracked.cpp'),
               '--out', str(ROOT / 'game' / 'game_code.dll'), '--work', str(ROOT / 'build' / 'game_code'),
               '--clang', str(llvm / 'clang-cl.exe'), '--lld', str(llvm / 'lld-link.exe'),
               '--cflags=' + defs, '--jobs', str(args.jobs)]
    if vu0:
        command.append('--source=%s=/clang:-ffp-contract=off' % (ROOT / 'src' / 'game' / 'tc3_vu0_native.cpp'))
    run_step(5 if vu0 else 4, 'compile', command)
    if not args.keep:
        shutil.rmtree(ROOT / 'generated', ignore_errors=True)
        shutil.rmtree(ROOT / 'build' / 'game_code', ignore_errors=True)
    print('done %.1f' % (time.perf_counter() - start), flush=True)


if __name__ == '__main__':
    main()
