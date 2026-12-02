"""Look at a recording of the game (camera or capture) for picture holds / jumps and audio drop-outs, and
compare the sound of two recordings of the same scene (real hardware against the port).
   python -I tools/clip_compare.py <clip> [<second clip>] [--start S] [--seconds N] [--ffmpeg <ffmpeg.exe>]
Picture: every frame is shrunk to 96x72 grey at 60 a second and compared with the one before. The timeline shows
one character per 60th: '.' no change, 'x' change, 'X' a change much larger than those around it (a jump).
A 30-picture-a-second movie reads x.x.x.x. ; a hold is three or more dots in a row.
Sound: loudness every 10 ms. With two clips, the second is slid against the first one second at a time; a
steady offset means the same sound, an offset that wanders or a low match means it skips."""
import os, subprocess, sys, statistics

args = sys.argv[1:]
def option(name, default=None):
    if name in args:
        i = args.index(name)
        value = args[i + 1]
        del args[i:i + 2]
        return value
    return default
FFMPEG = option('--ffmpeg', os.environ.get('TC3_FFMPEG', r'E:\Download\Porting\tools\downloads\ffmpeg\ffmpeg-9.0.2-essentials_build\bin\ffmpeg.exe'))
START = float(option('--start', '0'))
SECONDS = option('--seconds')
clips = args
if not clips:
    sys.exit(__doc__)
W, H, FPS, RATE, BIN = 96, 72, 60, 16000, 160   # BIN samples = 10 ms


def run(clip, extra):
    command = [FFMPEG, '-v', 'error', '-ss', str(START)] + (['-t', SECONDS] if SECONDS else []) + ['-i', clip] + extra + ['-']
    result = subprocess.run(command, capture_output=True)
    if result.returncode != 0 and not result.stdout:
        print('  ffmpeg:', result.stderr.decode(errors='replace').strip()[:300])
    return result.stdout


def percentile(values, p):
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, int(len(ordered) * p))] if ordered else 0.0


def picture(clip):
    raw = run(clip, ['-an', '-vf', f'fps={FPS},scale={W}:{H},format=gray', '-f', 'rawvideo'])
    size = W * H
    count = len(raw) // size
    if count < 3:
        print('  no picture read')
        return
    diffs = []
    previous = raw[:size]
    for i in range(1, count):
        frame = raw[i * size:(i + 1) * size]
        diffs.append(sum(abs(a - b) for a, b in zip(frame, previous)) / size)
        previous = frame
    floor, high = percentile(diffs, 0.10), percentile(diffs, 0.80)
    threshold = floor + 0.2 * (high - floor) + 0.02
    changed = [d >= threshold for d in diffs]
    changes = [d for d in diffs if d >= threshold]
    typical = statistics.median(changes) if changes else 0.0
    print(f'  {count} frames at {FPS}/s ({count / FPS:.1f} s); difference floor {floor:.2f}, typical change {typical:.2f}')
    big = []
    for i, d in enumerate(diffs):
        near = [x for x in diffs[max(0, i - 20):i + 21] if x >= threshold]
        local = statistics.median(near) if near else typical
        big.append(d >= threshold and local > 0 and d > 3.0 * local)
    print('  timeline (one row a second):')
    for second in range(0, len(diffs), FPS):
        row = ''.join('X' if big[i] else 'x' if changed[i] else '.' for i in range(second, min(second + FPS, len(diffs))))
        print(f'  {START + second / FPS:6.1f}  {row}')
    holds, run_start = [], None
    for i, c in enumerate(changed + [True]):
        if not c and run_start is None:
            run_start = i
        elif c and run_start is not None:
            if i - run_start >= 3:
                holds.append((run_start, i - run_start))
            run_start = None
    print(f'  holds of 3 or more 60ths: {len(holds)}')
    for start, length in holds[:40]:
        print(f'    at {START + start / FPS:6.2f} s for {length * 1000 / FPS:4.0f} ms')
    if len(holds) > 2:
        gaps = [(b[0] - a[0]) / FPS for a, b in zip(holds, holds[1:])]
        print(f'    seconds between holds: median {statistics.median(gaps):.2f}; all: ' + ' '.join(f'{g:.2f}' for g in gaps[:30]))
    jumps = [i for i, b in enumerate(big) if b]
    print(f'  jumps (a change over 3x those around it): {len(jumps)}' + (': at ' + ' '.join(f'{START + i / FPS:.2f}' for i in jumps[:30]) if jumps else ''))
    spacing = {}
    last = None
    for i, c in enumerate(changed):
        if c:
            if last is not None:
                spacing[i - last] = spacing.get(i - last, 0) + 1
            last = i
    print('  60ths between picture changes: ' + ', '.join(f'{k}: {v}' for k, v in sorted(spacing.items())[:10]))


