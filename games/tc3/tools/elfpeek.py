#!/usr/bin/env python3
"""Read words from the game's PS2 executable by address (analysis only, prints nothing of the game beyond what is asked).

    python -I tools/elfpeek.py build/elf/SLUS_206.45 0x263728 [0x263a30 ...]    one word each, with a rough decode
    python -I tools/elfpeek.py build/elf/SLUS_206.45 --words 0x3c0000 8          8 words from an address
"""
import struct
import sys


def load_segments(path):
    data = open(path, "rb").read()
    if data[:4] != b"\x7fELF":
        sys.exit("not an ELF file")
    phoff, = struct.unpack_from("<I", data, 0x1C)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x2A)
    segs = []
    for i in range(phnum):
        p_type, p_offset, p_vaddr, _p_paddr, p_filesz, _p_memsz, _f, _a = struct.unpack_from(
            "<8I", data, phoff + i * phentsize)
        if p_type == 1:
            segs.append((p_vaddr, p_offset, p_filesz))
    return data, segs


def word(data, segs, addr):
    for vaddr, off, size in segs:
        if vaddr <= addr < vaddr + size:
            return struct.unpack_from("<I", data, off + addr - vaddr)[0]
    return None


def decode(w):
    op = w >> 26
    rs, rt, rd = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
    funct = w & 63
    if w == 0:
        return "nop"
    if op == 0x10:  # COP0
        if rs == 0x00:
            return "mfc0 $%d, cop0 reg %d" % (rt, rd)
        if rs == 0x04:
            return "mtc0 $%d, cop0 reg %d" % (rt, rd)
        if rs == 0x08:
            return "bc0%s" % {0: "f", 1: "t", 2: "fl", 3: "tl"}.get(rt, "?")
        if rs == 0x10:
            return {0x38: "ei", 0x39: "di", 0x18: "eret", 0x02: "tlbwi"}.get(funct, "cop0 co funct 0x%02X" % funct)
        return "cop0 rs 0x%02X" % rs
    if op == 0x2F:
        return "cache 0x%02X, %d($%d)" % (rt, w & 0xFFFF, rs)
    if op == 0 and funct == 0x0F:
        return "sync"
    if op == 0 and funct == 0x0C:
        return "syscall"
    return "op 0x%02X" % op


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    data, segs = load_segments(sys.argv[1])
    if sys.argv[2] == "--words":
        addr, n = int(sys.argv[3], 16), int(sys.argv[4])
        for i in range(n):
            w = word(data, segs, addr + 4 * i)
            print("0x%08X: %s" % (addr + 4 * i, "outside the file" if w is None else "0x%08X" % w))
        return
    for a in sys.argv[2:]:
        addr = int(a, 16)
        w = word(data, segs, addr)
        print("0x%08X: %s" % (addr, "outside the file" if w is None else "0x%08X  %s" % (w, decode(w))))


if __name__ == "__main__":
    main()
