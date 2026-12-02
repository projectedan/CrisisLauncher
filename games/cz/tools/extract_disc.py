#!/usr/bin/env python3
"""Extract the game's files from the player's disc image into build/disc (ignored by git), and copy the
executable to build/elf. Reads a raw CD image (.bin, 2352-byte MODE2 sectors) or a plain .iso (2048-byte sectors).

    python -I tools/extract_disc.py "../Time Crisis - Crisis Zone (USA).iso"

Only the supported release is accepted: SLUS_209.27 with the SHA-1 below.
"""
import hashlib
import os
import struct
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
ELF_NAME = "SLUS_209.27"
ELF_SHA1 = "c600d73f693e2cfee2f32c19dea0f1cfab8db781"
SYNC = b"\x00" + b"\xff" * 10 + b"\x00"


def main(image):
    f = open(image, "rb")
    raw = f.read(12) == SYNC
    size, head = (2352, 24) if raw else (2048, 0)

    def read(lba, length):
        out = bytearray()
        for i in range((length + 2047) // 2048):
            f.seek((lba + i) * size + head)
            out += f.read(2048)
        return bytes(out[:length])

    pvd = read(16, 2048)
    if pvd[1:6] != b"CD001":
        sys.exit("not an ISO9660 disc image: " + image)
    files = []

    def walk(lba, length, prefix):
        data = read(lba, length)
        p = 0
        while p < len(data):
            n = data[p]
            if n == 0:
                p = (p // 2048 + 1) * 2048
                continue
            rec = data[p:p + n]
            p += n
            name = rec[33:33 + rec[32]]
            if name in (b"\x00", b"\x01"):
                continue
            lba2, len2 = struct.unpack_from("<I", rec, 2)[0], struct.unpack_from("<I", rec, 10)[0]
            name = name.decode("ascii").split(";")[0]
            if rec[25] & 2:
                walk(lba2, len2, prefix + name + "/")
            else:
                files.append((prefix + name, lba2, len2))

    root = pvd[156:190]
    walk(struct.unpack_from("<I", root, 2)[0], struct.unpack_from("<I", root, 10)[0], "")
    elf = [x for x in files if x[0] == ELF_NAME]
    if not elf:
        sys.exit("this disc has no %s: only Time Crisis: Crisis Zone (USA) is supported" % ELF_NAME)
    sha = hashlib.sha1(read(elf[0][1], elf[0][2])).hexdigest()
    if sha != ELF_SHA1:
        sys.exit("%s has SHA-1 %s, expected %s" % (ELF_NAME, sha, ELF_SHA1))

    disc = os.path.join(ROOT, "build", "disc")
    # Crisis Zone: DUMMY.000-002 (1 GB each) only push the data to the outer, faster part of the DVD; never read.
    skipped = [x for x in files if x[0].upper().startswith("DUMMY.")]
    files = [x for x in files if x not in skipped]
    for name, lba, length in skipped:
        print("%11d  %s (padding, not extracted)" % (length, name))
    for name, lba, length in files:
        dst = os.path.join(disc, *name.split("/"))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        with open(dst, "wb") as out:
            left, at = length, lba
            while left > 0:
                chunk = min(left, 2048 * 512)
                out.write(read(at, chunk))
                left -= chunk
                at += 512
        print("%11d  %s" % (length, name))
    os.makedirs(os.path.join(ROOT, "build", "elf"), exist_ok=True)
    with open(os.path.join(ROOT, "build", "elf", ELF_NAME), "wb") as out:
        out.write(read(elf[0][1], elf[0][2]))
    print("extracted %d files to build/disc; %s SHA-1 ok" % (len(files), ELF_NAME))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
