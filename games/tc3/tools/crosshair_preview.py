"""Draws candidate crosshairs as 64x64 RGBA PNG files (stdlib only), for a preview over game screenshots before one
is built into the port.   python -I tools/crosshair_preview.py <out folder>"""
import math, os, struct, sys, zlib

SIZE = 64; C = (SIZE - 1) / 2.0

def png(path, pixels):
    raw = b''.join(b'\0' + bytes(v for px in row for v in px) for row in pixels)
    def chunk(tag, data): return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', SIZE, SIZE, 8, 6, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))

def cover(d, half):            # coverage of a stroke of half-width `half` at distance d from its centre line
    return max(0.0, min(1.0, half + 0.5 - abs(d)))

def render(shape):             # shape(x, y) -> list of (coverage, (r, g, b)), later entries drawn on top
    rows = []
    for y in range(SIZE):
        row = []
        for x in range(SIZE):
            r = g = b = a = 0.0
            for cov, col in shape(x - C, y - C):
                if cov <= 0: continue
                r = r * (1 - cov) + col[0] * cov; g = g * (1 - cov) + col[1] * cov; b = b * (1 - cov) + col[2] * cov
                a = a + (1 - a) * cov
            row.append((int(r + 0.5), int(g + 0.5), int(b + 0.5), int(a * 255 + 0.5)))
        rows.append(row)
    return rows

BLACK, WHITE, RED, GREEN = (0, 0, 0), (255, 255, 255), (255, 40, 40), (60, 255, 90)

def ring(x, y, radius, half): return cover(math.hypot(x, y) - radius, half)
def dot(x, y, radius): return max(0.0, min(1.0, radius + 0.5 - math.hypot(x, y)))
def tick(x, y, inner, outer, half):   # four ticks along the axes between inner and outer
    best = 0.0
    for u, v in ((x, y), (y, x)):
        along = abs(u)
        if inner - 0.5 <= along <= outer + 0.5:
            best = max(best, cover(v, half) * max(0.0, min(1.0, along - inner + 0.5)) * max(0.0, min(1.0, outer - along + 0.5)))
    return best

def ring_dot(x, y):            # A: white ring, red centre dot, dark edges
    return [(ring(x, y, 17, 3.0) * 0.85, BLACK), (ring(x, y, 17, 1.5), WHITE), (dot(x, y, 3.5) * 0.85, BLACK), (dot(x, y, 2.0), RED)]
def ticks_dot(x, y):           # B: four ticks with a gap, centre dot
    return [(tick(x, y, 7, 22, 2.5) * 0.85, BLACK), (tick(x, y, 8, 21, 1.0), WHITE), (dot(x, y, 3.0) * 0.85, BLACK), (dot(x, y, 1.5), WHITE)]
def ring_ticks(x, y):          # C: green ring with four short ticks outside it, like the game's sniper scope
    return [(ring(x, y, 14, 2.8) * 0.85, BLACK), (tick(x, y, 17, 27, 2.5) * 0.85, BLACK), (ring(x, y, 14, 1.3), GREEN), (tick(x, y, 18, 26, 1.0), GREEN),
            (dot(x, y, 2.6) * 0.85, BLACK), (dot(x, y, 1.3), GREEN)]

out = sys.argv[1]; os.makedirs(out, exist_ok=True)
for name, shape in (('a_ring_dot', ring_dot), ('b_ticks_dot', ticks_dot), ('c_ring_ticks', ring_ticks)):
    png(os.path.join(out, name + '.png'), render(shape))
    print(name)
