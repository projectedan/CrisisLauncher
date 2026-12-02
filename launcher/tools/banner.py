"""Draws README banner mock-ups in the launcher's look (its fonts, colours and the icon's crosshair) as PNG files.

    python -I tools\\banner.py [--out out\\banner] [name ...]

Each design is a small HTML page drawn by Edge or Chrome without a window (--headless --screenshot, with a profile of
its own in the output folder), 1280 x 320 at twice the size. Design b is the one in use (the user's pick): copy
out\\banner\\banner_b.png to docs\\images\\banner.png.
The crosshair is the launcher's (src\\main.cpp `sight`): a ring of radius r, 0.20 r thick, two lines 0.15 r
thick turned 22 degrees, a red dot of 0.18 r, centred in the gap between the title's two words."""
import argparse, os, subprocess, sys

HERE = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
FONTS = 'file:///' + HERE.replace('\\', '/') + '/assets/fonts'
W, H = 1280, 320
GROUND, INK, PAPER, STEEL, DIM, RED = '#07080A', '#0D0E11', '#F0EDE4', '#7FA6B8', '#8A8F98', '#E6252A'
TC2, TC3, CZ = '#F2B705', '#1FC2C2', '#A9B4C2'

HEAD = """<!doctype html><meta charset="utf-8"><style>
@font-face { font-family: Light; src: url('%(f)s/BarlowCondensed/BarlowCondensed-Light.ttf'); }
@font-face { font-family: Medium; src: url('%(f)s/BarlowCondensed/BarlowCondensed-Medium.ttf'); }
@font-face { font-family: Mono; src: url('%(f)s/ShareTechMono/ShareTechMono-Regular.ttf'); }
html, body { margin: 0; background: %(ink)s; }
#b { position: relative; width: %(w)dpx; height: %(h)dpx; overflow: hidden; background: %(ink)s; }
.mono { font-family: Mono; font-size: 15px; letter-spacing: 2.4px; color: %(steel)s; position: absolute; white-space: nowrap; }
.title { font-family: Light; color: %(paper)s; position: absolute; white-space: nowrap; line-height: 1; letter-spacing: -0.006em; z-index: 2; }
.game { font-family: Medium; position: absolute; white-space: nowrap; color: %(paper)s; }
svg { position: absolute; left: 0; top: 0; z-index: 1; }
.bar { position: absolute; }
</style><div id="b">""" % dict(f=FONTS, ink=INK, w=W, h=H, steel=STEEL, paper=PAPER)

# places the crosshair in the gap between the title's two words once the fonts are in
SIGHT = """<svg id="s" width="%(w)d" height="%(h)d"></svg><script>
document.fonts.ready.then(() => {
  const g = document.getElementById('gap').getBoundingClientRect(), t = document.getElementById('t').getBoundingClientRect();
  const size = parseFloat(getComputedStyle(document.getElementById('t')).fontSize);
  const cx = g.left + g.width / 2, cy = t.top + size * %(drop)s, r = size * %(r)s, a = -22 * Math.PI / 180;
  const ux = Math.cos(a), uy = Math.sin(a), far = 3000, col = '%(ring)s', op = %(op)s;
  const reach = r * %(reach)s, east = %(east)s;
  const line = (x1, y1, x2, y2) => `<line x1="${x1}" y1="${y1}" x2="${x2}" y2="${y2}" stroke="${col}" stroke-opacity="${op}" stroke-width="${r * 0.15}"/>`;
  document.getElementById('s').innerHTML =
    line(cx - ux * reach, cy - uy * reach, cx + ux * (east ? far : reach), cy + uy * (east ? far : reach)) +
    line(cx + uy * reach, cy - ux * reach, cx - uy * reach, cy + ux * reach) +
    `<circle cx="${cx}" cy="${cy}" r="${r}" fill="none" stroke="${col}" stroke-opacity="${op}" stroke-width="${r * 0.2}"/>` +
    `<circle cx="${cx}" cy="${cy}" r="${r * 0.18}" fill="%(red)s"/>`;
});</script>"""


def sight(ring, op=0.47, r=0.455, drop=0.53, reach=3.75, east='true'):
    return SIGHT % dict(w=W, h=H, ring=ring, op=op, r=r, drop=drop, reach=reach, east=east, red=RED)


def title(x, y, size, centre=False):
    place = 'left:0; width:%dpx; text-align:center;' % W if centre else 'left:%dpx;' % x
    return '<div class="title" id="t" style="%s top:%dpx; font-size:%dpx">crisis<span id="gap"> </span>launcher</div>' % (place, y, size)


def games_row(y, x=None, size=26, gap=44, centre=False):
    items = ''.join('<span style="margin-right:%dpx"><span style="font-family:Mono; font-size:%dpx; color:%s; letter-spacing:1.5px; margin-right:12px">%s</span>%s</span>'
                    % (gap if n != '03' else 0, size * 0.52, c, n, name)
                    for n, name, c in (('01', 'TIME CRISIS II', TC2), ('02', 'TIME CRISIS 3', TC3), ('03', 'CRISIS ZONE', CZ)))
    place = 'left:0; width:%dpx; text-align:center;' % W if centre else 'left:%dpx;' % x
    return '<div class="game" style="%s top:%dpx; font-size:%dpx; letter-spacing:0.5px">%s</div>' % (place, y, size, items)


