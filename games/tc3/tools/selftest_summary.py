"""One line of figures per PresentMon recording of the display self-test (tools\\display_selftest.ps1).

    python -I tools/selftest_summary.py <skip seconds> <refresh Hz> <name>=<capture.csv> [<name>=<capture.csv> ...]

For each recording, after the first <skip seconds> (start-up and menus):
  pictures        presents counted
  held 2          share shown for exactly 60/refresh ... i.e. two refreshes at 120 Hz (the aim: 100%)
  held 1 / 3+     shown one refresh short / one or more too long
  never shown     replaced before they reached the screen
  to screen       ms from the present call to the screen: median, and the 95th percentile
  spread          how many different whole-refresh delays took over 2% of the pictures (1 = steady)
  GPU             the graphics card's busy time per frame, mean
  path            how Windows showed most of them (Independent Flip = straight to the display)
"""
import collections, csv, sys

skip = float(sys.argv[1]); hz = float(sys.argv[2])
refresh = 1000.0 / hz
want = max(1, round(hz / 60.0))  # refreshes a picture should stay up
def num(r, k):
    try: return float(r[k])
    except (ValueError, KeyError): return None
def secs(r):
    if 'TimeInDateTime' in r:
        h, m, s = r['TimeInDateTime'].split(' ')[1].split(':'); return int(h) * 3600 + int(m) * 60 + float(s)
    return (num(r, 'TimeInMs') or 0.0) / 1000.0
print('%-12s %8s %8s %7s %7s %7s  %-18s %6s %7s  %s' % ('run', 'pictures', 'held %d' % want, 'short', 'long', 'never', 'to screen ms', 'spread', 'GPU ms', 'path'))
for arg in sys.argv[3:]:
    name, path = arg.split('=', 1)
    try: rows = list(csv.DictReader(open(path, newline='')))
    except OSError: print('%-12s no recording' % name); continue
    if not rows: print('%-12s empty recording' % name); continue
    t0 = secs(rows[0]); rows = [r for r in rows if (secs(r) - t0) % 86400 >= skip]
    n = len(rows); held = collections.Counter(); until = []; gpu = []; modes = collections.Counter(); steps = collections.Counter()
    for r in rows:
        modes[r.get('PresentMode', '?')] += 1
        shown = num(r, 'MsBetweenDisplayChange')
        if shown is None or shown <= 0.0: held['never'] += 1; continue
        k = max(1, round(shown / refresh)); held['ok' if k == want else 'short' if k < want else 'long'] += 1
        u = num(r, 'MsUntilDisplayed')
        if u is not None: until.append(u); steps[round(u / refresh)] += 1
        g = num(r, 'MsGPUBusy')
        if g is not None: gpu.append(g)
    if not n: print('%-12s nothing after the first %.0f s' % (name, skip)); continue
    until.sort()
    med = until[len(until) // 2] if until else 0.0; p95 = until[len(until) * 95 // 100] if until else 0.0
    spread = sum(1 for c in steps.values() if c * 50 >= len(until)) if until else 0
    mode = modes.most_common(1)[0]
    print('%-12s %8d %7.1f%% %6.1f%% %6.1f%% %6.1f%%  %5.1f (95%%: %5.1f)   %4d %7.2f  %s (%d%%)' % (name, n, 100.0 * held['ok'] / n, 100.0 * held['short'] / n,
          100.0 * held['long'] / n, 100.0 * held['never'] / n, med, p95, spread, sum(gpu) / len(gpu) if gpu else 0.0, mode[0], 100 * mode[1] // n))
