# Reads a frame trace (TC3_VIF1_TRACE: one "vsync" line a frame, "chain" lines for the drawing work) and says what
# the late frames have in common: was the drawing work long, did the game thread have idle time, is a late frame
# followed by a short one (a late wake-up, not lost time).
# Usage: python -I tools\long_frames.py <trace.txt> [--over 17500]
import re
import sys

LINE = re.compile(r'submit (-?\d+) us gun \w+ vsync (\d+) us \(EE beside (\d+), wait (\d+)\) ipu (\d+) us idle (\d+) us cycles (\d+) spin (\d+) us')
CHAIN = re.compile(r'^chain (\d+) us (\d+) bytes')


def middle(values):
    values = sorted(values)
    return values[len(values) // 2] if values else 0


def main():
    path = sys.argv[1]
    over = int(sys.argv[sys.argv.index('--over') + 1]) if '--over' in sys.argv else 17500
    frames, chain = [], 0
    for line in open(path, errors='replace'):
        m = CHAIN.match(line)
        if m:
            chain = max(chain, int(m.group(1)))
            continue
        m = LINE.search(line)
        if m:
            submit, vsync, beside, wait, ipu, idle, cycles, spin = (int(x) for x in m.groups())
            frames.append(dict(vsync=vsync, submit=submit, beside=beside, wait=wait, ipu=ipu, idle=idle, cycles=cycles, chain=chain))
            chain = 0
    print('%d frames; over %.1f ms: %d; over 20 ms: %d' % (len(frames), over / 1000.0, sum(f['vsync'] > over for f in frames),
                                                         sum(f['vsync'] > 20000 for f in frames)))
    late = [i for i, f in enumerate(frames) if f['vsync'] > over]
    if not late:
        return
    normal = [f for f in frames if 16200 <= f['vsync'] <= 17100]

    def show(name, group):
        print('  %-22s %5d frames: frame %5.1f ms, drawing work %5.1f ms, game thread idle %5.1f ms, wait for drawing %4.1f ms, movie decode %4.1f ms'
              % (name, len(group), middle([f['vsync'] for f in group]) / 1000.0, middle([f['chain'] for f in group]) / 1000.0,
                 middle([f['idle'] for f in group]) / 1000.0, middle([f['wait'] for f in group]) / 1000.0, middle([f['ipu'] for f in group]) / 1000.0))
    show('normal (16.2-17.1 ms)', normal)
    show('late', [frames[i] for i in late])
    followed = sum(1 for i in late if i + 1 < len(frames) and frames[i + 1]['vsync'] < 16000)
    pair = sum(1 for i in late if i + 1 < len(frames) and 32500 <= frames[i]['vsync'] + frames[i + 1]['vsync'] <= 34200)
    print('  late frames followed by a short one (under 16.0 ms): %d of %d; late + next frame = two frames (32.5-34.2 ms): %d' % (followed, len(late), pair))
    no_idle = [frames[i] for i in late if frames[i]['idle'] < 300]
    long_draw = [frames[i] for i in late if frames[i]['chain'] > 15000]
    print('  late with under 0.3 ms idle on the game thread (it was busy): %d; late with drawing work over 15 ms: %d' % (len(no_idle), len(long_draw)))
    # where in the run
    step = max(len(frames) // 12, 1)
    print('  late frames by twelfth of the run: ' + ' '.join(str(sum(1 for i in late if k * step <= i < (k + 1) * step)) for k in range(12)))


main()
