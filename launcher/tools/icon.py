r"""The launcher's program icon: draws the designs (pure Python, no libraries) at any size.
   python -I icon.py sheet <out.rgb> <labels filter out>   a comparison sheet (raw RGB; prints its size), for ffmpeg
   python -I icon.py ico <design> <out.ico>                the icon file, sizes 256 to 16, each drawn at its own size
Designs are in the launcher's own colours: ink ground, paper lines, the three games' accents, the crosshair's red."""
import struct, sys, zlib

INK, PAPER, RED = (13, 14, 17), (240, 237, 228), (230, 37, 42)
YEL, TEAL, GREY = (242, 183, 5), (31, 194, 194), (169, 180, 194)
EDGE = (150, 152, 156)

def rounded(x, y, x0, y0, x1, y1, r):
    if not (x0 <= x <= x1 and y0 <= y <= y1): return False
    cx = min(max(x, x0 + r), x1 - r); cy = min(max(y, y0 + r), y1 - r)
    return (x - cx) ** 2 + (y - cy) ** 2 <= r * r
def rect(x, y, x0, y0, x1, y1): return x0 <= x <= x1 and y0 <= y <= y1
def ring(x, y, cx, cy, r, t): return abs(((x - cx) ** 2 + (y - cy) ** 2) ** 0.5 - r) <= t / 2
def disc(x, y, cx, cy, r): return (x - cx) ** 2 + (y - cy) ** 2 <= r * r

def sight(x, y):          # A: the games' crosshair beside a spine in the three games' colours
    c = None
    if rect(x, y, 0, 0, 0.17, 1): c = YEL if y < 1 / 3 else TEAL if y < 2 / 3 else GREY
    cx, cy = 0.585, 0.5
    if ring(x, y, cx, cy, 0.215, 0.055): c = PAPER
    for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
        ax, ay = cx + dx * 0.285, cy + dy * 0.285; bx, by = cx + dx * 0.365, cy + dy * 0.365
        if rect(x, y, min(ax, bx) - 0.0275, min(ay, by) - 0.0275, max(ax, bx) + 0.0275, max(ay, by) + 0.0275): c = PAPER
    if disc(x, y, cx, cy, 0.06): c = RED
    return c
def tabs(x, y):           # B: the launcher's own layout: the spine and the three games down the side
    c = None
    if rect(x, y, 0, 0, 0.17, 1): c = PAPER
    for i, col in enumerate((YEL, TEAL, GREY)):
        if rect(x, y, 0.27, 0.14 + i * 0.26, 0.88, 0.14 + i * 0.26 + 0.20): c = col
    return c
def brackets(x, y):       # C: the disc drop zone's corner brackets round the crosshair's dot
    c = None; a, b, t, n = 0.15, 0.85, 0.075, 0.25
    for (px, sx) in ((a, 1), (b, -1)):
        for (py, sy) in ((a, 1), (b, -1)):
            if rect(x, y, min(px, px + sx * n), min(py, py + sy * t), max(px, px + sx * n), max(py, py + sy * t)): c = PAPER
            if rect(x, y, min(px, px + sx * t), min(py, py + sy * n), max(px, px + sx * t), max(py, py + sy * n)): c = PAPER
    if disc(x, y, 0.5, 0.5, 0.12): c = RED
    return c
def sight_plain(x, y):    # D: the crosshair alone, with the title's accent rule under it
    c = None; cx, cy = 0.5, 0.44
    if ring(x, y, cx, cy, 0.22, 0.055): c = PAPER
    for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
        ax, ay = cx + dx * 0.29, cy + dy * 0.29; bx, by = cx + dx * 0.37, cy + dy * 0.37
        if rect(x, y, min(ax, bx) - 0.0275, min(ay, by) - 0.0275, max(ax, bx) + 0.0275, max(ay, by) + 0.0275): c = PAPER
    if disc(x, y, cx, cy, 0.06): c = RED
    if rect(x, y, 0.13, 0.875, 0.87, 0.945): c = YEL if x < 0.13 + 0.74 / 3 else TEAL if x < 0.13 + 0.74 * 2 / 3 else GREY
    return c
# The slanted sights (the user, 2026-11-30: the look of the arcade series' logo, whose crosshair is a thin tilted ring
# with long lines through it). Our own drawing in the launcher's colours, not a copy of that logo: a ring and two
# lines, turned `angle` degrees, optionally flattened into an ellipse as if seen from the side.
import math
def slanted(x, y, angle=-22.0, squash=1.0, reach=0.40, lines='through', colour=PAPER, rule=True, cy=0.44, r=0.20, t=0.045,
            cx=0.5, line_colour=None, line_t=None, rule_colour=None):
    c = None
    a = math.radians(angle); dx, dy = x - cx, y - cy
    u = dx * math.cos(a) + dy * math.sin(a); v = (-dx * math.sin(a) + dy * math.cos(a)) / squash
    lc = line_colour or colour; lt = line_t or t * 0.76
    if lines == 'through':                                   # two long lines right through the ring
        if (abs(v) <= lt / 2 and abs(u) <= reach) or (abs(u) <= lt / 2 and abs(v) <= reach): c = lc
    else:                                                    # four ticks outside the ring, as the games' crosshair
        for p, q in ((u, v), (v, u)):
            if abs(q) <= t * 0.6 and r + 0.07 <= abs(p) <= reach: c = colour
    if abs((u * u + v * v) ** 0.5 - r) <= t / 2: c = colour
    if u * u + v * v <= 0.055 ** 2: c = RED
    if rule:                                                 # the three games' colours, over the lines
        if y >= 0.855: c = INK
        if rect(x, y, 0.13, 0.875, 0.87, 0.945): c = rule_colour or (YEL if x < 0.13 + 0.74 / 3 else TEAL if x < 0.13 + 0.74 * 2 / 3 else GREY)
    return c
