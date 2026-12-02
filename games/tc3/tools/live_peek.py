"""Read guest memory of the running game (ps2EntryRunner.exe), read-only: for a hang that must be looked at while it
lasts. Finds the 32 MB of guest RAM in the process by the game's own code at 0x100000 (compared with the ELF).
   python -I tools/live_peek.py <address>[:<words>] [more ...]        words are 32-bit, hex; default 1
   python -I tools/live_peek.py --watch <seconds> <address>[:<words>] ...   sample ten times a second, print changes
Addresses are guest addresses (hex). gp is 0x4420F0: a variable at -0x7484(gp) is 0x43AC6C."""
import ctypes, ctypes.wintypes as wt, struct, subprocess, sys, time
from pathlib import Path

k32 = ctypes.WinDLL('kernel32', use_last_error=True)
class MBI(ctypes.Structure):
    _fields_ = [('BaseAddress', ctypes.c_void_p), ('AllocationBase', ctypes.c_void_p), ('AllocationProtect', wt.DWORD),
                ('PartitionId', wt.WORD), ('RegionSize', ctypes.c_size_t), ('State', wt.DWORD), ('Protect', wt.DWORD), ('Type', wt.DWORD)]
k32.OpenProcess.restype = wt.HANDLE; k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.VirtualQueryEx.restype = ctypes.c_size_t; k32.VirtualQueryEx.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.POINTER(MBI), ctypes.c_size_t]
k32.ReadProcessMemory.restype = wt.BOOL
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]

def pid_of(name):
    out = subprocess.run(['tasklist', '/FI', f'IMAGENAME eq {name}', '/FO', 'CSV', '/NH'], capture_output=True, text=True).stdout
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) > 1 and parts[0].lower() == name.lower(): return int(parts[1])
    raise SystemExit(f'{name} is not running')

def read(handle, address, size):
    buffer = ctypes.create_string_buffer(size); got = ctypes.c_size_t(0)
    if not k32.ReadProcessMemory(handle, ctypes.c_void_p(address), buffer, size, ctypes.byref(got)) or got.value != size: return None
    return buffer.raw

def find_ram(handle):
    elf = (Path(__file__).resolve().parents[1] / 'build/elf/SLUS_206.45').read_bytes()
    ph = struct.unpack_from('<I', elf, 28)[0]; n = struct.unpack_from('<H', elf, 44)[0]
    segment = next(s for s in (struct.unpack_from('<8I', elf, ph + 32 * i) for i in range(n)) if s[0] == 1 and s[2] <= 0x100000 < s[2] + s[4])
    want = elf[segment[1] + 0x100000 - segment[2]:][:64]
    address, info = 0, MBI()
    while k32.VirtualQueryEx(handle, ctypes.c_void_p(address), ctypes.byref(info), ctypes.sizeof(info)):
        base, size = info.BaseAddress or 0, info.RegionSize
        if info.State == 0x1000 and size >= 0x1000000 and (info.Protect & 0xFF) in (0x04, 0x40):   # committed, read-write
            # the allocation may start a few bytes into the region (a heap block's header): look for the code
            head = read(handle, base, 0x100000 + 0x2000)
            at = head.find(want, 0x100000) if head else -1
            if at >= 0: return base + at - 0x100000
        address = base + size
        if address >= 0x7FFFFFFF0000: break
    raise SystemExit('guest RAM not found in the process')

args = sys.argv[1:]
watch = 0.0
if args and args[0] == '--watch': watch = float(args[1]); args = args[2:]
spans = [(int(a.split(':')[0], 16), int(a.split(':')[1], 0) if ':' in a else 1) for a in args]
handle = k32.OpenProcess(0x0410, False, pid_of('ps2EntryRunner.exe'))   # query information, read memory
if not handle: raise SystemExit('cannot open the process')
ram = find_ram(handle)
def sample():
    out = []
    for address, words in spans:
        raw = read(handle, ram + (address & 0x1FFFFFF), 4 * words)
        out.append((address, struct.unpack('<%dI' % words, raw) if raw else None))
    return out
def show(values):
    for address, words in values:
        print('%08x: %s' % (address, ' '.join('%08x' % w for w in words) if words else 'unreadable'))
if not watch:
    show(sample())
else:
    last, end = None, time.time() + watch
    while time.time() < end:
        now = sample()
        if now != last:
            print('t+%.1f' % (watch - (end - time.time()))); show(now); last = now
        time.sleep(0.1)
