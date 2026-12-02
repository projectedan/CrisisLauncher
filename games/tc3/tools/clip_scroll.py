"""Frame-to-frame motion of a patch of a recording, to see whether a scroll moves every frame or in steps.
Reads grey frames from ffmpeg and finds, for each frame, the whole-pixel shift against the frame before that
matches best.   python -I tools/clip_scroll.py <ffmpeg.exe> <clip> <start s> <frames> <x> <y> <w> <h>"""
import subprocess, sys
ff, clip, start, count, x, y, w, h = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4]), *map(int, sys.argv[5:9])
raw = subprocess.run([ff, '-v', 'error', '-ss', start, '-i', clip, '-frames:v', str(count), '-vf',
                      f'crop={w}:{h}:{x}:{y},format=gray', '-f', 'rawvideo', '-'], capture_output=True).stdout
frames = [raw[i * w * h:(i + 1) * w * h] for i in range(len(raw) // (w * h))]
R = 7
def best(a, b):
    out = None
    for dy in range(-R, R + 1):
        for dx in range(-R, R + 1):
            s = 0
            for yy in range(R, h - R, 3):
                ra = yy * w; rb = (yy + dy) * w + dx
                for xx in range(R, w - R, 3):
                    d = a[ra + xx] - b[rb + xx]
                    s += d if d >= 0 else -d
            if out is None or s < out[0]: out = (s, dx, dy)
    return out[1], out[2]
moves = [best(frames[i - 1], frames[i]) for i in range(1, len(frames))]
print('dx per frame:', ' '.join(str(m[0]) for m in moves))
print('dy per frame:', ' '.join(str(m[1]) for m in moves))
print('frames', len(moves), 'total dx', sum(m[0] for m in moves), 'total dy', sum(m[1] for m in moves),
      '| frames with dx != 0:', sum(1 for m in moves if m[0]), ' with dy != 0:', sum(1 for m in moves if m[1]))
