#!/usr/bin/env python3
"""What the game thread was doing in a stretch of a profiling session.

    python -I tools/profile_session.py <session folder> <from s> <to s> [--top 40] [--against <from s> <to s>]
    python -I tools/profile_session.py <session folder> <from s> <to s> --spikes <ms> [--local] [--top 40]

Reads <session>/game_thread.txt (written by the game with TC3_PROFILE_SESSION, src/game/tc3_profiler.cpp: the game
thread sampled about 220 times a second for the whole run) and names the samples with the session's own linker map
(<session>/ps2EntryRunner.map). Seconds are the session report's (since the first VSync). --against prints a second
stretch beside the first, as milliseconds a frame, to show what a heavy scene spends more time on.
"""
import bisect
import collections
import os
import re
import sys


def simplify(name):
    if name.startswith("?"):
        m = re.match(r"\?+([^@]+)@([^@]*)@", name)
        if m:
            inner, outer = m.group(1), m.group(2)
            return "%s::%s" % (outer, inner) if outer and not outer.startswith("?") else inner
    return name


def load_map(path):
    preferred, syms = 0x140000000, []
    with open(path, encoding="latin-1") as f:
        for line in f:
            if "Preferred load address" in line:
                preferred = int(line.split()[-1], 16)
            parts = line.split()
            if len(parts) >= 4 and parts[0].startswith("0001:") and re.fullmatch(r"[0-9a-fA-F]{16}", parts[2]):
                syms.append((int(parts[2], 16), parts[1]))
    syms.sort()
    return preferred, syms


def read(path, spans):
    """Per span: Counter of (rip, caller, module) -> samples, and the seconds that had samples."""
    out = [collections.Counter() for _ in spans]
    seconds = [0 for _ in spans]
    base, inside = None, []
    for line in open(path, encoding="latin-1"):
        p = line.split()
        if not p:
            continue
        if p[0] == "base":
            base = int(p[1], 16)
        elif p[0] == "T":
            t = int(p[1])
            inside = [i for i, (a, b) in enumerate(spans) if a <= t < b]
            for i in inside:
                seconds[i] += 1
        elif inside and len(p) >= 3:
            key = (int(p[0], 16), int(p[1], 16), p[3] if len(p) > 3 else "?")
            for i in inside:
                out[i][key] += int(p[2])
    return base, out, seconds


def spikes(session, a, b, limit, top, local=False):
    """Frames in a-b s split by the game thread's own work (frame - idle - wait for drawing): at least `limit` ms
    against the rest, as milliseconds a frame of each kind. For work that comes on some frames only.
    local: `limit` ms above the median of the 40 frames around the frame, for spikes in a scene whose level moves."""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import session_report
    frames = session_report.read_frames(os.path.join(session, "frames.txt"))[0]
    inside = [f for f in frames if a <= f["t"] < b]
    work = [f["ms"] - f["idle"] - f["wait"] for f in inside]
    if local:
        import statistics
        work = [w - statistics.median(work[max(0, i - 20):i + 20]) for i, w in enumerate(work)]
    kind = {f["n"]: (0 if w >= limit else 1) for f, w in zip(inside, work)}
    count = [sum(1 for k in kind.values() if k == 0), sum(1 for k in kind.values() if k == 1)]
    preferred, syms = load_map(os.path.join(session, "ps2EntryRunner.map"))
    addrs = [x for x, _ in syms]
    by, base, samples = [collections.Counter(), collections.Counter()], None, 0
    for line in open(os.path.join(session, "game_thread.txt"), encoding="latin-1"):
        p = line.split()
        if p and p[0] == "base":
            base = int(p[1], 16)
        if len(p) < 5 or p[0] in ("base", "T"):
            continue
        k = kind.get(int(p[4]))
        if k is None:
            continue

        def name_of(addr):
            va = addr - base + preferred
            i = bisect.bisect_right(addrs, va) - 1
            return simplify(syms[i][1]) if i >= 0 and va - addrs[i] < 0x100000 else None

        name = name_of(int(p[0], 16))
        if name is None:
            via = name_of(int(p[1], 16)) if int(p[1], 16) else None
            name = "(outside: %s, via %s)" % (p[3].split("+")[0], via or "?")
        by[k][name] += int(p[2])
        samples += int(p[2])
    if not samples or not count[0] or not count[1]:
        print("no samples with frame numbers in that stretch, or no frames of one kind (%d heavy, %d other)" % tuple(count))
        return
    ms = 1000.0 * (len(kind) / 60.0) / samples   # what one sample stands for
    print("%g-%g s: %d frames with %g ms of work or more%s, %d others; %d samples, %.2f ms each"
          % (a, b, count[0], limit, " above the frames around them" if local else "", count[1], samples, ms))
    inside = [f for f in frames if a <= f["t"] < b]
    if inside and inside[0].get("gun") is not None:
        for label, k in (("heavy frames", 0), ("the others", 1)):
            mine = [f for f in inside if kind[f["n"]] == k]
            print("  %s: trigger down in %.0f%%, any gun button in %.0f%%" % (label, 100.0 * sum(1 for f in mine if f["gun"] & 0x2000) / len(mine),
                                                                          100.0 * sum(1 for f in mine if f["gun"]) / len(mine)))
    heavy = [f["n"] for f in inside if kind[f["n"]] == 0]
    gaps = collections.Counter(y - x for x, y in zip(heavy, heavy[1:]) if y - x <= 12)
    print("  frames from one heavy frame to the next (up to 12): " + ", ".join("%d: %d" % kv for kv in sorted(gaps.items())))
    print("  ms a frame: heavy frames, the others, difference")
    rows = sorted(set(by[0]) | set(by[1]), key=lambda n: -(by[0][n] / count[0] - by[1][n] / count[1]))
    for name in rows[:top]:
        x, y = ms * by[0][name] / count[0], ms * by[1][name] / count[1]
        print("  %5.2f  %5.2f  %+5.2f  %s" % (x, y, x - y, name))


