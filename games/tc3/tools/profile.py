#!/usr/bin/env python3
"""Name the samples in logs/profile.txt (written by src/game/tc3_profiler.cpp) with the linker map.

    python -I tools/profile.py [--top 40] [--thread TID]

Prints per-thread sample counts, then the hottest functions of the busiest thread (or --thread), with their share
of that thread's samples. Generated game functions keep their names (FUN_xxxxxxxx_0x...).
"""
import bisect
import collections
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
MAP = os.path.join(ROOT, "out", "game", "ps2xRuntime", "ps2EntryRunner.map")
PROFILE = os.path.join(ROOT, "logs", "profile.txt")


def simplify(name):
    if name.startswith("?"):
        m = re.match(r"\?+([^@]+)@([^@]*)@", name)
        if m:
            inner, outer = m.group(1), m.group(2)
            return "%s::%s" % (outer, inner) if outer and not outer.startswith("?") else inner
    return name


def load_map():
    preferred, syms = 0x140000000, []
    with open(MAP, encoding="latin-1") as f:
        for line in f:
            if "Preferred load address" in line:
                preferred = int(line.split()[-1], 16)
            parts = line.split()
            if len(parts) >= 4 and parts[0].startswith("0001:") and re.fullmatch(r"[0-9a-fA-F]{16}", parts[2]):
                syms.append((int(parts[2], 16), parts[1]))
    syms.sort()
    return preferred, syms


def main():
    top = 40
    want_tid = None
    args = sys.argv[1:]
    if "--top" in args:
        top = int(args[args.index("--top") + 1])
    if "--thread" in args:
        want_tid = args[args.index("--thread") + 1]
    global PROFILE
    if "--file" in args:  # e.g. an incident's profile: logs/incidents/<run>_<n>_profile.txt
        PROFILE = args[args.index("--file") + 1]
    preferred, syms = load_map()
    addrs = [a for a, _ in syms]
    base, per_thread, samples = None, {}, collections.defaultdict(collections.Counter)
    with open(PROFILE) as f:
        for line in f:
            p = line.split()
            if p[0] == "base":
                base = int(p[1], 16)
            elif p[0] == "thread":
                per_thread[p[1]] = int(p[2])
            else:
                tid, rip, n = p[0], int(p[1], 16), int(p[2])
                caller = int(p[3], 16) if len(p) > 3 else 0
                module = p[4] if len(p) > 4 else "?"

                def name_of(addr):
                    va = addr - base + preferred
                    i = bisect.bisect_right(addrs, va) - 1
                    return simplify(syms[i][1]) if i >= 0 and va - addrs[i] < 0x100000 else None

                name = name_of(rip)
                if name is None:
                    via = name_of(caller) if caller else None
                    name = "(outside: %s, via %s)" % (module, via or "?")
                samples[tid][name] += n
    print("samples per thread:", ", ".join("%s=%d" % kv for kv in sorted(per_thread.items(), key=lambda kv: -kv[1])))
    def busy(t):
        return sum(n for name, n in samples[t].items() if not name.startswith("(outside"))
    # Threads ranked by samples inside the executable; time outside it is mostly Windows waits (idle).
    tids = [want_tid] if want_tid else sorted(samples, key=lambda t: -busy(t))[:3]
    for tid in tids:
        total = sum(samples[tid].values())
        print("\nthread %s: %d samples, %d (%.0f%%) inside the exe" % (tid, total, busy(tid), 100.0 * busy(tid) / total))
        for name, n in samples[tid].most_common(top):
            print("  %5.1f%%  %6d  %s" % (100.0 * n / total, n, name))


if __name__ == "__main__":
    main()
