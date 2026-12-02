#!/usr/bin/env python3
"""Find functions hidden inside other functions (analysis only).

Ghidra sometimes lumps several small functions into one when nothing calls them directly (they are reached through
function pointers): `jr ra`, its delay slot, padding nops, then the next function's code, all inside one record of
functions.csv. The recompiler then has no entry point for the hidden function, and the game stops at a
"missing-target" indirect call (TC3: 0x17A280, 0x17E0B0).

A candidate is the first non-nop word after `jr ra` + delay slot (+ optional nops), inside a function, at a
16-byte-aligned address, that no branch or jump inside the same function targets at or beyond (so the function's
own code doesn't continue there).

    python -I tools/find_packed_functions.py build/elf/SLUS_202.19 config/functions.csv [--toml]
"""
import csv
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from elfpeek import load_segments, word  # noqa: E402

JR_RA = 0x03E00008


def branch_target(addr, w):
    op = w >> 26
    if op in (2, 3):  # j / jal
        return ((addr + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
    if op in (4, 5, 6, 7, 0x14, 0x15, 0x16, 0x17) or (op == 1 and ((w >> 16) & 0x1F) in (0, 1, 2, 3, 0x10, 0x11, 0x12, 0x13)) \
            or (op == 0x10 or op == 0x11 or op == 0x12) and ((w >> 21) & 0x1F) == 8:  # bc0x/bc1x/bc2x
        off = w & 0xFFFF
        if off & 0x8000:
            off -= 0x10000
        return addr + 4 + (off << 2)
    return None


def find(elf_path, csv_path):
    """[(address, where)] of function starts that no record of csv_path covers."""
    data, segs = load_segments(elf_path)
    known = set()
    funcs = []
    with open(csv_path, newline="") as f:
        for row in csv.reader(f):
            if not row or not row[1].startswith("0x"):
                continue
            start, end = int(row[1], 16), int(row[2], 16)
            known.add(start)
            funcs.append((row[0], start, end))

    found = []
    for name, start, end in funcs:
        targets = []
        for a in range(start, end, 4):
            w = word(data, segs, a)
            if w is None:
                break
            t = branch_target(a, w)
            if t is not None:
                targets.append((a, t))
        a = start
        while a < end:
            if word(data, segs, a) == JR_RA:
                b = a + 8
                while b < end and word(data, segs, b) == 0:
                    b += 4
                # Time Crisis II's functions are aligned to 8 bytes, not Time Crisis 3's 16 (0x1AEA38, reached
                # through a pointer from 0x1AF5C8, was missed with 16: a black screen after the main menu).
                if b < end and b % 8 == 0 and b not in known and not any(t >= b for s, t in targets if s < b and start <= t < end):
                    found.append((b, name))
                    known.add(b)
                a = b
            elif (word(data, segs, a) or 0) >> 26 == 2:
                # A function can also end in a tail jump (`j target` + delay slot). After it only a stack-frame
                # prologue (`addiu sp, sp, -N`) is taken for a new function: code after a plain `j` is more often
                # the same function's else-branch. (0x1A5290 after `j 0x1EC1A0` at 0x1A5284, called through a
                # pointer from 0x1A73C4: the game stopped drawing one press after the main menu.)
                b = a + 8
                while b < end and word(data, segs, b) == 0:
                    b += 4
                w = word(data, segs, b) if b < end else None
                if w is not None and (w & 0xFFFF8000) == 0x27BD8000 and b % 8 == 0 and b not in known \
                        and not any(t >= b for s, t in targets if s < b and start <= t < end):
                    found.append((b, name))
                    known.add(b)
                a += 4
            else:
                a += 4
    # Gaps: code between one function's end and the next one's start that no function covers (TC3: 0x17A280).
    # Only gaps that end in jr ra + delay slot (a whole function), to skip data and jump tables.
    ordered = sorted(funcs, key=lambda x: x[1])
    for (name, start, end), (_, nstart, _) in zip(ordered, ordered[1:]):
        b = end
        while b < nstart and word(data, segs, b) == 0:
            b += 4
        if b >= nstart or b % 8 != 0 or b in known:
            continue
        # The gap must be a function: under 4 KB, ending in jr ra + delay slot + nop padding up to the next function
        # (data between functions, e.g. at 0x34ACD8 in TC3, fails this).
        if nstart - b > 0x1000:
            continue
        e = nstart - 4
        while e > b and word(data, segs, e) == 0:
            e -= 4
        ends_in_return = word(data, segs, e) == JR_RA or word(data, segs, e - 4) == JR_RA
        if ends_in_return:
            found.append((b, "gap after " + name))
            known.add(b)
    # Stretches of .text that no record covers at all (Ghidra never analysed them; Time Crisis II has functions
    # there that are only reached through pointers: 0x145028, called from 0x107E44 when a cutscene is skipped).
    # Walked like a record: a start is the first code of the stretch, the first non-nop word after `jr ra` + delay
    # slot, or a stack-frame prologue after a tail jump, on an 8-byte boundary, unless an earlier branch in the
    # stretch jumps to or past it. A stretch must look like code: it has to contain a `jr ra`.
    for (name, start, end), (_, nstart, _) in zip(ordered, ordered[1:]):
        if nstart - end < 8:
            continue
        words = [word(data, segs, a) for a in range(end, nstart, 4)]
        if any(w is None for w in words) or JR_RA not in words:
            continue
        targets = [(end + 4 * i, branch_target(end + 4 * i, w)) for i, w in enumerate(words)]
        targets = [(s, t) for s, t in targets if t is not None]

        def consider(b, need_prologue):
            while b < nstart and word(data, segs, b) == 0:
                b += 4
            if b >= nstart or b % 8 != 0 or b in known:
                return
            if need_prologue and (word(data, segs, b) & 0xFFFF8000) != 0x27BD8000:
                return
            if any(t >= b for s, t in targets if s < b and end <= t < nstart):
                return
            found.append((b, "unanalysed stretch after " + name))
            known.add(b)

        consider(end, False)
        a = end
        while a < nstart:
            w = word(data, segs, a)
            if w == JR_RA:
                consider(a + 8, False)
            elif w >> 26 == 2:
                consider(a + 8, True)
            a += 4
    found.sort()
    return found


def main():
    found = find(sys.argv[1], sys.argv[2])

    if "--toml" in sys.argv:
        for b, name in found:
            print('  "packed_%08x@0x%08X", # inside %s' % (b, b, name))
    else:
        for b, name in found:
            print("0x%08X inside %s" % (b, name))
        print("%d candidates" % len(found))


if __name__ == "__main__":
    main()
