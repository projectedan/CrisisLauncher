#!/usr/bin/env python3
"""Report on a profiling session (play_current.bat ... profile -> logs\\sessions\\<date_time>\\), for either game.

    python -I tools\\session_report.py [session folder]     (default: the newest under logs\\sessions)

Reads session.txt, frames.txt (every game frame: TC3_VIF1_TRACE), fields.txt (every field the renderer finished:
TC3_GS_FIELD_TRACE), incidents\\ (the flight recorder: frame records, a profile of all threads, drawing data),
game.err.log (slow paths: VU0 programs still interpreted, VU1 code the interpreter runs) and shots\\ (a picture of
the game every 10 s), and writes report.txt into the session folder (also printed).

Times are seconds from the first game frame; each line that points at a moment names the nearest picture
(shots\\<seconds since launch>.jpg). "Work" is the game thread's processor time in a frame without its spin before the
deadline; "drawing" is the VIF1 worker's time for that frame's drawing list. A frame is late over 18.5 ms.
"""
import bisect
import collections
import os
import re
import statistics
import sys
from pathlib import Path

LATE_MS, BUDGET_MS = 18.5, 1000.0 / 60.0


def newest_session(root):
    sessions = sorted((root / 'logs' / 'sessions').glob('*/'))
    if not sessions:
        sys.exit('no sessions under logs\\sessions')
    return sessions[-1]


def read_session_info(folder):
    info, start_ms = [], None
    path = folder / 'session.txt'
    if path.exists():
        info = path.read_text(encoding='utf-8', errors='replace').splitlines()
        for line in info:
            m = re.search(r'unix ms (\d+)', line)
            if m:
                start_ms = int(m.group(1))
    return info, start_ms


def read_frames(path):
    """Frames from a frame trace: per VSync line, with the chain lines since the previous one."""
    frames, clocks = [], []
    t, n = 0.0, 0
    chain_us = chain_cycles = chain_bytes = 0
    cycles_per_us = None
    for line in open(path, encoding='utf-8', errors='replace'):
        if line.startswith('clock '):
            m = re.match(r'clock (\d+) vsync (\d+)', line)
            if m:
                clocks.append((int(m.group(2)), int(m.group(1))))
            continue
        m = re.match(r'chain (\d+) us (\d+) bytes(?: cycles (\d+))?', line)
        if m:
            chain_us += int(m.group(1)); chain_bytes += int(m.group(2)); chain_cycles += int(m.group(3) or 0)
            continue
        m = re.search(r'vsync (\d+) us \(EE beside (\d+), wait (\d+)\) ipu (\d+) us idle (\d+) us cycles (\d+)(?: spin (\d+) us)?(?: gun ([0-9a-f]+))?', line)
        if not m:
            continue
        iv, beside, wait, ipu, idle, cycles, spin = (int(g or 0) for g in m.groups()[:7])
        gun = int(m.group(8), 16) if m.group(8) else None   # gun buttons pressed in the frame (0x2000 = trigger); None: an older trace
        t += iv / 1e6
        n += 1
        frames.append(dict(n=n, t=t, ms=iv / 1000, wait=wait / 1000, beside=beside / 1000, idle=idle / 1000,
                           cycles=cycles, spin=spin / 1000, chain_ms=chain_us / 1000, chain_cycles=chain_cycles,
                           chain_bytes=chain_bytes, gun=gun))
        chain_us = chain_cycles = chain_bytes = 0
    # The processor's cycle rate from the frames themselves: in a frame with no waiting at all the game thread ran
    # the whole time (cycles = rate * time). Fall back to 3.5 GHz.
    busy = [f['cycles'] / ((f['ms'] - f['idle']) * 1000) for f in frames if f['ms'] - f['idle'] > 4 and f['wait'] == 0]
    cycles_per_us = statistics.median(busy) if len(busy) > 50 else 3500.0
    cycles_per_us = min(max(cycles_per_us, 1500.0), 6000.0)
    for f in frames:
        f['work'] = max(0.0, f['cycles'] / cycles_per_us / 1000 - f['spin'])
    return frames, clocks, cycles_per_us


