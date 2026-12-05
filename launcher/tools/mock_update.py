"""Mock-ups of the version beside the title and a CHECK FOR UPDATES button, on tools\\mock_import_save.py's drawing.

    python -I tools\\mock_update.py

A: the version beside the title, a small CHECK FOR UPDATES box beside it in the banner.
B: the version beside the title, CHECK FOR UPDATES as a full button at the bottom, beside ADD LAUNCHER TO STEAM.
Then the pop-ups a check opens: a newer version found, and the download running.
A mock-up only: nothing here is in the launcher."""
import importlib.util, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('m', os.path.join(HERE, 'mock_import_save.py'))
m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
m.NORMAL = [('PLAY', 'main'), ('ADD TO STEAM', ''), ('OPEN FOLDER', ''), ('IMPORT SAVE', '')]

VERSION = '<span style="font-family:Mono;font-size:15px;letter-spacing:2px;color:%s;margin-left:16px;vertical-align:14px">V1.2.0</span>' % m.STEEL
SMALL = ('<span style="font-family:Mono;font-size:12px;letter-spacing:1.5px;color:%s;margin-left:16px;vertical-align:15px;'
         'padding:5px 10px;box-shadow:inset 0 0 0 1px %s">CHECK FOR UPDATES</span>') % (m.PAPER, m.paper(.7))


def title(h, extra):
    return h.replace('>crisis launcher</div>', '>crisis launcher' + extra + '</div>')


def footer_b(h):
    old = '<div class="a" style="%sbox-shadow:inset 0 0 0 1px %s">ADD LAUNCHER TO STEAM</div>' % (
        'position:static;height:46px;line-height:46px;padding:0 30px;font-family:Medium;font-size:24px;letter-spacing:1px;color:%s;' % m.PAPER, m.paper(.7))
    st = 'position:static;height:46px;line-height:46px;padding:0 30px;font-family:Medium;font-size:24px;letter-spacing:1px;color:%s;' % m.PAPER
    new = '<div class="a" style="%sbox-shadow:inset 0 0 0 1px %s;background:%s">CHECK FOR UPDATES</div>' % (st, m.PAPER, m.paper(.08)) + old
    if old not in h: sys.exit('footer not found')
    return h.replace(old, new)


def popup(kicker, heading, lines, buttons, bar=None):
    pw, ph = 560, 232
    px, py = m.SX + (m.W - pw) // 2, m.SY + (m.H - ph) // 2 + 10
    h = m.box(m.SX, m.SY, m.W, m.H, 'rgba(7,8,10,.72)') + m.box(px, py, pw, ph, '#14161A') + m.box(px, py, pw, 1, m.PAPER) + m.box(px, py + 1, 6, ph - 1, m.ACC)
    h += m.text('Mono', kicker, px + 34, py + 26, 12, m.STEEL, 2) + m.text('Medium', heading, px + 34, py + 44, 30, m.PAPER, .5)
    for i, s in enumerate(lines): h += m.text('Mono', s, px + 34, py + 92 + i * 19, 12, m.DIM if i else m.PAPER, 1.5)
    if bar is not None:
        h += m.box(px + 34, py + 140, pw - 68, 10, m.paper(.12)) + m.box(px + 34, py + 140, (pw - 68) * bar, 10, m.ACC)
    bx = '<div class="a" style="left:%spx;top:%spx;display:flex;gap:14px">' % (px + 34, py + ph - 46 - 24)
    for lab, kind in buttons:
        st = 'position:static;height:46px;line-height:46px;padding:0 30px;font-family:Medium;font-size:24px;letter-spacing:1px;'
        st += 'background:%s;color:%s;' % (m.ACC, m.INK) if kind == 'main' else 'color:%s;box-shadow:inset 0 0 0 1px %s;' % (m.PAPER, m.paper(.7))
        bx += '<div class="a" style="%s">%s</div>' % (st, lab)
    return h + bx + '</div>'


def page(label, small=False, bottom=False, pop=None):
    h = m.page(None, label)
    h = title(h, VERSION + (SMALL if small else ''))
    if bottom: h = footer_b(h)
    if pop: h = h[:-6] + pop + '</div>'
    return h


FOUND = popup('UPDATE', 'VERSION 1.3.0 IS OUT', ['YOU HAVE 1.2.0 &middot; 180 MB TO DOWNLOAD',
                                                  'GAMES AND SAVES STAY; EACH GAME INSTALLS AGAIN'],
              [('DOWNLOAD AND INSTALL', 'main'), ('LATER', '')])
RUNNING = popup('UPDATE', 'DOWNLOADING 1.3.0', ['112 OF 180 MB', 'THE LAUNCHER RESTARTS BY ITSELF WHEN IT IS DONE'], [('CANCEL', '')], bar=112 / 180)
CURRENT = popup('UPDATE', 'YOU HAVE THE LATEST', ['1.2.0 IS THE NEWEST VERSION'], [('OK', 'main')])

PAGES = {
    'a_banner': page('A &middot; BESIDE THE VERSION', small=True),
    'b_bottom': page('B &middot; A BUTTON AT THE BOTTOM', bottom=True),
    'c_found': page('THE CHECK FINDS 1.3.0', small=True, pop=FOUND),
    'd_downloading': page('DOWNLOADING', small=True, pop=RUNNING),
    'e_current': page('NOTHING NEWER', small=True, pop=CURRENT),
}


def main():
    out = os.path.abspath(os.path.join(HERE, '..', 'out', 'mock_update')); os.makedirs(out, exist_ok=True)
    exe = next((p for p in (os.path.expandvars(r'%ProgramFiles%\Google\Chrome\Application\chrome.exe'),
                            os.path.expandvars(r'%ProgramFiles(x86)%\Microsoft\Edge\Application\msedge.exe')) if os.path.isfile(p)), None)
    if not exe: sys.exit('neither Chrome nor Edge was found')
    for name, html_text in PAGES.items():
        html = os.path.join(out, name + '.html'); png = os.path.join(out, name + '.png')
        with open(html, 'w', encoding='utf-8') as f: f.write(html_text)
        if os.path.exists(png): os.remove(png)
        subprocess.run([exe, '--headless', '--disable-gpu', '--hide-scrollbars', '--force-device-scale-factor=1.5', '--allow-file-access-from-files', '--virtual-time-budget=4000',
                        '--user-data-dir=' + os.path.join(out, 'browser-profile'), '--window-size=%d,%d' % (m.W, m.H), '--screenshot=' + png, 'file:///' + html.replace('\\', '/')],
                       capture_output=True, timeout=120)
        print(name, 'ok' if os.path.isfile(png) else 'NO PICTURE', png)


if __name__ == '__main__':
    main()
