r"""Builds the game code DLL on the player's PC (PS2X_SPLIT_GAME), from code recompiled from their own disc.

[cz-recomp] 2026-11-26 (build from disc). The runtime executable is shipped without any game code; this compiles
the recompiled EE code (ps2xRecomp's output) and the generated VU1 code (vu1_recomp.py's) with clang-cl, against
the guest headers (ps2xRuntime/guest/include: no C++ library, no Windows SDK, no Visual Studio), and links them with
lld-link into a DLL that imports what it calls from the executable. The compile switches are the runtime build's
own for the same files (CMake, ps2EntryRunner), so the code is compiled as it was when it was linked into the
executable: EE files in the same unity batches of 32 (sorted by name, as CMake's), each VU1 file with its own extra
switches (tc3_vu1_compiled.cpp: -ffp-contract=off), split into parts that compile in parallel (split_vu1.py) but
with every function whole. Only these differ, all needed for a DLL with no C runtime: /X (no system headers),
/Zc:threadSafeInit- (no C runtime for guarded statics), PS2_GUEST_CODE (the guest headers).

    python -I build_game_code.py --exe <runtime .exe> --guest <ps2xRuntime/guest> --include <ps2xRuntime/include>
        --ee <generated/ee> [--vu1 <generated VU1 .cpp>[=<extra switches>] ...] --out <game_code.dll>
        --work <scratch folder> [--clang <clang-cl.exe>] [--lld <lld-link.exe>] [--jobs N] [--cflags "<switches>"]
        [--unity N]

Progress goes to the standard output, one line at a time (a launcher can show it as a bar): `step <name>`,
`progress <done> <total>`, `done <seconds>`; errors end with `failed <reason>` and exit code 1.
"""
import argparse, concurrent.futures, os, shutil, struct, subprocess, sys, threading, time
from pathlib import Path

# The real runtime headers the game code needs, copied beside the guest headers (their own quote-includes then find
# the slim ps2_runtime.h there, not the runtime's): the shared state and macros, both sides' layout check.
SHARED_HEADERS = ['ps2_guest_shared.h', 'ps2_host_api.h', 'ps2_runtime_macros.h', 'ps2_call_list.h',
                  'ps2_game_code_abi.h', 'runtime/ps2_address.h', 'runtime/ps2_vu1.h', 'runtime/ps2_vu1_compiled.h']

# The runtime build's switches for the generated code (CMake: CMAKE_CXX_FLAGS_RELEASE, EnableFastReleaseMode, the
# ps2EntryRunner target), then the game code DLL's own.
BASE_FLAGS = ['/nologo', '-TP', '/DWIN32', '/D_WINDOWS', '/EHsc', '/O2', '/Ob2', '/DNDEBUG', '-std:c++20', '-MD',
              '/Oi', '/Gy', '/Gw', '/GF', '/Zc:inline', '/arch:AVX2', '/GS-']
GUEST_FLAGS = ['/X', '/Zc:threadSafeInit-', '/DPS2_GUEST_CODE']

print_lock = threading.Lock()


def say(line):
    with print_lock:
        print(line, flush=True)


def fail(reason):
    say('failed ' + reason)
    sys.exit(1)


def available_memory_mb():
    """Free physical memory (GlobalMemoryStatusEx; Wine answers it too), or None."""
    try:
        import ctypes

        class Status(ctypes.Structure):
            _fields_ = [('length', ctypes.c_uint32), ('load', ctypes.c_uint32), ('total', ctypes.c_uint64),
                        ('avail', ctypes.c_uint64), ('total_page', ctypes.c_uint64), ('avail_page', ctypes.c_uint64),
                        ('total_virtual', ctypes.c_uint64), ('avail_virtual', ctypes.c_uint64),
                        ('avail_extended', ctypes.c_uint64)]
        s = Status()
        s.length = ctypes.sizeof(Status)
        if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(s)):
            return s.avail // (1024 * 1024)
    except Exception:
        pass
    return None


# One compile's peak memory (Crisis Zone, 2026-11-26): VU1 parts 220-280 MB, EE batches up to 1.1 GB (the function
# table's batch, one of 135), ~350 MB on average. Jobs are capped so that the compiles at once fit in the free memory at
# 500 MB each (this PC with 9 GB free keeps its 16 threads, a 16 GB BC250 with ~10 GB free its 12; a smaller machine
# runs fewer at a time rather than swapping).
MB_PER_JOB = 500


def find_tool(given, name):
    if given:
        if not Path(given).is_file():
            fail('%s not found: %s' % (name, given))
        return str(given)
    found = shutil.which(name)
    if not found:
        fail('%s not found (pass --%s)' % (name, 'clang' if 'clang' in name else 'lld'))
    return found