def read_fields(path):
    fields, first_ms = [], None
    if not path.exists():
        return fields, first_ms
    for line in open(path, encoding='utf-8', errors='replace'):
        m = re.match(r'clock (\d+) first field', line)
        if m:
            first_ms = int(m.group(1)); continue
        # pipes: GPU pipelines the renderer built for the first time in that field (2026-11-26; the pipeline list)
        m = re.match(r'([\d.]+) gap (\d+) game (\d+) lag (\d+) call (\d+)(?: pipes (\d+))?', line)
        if m:
            fields.append(dict(t=float(m.group(1)), gap=int(m.group(2)) / 1000, lag=int(m.group(4)) / 1000, call=int(m.group(5)) / 1000,
                               pipes=int(m.group(6) or 0)))
    return fields, first_ms


class Clock:
    """Run time (s from the first frame) <-> wall clock (unix ms), and the picture nearest a moment."""
    def __init__(self, frames, clocks, start_ms, shots):
        self.points = []
        by_n = {f['n']: f['t'] for f in frames}
        for n, ms in clocks:
            if n in by_n:
                self.points.append((by_n[n], ms))
            elif n == 0:
                self.points.append((0.0, ms))
        self.start_ms = start_ms
        self.shots = sorted(int(p.stem) for p in shots) if shots else []

    def unix_ms(self, t):
        if not self.points:
            return None
        i = max(0, bisect.bisect_right([p[0] for p in self.points], t) - 1)
        t0, ms0 = self.points[i]
        return ms0 + (t - t0) * 1000

    def during_picture(self, t):
        """True if a session picture was being taken at run time t (from 0.2 s before its second to 0.8 s after)."""
        ms = self.unix_ms(t)
        if ms is None or self.start_ms is None or not self.shots:
            return False
        s = (ms - self.start_ms) / 1000
        i = bisect.bisect_right(self.shots, s + 0.2) - 1
        return i >= 0 and -0.2 <= s - self.shots[i] <= 0.8

    def shot(self, t):
        ms = self.unix_ms(t)
        if ms is None or self.start_ms is None or not self.shots:
            return ''
        s = (ms - self.start_ms) / 1000
        i = bisect.bisect_left(self.shots, s)
        best = min((c for c in self.shots[max(0, i - 1):i + 1]), key=lambda c: abs(c - s), default=None)
        return f'shots\\{best:05d}.jpg' if best is not None and abs(best - s) <= 11 else ''


def pct(values, p):
    v = sorted(values)
    return v[min(len(v) - 1, int(len(v) * p))] if v else 0.0


def classify(f, clock=None):
    if clock is not None and clock.during_picture(f['t']):
        return 'during a session picture'   # the session's own: PrintWindow made Windows draw the window again
    if f['wait'] > 0:
        return 'waited for drawing'
    if f['n'] % 120 == 119 and f['work'] < 8:
        return 'last of a 120-frame block'
    if f['work'] > 12:
        return 'heavy game work'
    if f['idle'] > BUDGET_MS - f['work'] + 1.0 or (f['spin'] == 0 and f['idle'] > BUDGET_MS - f['work'] - 0.2):
        return 'wait woke late (Windows)'
    return 'other'


def load_map(path):
    preferred, syms = 0x140000000, []
    with open(path, encoding='latin-1') as f:
        for line in f:
            if 'Preferred load address' in line:
                preferred = int(line.split()[-1], 16)
            parts = line.split()
            if len(parts) >= 4 and parts[0].startswith('0001:') and re.fullmatch(r'[0-9a-fA-F]{16}', parts[2]):
                syms.append((int(parts[2], 16), parts[1]))
    syms.sort()
    return preferred, syms


def simplify(name):
    if name.startswith('?'):
        m = re.match(r'\?+([^@]+)@([^@]*)@', name)
        if m:
            inner, outer = m.group(1), m.group(2)
            return '%s::%s' % (outer, inner) if outer and not outer.startswith('?') else inner
    return name


