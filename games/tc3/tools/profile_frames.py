"""What long frames spend their extra time on: logs/profile_frames.txt (TC3_PROFILE_FRAMES=1, see
src/game/tc3_profiler.cpp) holds game-thread samples filed under long (over 20 ms) and normal frames.
Prints, per function, milliseconds per long frame against milliseconds per normal frame, largest excess first.
   python -I tools/profile_frames.py [--top 25]"""
import bisect, collections, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import profile as tc3profile   # tools/profile.py: map loading and name simplifying

top = int(sys.argv[sys.argv.index('--top') + 1]) if '--top' in sys.argv else 25
preferred, syms = tc3profile.load_map()
addrs = [a for a, _ in syms]
ms = {'L': collections.Counter(), 'N': collections.Counter()}
with open(os.path.join(tc3profile.ROOT, 'logs', 'profile_frames.txt')) as f:
    head = f.readline().split()
    base, period, frames = int(head[1], 16), float(head[3]), {'L': int(head[5]), 'N': int(head[7])}

    def name_of(address):
        va = address - base + preferred
        i = bisect.bisect_right(addrs, va) - 1
        return tc3profile.simplify(syms[i][1]) if i >= 0 and va - addrs[i] < 0x100000 else None

    for line in f:
        kind, rip, caller, count, module = line.split()[:5]
        name = name_of(int(rip, 16))
        if name is None:
            via = name_of(int(caller, 16)) if int(caller, 16) else None
            name = '(%s, via %s)' % (module.split('+')[0], via or '?')
        ms[kind][name] += int(count) * period / 1000.0
print(f"{frames['L']} long frames, {frames['N']} normal frames, one sample every {period:.0f} us")
if not frames['L'] or not frames['N']:
    sys.exit('need both kinds of frame')
per = {k: {n: v / frames[k] for n, v in ms[k].items()} for k in ms}
print(f"sampled time per frame: long {sum(per['L'].values()):.1f} ms, normal {sum(per['N'].values()):.1f} ms")
names = sorted(set(per['L']) | set(per['N']), key=lambda n: -(per['L'].get(n, 0) - per['N'].get(n, 0)))
print('  long ms  normal ms   extra ms  function')
for n in names[:top]:
    a, b = per['L'].get(n, 0), per['N'].get(n, 0)
    print(f'{a:9.2f} {b:10.2f} {a - b:+10.2f}  {n}')
