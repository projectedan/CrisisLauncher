#!/usr/bin/env python3
"""Two outputs of tools/profile.py (busiest thread's list) compared, each scaled by one function's samples (by default
tc2Vif1Bench, the bench's own work, run once a chain either way), so the columns are samples per the same work.

    python -I tools/profile_diff.py logs/prof_a.txt logs/prof_b.txt [--by tc2Vif1Bench] [--top 30]
"""
import re
import sys


def read(path):
    rows, started = {}, False
    with open(path, encoding='utf-8-sig') as f:
        for line in f:
            if line.startswith('thread '):
                if started:
                    break
                started = True
                continue
            m = re.match(r'\s+[\d.]+%\s+(\d+)\s+(.*)$', line.rstrip('\n'))
            if started and m:
                rows[m.group(2).strip()] = int(m.group(1))
    return rows


def main():
    args = sys.argv[1:]
    by = args[args.index('--by') + 1] if '--by' in args else 'tc2Vif1Bench'
    top = int(args[args.index('--top') + 1]) if '--top' in args else 30
    a, b = read(args[0]), read(args[1])
    sa, sb = a.get(by), b.get(by)
    if not sa or not sb:
        sys.exit('%s missing from one of the two' % by)
    total_a = sum(v for k, v in a.items() if not k.startswith('(outside')) / sa
    total_b = sum(v for k, v in b.items() if not k.startswith('(outside')) / sb
    print('per %s sample: inside the exe %.2f -> %.2f (%+.0f%%)' % (by, total_a, total_b, 100.0 * (total_b / total_a - 1.0)))
    names = set(a) | set(b)
    rows = sorted(((b.get(n, 0) / sb - a.get(n, 0) / sa, n) for n in names), reverse=True)
    print('%8s %8s %8s  %s' % ('first', 'second', 'change', 'function (samples per one of ' + by + ')'))
    for d, n in rows[:top]:
        print('%8.3f %8.3f %+8.3f  %s' % (a.get(n, 0) / sa, b.get(n, 0) / sb, d, n))
    print('...')
    for d, n in rows[-8:]:
        print('%8.3f %8.3f %+8.3f  %s' % (a.get(n, 0) / sa, b.get(n, 0) / sb, d, n))


if __name__ == '__main__':
    main()
