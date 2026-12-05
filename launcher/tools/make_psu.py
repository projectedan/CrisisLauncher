"""Packs a save folder into a .psu file, for tools\\test_import_save.ps1 (a stand-in: written from the format's
description in mymc's ps2save.py, not taken from a real card).

    python -I tools\\make_psu.py <save folder> <out.psu>

A .psu is the memory card's 512-byte directory entries one after another: the folder, ".", "..", then each file's
entry followed by its data filled up to a multiple of 1024. Entry: "<HHL8sLL8sL28x448s" = mode, unused, length,
created, cluster, dir entry, modified, attributes, name."""
import os, struct, sys

DIR, FILE = 0x8427, 0x8497


def entry(mode, length, name):
    return struct.pack('<HHL8sLL8sL28x448s', mode, 0, length, b'\0' * 8, 0, 0, b'\0' * 8, 0, name.encode('ascii'))


def main():
    folder, out = sys.argv[1], sys.argv[2]
    names = sorted(os.listdir(folder))
    data = entry(DIR, len(names) + 2, os.path.basename(folder.rstrip('\\/'))) + entry(DIR, 0, '.') + entry(DIR, 0, '..')
    for n in names:
        body = open(os.path.join(folder, n), 'rb').read()
        data += entry(FILE, len(body), n) + body + b'\0' * (-len(body) % 1024)
    open(out, 'wb').write(data)
    print(out, len(data), 'bytes')


if __name__ == '__main__':
    main()
