#!/usr/bin/env python3
"""Where inside one function the samples of logs/profile.txt fall.

    python -I tools/profile_inside.py <part of the function's name> [--bucket 16] [--top 40] [--thread TID]

Prints the function's address in the exe (for a disassembler: llvm-objdump --start-address) and the hottest
buckets of offsets within it, with their share of the function's samples. The map file must be the profiled build's.
"""
import bisect
import collections
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
MAP = os.path.join(ROOT, "out", "game", "ps2xRuntime", "ps2EntryRunner.map")
PROFILE = os.path.join(ROOT, "logs", "profile.txt")


def main():
    args = sys.argv[1:]
    want = args[0]
    bucket = int(args[args.index("--bucket") + 1]) if "--bucket" in args else 16
    top = int(args[args.index("--top") + 1]) if "--top" in args else 40
    want_tid = args[args.index("--thread") + 1] if "--thread" in args else None
    global PROFILE
    if "--file" in args:
        PROFILE = args[args.index("--file") + 1]
    preferred, syms = 0x140000000, []
    with open(MAP, encoding="latin-1") as f:
        for line in f:
            if "Preferred load address" in line:
                preferred = int(line.split()[-1], 16)
            parts = line.split()
            if len(parts) >= 4 and parts[0].startswith("0001:") and re.fullmatch(r"[0-9a-fA-F]{16}", parts[2]):
                syms.append((int(parts[2], 16), parts[1]))
    syms.sort()
    addrs = [a for a, _ in syms]
    matches = [i for i, (_, n) in enumerate(syms) if want in n]
    if not matches:
        sys.exit("no function named like %s" % want)
    base = None
    counts = collections.defaultdict(collections.Counter)
    with open(PROFILE) as f:
        for line in f:
            p = line.split()
            if p[0] == "base":
                base = int(p[1], 16)
            elif p[0] != "thread" and (want_tid is None or p[0] == want_tid):
                va = int(p[1], 16) - base + preferred
                i = bisect.bisect_right(addrs, va) - 1
                if i in matches:
                    counts[i][(va - addrs[i]) // bucket * bucket] += int(p[2])
    for i in matches:
        if not counts[i]:
            continue
        total = sum(counts[i].values())
        size = (addrs[i + 1] - addrs[i]) if i + 1 < len(addrs) else 0
        print("%s at 0x%x, %d bytes, %d samples" % (syms[i][1], addrs[i], size, total))
        for off, n in sorted(counts[i].most_common(top)):
            print("  +0x%04x  %5.1f%%  %6d" % (off, 100.0 * n / total, n))


if __name__ == "__main__":
    main()
