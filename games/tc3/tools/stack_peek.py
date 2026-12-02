"""Prints a few approximate call stacks of a process's busiest thread: every address on the stack that lies inside
one module, symbolized with its PDB (stale return addresses can appear; read it as a hint, not an exact unwind).
   python -I tools/stack_peek.py <pid> <module.dll> <llvm-symbolizer> [samples] [seconds between]"""
import ctypes, ctypes.wintypes as w, subprocess, sys, time, os
k32 = ctypes.WinDLL('kernel32'); psapi = ctypes.WinDLL('psapi')
pid, modname, symbolizer = int(sys.argv[1]), sys.argv[2].lower(), sys.argv[3]
count = int(sys.argv[4]) if len(sys.argv) > 4 else 3
gap = float(sys.argv[5]) if len(sys.argv) > 5 else 1.0
class CONTEXT(ctypes.Structure):
    _pack_ = 16
    _fields_ = [('pad0', ctypes.c_ubyte * 0x30), ('ContextFlags', w.DWORD), ('pad1', ctypes.c_ubyte * (0x98 - 0x34)),
                ('Rsp', ctypes.c_uint64), ('pad1b', ctypes.c_ubyte * (0xF8 - 0xA0)), ('Rip', ctypes.c_uint64),
                ('pad2', ctypes.c_ubyte * (0x4D0 - 0x100))]
class THREADENTRY32(ctypes.Structure):
    _fields_ = [('dwSize', w.DWORD), ('cntUsage', w.DWORD), ('th32ThreadID', w.DWORD), ('th32OwnerProcessID', w.DWORD),
                ('tpBasePri', w.LONG), ('tpDeltaPri', w.LONG), ('dwFlags', w.DWORD)]
class MODULEINFO(ctypes.Structure):
    _fields_ = [('lpBaseOfDll', ctypes.c_void_p), ('SizeOfImage', w.DWORD), ('EntryPoint', ctypes.c_void_p)]
k32.OpenProcess.restype = w.HANDLE; k32.OpenThread.restype = w.HANDLE; k32.CreateToolhelp32Snapshot.restype = w.HANDLE
k32.ReadProcessMemory.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p]
process = k32.OpenProcess(0x0410, False, pid)
mods = (w.HMODULE * 1024)(); needed = w.DWORD()
psapi.EnumProcessModules(w.HANDLE(process), mods, ctypes.sizeof(mods), ctypes.byref(needed))
base = size = 0; path = ''
for i in range(needed.value // ctypes.sizeof(w.HMODULE)):
    info = MODULEINFO(); name = ctypes.create_unicode_buffer(520)
    psapi.GetModuleInformation(w.HANDLE(process), w.HMODULE(mods[i]), ctypes.byref(info), ctypes.sizeof(info))
    psapi.GetModuleFileNameExW(w.HANDLE(process), w.HMODULE(mods[i]), name, 520)
    if os.path.basename(name.value).lower() == modname: base, size, path = info.lpBaseOfDll, info.SizeOfImage, name.value
if not base: sys.exit('module not loaded')
snap = k32.CreateToolhelp32Snapshot(4, 0); te = THREADENTRY32(); te.dwSize = ctypes.sizeof(te); threads = []
ok = k32.Thread32First(w.HANDLE(snap), ctypes.byref(te))
while ok:
    if te.th32OwnerProcessID == pid:
        h = k32.OpenThread(0x004A, False, te.th32ThreadID)
        if h: threads.append(h)
    ok = k32.Thread32Next(w.HANDLE(snap), ctypes.byref(te))
def cpu(h):
    c, e, kt, ut = w.FILETIME(), w.FILETIME(), w.FILETIME(), w.FILETIME()
    k32.GetThreadTimes(w.HANDLE(h), ctypes.byref(c), ctypes.byref(e), ctypes.byref(kt), ctypes.byref(ut))
    return ((kt.dwHighDateTime << 32) | kt.dwLowDateTime) + ((ut.dwHighDateTime << 32) | ut.dwLowDateTime)
before = [cpu(h) for h in threads]; time.sleep(0.3)
thread = max(zip(threads, before), key=lambda p: cpu(p[0]) - p[1])[0]
ctx = CONTEXT(); stack = (ctypes.c_uint64 * 1024)()
for n in range(count):
    k32.SuspendThread(w.HANDLE(thread)); ctx.ContextFlags = 0x100003
    k32.GetThreadContext(w.HANDLE(thread), ctypes.byref(ctx)); got = ctypes.c_size_t()
    k32.ReadProcessMemory(w.HANDLE(process), ctypes.c_void_p(ctx.Rsp), stack, ctypes.sizeof(stack), ctypes.byref(got))
    k32.ResumeThread(w.HANDLE(thread))
    addrs = ([ctx.Rip] if base <= ctx.Rip < base + size else []) + [q for q in stack if base <= q < base + size]
    text = subprocess.run([symbolizer, '--obj=' + path, '--relative-address', '--functions=short', '--no-inlines', '--output-style=LLVM'],
                          input='\n'.join(hex(a - base) for a in addrs[:40]), capture_output=True, text=True).stdout
    names = [b.strip().splitlines()[0][:90] for b in text.split('\n\n') if b.strip()]
    out = []
    for name in names:
        if not out or out[-1] != name: out.append(name)
    print(f'--- sample {n}: rip in module: {base <= ctx.Rip < base + size}')
    for name in out[:22]: print('   ', name)
    time.sleep(gap)
