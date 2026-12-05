"""Mock-ups of "Import save" on a game's tab, in the launcher's own layout (the numbers are src\\main.cpp draw()'s).

    python -I tools\\mock_import_save.py [--out out\\mock_import_save]

Draws four pictures with Chrome or Edge without a window: the tab with the button, a save for another game, a save
already there, and the import done. A mock-up only: nothing here is in the launcher."""
import argparse, os, subprocess, sys

HERE = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
FONTS = 'file:///' + HERE.replace('\\', '/') + '/assets/fonts'
W, H, SX, SY = 1184, 739, 48, 32
INK, PAPER, STEEL, DIM, RED = '#0D0E11', '#F0EDE4', '#7FA6B8', '#8A8F98', '#E6252A'
TC2, TC3, CZ = '#F2B705', '#1FC2C2', '#A9B4C2'
ACC = TC3
X0, X1, TOP, BOTTOM = 110, 1192, 192, 673
CX, CW, BY = 464, 728, 627


def paper(a): return 'rgba(240,237,228,%s)' % a
def box(x, y, w, h, c): return '<div class="a" style="left:%spx;top:%spx;width:%spx;height:%spx;background:%s"></div>' % (x, y, w, h, c)


def text(face, s, x, y, size, c, sp=0, align=0):
    place = 'left:%spx;' % x if align == 0 else 'right:%spx;' % (1280 - x) if align == 1 else 'left:%spx;transform:translateX(-50%%);' % x
    return '<div class="a" style="%stop:%spx;font-family:%s;font-size:%spx;letter-spacing:%spx;color:%s">%s</div>' % (place, y, face, size, sp, c, s)


def button(label, x, y, fill=None, ink=PAPER, edge=None, id_=''):
    style = 'left:%spx;top:%spx;height:46px;line-height:46px;padding:0 30px;box-sizing:border-box;font-family:Medium;font-size:24px;letter-spacing:1px;color:%s;' % (x, y, ink)
    if fill: style += 'background:%s;' % fill
    if edge: style += 'box-shadow:inset 0 0 0 1px %s;' % edge
    return '<div class="a btn" %s style="%s">%s</div>' % (id_, style, label)


def row(y, num, title, right, ink=PAPER, mark=1, right_col=STEEL):
    h = text('Mono', num, CX, y + 9, 15, ACC) + '<div class="a" style="left:%spx;top:%spx;font-family:Medium;font-size:26px;letter-spacing:.5px;color:%s">%s' % (CX + 31, y, ink, title)
    if mark: h += '<span style="display:inline-block;width:8px;height:8px;margin-left:14px;vertical-align:4px;%s"></span>' % ('background:' + ACC if mark == 1 else 'box-shadow:inset 0 0 0 1px ' + DIM)
    return h + '</div>' + text('Mono', right, X1, y + 12, 12, right_col, 1.5, 1)


def popup(title, lines, buttons, colour):
    """A small panel over the middle of the sheet, the rest dimmed: a heading, one or two lines, its own buttons."""
    pw, ph = 560, 212
    px, py = SX + (W - pw) // 2, SY + (H - ph) // 2 + 10
    h = box(SX, SY, W, H, 'rgba(7,8,10,.72)') + box(px, py, pw, ph, '#14161A') + box(px, py, pw, 1, PAPER) + box(px, py + 1, 6, ph - 1, colour)
    h += text('Mono', 'SAVE', px + 34, py + 26, 12, STEEL, 2) + text('Medium', title, px + 34, py + 44, 30, PAPER, .5)
    for i, s in enumerate(lines): h += text('Mono', s, px + 34, py + 92 + i * 19, 12, DIM if i else PAPER, 1.5)
    bx = '<div class="a" style="left:%spx;top:%spx;display:flex;gap:14px">' % (px + 34, py + ph - 46 - 24)
    for lab, kind in buttons:
        st = 'position:static;height:46px;line-height:46px;padding:0 30px;font-family:Medium;font-size:24px;letter-spacing:1px;'
        st += 'background:%s;color:%s;' % (ACC, INK) if kind == 'main' else 'color:%s;box-shadow:inset 0 0 0 1px %s;' % (PAPER, paper(.7))
        bx += '<div class="a" style="%s">%s</div>' % (st, lab)
    return h + bx + '</div>'