def design_a():
    """The launcher's header as it is: label, title with the crosshair, the accent bar, the three games beneath."""
    x = 72
    return (HEAD + '<div class="bar" style="left:0; top:0; width:14px; height:%dpx; background:%s"></div>' % (H, TC3)
            + '<div class="mono" style="left:%dpx; top:40px">LIGHTGUN COLLECTION &middot; PC PORTS</div>' % x
            + '<div class="mono" style="right:56px; top:40px">WINDOWS &middot; LINUX &middot; STEAMOS</div>'
            + title(x - 4, 66, 132) + sight(TC3)
            + '<div class="bar" style="left:%dpx; top:218px; width:260px; height:7px; background:%s"></div>' % (x, TC3)
            + '<div class="bar" style="left:%dpx; top:224px; width:%dpx; height:1px; background:%s; opacity:.35"></div>' % (x + 260, W - x - 260 - 56, PAPER)
            + games_row(252, x=x))


def design_b():
    """Centred, with a large crosshair behind the title and the games in a row under it."""
    return (HEAD + '<div class="mono" style="left:0; width:%dpx; text-align:center; top:36px">LIGHTGUN COLLECTION &middot; PC PORTS</div>' % W
            + title(0, 70, 150, centre=True) + sight(STEEL, op=0.5, r=0.5, reach=4.2)
            + '<div class="bar" style="left:%dpx; top:240px; width:300px; height:1px; background:%s; opacity:.35"></div>' % ((W - 300) // 2, PAPER)
            + games_row(258, centre=True))


def design_c():
    """Title left; the accent bar in the three games' colours; the games listed at the right as in the launcher's side list."""
    x = 72
    side = ''.join('<div class="game" style="left:930px; top:%dpx; font-size:30px; letter-spacing:.5px">'
                   '<span style="font-family:Mono; font-size:15px; color:%s; letter-spacing:1.5px; margin-right:16px">%s</span>%s</div>'
                   '<div class="bar" style="left:930px; top:%dpx; width:294px; height:1px; background:%s; opacity:.18"></div>'
                   % (64 + i * 70, c, n, name, 64 + i * 70 + 52, PAPER)
                   for i, (n, name, c) in enumerate((('01', 'TIME CRISIS II', TC2), ('02', 'TIME CRISIS 3', TC3), ('03', 'CRISIS ZONE', CZ))))
    bars = ''.join('<div class="bar" style="left:%dpx; top:232px; width:120px; height:7px; background:%s"></div>' % (x + i * 120, c)
                   for i, c in enumerate((TC2, TC3, CZ)))
    return (HEAD + '<div class="mono" style="left:%dpx; top:52px">LIGHTGUN COLLECTION &middot; PC PORTS</div>' % x
            + title(x - 4, 80, 132) + sight(STEEL, op=0.55) + bars
            + '<div class="bar" style="left:%dpx; top:238px; width:%dpx; height:1px; background:%s; opacity:.35"></div>' % (x + 360, 890 - x - 360, PAPER)
            + '<div class="bar" style="left:890px; top:40px; width:1px; height:240px; background:%s; opacity:.18"></div>' % PAPER
            + side)


def design_d():
    """Spare: only the title and the crosshair, large, the red dot the one colour."""
    return (HEAD + title(0, 76, 176, centre=True) + sight(PAPER, op=0.2, r=0.5, reach=6)
            + '<div class="mono" style="left:0; width:%dpx; text-align:center; top:268px; color:%s">TIME CRISIS II &middot; TIME CRISIS 3 &middot; CRISIS ZONE &middot; PC PORTS</div>' % (W, DIM))


DESIGNS = {'a': design_a, 'b': design_b, 'c': design_c, 'd': design_d}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', default=os.path.join(HERE, 'out', 'banner'))
    ap.add_argument('names', nargs='*')
    args = ap.parse_args()
    edge = next((p for p in (os.path.expandvars(r'%ProgramFiles(x86)%\Microsoft\Edge\Application\msedge.exe'),
                             os.path.expandvars(r'%ProgramFiles%\Microsoft\Edge\Application\msedge.exe'),
                             os.path.expandvars(r'%ProgramFiles%\Google\Chrome\Application\chrome.exe')) if os.path.isfile(p)), None)
    if not edge: sys.exit('neither Edge nor Chrome was found')
    os.makedirs(args.out, exist_ok=True)
    for name in args.names or sorted(DESIGNS):
        html = os.path.join(args.out, 'banner_%s.html' % name); png = os.path.join(args.out, 'banner_%s.png' % name)
        with open(html, 'w', encoding='utf-8') as f: f.write(DESIGNS[name]() + '</div>')
        if os.path.exists(png): os.remove(png)
        subprocess.run([edge, '--headless', '--disable-gpu', '--hide-scrollbars', '--force-device-scale-factor=2', '--allow-file-access-from-files',
                        '--virtual-time-budget=4000', '--user-data-dir=' + os.path.join(args.out, 'browser-profile'), '--window-size=%d,%d' % (W, H), '--screenshot=' + png, 'file:///' + html.replace('\\', '/')],
                       capture_output=True, timeout=120)
        print(name, 'ok' if os.path.isfile(png) else 'NO PICTURE', png)


if __name__ == '__main__':
    main()