def profile_top(path, symbols, count=6):
    """The two busiest threads (samples inside the exe) of an incident's profile, with their top functions."""
    if symbols is None:
        return []
    preferred, syms = symbols
    addrs = [a for a, _ in syms]
    base, samples = None, collections.defaultdict(collections.Counter)
    for line in open(path, errors='replace'):
        p = line.split()
        if not p:
            continue
        if p[0] == 'base':
            base = int(p[1], 16); continue
        if p[0] == 'thread' or base is None or len(p) < 3:
            continue
        rip, n = int(p[1], 16), int(p[2])
        va = rip - base + preferred
        i = bisect.bisect_right(addrs, va) - 1
        name = simplify(syms[i][1]) if i >= 0 and va - addrs[i] < 0x100000 else None
        samples[p[0]][name or '(outside the exe: waits, drivers)'] += n
    inside = lambda tid: sum(n for k, n in samples[tid].items() if not k.startswith('(outside'))
    out = []
    for tid in sorted(samples, key=lambda t: -inside(t))[:2]:
        total = sum(samples[tid].values()) or 1
        tops = ', '.join(f'{name} {100 * n / total:.0f}%' for name, n in samples[tid].most_common(count + 1)
                         if not name.startswith('(outside'))[:400]
        out.append(f'thread {tid} ({100 * inside(tid) / total:.0f}% busy in the exe): {tops}')
    return out


def pipeline_list_lines(folder, info):
    """The pipeline list in this session (2026-11-26): what the game and the bridge said about it, and warnings when it
    was not used, could not be written, or was set aside. Returns (lines, warnings)."""
    out, warnings = [], []
    counts = [l for l in info if l.startswith('pipeline list:')]
    err = folder / 'game.err.log'
    text = err.read_text(errors='replace').splitlines() if err.exists() else []
    said = [l for l in text if 'pipeline list' in l]
    launch = [l for l in said if re.search(r'\[gs-pcsx2\] pipeline list: \d+ entries, \d+ built', l)]
    end = [l for l in said if 'pipeline list at the end' in l]
    for l in said:
        if 'WARNING' in l or 'ERROR' in l or 'pipeline list: none' in l:
            warnings.append(l.split('] ', 1)[-1][:220])
    if not launch:
        warnings.append('the pipeline list was not built at launch in this session (no "pipeline list: N entries, N built" line)')
    for l in launch:
        m = re.search(r'pipeline list: (\d+) entries, (\d+) built, (\d+) skipped, in (\d+) ms', l)
        if m and int(m.group(2)) + int(m.group(3)) != int(m.group(1)):
            warnings.append(f'only {m.group(2)} of {m.group(1)} entries were built at a launch')
        if m and int(m.group(3)):
            warnings.append(f'{m.group(3)} of {m.group(1)} entries were skipped at a launch (not for this graphics card, '
                            f'or their build failed: see game.err.log)')
    # (the start and end counts from session.txt are already in the report's header)
    out += [l.split('] ', 1)[-1] for l in launch[:3]]
    if len(launch) > 3:
        out.append(f'(and {len(launch) - 3} more renderer starts)')
    out += [l.split('] ', 1)[-1] for l in end]
    return out, warnings


