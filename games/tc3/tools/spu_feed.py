"""TC3's movie sound: what the game feeds into the SPU2 block buffer against real time.
Reads logs/spu_stream_refills.txt and logs/spu_stream.raw (TC3_DUMP_SPU_STREAM=1): every transfer into the 32 KB
looping buffer with its host time and VSync tick. The buffer is played at 48 kHz stereo (192,000 bytes a second),
so feeding more than that overwrites sound that has not been played yet, and feeding less replays old sound.
   python -I tools/spu_feed.py [--wav <out.wav>]   (the fed stream as a WAV, to compare with a recording)"""
import collections, os, struct, sys, wave

root = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
rows = []
for line in open(os.path.join(root, 'logs', 'spu_stream_refills.txt')):
    p = line.split()
    if len(p) >= 5:
        rows.append((int(p[0]), int(p[1], 16), int(p[2], 16), int(p[3], 16), int(p[4])))
if not rows:
    sys.exit('no refills logged')
t0, tick0 = rows[0][0], rows[0][4]
total = sum(r[3] for r in rows)
span = (rows[-1][0] - t0) / 1000
print(f'{len(rows)} transfers, {total} bytes = {total / 192000:.1f} s of sound, over {span:.1f} s of real time '
      f'and {rows[-1][4] - tick0} VSyncs ({(rows[-1][4] - tick0) / 60:.1f} s at 60)')
print('sizes:', ', '.join(f'0x{k:x}: {v}' for k, v in sorted(collections.Counter(r[3] for r in rows).items())))
print('destinations:', ', '.join(f'0x{k:06x}: {v}' for k, v in sorted(collections.Counter(r[2] for r in rows).items())[:8]))
gaps = [b[4] - a[4] for a, b in zip(rows, rows[1:])]
print('VSyncs between transfers:', ', '.join(f'{k}: {v}' for k, v in sorted(collections.Counter(gaps).items())[:16]))
print()
print(' real s   fed s   fed-real   fed this 2 s (s of sound)   transfers')
fed, window, count, edge = 0, 0, 0, 2000
for t, src, dest, size, tick in rows:
    while t - t0 >= edge:
        mark = '   <- more than was played' if window / 192000 > 2.3 else '   <- less than was played' if window / 192000 < 1.7 else ''
        print(f'{edge / 1000:7.0f} {fed / 192000:7.2f} {fed / 192000 - edge / 1000:+10.2f} {window / 192000:14.2f} {count:22d}{mark}')
        window, count, edge = 0, 0, edge + 2000
    fed += size; window += size; count += 1
print(f'{(rows[-1][0] - t0) / 1000:7.1f} {fed / 192000:7.2f} {fed / 192000 - (rows[-1][0] - t0) / 1000:+10.2f}')

if '--wav' in sys.argv:
    out = sys.argv[sys.argv.index('--wav') + 1]
    data = open(os.path.join(root, 'logs', 'spu_stream.raw'), 'rb').read()
    frames = bytearray()
    for block in range(0, len(data) - 1023, 1024):     # 512 bytes left, then 512 bytes right
        left, right = data[block:block + 512], data[block + 512:block + 1024]
        pair = bytearray(1024)
        pair[0::4], pair[1::4], pair[2::4], pair[3::4] = left[0::2], left[1::2], right[0::2], right[1::2]
        frames += pair
    with wave.open(out, 'wb') as w:
        w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000); w.writeframes(bytes(frames))
    print(f'wrote {out}: {len(frames) / 192000:.1f} s')