def long_lines(**k):
    base = dict(reach=0.9, rule=False, cy=0.5, r=0.24); base.update(k)
    return lambda x, y: slanted(x, y, **base)
# The launcher's icon (the user's pick, 2026-11-30) and each game's: the same drawing in that game's launcher colour.
def launcher_icon(**k):
    base = dict(rule=True, cy=0.43, r=0.22); base.update(k)
    return long_lines(**base)
GAMES = (('TC2', YEL), ('TC3', TEAL), ('CZ', GREY))
DESIGNS = [('LAUNCHER', launcher_icon())]
for name, col in GAMES:
    DESIGNS += [(name + '-1 RULE', launcher_icon(rule_colour=col)),                              # only the rule in the game's colour
                (name + '-2 SIGHT', launcher_icon(colour=col, rule_colour=col)),                 # the sight and the rule
                (name + '-3 LINES', launcher_icon(line_colour=col, rule_colour=col))]            # the lines and the rule; the ring stays paper

def render(design, size, ss=4):
    """RGBA rows: the design on a rounded ink square, the corners clear"""
    out = bytearray(size * size * 4); n = ss * ss
    for py in range(size):
        for px in range(size):
            r = g = b = a = 0
            for sy in range(ss):
                for sx in range(ss):
                    x = (px + (sx + 0.5) / ss) / size; y = (py + (sy + 0.5) / ss) / size
                    if not rounded(x, y, 0, 0, 1, 1, 0.16): continue
                    # the edge (the user, 2026-11-30: "a border to separate it from darkened task bars"): a light
                    # line just inside the outline, never thinner than one pixel
                    t = max(0.022, 1.0 / size)
                    c = EDGE if not rounded(x, y, t, t, 1 - t, 1 - t, 0.16 - t) else (design(x, y) or INK)
                    r += c[0]; g += c[1]; b += c[2]; a += 1
            o = (py * size + px) * 4
            if a: out[o] = r // a; out[o + 1] = g // a; out[o + 2] = b // a; out[o + 3] = 255 * a // n
    return out

def png(rgba, size):
    raw = b''.join(b'\x00' + bytes(rgba[y * size * 4:(y + 1) * size * 4]) for y in range(size))
    def chunk(kind, data): return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xFFFFFFFF)
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', size, size, 8, 6, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b'')

if sys.argv[1] == 'ico':
    design = dict([(name.split()[0], f) for name, f in DESIGNS] + [('G4', launcher_icon())])[sys.argv[2].upper()]
    sizes = [256, 64, 48, 32, 24, 16]
    images = [png(render(design, s, 6), s) for s in sizes]
    head = struct.pack('<HHH', 0, 1, len(sizes)); at = 6 + 16 * len(sizes); entries = b''
    for s, data in zip(sizes, images):
        entries += struct.pack('<BBBBHHII', s % 256, s % 256, 0, 0, 1, 32, len(data), at); at += len(data)
    open(sys.argv[3], 'wb').write(head + entries + b''.join(images))
    print('icon:', sys.argv[3], sizes)
else:
    COL, BIG, PAD, HEAD = 300, 256, 22, 44
    W, H = COL * len(DESIGNS), HEAD + BIG + PAD * 2 + 2 * 84
    img = bytearray(bytes((24, 26, 30)) * (W * H))
    def blit(rgba, size, x0, y0):
        for y in range(size):
            for x in range(size):
                o = (y * size + x) * 4; a = rgba[o + 3]
                if not a: continue
                d = ((y0 + y) * W + x0 + x) * 3
                for k in range(3): img[d + k] = (rgba[o + k] * a + img[d + k] * (255 - a)) // 255
    def fill(x0, y0, w, h, c):
        for y in range(y0, y0 + h): img[(y * W + x0) * 3:(y * W + x0 + w) * 3] = bytes(c) * w
    for i, (name, f) in enumerate(DESIGNS):
        x = i * COL + PAD
        blit(render(f, BIG), BIG, x, HEAD + PAD // 2)
        for row, ground in enumerate(((32, 32, 32), (243, 243, 243))):     # a dark and a light taskbar
            y = HEAD + BIG + PAD + row * 84
            fill(i * COL + 8, y, COL - 16, 72, ground)
            sx = x
            for s in (48, 32, 24, 16):
                blit(render(f, s, 6), s, sx, y + (72 - s) // 2); sx += s + 22
    open(sys.argv[2], 'wb').write(img)
    FONT = "fontfile='E\\:/Download/CrisisLauncher/assets/fonts/ShareTechMono/ShareTechMono-Regular.ttf'"
    f = ["[0:v]null"] + ["drawtext=expansion=none:%s:text='%s':x=%d:y=14:fontsize=18:fontcolor=0xf0ede4" % (FONT, n, i * COL + PAD) for i, (n, _) in enumerate(DESIGNS)]
    open(sys.argv[3], 'w').write(','.join(f))
    print(W, H)