def loudness(clip):
    raw = run(clip, ['-vn', '-ac', '1', '-ar', str(RATE), '-f', 's16le'])
    samples = memoryview(raw).cast('h') if len(raw) >= 2 else []
    envelope = []
    for i in range(0, len(samples) - BIN + 1, BIN):
        block = samples[i:i + BIN]
        envelope.append((sum(s * s for s in block) / BIN) ** 0.5)
    return envelope


def sound(clip):
    envelope = loudness(clip)
    if len(envelope) < 100:
        print('  no sound read')
        return envelope
    quiet = 0.1 * statistics.median(envelope)   # below this the passage is silent anyway
    drops, i = [], 0
    while i < len(envelope):
        window = envelope[max(0, i - 50):i + 51]
        local = statistics.median(window)
        if local > max(quiet, 30) and envelope[i] < 0.1 * local:
            j = i
            while j < len(envelope) and envelope[j] < 0.1 * local:
                j += 1
            if j - i >= 2:
                drops.append((i, j - i))
            i = j
        else:
            i += 1
    print(f'  sound: {len(envelope) / 100:.1f} s, median level {statistics.median(envelope):.0f}; drop-outs of 20 ms or more: {len(drops)}')
    for start, length in drops[:40]:
        print(f'    at {START + start / 100:6.2f} s for {length * 10} ms')
    if len(drops) > 2:
        gaps = [(b[0] - a[0]) / 100 for a, b in zip(drops, drops[1:])]
        print(f'    seconds between drop-outs: median {statistics.median(gaps):.2f}')
    return envelope


def match(a, b, lag):
    """normalised correlation of a against b shifted by lag (b[i + lag] ~ a[i])"""
    pairs = [(x, b[i + lag]) for i, x in enumerate(a) if 0 <= i + lag < len(b)]
    if len(pairs) < len(a) // 2:
        return -1.0
    ma, mb = sum(p[0] for p in pairs) / len(pairs), sum(p[1] for p in pairs) / len(pairs)
    num = sum((x - ma) * (y - mb) for x, y in pairs)
    den = (sum((x - ma) ** 2 for x, _ in pairs) * sum((y - mb) ** 2 for _, y in pairs)) ** 0.5
    return num / den if den > 0 else 0.0


def compare(a, b):
    import math
    la, lb = [math.log1p(x) for x in a], [math.log1p(x) for x in b]
    coarse_a, coarse_b = la[::5], lb[::5]          # 50 ms steps for the overall offset
    span = max(len(coarse_a), len(coarse_b))
    best = max(range(-span + 20, span - 20), key=lambda lag: match(coarse_a[:400], coarse_b, lag))
    offset = best * 5
    print(f'second clip against the first: overall offset {offset * 10} ms (found on the first 20 s)')
    print('   time s   offset ms   match')
    lags, poor = [], 0
    for start in range(0, len(la) - 100, 50):
        window = la[start:start + 100]
        if max(window) - min(window) < 0.3:
            continue   # near silence: nothing to line up
        def score_at(k, window=window, start=start):
            s = start + k
            return match(window, lb[s:s + 100], 0) if s >= 0 and s + 100 <= len(lb) else -1.0
        lag = max(range(offset - 80, offset + 81), key=score_at)   # within 0.8 s of the overall offset
        score = score_at(lag)
        if score < 0:
            continue
        lags.append(lag * 10)
        poor += score < 0.6
        print(f'  {START + start / 100:7.1f} {lag * 10:10d} {score:8.2f}')
    if lags:
        steps = [abs(y - x) for x, y in zip(lags, lags[1:])]
        print(f'offset range {min(lags)}..{max(lags)} ms, median step between windows {statistics.median(steps) if steps else 0} ms, '
              f'windows matching under 0.6: {poor} of {len(lags)}')


envelopes = []
for clip in clips[:2]:
    print(f'== {clip}')
    picture(clip)
    envelopes.append(sound(clip))
if len(envelopes) == 2 and all(len(e) >= 200 for e in envelopes):
    compare(envelopes[0], envelopes[1])
