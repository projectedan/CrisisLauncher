"""Writes the ffmpeg filter graph for the late-90s arcade-console Quick Menu mock-up: flat mustard and charcoal,
thin condensed type, hairlines, numbered rows, segmented selectors, technical readouts, corner brackets and a red
sight on the row under the pointer. Input 0 is a 1458-wide capture of the game window.
   python -I tools/quick_menu_mockup_90s.py <filter file out>
   ffmpeg -i <capture.png> -/filter_complex <filter file> -frames:v 1 <out.png>"""
import sys
ROOT = "E\\:/Download/TimeCrisis3-Recomp/third_party/quickmenu_assets/fonts/"
LIGHT = "fontfile='%sBarlowCondensed/BarlowCondensed-Light.ttf'" % ROOT
MED = "fontfile='%sBarlowCondensed/BarlowCondensed-Medium.ttf'" % ROOT
ITAL = "fontfile='%sBarlowCondensed/BarlowCondensed-SemiBoldItalic.ttf'" % ROOT
MONO = "fontfile='%sShareTechMono/ShareTechMono-Regular.ttf'" % ROOT
YEL, INK, PAPER, RED, STEEL, DIM = '0xf2b705', '0x0d0e11', '0xf0ede4', '0xe6252a', '0x7fa6b8', '0x8a8f98'
f = []
def box(x, y, w, h, c, t='fill'): f.append("drawbox=x=%d:y=%d:w=%d:h=%d:color=%s:t=%s" % (x, y, w, h, c, t))
def text(t, x, y, size, color, font, anchor='l'):
    xs = {'l': '%d' % x, 'c': '%d-text_w/2' % x, 'r': '%d-text_w' % x}[anchor]
    f.append("drawtext=expansion=none:%s:text='%s':x=%s:y=%d:fontsize=%d:fontcolor=%s" % (font, t.replace(':', '\\:'), xs, y, size, color))
def bracket(x, y, w, h, c, n=22, t=4):       # four corner brackets
    for bx, by in ((x, y), (x + w - n, y), (x, y + h - t), (x + w - n, y + h - t)): box(bx, by, n, t, c)
    for bx, by in ((x, y), (x + w - t, y), (x, y + h - n), (x + w - t, y + h - n)): box(bx, by, t, n, c)
f.append("[0:v]crop=1440:1080:9:38,boxblur=18:2,eq=brightness=-0.34:saturation=0.35")
# faint survey grid
for gx in range(0, 1440, 90): box(gx, 0, 1, 1080, STEEL + '@0.10')
for gy in range(0, 1080, 90): box(0, gy, 1440, 1, STEEL + '@0.10')
# the sheet
X, Y, W, H = 170, 96, 1100, 880
box(X, Y, W, H, INK + '@0.90')
box(X, Y, 34, H, YEL)                         # mustard spine
for i in range(0, 12): box(X + 6, Y + 640 + i * 18, 22, 8, INK)   # ticks down the spine
box(X + 34, Y, W - 34, 3, PAPER + '@0.9')
# header
text('REAL TIME OPTION SELECT', X + 84, Y + 26, 22, STEEL, MONO)
text('SYS-01 / AIM', X + W - 40, Y + 26, 22, STEEL, MONO, 'r')
text('quick menu', X + 80, Y + 62, 126, PAPER, LIGHT)
box(X + 84, Y + 206, W - 124, 2, PAPER + '@0.55')
box(X + 84, Y + 206, 210, 8, YEL)
# pages
tabs = [('01', 'AIMING', True), ('02', 'DISPLAY', False), ('03', 'GRAPHICS', False), ('04', 'EFFECTS', False)]
tx = X + 84
for n, name, on in tabs:
    if on: box(tx, Y + 236, 232, 52, YEL)
    text(n, tx + 14, Y + 250, 24, INK if on else DIM, MONO)
    text(name, tx + 54, Y + 242, 38, INK if on else DIM, MED)
    tx += 250
# rows
rows = [('CROSSHAIR', ['ON', 'OFF'], 0), ('CROSSHAIR TRAIL', ['ON', 'OFF'], 0), ('CROSSHAIR GLOW', ['ON', 'OFF'], 1),
        ('CROSSHAIR SIZE', ['75', '100', '125', '150'], 1), ('TRAIL LENGTH', ['SHORT', 'MEDIUM', 'LONG'], 2)]
ry = Y + 330
for i, (name, values, sel) in enumerate(rows):
    box(X + 84, ry + 76, W - 124, 1, PAPER + '@0.30')
    text('%02d' % (i + 1), X + 90, ry + 24, 26, YEL, MONO)
    text(name, X + 150, ry + 12, 46, PAPER, MED)
    seg_w = 440 // len(values); sx = X + W - 40 - seg_w * len(values)
    for j, v in enumerate(values):
        if j == sel: box(sx, ry + 10, seg_w - 6, 54, YEL)
        else: box(sx, ry + 10, seg_w - 6, 54, PAPER + '@0.55', '2')
        text(v, sx + (seg_w - 6) // 2, ry + 18, 36, INK if j == sel else PAPER, MED, 'c')
        sx += seg_w
    if i == 1:
        bracket(X + 70, ry - 2, W - 96, 80, RED)
        text('TARGET', X + 70, ry - 26, 18, RED, MONO)
    ry += 88
# foot
box(X + 84, Y + H - 96, 250, 58, PAPER + '@0.8', '2'); text('CLOSE', X + 84 + 125, Y + H - 88, 38, PAPER, MED, 'c')
box(X + 350, Y + H - 96, 250, 58, RED); text('QUIT GAME', X + 350 + 125, Y + H - 88, 38, PAPER, MED, 'c')
text('SHOOT TO SELECT', X + W - 40, Y + H - 96, 22, STEEL, MONO, 'r')
text('60.00 HZ  LOCK  /  GUN 1P  /  F1', X + W - 40, Y + H - 66, 22, STEEL, MONO, 'r')
# the sight on the hovered row
cx, cy = X + W - 150, Y + 330 + 88 + 37
box(cx - 30, cy - 1, 22, 3, RED); box(cx + 9, cy - 1, 22, 3, RED); box(cx - 1, cy - 30, 3, 22, RED); box(cx - 1, cy + 9, 3, 22, RED)
box(cx - 12, cy - 12, 24, 24, RED, '3')
open(sys.argv[1], 'w', encoding='utf-8').write(','.join(f))
