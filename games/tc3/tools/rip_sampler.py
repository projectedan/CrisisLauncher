"""Leaf-address sampler: where is one process spending its time, by module and (with a PDB) by function.
   python -I tools/rip_sampler.py <pid> <seconds> [thread: main|busiest] [llvm-symbolizer path]
Suspends each sampled thread for a moment to read its instruction pointer (diagnostic use only)."""
import ctypes, ctypes.wintypes as w, collections, subprocess, sys, time, os

k32 = ctypes.WinDLL('kernel32', use_last_error=True)
psapi = ctypes.WinDLL('psapi', use_last_error=True)
pid, seconds = int(sys.argv[1]), float(sys.argv[2])
symbolizer = sys.argv[4] if len(sys.argv) > 4 else None

class CONTEXT(ctypes.Structure):
    _pack_ = 16
    _fields_ = [('pad0', ctypes.c_ubyte * 0x30), ('ContextFlags', w.DWORD), ('pad1', ctypes.c_ubyte * (0x98 - 0x34)),
                ('Rsp', ctypes.c_uint64), ('pad1b', ctypes.c_ubyte * (0xF8 - 0xA0)),
                ('Rip', ctypes.c_uint64), ('pad2', ctypes.c_ubyte * (0x4D0 - 0x100))]
class THREADENTRY32(ctypes.Structure):
    _fields_ = [('dwSize', w.DWORD), ('cntUsage', w.DWORD), ('th32ThreadID', w.DWORD), ('th32OwnerProcessID', w.DWORD),
                ('tpBasePri', w.LONG), ('tpDeltaPri', w.LONG), ('dwFlags', w.DWORD)]
class MODULEINFO(ctypes.Structure):
    _fields_ = [('lpBaseOfDll', ctypes.c_void_p), ('SizeOfImage', w.DWORD), ('EntryPoint', ctypes.c_void_p)]

k32.OpenProcess.restype = w.HANDLE; k32.OpenThread.restype = w.HANDLE; k32.CreateToolhelp32Snapshot.restype = w.HANDLE
process = k32.OpenProcess(0x0410, False, pid)
if not process: sys.exit('cannot open process')
mods = (w.HMODULE * 1024)(); needed = w.DWORD()
psapi.EnumProcessModules(w.HANDLE(process), mods, ctypes.sizeof(mods), ctypes.byref(needed))
modules = []
for i in range(needed.value // ctypes.sizeof(w.HMODULE)):
    info = MODULEINFO(); name = ctypes.create_unicode_buffer(520)
    psapi.GetModuleInformation(w.HANDLE(process), w.HMODULE(mods[i]), ctypes.byref(info), ctypes.sizeof(info))
    psapi.GetModuleFileNameExW(w.HANDLE(process), w.HMODULE(mods[i]), name, 520)
    modules.append((info.lpBaseOfDll or 0, (info.lpBaseOfDll or 0) + info.SizeOfImage, name.value))

snap = k32.CreateToolhelp32Snapshot(4, 0); te = THREADENTRY32(); te.dwSize = ctypes.sizeof(te)
threads = []
ok = k32.Thread32First(w.HANDLE(snap), ctypes.byref(te))
while ok:
    if te.th32OwnerProcessID == pid:
        h = k32.OpenThread(0x004A, False, te.th32ThreadID)
        if h: threads.append((te.th32ThreadID, h))
    ok = k32.Thread32Next(w.HANDLE(snap), ctypes.byref(te))

def cpu(h):
    c, e, kt, ut = w.FILETIME(), w.FILETIME(), w.FILETIME(), w.FILETIME()
    k32.GetThreadTimes(w.HANDLE(h), ctypes.byref(c), ctypes.byref(e), ctypes.byref(kt), ctypes.byref(ut))
    return ((kt.dwHighDateTime << 32) | kt.dwLowDateTime) + ((ut.dwHighDateTime << 32) | ut.dwLowDateTime)
before = {t: cpu(h) for t, h in threads}; time.sleep(0.5)
busy = sorted(threads, key=lambda th: cpu(th[1]) - before[th[0]], reverse=True)
print('busiest threads (100ns units of CPU in 0.5 s):', [(t, cpu(h) - before[t]) for t, h in busy[:4]])
which = sys.argv[3] if len(sys.argv) > 3 else 'busiest'
targets = busy[:1] if which == 'busiest' else threads[:1]

focus_name = sys.argv[5].lower() if len(sys.argv) > 5 else None
focus = next(((lo, hi) for lo, hi, name in modules if focus_name and os.path.basename(name).lower() == focus_name), None)
stack = (ctypes.c_uint64 * 256)(); outside = collections.Counter()
k32.ReadProcessMemory.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p]
ctx = CONTEXT(); samples = collections.Counter(); end = time.time() + seconds; total = 0
while time.time() < end:
    for _, h in targets:
        if k32.SuspendThread(w.HANDLE(h)) == 0xFFFFFFFF: continue
        ctx.ContextFlags = 0x100001
        if k32.GetThreadContext(w.HANDLE(h), ctypes.byref(ctx)):
            rip = ctx.Rip
            # Outside the module of interest (heap, locks, drivers): charge the first return address on the stack
            # that lies inside it, so the caller is named instead of ntdll.
            if focus and not (focus[0] <= rip < focus[1]):
                got = ctypes.c_size_t()
                if k32.ReadProcessMemory(w.HANDLE(process), ctypes.c_void_p(ctx.Rsp), stack, ctypes.sizeof(stack), ctypes.byref(got)):
                    for q in stack:
                        if focus[0] <= q < focus[1]: rip = q; outside[q] += 1; break
            samples[rip] += 1; total += 1
        k32.ResumeThread(w.HANDLE(h))
    time.sleep(0.001)

by_module = collections.Counter(); per_module = collections.defaultdict(collections.Counter)
for rip, n in samples.items():
    for lo, hi, name in modules:
        if lo <= rip < hi:
            by_module[name] += n; per_module[name][rip - lo] += n; break
    else:
        by_module['?'] += n
print('samples', total)
for name, n in by_module.most_common(8):
    print(f'{100*n/total:5.1f}%  {os.path.basename(name)}')
if symbolizer:
    for name, n in by_module.most_common(2):
        if name == '?' or not os.path.exists(os.path.splitext(name)[0] + '.pdb'): continue
        rvas = per_module[name]
        text = subprocess.run([symbolizer, '--obj=' + name, '--relative-address', '--functions=short', '--no-inlines', '--output-style=LLVM'],
                              input='\n'.join(hex(r) for r in rvas), capture_output=True, text=True).stdout
        funcs = collections.Counter()
        blocks = [b for b in text.split('\n\n') if b.strip()]
        for (rva, count), block in zip(rvas.items(), blocks):
            funcs[block.strip().splitlines()[0]] += count
        print('--', os.path.basename(name))
        for f, c in funcs.most_common(18):
            print(f'{100*c/total:5.1f}%  {f}')
