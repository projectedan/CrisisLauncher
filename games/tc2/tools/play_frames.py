# The gameplay part of a frame trace (TC3_VIF1_TRACE; frames with real drawing work): how even the frames are, how
# long the drawing took, and the frames that stand out with what was going on in them.
# Usage: python -I tools\play_frames.py <trace.txt> [--worst 20]
import re
import sys

LINE = re.compile(r'submit (-?\d+) us gun (\w+) vsync (\d+) us \(EE beside (\d+), wait (\d+)\) ipu (\d+) us idle (\d+) us cycles (\d+) spin (\d+) us')
CHAIN = re.compile(r'^chain (\d+) us (\d+) bytes')


def at(values, share):
    values = sorted(values)
    return values[min(len(values) - 1, int(share * len(values)))] if values else 0


def main():
    path = sys.argv[1]
    worst = int(sys.argv[sys.argv.index('--worst') + 1]) if '--worst' in sys.argv else 20
    frames, chain, size = [], 0, 0
    for line in open(path, errors='replace'):
        m = CHAIN.match(line)
        if m:
            if int(m.group(1)) > chain:
                chain, size = int(m.group(1)), int(m.group(2))
            continue
        m = LINE.search(line)
        if m:
            submit, gun, vsync, beside, wait, ipu, idle, cycles, spin = m.groups()
            frames.append(dict(n=len(frames), vsync=int(vsync), submit=int(submit), gun=int(gun, 16), wait=int(wait), idle=int(idle),
                               chain=chain, size=size, cycles=int(cycles)))
            chain, size = 0, 0
    play = [f for f in frames if f['size'] > 1000000]   # frames whose drawing list is a 3D scene's
    print('%d frames in all, %d with a scene to draw (%.0f s of play)' % (len(frames), len(play), len(play) / 60.0))
    if not play:
        return
    chains = [f['chain'] for f in play]
    print('drawing work: half %.1f ms, 90%% %.1f, 99%% %.1f, worst %.1f; over 14 ms: %d, over 16 ms: %d' % (
        at(chains, 0.5) / 1000.0, at(chains, 0.9) / 1000.0, at(chains, 0.99) / 1000.0, max(chains) / 1000.0,
        sum(c > 14000 for c in chains), sum(c > 16000 for c in chains)))
    v = [f['vsync'] for f in play]
    print('frame times: within 0.3 ms of 16.7: %d; 17.0-17.5: %d; 17.5-20: %d; over 20: %d; under 16.3: %d' % (
        sum(16370 <= x <= 16970 for x in v), sum(17000 < x <= 17500 for x in v), sum(17500 < x <= 20000 for x in v),
        sum(x > 20000 for x in v), sum(x < 16300 for x in v)))
    # the game thread's own work in a frame = frame time less its idle time
    busy = [f['vsync'] - f['idle'] for f in play]
    print('game thread busy: half %.1f ms, 90%% %.1f, 99%% %.1f, worst %.1f' % (at(busy, 0.5) / 1000.0, at(busy, 0.9) / 1000.0, at(busy, 0.99) / 1000.0, max(busy) / 1000.0))
    index = {f['n']: f for f in frames}
    if '--spikes' in sys.argv:
        # every frame of play over 17.0 ms, by what held it up, and where in the session they sit
        def cause(f):
            busy = f['vsync'] - f['idle']
            nxt = index.get(f['n'] + 1)
            if f['wait'] > 500 or f['chain'] > 15500:
                return 'drawing'
            if busy > 12000:
                return 'game thread'
            if nxt and nxt['vsync'] < 16400:
                return 'late wake-up'
            return 'other'
        spikes = [f for f in play if f['vsync'] > 17000]
        counts = {}
        for f in spikes:
            counts[cause(f)] = counts.get(cause(f), 0) + 1
        print('frames of play over 17.0 ms: %d: %s' % (len(spikes), ', '.join('%s %d' % kv for kv in sorted(counts.items(), key=lambda kv: -kv[1]))))
        first = play[0]['n']
        for name in ('drawing', 'game thread', 'other'):
            rows = [f for f in spikes if cause(f) == name]
            if rows:
                print('  %s:' % name)
                for f in rows:
                    print('    %5.1f s into play (frame %d): %5.1f ms; drawing %5.1f ms (%.1f MB), game thread busy %5.1f ms, waited for drawing %4.1f ms%s' % (
                        (f['n'] - first) / 60.0, f['n'], f['vsync'] / 1000.0, f['chain'] / 1000.0, f['size'] / 1048576.0,
                        (f['vsync'] - f['idle']) / 1000.0, f['wait'] / 1000.0,
                        '  trigger' if any(index.get(f['n'] - k) and not (index[f['n'] - k]['gun'] & 0x2000) for k in range(4)) else ''))
        heavy = [f for f in play if f['chain'] > 14000]
        print('frames with drawing over 14 ms: %d; of them over 17.0 ms long: %d' % (len(heavy), sum(f['vsync'] > 17000 for f in heavy)))
        # in which ten-second stretches of play
        stretch = {}
        for f in heavy:
            stretch[(f['n'] - first) // 600] = stretch.get((f['n'] - first) // 600, 0) + 1
        print('  by ten seconds of play: ' + ', '.join('%d-%d s: %d' % (k * 10, k * 10 + 10, v) for k, v in sorted(stretch.items())))
        # the drawing work by ten seconds: where the heavy scenes are
        print('  drawing work by ten seconds of play (half / worst ms): ' + ' '.join(
            '%d:%.0f/%.0f' % (k * 10, at([f['chain'] for f in play if (f['n'] - first) // 600 == k], 0.5) / 1000.0,
                              max(f['chain'] for f in play if (f['n'] - first) // 600 == k) / 1000.0)
            for k in sorted({(f['n'] - first) // 600 for f in play})))
        return
    late = sorted((f for f in play if f['vsync'] > 17300), key=lambda f: -f['vsync'])
    print('the %d longest frames of play (n = frame number; trigger = a trigger pull within the 3 frames before):' % min(worst, len(late)))
    for f in late[:worst]:
        before = [index.get(f['n'] - k) for k in range(0, 4)]
        trigger = any(b and not (b['gun'] & 0x2000) for b in before)
        nxt = index.get(f['n'] + 1)
        print('  n %6d  frame %5.1f ms  drawing %5.1f ms (%.1f MB)  game thread busy %5.1f ms  waited for drawing %4.1f ms  next frame %5.1f ms%s' % (
            f['n'], f['vsync'] / 1000.0, f['chain'] / 1000.0, f['size'] / 1048576.0, (f['vsync'] - f['idle']) / 1000.0, f['wait'] / 1000.0,
            nxt['vsync'] / 1000.0 if nxt else 0.0, '  trigger' if trigger else ''))


main()
