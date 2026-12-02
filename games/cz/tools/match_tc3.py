#!/usr/bin/env python3
"""Find Time Crisis 3 functions in this game's executable by their instructions.

The two games share an engine and SDK, so a function fixed or replaced in Time Crisis 3 often exists here at another
address. Each instruction is compared with its addresses masked out (jump targets, and the 16-bit immediates of
loads, stores and immediate arithmetic), over the whole of the Time Crisis 3 function.

    python -I tools/match_tc3.py 0x238630 0x2A3118 ...       Time Crisis 3 function starts (from its functions.csv)

Prints every place in this game's .text that matches. One match is a find; several mean the function is too short
or too generic to tell; none means the code differs (try a shorter prefix: 0x238630:24 compares 24 instructions).
"""
import csv
import os
import struct
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
TC3 = r"E:\Download\TimeCrisis3-Recomp"
OURS = os.path.join(ROOT, "build", "elf", "SLUS_209.27")
THEIRS = os.path.join(TC3, "build", "elf", "SLUS_206.45")


def text(path):
    data = open(path, "rb").read()
    shoff, = struct.unpack_from("<I", data, 32)
    shentsize, shnum, shstr = struct.unpack_from("<HHH", data, 46)
    secs = [struct.unpack_from("<10I", data, shoff + i * shentsize) for i in range(shnum)]
    names = secs[shstr][4]
    for s in secs:
        if data[names + s[0]:names + s[0] + 6] == b".text\0":
            return s[3], struct.unpack_from("<%dI" % (s[5] // 4), data, s[4])
    # no section names (Time Crisis 3's executable): the first loadable segment, as far as the file holds it
    phoff, = struct.unpack_from("<I", data, 28)
    phentsize, phnum = struct.unpack_from("<HH", data, 42)
    for i in range(phnum):
        t, off, va, pa, fs, ms, fl, al = struct.unpack_from("<8I", data, phoff + i * phentsize)
        if t == 1:
            return va, struct.unpack_from("<%dI" % (fs // 4), data, off)
    sys.exit("no code found in " + path)


def mask(w):
    op = w >> 26
    if op in (2, 3):                      # j, jal: target differs
        return op << 26
    if op in (0, 0x1C, 0x10, 0x11, 0x12, 0x13) or op in (1, 4, 5, 6, 7, 20, 21, 22, 23):
        return w                          # register forms and relative branches: compare whole
    return w & 0xFFFF0000                 # immediates, loads, stores: the offset or constant differs


def main(args):
    their_base, their = text(THEIRS)
    our_base, ours = text(OURS)
    our_masked = [mask(w) for w in ours]
    sizes = {}
    with open(os.path.join(TC3, "config", "functions.csv")) as f:
        for row in csv.DictReader(f):
            sizes[int(row["Start"], 16)] = (int(row["End"], 16) - int(row["Start"], 16)) // 4
    index = {}
    for i, w in enumerate(our_masked):
        index.setdefault(w, []).append(i)
    for arg in args:
        addr, _, n = arg.partition(":")
        addr = int(addr, 16)
        count = int(n) if n else sizes.get(addr)
        if not count:
            print("0x%08X: not a function start in Time Crisis 3's functions.csv; give a length (addr:count)" % addr)
            continue
        at = (addr - their_base) // 4
        sig = [mask(w) for w in their[at:at + count]]
        hits = [i for i in index.get(sig[0], []) if our_masked[i:i + count] == sig]
        print("TC3 0x%08X (%d instructions): %s" % (
            addr, count, ", ".join("0x%08X" % (our_base + 4 * i) for i in hits) or "no match"))


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    main(sys.argv[1:])