def page(pop, label):
    line, line_col, buttons = '', STEEL, NORMAL
    h = """<!doctype html><meta charset="utf-8"><style>
@font-face { font-family: Light; src: url('%(f)s/BarlowCondensed/BarlowCondensed-Light.ttf'); }
@font-face { font-family: Medium; src: url('%(f)s/BarlowCondensed/BarlowCondensed-Medium.ttf'); }
@font-face { font-family: Mono; src: url('%(f)s/ShareTechMono/ShareTechMono-Regular.ttf'); }
html, body { margin: 0; background: %(ink)s; overflow: hidden; }
#s { position: absolute; left: -%(sx)dpx; top: -%(sy)dpx; width: 1280px; height: 803px; }
.a { position: absolute; white-space: nowrap; line-height: 1.2; }
</style><div id="s">""" % dict(f=FONTS, ink=INK, sx=SX, sy=SY)
    h += box(SX, SY, W, 1, PAPER) + box(SX, SY + 1, 26, H - 1, ACC)
    h += ''.join(box(SX + 6, SY + H - 28 - i * 11, 14, 4, INK) for i in range(10))
    h += text('Mono', 'LIGHTGUN COLLECTION &middot; PC PORTS', X0, 52, 13, STEEL, 2) + text('Mono', 'SYS-00 / SELECT GAME', 1094, 52, 13, STEEL, 2, 1)
    # the crosshair (centre found by eye from the launcher: the gap between the title's words)
    h += '<svg class="a" style="left:0;top:33px" width="1300" height="133"><g transform="translate(0,-33)" stroke="%s" stroke-opacity=".47" fill="none">' % ACC
    gx, gy, r = 283, 113, 40
    import math
    a = math.radians(-22); ux, uy = math.cos(a), math.sin(a)
    h += '<line x1="%s" y1="%s" x2="%s" y2="%s" stroke-width="6"/>' % (gx - ux * 150, gy - uy * 150, gx + ux * 240, gy + uy * 240)
    h += '<line x1="%s" y1="%s" x2="%s" y2="%s" stroke-width="6"/>' % (gx + uy * 150, gy - ux * 150, gx - uy * 150, gy + ux * 150)
    h += '<circle cx="%s" cy="%s" r="%s" stroke-width="8"/><circle cx="%s" cy="%s" r="7.2" fill="%s" stroke="none"/></g></svg>' % (gx, gy, r, gx, gy, RED)
    h += '<div class="a" id="t" style="left:%spx;top:66px;font-family:Light;font-size:88px;letter-spacing:-.5px;color:%s">crisis launcher</div>' % (X0 - 3, PAPER)
    h += box(X0, 168, 200, 6, ACC) + box(X0 + 200, 173, X1 - X0 - 200, 1, paper(.35))
    for i, (name, c, on) in enumerate((('TIME CRISIS II', TC2, 0), ('TIME CRISIS 3', TC3, 1), ('CRISIS ZONE', CZ, 0))):
        y = TOP + i * 82
        if on: h += box(X0, y, 290, 76, c)
        h += box(X0, y + 76, 290, 1, paper(.14)) + text('Mono', '0%d' % (i + 1), X0 + 18, y + 24, 15, INK if on else c)
        h += text('Medium', name, X0 + 49, y + 11, 30, INK if on else PAPER, .5) + text('Mono', 'READY', X0 + 49, y + 50, 12, INK if on else DIM, 1.5)
    h += box(432, TOP, 1, BOTTOM - TOP, paper(.12)) + text('Medium', 'TIME CRISIS 3', CX, TOP - 2, 34, PAPER, .5)
    h += text('Mono', 'SLUS-20645 &middot; USA &middot; DVD &middot; ISO', X1, TOP + 16, 13, STEEL, 2, 1) + box(CX, TOP + 46, CW, 1, paper(.35))
    y = 255
    h += row(y, '01', 'YOUR DISC', 'VERIFIED'); y += 48; h += box(CX, y, CW, 1, paper(.14)); y += 17
    h += row(y, '02', 'BUILT FOR THIS PC', '6,528 FILES'); y += 48; h += box(CX, y, CW, 1, paper(.14)); y += 17
    h += row(y, '03', 'SHADERS READY', '', right_col=PAPER) + text('Mono', '2,114 / 2,114', X1, y + 11, 13, PAPER, 1.5, 1)
    each = (CW - 3 * 47) / 48
    h += ''.join(box(CX + i * (each + 3), y + 42, each, 16, ACC) for i in range(48))
    y += 74; h += box(CX, y, CW, 1, paper(.14))
    if line: h += text('Mono', line, CX, y + 12, 12, line_col, 1.5)
    bx = '<div class="a" style="left:%spx;top:%spx;display:flex;gap:14px">' % (CX, BY)
    for lab, kind in buttons:
        st = 'position:static;height:46px;line-height:46px;padding:0 30px;font-family:Medium;font-size:24px;letter-spacing:1px;'
        if kind == 'main': st += 'background:%s;color:%s;' % (ACC, INK)
        elif kind == 'new': st += 'color:%s;box-shadow:inset 0 0 0 1px %s;background:%s;' % (PAPER, PAPER, paper(.08))
        elif kind == 'off': st += 'color:%s;box-shadow:inset 0 0 0 1px %s;' % (DIM, paper(.25))
        else: st += 'color:%s;box-shadow:inset 0 0 0 1px %s;' % (PAPER, paper(.7))
        bx += '<div class="a" style="%s">%s</div>' % (st, lab)
    h += bx + '</div>'
    h += box(X0, SY + H - 86, X1 - X0, 1, paper(.14))
    hx = '<div class="a" style="left:%spx;top:%spx;font-family:Mono;font-size:13px;letter-spacing:1.5px">' % (X0, SY + H - 60)
    for k, wht in (('A', 'SELECT'), ('B', 'BACK'), ('LB / RB', 'GAME'), ('MOUSE', 'CLICK OR DROP A DISC OR A SAVE')):
        hx += '<span style="color:%s;margin-right:9px">%s</span><span style="color:%s;margin-right:22px">%s</span>' % (ACC, k, STEEL, wht)
    h += hx + '</div>'
    h += '<div class="a" style="right:%spx;top:%spx;display:flex;gap:14px;position:absolute">' % (1280 - X1, SY + H - 76)
    st = 'position:static;height:46px;line-height:46px;padding:0 30px;font-family:Medium;font-size:24px;letter-spacing:1px;color:%s;' % PAPER
    h += '<div class="a" style="%sbox-shadow:inset 0 0 0 1px %s">ADD LAUNCHER TO STEAM</div><div class="a" style="%sbackground:%s">QUIT</div></div>' % (st, paper(.7), st, RED)
    h += text('Mono', 'UNOFFICIAL PC PORTS. REQUIRES YOUR OWN DISCS. TIME CRISIS AND CRISIS ZONE ARE TRADEMARKS OF BANDAI NAMCO ENTERTAINMENT INC.', X0, SY + H - 15, 11, DIM, 1)
    h += '<div class="a" style="left:%spx;top:%spx;font-family:Mono;font-size:11px;letter-spacing:1px;color:%s;background:%s;padding:3px 8px">MOCK-UP %s</div>' % (X1 - 300, 132, INK, PAPER, label)
    if pop: h += popup(*pop)
    return h + '</div>'


