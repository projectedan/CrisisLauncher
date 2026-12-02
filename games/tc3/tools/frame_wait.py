#!/usr/bin/env python3
"""Frame pacing and the game thread's waiting, from frame traces (TC3_VIF1_TRACE / play_current.bat frametrace).

    python -I tools/frame_wait.py logs/ft_a.txt [logs/ft_b.txt ...] [--min-chain-mb 1]

For the frames whose drawing list is at least --min-chain-mb (gameplay; the movie's lists are under 1 MB):
the time between the game's VSyncs (target 16,667 us), the game thread's spin before its frame deadline, its idle
time and its processor cycles a frame.
"""
import re
import statistics
import sys


def frames(path, min_bytes):
    last_bytes = 0
    out = []
    for line in open(path, encoding='utf-8', errors='replace'):
        m = re.match(r'chain (\d+) us (\d+) bytes', line)
        if m:
            last_bytes = int(m.group(2))
            continue
        m = re.search(r'vsync (\d+) us .* idle (\d+) us cycles (\d+) spin (\d+) us', line)
        if m and last_bytes >= min_bytes:
            out.append(tuple(int(m.group(k)) for k in range(1, 5)))
    return out


def main():
    args = sys.argv[1:]
    min_mb = float(args[args.index('--min-chain-mb') + 1]) if '--min-chain-mb' in args else 1.0
    paths = [a for a in args if not a.startswith('--') and not re.fullmatch(r'[\d.]+', a)]
    for path in paths:
        f = frames(path, int(min_mb * 1024 * 1024))
        if len(f) < 10:
            print('%s: only %d frames with lists of %.1f MB or more' % (path, len(f), min_mb))
            continue
        vs = sorted(x[0] for x in f)
        spin = [x[3] for x in f]
        cyc = [x[2] for x in f]
        idle = [x[1] for x in f]
        p = lambda q: vs[min(len(vs) - 1, int(q * len(vs)))]
        print('%s: %d frames' % (path, len(f)))
        print('  VSync to VSync: mean %.0f us, sd %.0f, 1%% %d, 99%% %d, worst %d; over 17,500 us: %d, under 15,800 us: %d' % (
            statistics.mean(vs), statistics.pstdev(vs), p(0.01), p(0.99), vs[-1],
            sum(1 for v in vs if v > 17500), sum(1 for v in vs if v < 15800)))
        print('  spin a frame: mean %.0f us; idle %.0f us; game thread cycles a frame %.2f M' % (
            statistics.mean(spin), statistics.mean(idle), statistics.mean(cyc) / 1e6))


if __name__ == '__main__':
    main()
