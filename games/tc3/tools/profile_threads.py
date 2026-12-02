# Reads logs\profile.txt (TC3_PROFILE: every thread sampled) and lists the threads by how much of the time they
# were running code, with the modules they were in. A sample in ntdll / win32u / KERNELBASE counts as waiting
# (that is where a sleeping thread sits); anything else as running.
# Usage: python -I tools\profile_threads.py [file]
import collections
import os
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
WAITING = ('ntdll', 'win32u', 'kernelbase', 'kernel32')


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'logs', 'profile.txt')
    total = {}
    modules = collections.defaultdict(collections.Counter)
    for line in open(path):
        p = line.split()
        if not p or p[0] == 'base':
            continue
        if p[0] == 'thread':
            total[p[1]] = int(p[2])
            continue
        tid, count = p[0], int(p[2])
        module = p[4].lower() if len(p) > 4 else 'the game (exe)'
        modules[tid][module] += count
    rows = []
    for tid, n in total.items():
        waiting = sum(c for m, c in modules[tid].items() if any(m.startswith(w) for w in WAITING))
        running = sum(modules[tid].values()) - waiting
        where = ', '.join('%s %.0f%%' % (m, 100.0 * c / n) for m, c in modules[tid].most_common(4)
                          if not any(m.startswith(w) for w in WAITING) and c * 50 > n)
        rows.append((100.0 * running / max(n, 1), tid, where))
    rows.sort(reverse=True)
    print('%d threads; running code, as a share of the time sampled:' % len(rows))
    for share, tid, where in rows:
        if share >= 1.0:
            print('  thread %6s  %5.1f%%   %s' % (tid, share, where))
    print('all threads together: %.2f cores busy on average' % (sum(r[0] for r in rows) / 100.0))


main()
