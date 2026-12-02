#!/usr/bin/env python3
"""List records of config/functions.csv that start in a branch's delay slot (analysis only).

A record that begins right after a branch or jump of the record before it cuts that branch from its delay slot.
ps2_recomp then drops the delay-slot instruction and leaves the function with pc = start + 4, which is no entry
point: the game stops at "missing-target ... EE scheduler" (Time Crisis II: 0x1A4004, the record at 0x1A4000 begins
in the delay slot of the `beqz` at 0x1A3FFC; the first stage froze at the move to the second point).

    python -I tools/delay_slot_splits.py build/elf/SLUS_209.27 config/functions.csv
"""
import csv
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from elfpeek import load_segments, word  # noqa: E402


def has_delay_slot(w):
    """True for every R5900 instruction that is followed by a delay slot."""
    if w is None:
        return False
    op = w >> 26
    if op in (2, 3, 4, 5, 6, 7, 0x14, 0x15, 0x16, 0x17):          # j jal beq bne blez bgtz and the likely forms
        return True
    if op == 0 and (w & 0x3F) in (8, 9):                          # jr jalr
        return True
    if op == 1 and ((w >> 16) & 0x1F) in (0, 1, 2, 3, 0x10, 0x11, 0x12, 0x13):   # bltz bgez ... and link forms
        return True
    if op in (0x10, 0x11, 0x12) and ((w >> 21) & 0x1F) == 8:      # bc0x bc1x bc2x
        return True
    return False


def find(elf_path, rows):
    """Starts (from rows of (name, start, end)) that sit in the delay slot of the record ending there."""
    data, segs = load_segments(elf_path)
    ends = {e for _, _, e in rows}
    return [(n, s, e) for n, s, e in rows if s in ends and has_delay_slot(word(data, segs, s - 4))]


def main():
    rows = []
    with open(sys.argv[2], newline="") as f:
        for row in csv.reader(f):
            if row and row[1].startswith("0x"):
                rows.append((row[0], int(row[1], 16), int(row[2], 16)))
    found = find(sys.argv[1], rows)
    kinds = {}
    for n, s, e in found:
        kinds[n.split("_")[0]] = kinds.get(n.split("_")[0], 0) + 1
        if "--list" in sys.argv:
            print("0x%08X %s" % (s, n))
    print("%d of %d records start in a delay slot: %s" % (len(found), len(rows), kinds))


if __name__ == "__main__":
    main()
