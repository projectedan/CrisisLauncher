#!/usr/bin/env python3
"""Nearest exported name for an offset in a Windows DLL (reads the export table from disk; no symbols needed).

    python -I tools/dllsym.py ntdll.dll 0xa1e54 [0x...]
"""
import os
import struct
import sys


def exports(path):
    d = open(path, "rb").read()
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    nsec = struct.unpack_from("<H", d, pe + 6)[0]
    opt = pe + 24
    magic = struct.unpack_from("<H", d, opt)[0]
    ddir = opt + (112 if magic == 0x20B else 96)
    exp_rva = struct.unpack_from("<I", d, ddir)[0]
    secs = []
    sec = opt + struct.unpack_from("<H", d, pe + 20)[0]
    for i in range(nsec):
        vs, va, raw_sz, raw = struct.unpack_from("<IIII", d, sec + i * 40 + 8)
        secs.append((va, max(vs, raw_sz), raw))

    def off(rva):
        for va, sz, raw in secs:
            if va <= rva < va + sz:
                return raw + rva - va
        raise ValueError(hex(rva))

    e = off(exp_rva)
    nfunc, nname, afunc, aname, aord = struct.unpack_from("<IIIII", d, e + 20)
    funcs = [struct.unpack_from("<I", d, off(afunc) + 4 * i)[0] for i in range(nfunc)]
    out = []
    for i in range(nname):
        name_rva = struct.unpack_from("<I", d, off(aname) + 4 * i)[0]
        ordinal = struct.unpack_from("<H", d, off(aord) + 2 * i)[0]
        name = d[off(name_rva):].split(b"\0")[0].decode()
        out.append((funcs[ordinal], name))
    out.sort()
    return out


def main():
    dll = sys.argv[1]
    path = dll if os.path.isabs(dll) else os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", dll)
    ex = exports(path)
    for a in sys.argv[2:]:
        rva = int(a, 16)
        best = max((e for e in ex if e[0] <= rva), default=None)
        print("%s+%s -> %s+0x%x" % (dll, a, best[1], rva - best[0]) if best else "%s+%s -> ?" % (dll, a))


if __name__ == "__main__":
    main()