def pe_exports(path):
    """The executable's link time stamp and its exports: (stamp, [(name, is_data)]). An export is data when its address
    is not in an executable section."""
    data = Path(path).read_bytes()
    if data[:2] != b'MZ':
        fail('not an executable: %s' % path)
    pe = struct.unpack_from('<I', data, 0x3C)[0]
    if data[pe:pe + 4] != b'PE\0\0':
        fail('not a PE file: %s' % path)
    machine, nsections, stamp = struct.unpack_from('<HHI', data, pe + 4)
    if machine != 0x8664:
        fail('not an x64 executable: %s' % path)
    opt_size = struct.unpack_from('<H', data, pe + 20)[0]
    opt = pe + 24
    if struct.unpack_from('<H', data, opt)[0] != 0x20B:
        fail('not a PE32+ executable: %s' % path)
    export_rva, export_size = struct.unpack_from('<II', data, opt + 112)
    sections = []
    for i in range(nsections):
        s = opt + opt_size + 40 * i
        vsize, vaddr, rsize, rptr = struct.unpack_from('<IIII', data, s + 8)
        flags = struct.unpack_from('<I', data, s + 36)[0]
        sections.append((vaddr, max(vsize, rsize), rptr, flags))

    def section_of(rva):
        return next((sec for sec in sections if sec[0] <= rva < sec[0] + sec[1]), None)

    def offset(rva):
        sec = section_of(rva)
        if sec is None:
            fail('bad address 0x%x in %s' % (rva, path))
        return rva - sec[0] + sec[2]

    if export_rva == 0:
        fail('%s exports nothing: it is not a runtime built for a game code DLL (PS2X_SPLIT_GAME)' % path)
    d = offset(export_rva)
    nfuncs, nnames, funcs_rva, names_rva, ords_rva = struct.unpack_from('<IIIII', data, d + 20)
    funcs, names, ords = offset(funcs_rva), offset(names_rva), offset(ords_rva)
    exports = []
    for i in range(nnames):
        name_off = offset(struct.unpack_from('<I', data, names + 4 * i)[0])
        name = data[name_off:data.index(b'\0', name_off)].decode('ascii')
        ordinal = struct.unpack_from('<H', data, ords + 2 * i)[0]
        rva = struct.unpack_from('<I', data, funcs + 4 * ordinal)[0]
        if export_rva <= rva < export_rva + export_size:
            fail('forwarded export %s in %s' % (name, path))
        sec = section_of(rva)
        exports.append((name, sec is None or not (sec[3] & 0x20000000)))
    return stamp, exports


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', required=True)
    ap.add_argument('--guest', required=True)
    ap.add_argument('--include', required=True)
    ap.add_argument('--ee', required=True)
    ap.add_argument('--vu1', action='append', default=[])
    ap.add_argument('--source', action='append', default=[],
                    help='a hand-written source that holds game-derived code, compiled into the DLL as it is '
                         '(<file>[=<extra switches>]; Time Crisis II/3: src/game/tc3_vu0_native.cpp, which includes '
                         'the generated VU0 programs)')
    ap.add_argument('--out', required=True)
    ap.add_argument('--work', required=True)
    ap.add_argument('--clang')
    ap.add_argument('--lld')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--cflags', default='')
    ap.add_argument('--unity', type=int, default=32)
    ap.add_argument('--asm', help='also write each object\'s assembly here (a check against the runtime build)')
    args = ap.parse_args()
    start = time.perf_counter()
    clang, lld = find_tool(args.clang, 'clang-cl.exe'), find_tool(args.lld, 'lld-link.exe')
    exe, guest, runtime_inc = Path(args.exe), Path(args.guest), Path(args.include)
    ee, out, work = Path(args.ee), Path(args.out), Path(args.work)

    say('step prepare')
    stamp, exports = pe_exports(exe)
    if not (ee / 'register_functions.cpp').is_file():
        fail('no recompiled game code in %s' % ee)
    for sub in ('include', 'vu1', 'ee', 'obj'):
        shutil.rmtree(work / sub, ignore_errors=True)
    inc = work / 'include'
    shutil.copytree(guest / 'include', inc)
    for h in SHARED_HEADERS:
        (inc / h).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(runtime_inc / h, inc / h)
    (work / 'obj').mkdir(parents=True)
    (work / 'ee').mkdir(parents=True)

    flags = BASE_FLAGS + args.cflags.split() + GUEST_FLAGS + ['/I' + str(inc), '/I' + str(inc / 'std'), '/I' + str(ee)]
    jobs = []  # (source, object, extra switches, cost: bytes of source, for the order)

    # EE: unity batches as CMake makes them (sorted paths, N to a file, each included by its absolute path).
    sources = sorted(str(p).replace('\\', '/') for p in ee.glob('*.cpp'))
    for n in range(0, len(sources), args.unity):
        batch = work / 'ee' / ('unity_%d_cxx.cpp' % (n // args.unity))
        batch.write_text(''.join('#include "%s"\n' % s for s in sources[n:n + args.unity]), encoding='utf-8')
        cost = sum(os.path.getsize(s) for s in sources[n:n + args.unity])
        jobs.append((batch, work / 'obj' / (batch.stem + '.obj'), [], cost))

    # VU1: each file split into parts, compiled with that file's own extra switches.
    for spec in args.vu1:
        path, _, extra = spec.partition('=')
        path = Path(path)
        ns = 'vu1c_' + ''.join(c if c.isalnum() else '_' for c in path.stem)
        r = subprocess.run([sys.executable, '-I', str(Path(__file__).with_name('split_vu1.py')), str(path),
                            str(work / 'vu1'), ns], capture_output=True, text=True)
        if r.returncode != 0:
            fail('splitting %s: %s' % (path.name, (r.stderr or r.stdout).strip()))
        for part in sorted((work / 'vu1').glob(ns + '_*.cpp')):
            jobs.append((part, work / 'obj' / (part.stem + '.obj'), extra.split(), part.stat().st_size))

    for spec in args.source:
        path, _, extra = spec.partition('=')
        path = Path(path)
        if not path.is_file():
            fail('no such source: %s' % path)
        jobs.append((path, work / 'obj' / ('src_' + path.stem + '.obj'), extra.split(), path.stat().st_size))

    for name in ('guest_crt.cpp', 'guest_interface.cpp'):
        extra = ['/DPS2_GAME_CODE_HOST_STAMP=0x%08x' % stamp] if name == 'guest_interface.cpp' else []
        jobs.append((guest / 'src' / name, work / 'obj' / (Path(name).stem + '.obj'), extra, 0))

    # The import library: the executable's exports as a .def file (data exports marked DATA).
    say('step imports')
    deffile = work / 'host.def'
    deffile.write_text('LIBRARY "%s"\nEXPORTS\n' % exe.name +
                       ''.join('    %s%s\n' % (name, ' DATA' if is_data else '') for name, is_data in exports),
                       encoding='ascii')
    r = subprocess.run([lld, '/lib', '/nologo', '/machine:x64', '/def:' + str(deffile), '/out:' + str(work / 'host.lib')],
                       capture_output=True, text=True)
    if r.returncode != 0:
        fail('import library: ' + (r.stdout + r.stderr).strip())
    # and the C runtime functions the game code may call, from the same Windows DLLs as the executable's (guest/lib)
    libs = [work / 'host.lib']
    for d in sorted((guest / 'lib').glob('*.def')):
        lib = work / (d.stem + '.lib')
        r = subprocess.run([lld, '/lib', '/nologo', '/machine:x64', '/def:' + str(d), '/out:' + str(lib)],
                           capture_output=True, text=True)
        if r.returncode != 0:
            fail('import library %s: %s' % (d.name, (r.stdout + r.stderr).strip()))
        libs.append(lib)

    # Compile, biggest first (the VU1 parts and the largest batches), so the last ones to finish are short.
    workers = max(1, args.jobs)
    free = available_memory_mb()
    if free is not None and free // MB_PER_JOB < workers:
        workers = max(1, free // MB_PER_JOB)
        say('note %d MB free: %d compiles at a time' % (free, workers))
    say('step compile %d' % len(jobs))
    jobs.sort(key=lambda j: -j[3])
    env = dict(os.environ, INCLUDE='', LIB='', CL='', _CL_='')
    done, failed, cancel = [0], [], threading.Event()

    asm = Path(args.asm) if args.asm else None
    if asm:
        asm.mkdir(parents=True, exist_ok=True)

    def compile_one(job):
        source, obj, extra, _ = job
        if cancel.is_set():
            return
        listing = ['/FA', '/Fa' + str(asm / (obj.stem + '.asm'))] if asm else []
        r = subprocess.run([clang] + flags + extra + listing + ['/c', str(source), '/Fo' + str(obj)],
                           capture_output=True, text=True, env=env)
        with print_lock:
            done[0] += 1
            print('progress %d %d' % (done[0], len(jobs)), flush=True)
        if r.returncode != 0:
            failed.append((source, (r.stdout + r.stderr).strip()))
            cancel.set()

    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
        list(pool.map(compile_one, jobs))
    if failed:
        source, text = failed[0]
        lines = [l for l in text.splitlines() if 'error' in l][:20] or text.splitlines()[:20]
        say('\n'.join(lines))
        fail('compiling %s' % source.name)

    say('step link')
    rsp = work / 'link.rsp'
    rsp.write_text('\n'.join('"%s"' % p for p in [j[1] for j in jobs] + libs) + '\n', encoding='utf-8')
    out.parent.mkdir(parents=True, exist_ok=True)
    r = subprocess.run([lld, '/nologo', '/dll', '/noentry', '/nodefaultlib', '/machine:x64', '/incremental:no',
                        '/out:' + str(out), '/map:' + str(work / 'game_code.map'), '@' + str(rsp)],
                       capture_output=True, text=True)
    if r.returncode != 0:
        say('\n'.join((r.stdout + r.stderr).strip().splitlines()[:40]))
        fail('linking')
    say('done %.1f' % (time.perf_counter() - start))


if __name__ == '__main__':
    main()
