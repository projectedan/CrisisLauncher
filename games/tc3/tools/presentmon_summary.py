"""Summarise a PresentMon CSV of the game: how long each picture stayed on the screen.

    python -I tools/presentmon_summary.py <capture.csv> [refresh Hz, default 120]

Per 10 seconds: pictures presented, how many were never shown, and how many stayed up for 1, 2, 3, 4+ refreshes.
At 60 pictures a second on a 120 Hz display every picture should stay for 2. A mix of 1 and 3 is the uneven
motion that looks like half the frame rate while frame times are steady.
"""
import collections, csv, sys

path = sys.argv[1]
hz = float(sys.argv[2]) if len(sys.argv) > 2 else 120.0
refresh = 1000.0 / hz
rows = list(csv.DictReader(open(path, newline='')))
if not rows:
    sys.exit('no rows')
modes = collections.Counter(r['PresentMode'] for r in rows)
print('%d presents; present modes: %s' % (len(rows), ', '.join('%s x%d' % kv for kv in modes.most_common())))
def number(r, name):
    try: return float(r[name])
    except (ValueError, KeyError): return None
def when(r):  # ms; with --date_time the column holds a clock time (the launcher records that way)
    if 'TimeInDateTime' in r:
        h, m, s = r['TimeInDateTime'].split(' ')[1].split(':')
        return (int(h) * 3600 + int(m) * 60 + float(s)) * 1000.0
    return number(r, 'TimeInMs')
clock = 'TimeInDateTime' in rows[0]
t0 = when(rows[0]) or 0.0
if clock: t0 -= t0 % 10000  # buckets on whole 10 s of the clock, to match the incident files' times
buckets, labels = collections.OrderedDict(), {}
for r in rows:
    t = when(r)
    if t is None: continue
    if t < t0: t += 86400000.0  # past midnight
    k = int((t - t0) // 10000)
    b = buckets.setdefault(k, collections.Counter())
    if clock: labels.setdefault(k, r['TimeInDateTime'].split(' ')[1][:8])
    b['presents'] += 1
    shown = number(r, 'MsBetweenDisplayChange')
    if shown is None or shown <= 0.0:
        b['never shown'] += 1
        continue
    n = max(1, int(round(shown / refresh)))
    b[min(n, 4)] += 1
    until = number(r, 'MsUntilDisplayed')
    if until is not None: b['until'] += until; b['untilN'] += 1
    gpu = number(r, 'MsGPUBusy')
    if gpu is not None: b['gpu'] += gpu; b['gpuN'] += 1
print('time s  presents  never shown   1 refresh  2 refreshes  3 refreshes  4+   present to screen ms   GPU busy ms')
for k, b in buckets.items():
    print('%8s  %5d   %9d   %9d  %10d  %10d  %4d   %12.1f   %15.2f' % (labels.get(k, str(k * 10)), b['presents'], b['never shown'], b[1], b[2], b[3], b[4],
          b['until'] / b['untilN'] if b['untilN'] else 0.0, b['gpu'] / b['gpuN'] if b['gpuN'] else 0.0))