NORMAL = [('PLAY', 'main'), ('ADD TO STEAM', ''), ('OPEN FOLDER', ''), ('IMPORT SAVE', 'new')]
PAGES = {
    '1_button': page(None, '1 OF 4 &middot; THE BUTTON'),
    '2_done': page(('SAVE IMPORTED', ['TIME CRISIS 3 LOADS IT THE NEXT TIME IT STARTS'], [('OK', 'main')], ACC), '2 OF 4 &middot; DONE'),
    '3_replace': page(('REPLACE YOUR SAVE?', ['YOU ALREADY HAVE A TIME CRISIS 3 SAVE', 'YOURS IS KEPT IN SAVES\\BACKUP 2026-12-03'],
                       [('REPLACE', 'main'), ('KEEP MINE', '')], ACC), '3 OF 4 &middot; A SAVE ALREADY THERE'),
    '4_wrong_game': page(('NOT A TIME CRISIS 3 SAVE', ['THAT SAVE IS FOR CRISIS ZONE (SLUS-20927)', 'IMPORT IT FROM THAT GAME AT THE LEFT'], [('OK', '')], RED), '4 OF 4 &middot; ANOTHER GAME\'S SAVE'),
}


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('--out', default=os.path.join(HERE, 'out', 'mock_import_save')); args = ap.parse_args()
    exe = next((p for p in (os.path.expandvars(r'%ProgramFiles%\Google\Chrome\Application\chrome.exe'),
                            os.path.expandvars(r'%ProgramFiles(x86)%\Microsoft\Edge\Application\msedge.exe')) if os.path.isfile(p)), None)
    if not exe: sys.exit('neither Chrome nor Edge was found')
    os.makedirs(args.out, exist_ok=True)
    for name, html_text in PAGES.items():
        html = os.path.join(args.out, name + '.html'); png = os.path.join(args.out, name + '.png')
        with open(html, 'w', encoding='utf-8') as f: f.write(html_text)
        if os.path.exists(png): os.remove(png)
        subprocess.run([exe, '--headless', '--disable-gpu', '--hide-scrollbars', '--force-device-scale-factor=1.5', '--allow-file-access-from-files', '--virtual-time-budget=4000',
                        '--user-data-dir=' + os.path.join(args.out, 'browser-profile'), '--window-size=%d,%d' % (W, H), '--screenshot=' + png, 'file:///' + html.replace('\\', '/')],
                       capture_output=True, timeout=120)
        print(name, 'ok' if os.path.isfile(png) else 'NO PICTURE', png)


if __name__ == '__main__':
    main()
