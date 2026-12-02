"""Find stretches of a recording where the sound repeats itself at a fixed period: TC3's movie sound goes through
a looping 8192-frame SPU2 buffer (0.1707 s at 48 kHz), so when the game stops refilling it the console plays the
same 0.17 s over and over. Prints each stretch where one 0.17 s piece matches the next one closely.
   python -I tools/clip_audio_loops.py <clip> [period in seconds, default 0.170667]"""
import math, os, subprocess, sys

FFMPEG = os.environ.get('TC3_FFMPEG', r'E:\Download\Porting\tools\downloads\ffmpeg\ffmpeg-9.0.2-essentials_build\bin\ffmpeg.exe')
clip = sys.argv[1]
period = float(sys.argv[2]) if len(sys.argv) > 2 else 8192 / 48000
RATE = 12000
raw = subprocess.run([FFMPEG, '-v', 'error', '-i', clip, '-vn', '-ac', '1', '-ar', str(RATE), '-f', 's16le', '-'], capture_output=True).stdout
x = memoryview(raw).cast('h')
lag = round(period * RATE)
step = RATE // 20          # every 0.05 s
length = lag               # compare one whole period
rows = []
for start in range(0, len(x) - lag - length, step):
    a, b = x[start:start + length], x[start + lag:start + lag + length]
    saa = sum(v * v for v in a); sbb = sum(v * v for v in b)
    if saa < length * 400 or sbb < length * 400:     # too quiet to judge
        rows.append(0.0); continue
    rows.append(sum(p * q for p, q in zip(a, b)) / math.sqrt(saa * sbb))
print(f'{len(x) / RATE:.1f} s; period {period * 1000:.1f} ms')
run_start = None
found = 0
for i, score in enumerate(rows + [0.0]):
    if score > 0.8 and run_start is None:
        run_start = i
    elif score <= 0.8 and run_start is not None:
        duration = (i - run_start) * step / RATE + period
        if duration >= 0.4:
            found += 1
            print(f'  repeats from {run_start * step / RATE:6.2f} s for {duration:5.2f} s (best match {max(rows[run_start:i]):.2f})')
        run_start = None
print(f'{found} stretches of repeating sound')