def main():
    args = sys.argv[1:]
    top = 40
    if "--spikes" in args:   # <session> <from s> <to s> --spikes <ms> [--top n]
        i = args.index("--spikes"); limit = float(args[i + 1]); del args[i:i + 2]
        if "--top" in args:
            i = args.index("--top"); top = int(args[i + 1]); del args[i:i + 2]
        local = "--local" in args
        if local:
            args.remove("--local")
        return spikes(args[0], float(args[1]), float(args[2]), limit, top, local)
    if "--top" in args:
        i = args.index("--top"); top = int(args[i + 1]); del args[i:i + 2]
    spans = []
    if "--against" in args:
        i = args.index("--against"); spans.append((float(args[i + 1]), float(args[i + 2]))); del args[i:i + 3]
    session = args[0]
    spans.insert(0, (float(args[1]), float(args[2])))
    preferred, syms = load_map(os.path.join(session, "ps2EntryRunner.map"))
    addrs = [a for a, _ in syms]
    base, counts, seconds = read(os.path.join(session, "game_thread.txt"), spans)

    def name_of(addr):
        va = addr - base + preferred
        i = bisect.bisect_right(addrs, va) - 1
        return simplify(syms[i][1]) if i >= 0 and va - addrs[i] < 0x100000 else None

    named = []
    for c in counts:
        by = collections.Counter()
        for (rip, caller, module), n in c.items():
            name = name_of(rip)
            if name is None:
                via = name_of(caller) if caller else None
                name = "(outside: %s, via %s)" % (module.split("+")[0], via or "?")
            by[name] += n
        named.append(by)
    for (a, b), by, secs in zip(spans, named, seconds):
        total = sum(by.values())
        print("%g-%g s: %d samples over %d s (%.0f a second)" % (a, b, total, secs, total / max(secs, 1)))
    first, total = named[0], sum(named[0].values()) or 1
    # one sample stands for 1 / rate of a second; a frame is 1/60 s, so ms a frame = share of samples * 16.67
    if len(named) == 1:
        for name, n in first.most_common(top):
            print("  %5.1f%%  %5.2f ms a frame  %s" % (100.0 * n / total, 16.667 * n / total, name))
    else:
        other, total2 = named[1], sum(named[1].values()) or 1
        rows = sorted(set(first) | set(other), key=lambda k: -(first[k] / total - other[k] / total2))
        print("  ms a frame: first stretch, second stretch, difference")
        for name in rows[:top]:
            x, y = 16.667 * first[name] / total, 16.667 * other[name] / total2
            print("  %5.2f  %5.2f  %+5.2f  %s" % (x, y, x - y, name))


if __name__ == "__main__":
    main()