def main():
    root = Path(__file__).resolve().parents[1]
    folder = Path(sys.argv[1]) if len(sys.argv) > 1 else newest_session(root)
    lines = []
    say = lines.append
    info, start_ms = read_session_info(folder)
    say(f'Profiling session {folder.name}')
    say('=' * 78)
    pipeline_lines, pipeline_warnings = pipeline_list_lines(folder, info)
    for w in pipeline_warnings:
        say('WARNING (pipeline list): ' + w)
    for line in info:
        if not line.startswith('  ') and not line.startswith('environment'):
            say(line)
    settings = folder / 'tc3_settings.ini'
    if settings.exists():
        keep = [l.strip() for l in settings.read_text(errors='replace').splitlines()
                if re.match(r'\s*(vsync|resolution|window_mode|aspect)\s*=', l)]
        say('Quick Menu settings: ' + ', '.join(keep))
    env = [l.strip() for l in info if l.startswith('  ')]
    scale = next((l.split('=', 1)[1] for l in env if l.startswith('TC3_GS_PCSX2_RENDERER=')), '?')
    say(f'renderer: {scale}')

    frames_path = folder / 'frames.txt'
    if not frames_path.exists():
        say('no frames.txt: the game did not get to its first frame, or the session was not started with -Session')
        return finish(folder, lines)
    frames, clocks, rate = read_frames(frames_path)
    frames = [f for f in frames if f['t'] > 1.0]   # the first second is start-up
    fields, _ = read_fields(folder / 'fields.txt')
    clock = Clock(frames, clocks, start_ms, list((folder / 'shots').glob('*.jpg')))
    if not frames:
        say('no frames after the first second')
        return finish(folder, lines)
    span = frames[-1]['t'] - frames[0]['t']
    late = [f for f in frames if f['ms'] > LATE_MS]
    say('')
    say(f'SUMMARY: {len(frames)} frames over {span / 60:.1f} min ({len(frames) / span:.2f} a second); processor {rate / 1000:.2f} GHz (measured)')
    say(f'  late frames (over {LATE_MS} ms): {len(late)}; over 25 ms: {sum(1 for f in late if f["ms"] > 25)}; '
        f'worst {max(f["ms"] for f in frames):.1f} ms at {max(frames, key=lambda f: f["ms"])["t"]:.1f} s')
    say(f'  frames more than 1 ms off {BUDGET_MS:.1f} ms: {sum(1 for f in frames if abs(f["ms"] - BUDGET_MS) > 1)}')
    if fields:
        lf = [x for x in fields if x['gap'] > LATE_MS and x['t'] > 1]
        say(f'  renderer: {len(fields)} fields; late (gap over {LATE_MS} ms) {len(lf)}, over 25 ms {sum(1 for x in lf if x["gap"] > 25)}'
            f'; of the late, {sum(1 for x in lf if x["pipes"])} built a GPU pipeline for the first time')
        new = sum(x['pipes'] for x in fields)
        say(f'  pipeline list: {new} pipelines built for the first time this session (now on the list, built at launch from '
            f'the next run on: first-time costs, not a performance problem)')
    for l in pipeline_lines:
        say('  ' + l)
    work = [f['work'] for f in frames]
    draw = [f['chain_ms'] for f in frames if f['chain_ms'] > 0]
    say(f'  game work a frame (ms): median {pct(work, .5):.2f}, 99% {pct(work, .99):.2f}, 99.9% {pct(work, .999):.2f}, max {max(work):.2f}'
        f'  -> {100 * pct(work, .999) / BUDGET_MS:.0f}% of the budget at the 99.9th percentile')
    if draw:
        say(f'  drawing a frame (ms): median {pct(draw, .5):.2f}, 99% {pct(draw, .99):.2f}, 99.9% {pct(draw, .999):.2f}, max {max(draw):.2f}')
    if late:
        kinds = collections.Counter(classify(f, clock) for f in late)
        say('  late frames by kind: ' + ', '.join(f'{k} {v}' for k, v in kinds.most_common()))

    say('')
    say('PER MINUTE (play time from the first frame)')
    say('  min  frames  late  >25ms  worst ms  work 99%/max  drawing 99%/max  late fields  new pipelines  picture')
    by_min = collections.defaultdict(list)
    for f in frames:
        by_min[int(f['t'] // 60)].append(f)
    fields_by_min = collections.Counter(int(x['t'] // 60) for x in fields if x['gap'] > LATE_MS and x['t'] > 1)
    pipes_by_min = collections.Counter()
    for x in fields:
        pipes_by_min[int(x['t'] // 60)] += x['pipes']
    for m in sorted(by_min):
        fs = by_min[m]
        w = [f['work'] for f in fs]
        d = [f['chain_ms'] for f in fs if f['chain_ms'] > 0] or [0.0]
        lt = [f for f in fs if f['ms'] > LATE_MS]
        say(f'  {m:3d}  {len(fs):6d}  {len(lt):4d}  {sum(1 for f in lt if f["ms"] > 25):5d}  {max(f["ms"] for f in fs):8.1f}'
            f'  {pct(w, .99):5.2f}/{max(w):5.2f}   {pct(d, .99):6.2f}/{max(d):6.2f}  {fields_by_min.get(m, 0):11d}'
            f'  {pipes_by_min.get(m, 0):13d}  {clock.shot(m * 60 + 30)}')

    say('')
    say('HOT SPOTS: late frames grouped (within 5 s of each other), most first')
    groups = []
    for f in late:
        if groups and f['t'] - groups[-1][-1]['t'] <= 5:
            groups[-1].append(f)
        else:
            groups.append([f])
    for g in sorted(groups, key=lambda g: -len(g))[:15]:
        kinds = collections.Counter(classify(f, clock) for f in g)
        say(f'  {g[0]["t"]:8.1f}-{g[-1]["t"]:8.1f} s: {len(g):3d} late, worst {max(f["ms"] for f in g):5.1f} ms; '
            + ', '.join(f'{k} {v}' for k, v in kinds.most_common()) + f'; {clock.shot(g[0]["t"])}')

    say('')
    say('HEAVIEST FRAMES (headroom: what a slower PC runs out of first)')
    seen = set()
    for key, label in [('work', 'game work'), ('chain_ms', 'drawing')]:
        say(f'  by {label}:')
        for f in sorted(frames, key=lambda f: -f[key])[:8]:
            sec = int(f['t'])
            if (key, sec) in seen:
                continue
            seen.add((key, sec))
            say(f'    {f["t"]:8.2f} s  {label} {f[key]:5.2f} ms  (frame {f["ms"]:4.1f} ms, drawing {f["chain_ms"]:4.2f}, waited {f["wait"]:3.1f})  {clock.shot(f["t"])}')

    late_fields = [x for x in fields if x['gap'] > LATE_MS and x['t'] > 1]
    if late_fields:
        say('')
        say('LATE RENDERER FIELDS (first 40; the fields trace counts from the renderer\'s first field)')
        for x in late_fields[:40]:
            why = f'built {x["pipes"]} GPU pipeline(s) for the first time' if x['pipes'] else 'no new pipeline'
            say(f'  {x["t"]:8.2f} s  gap {x["gap"]:5.1f} ms  call {x["call"]:5.1f} ms  {why}')

    if late:
        say('')
        say('LATE FRAMES (first 40)')
        for f in late[:40]:
            say(f'  {f["t"]:8.2f} s  {f["ms"]:5.1f} ms  {classify(f, clock):26}  work {f["work"]:5.2f}  drawing {f["chain_ms"]:5.2f}'
                f'  idle {f["idle"]:5.2f}  spin {f["spin"]:4.2f}  waited {f["wait"]:4.2f}  {clock.shot(f["t"])}')

    say('')
    incidents = sorted((folder / 'incidents').glob('*.txt')) if (folder / 'incidents').exists() else []
    texts = [p for p in incidents if not p.name.endswith('_profile.txt')]
    say(f'INCIDENTS (the flight recorder): {len(texts)}')
    map_path = folder / 'ps2EntryRunner.map'
    symbols = load_map(map_path) if map_path.exists() else None
    for p in texts:
        head = p.read_text(errors='replace').splitlines()[:2]
        m = re.search(r'at ([\d.]+) s after the first frame', ' '.join(head))
        at = float(m.group(1)) if m else None
        say(f'  {p.name}: {head[0] if head else ""}' + (f'  ({clock.shot(at)})' if at is not None else ''))
        number = re.match(r'(.+_\d\d)_', p.name)
        if number:
            prof = p.with_name(number.group(1) + '_profile.txt')
            if prof.exists():
                for row in profile_top(prof, symbols):
                    say(f'      {row}')
            chains = list(p.parent.glob(number.group(1) + '_chain_*.bin'))
            if chains:
                say(f'      drawing data saved: {len(chains)} chains (replay offline: TC3_VIF1_CHAIN_REPLAY)')

    say('')
    say('SLOW PATHS AND WARNINGS (game.err.log)')
    err = folder / 'game.err.log'
    if err.exists():
        text = err.read_text(errors='replace').splitlines()
        # [tc3] 2026-11-29: the renderer's copy log (RRV_PCSX2_GS_COPYLOG): fields over the copy or pass threshold,
        # with the time in the session and the kinds of draw that made the copies (by texture and target).
        start_ms = None
        st = folder / 'session.txt'
        if st.exists():
            m0 = re.search(r'unix ms (\d+)', st.read_text(errors='replace'))
            start_ms = int(m0.group(1)) if m0 else None
        fields = [l for l in text if l.startswith('[gs-copylog] unix_ms')]
        if fields:
            say(f'  RENDERER COPY LOG: {len(fields)} fields over the threshold (draw by draw in game.err.log, "[gs-copylog]")')
            kinds = {}
            for l in fields[:40]:
                m1 = re.search(r'unix_ms (\d+) field (\d+): (\d+) texture copies, (\d+) render passes \((\d+) draws; outside draws (\d+) copies', l)
                if m1:
                    at = f'{(int(m1.group(1)) - start_ms) / 1000:7.1f} s' if start_ms else '        '
                    say(f'    {at}  field {m1.group(2)}: {m1.group(3)} copies, {m1.group(4)} passes, {m1.group(5)} draws (outside draws {m1.group(6)} copies)  shots\\{(int(m1.group(1)) - start_ms) // 10000 * 10:05d}.jpg' if start_ms else f'    {l}')
            for l in text:
                m2 = re.match(r'\[gs-copylog\]\s+draw\d+ copies (\d+) passes (\d+) \| prim (\d+) .*?\| TEX0 (\S+) .*?\| FRAME (\S+) .*?\| ZBUF (\S+) .*?\| src (.*?) \| rt', l)
                if m2:
                    key = f'TEX0 {m2.group(4)} FRAME {m2.group(5)} ZBUF {m2.group(6)} src {re.sub(r" valid [^ ]+", "", m2.group(7))}'
                    c, p = kinds.get(key, (0, 0)); kinds[key] = (c + int(m2.group(1)), p + int(m2.group(2)))
            for key, (c, p) in sorted(kinds.items(), key=lambda kv: -kv[1][0] - kv[1][1])[:8]:
                say(f'      {c:5d} copies {p:5d} passes  {key}')
        vu0 = [l for l in text if l.startswith('[tc3:vu0-miss]')]
        if vu0:
            say(f'  VU0 programs still interpreted: {vu0[-1]}')
        else:
            say('  VU0: no program ran in the interpreter (every call native)')
        misses = list((folder / 'misses').glob('*.bin')) if (folder / 'misses').exists() else []
        if misses:
            say(f'  VU0 code images saved for native code (tools\\generate_vu0.py): ' + ', '.join(p.name for p in misses))
        patterns = [r'^\[vu1\] .*interpreter', r'^\[vu1compiled\] .*not used', r'(?i)\berror\b|\bexception\b|\bfailed\b|\bunresolved\b']
        for pat in patterns:
            hits = [l for l in text if re.search(pat, l) and 'sce1394' not in l and not l.startswith('[tc2:vif1-mt]')]   # i.LINK: no such port; threaded-drawing statistics
            if hits:
                say(f'  {len(hits)} x {hits[0][:150]}')
    else:
        say('  no game.err.log')
    return finish(folder, lines)


def finish(folder, lines):
    text = '\n'.join(lines) + '\n'
    (folder / 'report.txt').write_text(text, encoding='utf-8')
    sys.stdout.write(text)


if __name__ == '__main__':
    main()
