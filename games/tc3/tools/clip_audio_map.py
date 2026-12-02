"""Where does each moment of one recording's sound come from in another recording of the same scene?
For every half second of the second clip (the port), the 1.5 s of loudness around it is searched for in the whole
of the first clip (real hardware). Sound that plays straight through gives a steady "source - time" difference;
repeats, skips and out-of-order pieces show as that difference jumping about.
   python -I tools/clip_audio_map.py <reference clip> <port clip> [--ffmpeg <ffmpeg.exe>]"""
import math, os, subprocess, sys

args = sys.argv[1:]
FFMPEG = os.environ.get('TC3_FFMPEG', r'E:\Download\Porting\tools\downloads\ffmpeg\ffmpeg-9.0.2-essentials_build\bin\ffmpeg.exe')
if '--ffmpeg' in args:
    i = args.index('--ffmpeg'); FFMPEG = args[i + 1]; del args[i:i + 2]
RATE, BIN, WINDOW, STEP = 16000, 160, 150, 50   # 10 ms bins, 1.5 s windows, every 0.5 s


def envelope(clip):
    raw = subprocess.run([FFMPEG, '-v', 'error', '-i', clip, '-vn', '-ac', '1', '-ar', str(RATE), '-f', 's16le', '-'], capture_output=True).stdout
    samples = memoryview(raw).cast('h')
    return [math.log1p((sum(s * s for s in samples[i:i + BIN]) / BIN) ** 0.5) for i in range(0, len(samples) - BIN + 1, BIN)]


reference, port = envelope(args[0]), envelope(args[1])
print(f'reference {len(reference) / 100:.1f} s, port {len(port) / 100:.1f} s')
prefix, prefix2 = [0.0], [0.0]
for value in reference:
    prefix.append(prefix[-1] + value)
    prefix2.append(prefix2[-1] + value * value)
print(' port s   source s   source-port   match')
previous = None
rows = []
for start in range(0, len(port) - WINDOW, STEP):
    window = port[start:start + WINDOW]
    mean = sum(window) / WINDOW
    centred = [w - mean for w in window]
    norm = math.sqrt(sum(c * c for c in centred))
    if norm < 1.5:      # near-silent or flat: nothing to recognise
        rows.append((start, None, 0.0))
        continue
    best, best_score = 0, -2.0
    for lag in range(0, len(reference) - WINDOW):
        segment_sum = prefix[lag + WINDOW] - prefix[lag]
        variance = prefix2[lag + WINDOW] - prefix2[lag] - segment_sum * segment_sum / WINDOW
        if variance <= 1e-9:
            continue
        score = sum(c * r for c, r in zip(centred, reference[lag:lag + WINDOW])) / (norm * math.sqrt(variance))
        if score > best_score:
            best, best_score = lag, score
    rows.append((start, best, best_score))
for start, best, score in rows:
    if best is None:
        print(f'{start / 100:7.1f}        -            -        (quiet)')
        continue
    difference = (best - start) / 100
    mark = ''
    if previous is not None and abs(difference - previous) > 0.15:
        mark = f'   <- moved {difference - previous:+.2f} s'
    if score < 0.6:
        mark += '   (weak match)'
    else:
        previous = difference
    print(f'{start / 100:7.1f} {best / 100:10.1f} {difference:+12.2f} {score:8.2f}{mark}')
