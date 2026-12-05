"""Mock-ups of a desktop shortcut button on a game's tab (GitHub issue 8), on tools\\mock_import_save.py's drawing.

    python -I tools\\mock_shortcut.py

A: the user's idea, the shortcut buttons stacked in a row of their own above the main row.
B: one ADD SHORTCUT button in place of ADD TO STEAM, whose panel asks where.
A mock-up only: nothing here is in the launcher."""
import importlib.util, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('m', os.path.join(HERE, 'mock_import_save.py'))
m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)


def row(buttons, y):
    h = '<div class="a" style="left:%spx;top:%spx;display:flex;gap:14px">' % (m.CX, y)
    for lab, kind in buttons:
        st = 'position:static;height:46px;line-height:46px;padding:0 30px;font-family:Medium;font-size:24px;letter-spacing:1px;'
        st += 'color:%s;box-shadow:inset 0 0 0 1px %s;' % (m.PAPER, m.PAPER if kind == 'new' else m.paper(.7))
        if kind == 'new': st += 'background:%s;' % m.paper(.08)
        h += '<div class="a" style="%s">%s</div>' % (st, lab)
    return h + '</div>'


def page(bottom, label, above=None, pop=None, note=''):
    m.NORMAL = bottom
    h = m.page(None, label)[:-6]
    if above: h += row(above, m.BY - 46 - 14)
    if note: h += m.text('Mono', note, m.CX, 471, 12, m.STEEL, 1.5)
    if pop: h += pop
    return h + '</div>'


def ask():
    """B's panel: where the shortcut goes."""
    pw, ph = 560, 212
    px, py = m.SX + (m.W - pw) // 2, m.SY + (m.H - ph) // 2 + 10
    h = m.box(m.SX, m.SY, m.W, m.H, 'rgba(7,8,10,.72)') + m.box(px, py, pw, ph, '#14161A') + m.box(px, py, pw, 1, m.PAPER) + m.box(px, py + 1, 6, ph - 1, m.ACC)
    h += m.text('Mono', 'SHORTCUT', px + 34, py + 26, 12, m.STEEL, 2) + m.text('Medium', 'START TIME CRISIS 3 FROM...', px + 34, py + 44, 30, m.PAPER, .5)
    h += m.text('Mono', 'A SHORTCUT STARTS THE GAME WITHOUT THIS WINDOW', px + 34, py + 92, 12, m.PAPER, 1.5)
    h += '<div class="a" style="left:%spx;top:%spx;display:flex;gap:14px">' % (px + 34, py + ph - 70)
    for lab in ('STEAM', 'DESKTOP', 'CANCEL'):
        h += '<div class="a" style="position:static;height:46px;line-height:46px;padding:0 30px;font-family:Medium;font-size:24px;letter-spacing:1px;color:%s;box-shadow:inset 0 0 0 1px %s">%s</div>' % (m.PAPER, m.paper(.7), lab)
    return h + '</div>'


PAGES = {
    'a_stacked': page([('PLAY', 'main'), ('OPEN FOLDER', ''), ('IMPORT SAVE', '')], 'A &middot; STACKED: A SHORTCUT ROW ABOVE',
                      above=[('ADD TO STEAM', ''), ('ADD TO DESKTOP', 'new')]),
    'a_done': page([('PLAY', 'main'), ('OPEN FOLDER', ''), ('IMPORT SAVE', '')], 'A &middot; AFTER THE CLICK',
                   above=[('ADD TO STEAM', ''), ('ADD TO DESKTOP', 'new')], note='TIME CRISIS 3 IS ON YOUR DESKTOP &middot; IT STARTS THE GAME WITHOUT THE LAUNCHER'),
    'b_one_button': page([('PLAY', 'main'), ('ADD SHORTCUT', 'new'), ('OPEN FOLDER', ''), ('IMPORT SAVE', '')], 'B &middot; ONE BUTTON'),
    'b_asks': page([('PLAY', 'main'), ('ADD SHORTCUT', 'new'), ('OPEN FOLDER', ''), ('IMPORT SAVE', '')], 'B &middot; IT ASKS WHERE', pop=ask()),
}


def main():
    out = os.path.join(HERE, '..', 'out', 'mock_shortcut'); os.makedirs(out, exist_ok=True); out = os.path.abspath(out)
    exe = next((p for p in (os.path.expandvars(r'%ProgramFiles%\Google\Chrome\Application\chrome.exe'),
                            os.path.expandvars(r'%ProgramFiles(x86)%\Microsoft\Edge\Application\msedge.exe')) if os.path.isfile(p)), None)
    if not exe: sys.exit('neither Chrome nor Edge was found')
    for name, text in PAGES.items():
        html = os.path.join(out, name + '.html'); png = os.path.join(out, name + '.png')
        with open(html, 'w', encoding='utf-8') as f: f.write(text)
        if os.path.exists(png): os.remove(png)
        subprocess.run([exe, '--headless', '--disable-gpu', '--hide-scrollbars', '--force-device-scale-factor=1.5', '--allow-file-access-from-files', '--virtual-time-budget=4000',
                        '--user-data-dir=' + os.path.join(out, 'browser-profile'), '--window-size=%d,%d' % (m.W, m.H), '--screenshot=' + png, 'file:///' + html.replace('\\', '/')],
                       capture_output=True, timeout=120)
        print(name, 'ok' if os.path.isfile(png) else 'NO PICTURE', png)


if __name__ == '__main__':
    main()
