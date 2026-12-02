#!/usr/bin/env python3
"""Save the image uploads of a VIF1 chain dump (logs/incidents/*_chain_*.bin, TC3_VIF1_CHAIN_DUMP) as BMP files.

Walks the VIF codes; for every DIRECT / DIRECTHL it follows the GIF tags inside, remembering BITBLTBUF and TRXREG,
and writes each IMAGE transfer's pixels (32-bit, 24-bit and 8-bit greyscale for indexed data) to
<out prefix>_<n>_dbp<addr>_<w>x<h>.bmp. Image data may arrive in a later DIRECT than its tag.

    python -I tools/vif1_chain_images.py <chain.bin> <out prefix>
"""
import struct
import sys


def bmp(path, w, h, rgba):
    row = w * 4
    head = struct.pack("<2sIHHI", b"BM", 54 + len(rgba), 0, 0, 54) + struct.pack("<IiiHHIIiiII", 40, w, -h, 1, 32, 0, len(rgba), 0, 0, 0, 0)
    out = bytearray(len(rgba))
    out[0::4] = rgba[2::4]; out[1::4] = rgba[1::4]; out[2::4] = rgba[0::4]
    out[3::4] = bytes(min(255, a * 2) for a in rgba[3::4])
    open(path, "wb").write(head + bytes(out))


def main(path, prefix):
    data = open(path, "rb").read()
    pos, n = 0, len(data)
    bitblt, trxreg, pending, saved = 0, 0, None, 0
    summary = []
    while pos + 4 <= n:
        code, = struct.unpack_from("<I", data, pos)
        cmd, num, imm = (code >> 24) & 0x7F, (code >> 16) & 0xFF, code & 0xFFFF
        pos += 4
        if cmd in (0x50, 0x51):
            qw = imm or 65536
            body = data[pos:pos + qw * 16]
            pos += qw * 16
            at = 0
            while at + 16 <= len(body):
                if pending is not None and pending[0] > 0:
                    take = min(pending[0], len(body) - at)
                    pending[1] += body[at:at + take]
                    pending[0] -= take
                    at += take
                    if pending[0] == 0:
                        dbp, dpsm, w, h, pix = pending[2], pending[3], pending[4], pending[5], bytes(pending[1])
                        summary.append((dbp, dpsm, w, h, len(pix)))
                        if dpsm == 0 and len(pix) >= w * h * 4:
                            bmp("%s_%02d_dbp%04x_%dx%d.bmp" % (prefix, saved, dbp, w, h), w, h, pix[:w * h * 4])
                            saved += 1
                        pending = None
                    continue
                lo, hi = struct.unpack_from("<QQ", body, at)
                at += 16
                nloop, flg, nreg = lo & 0x7FFF, (lo >> 58) & 3, ((lo >> 60) & 15) or 16
                if flg == 0:
                    for i in range(nloop * nreg):
                        if at + 16 > len(body):
                            break
                        reg = (hi >> (4 * (i % nreg))) & 15
                        d0, d1 = struct.unpack_from("<QQ", body, at)
                        at += 16
                        if reg == 0xE:
                            if d1 & 0xFF == 0x50: bitblt = d0
                            elif d1 & 0xFF == 0x52: trxreg = d0
                elif flg == 1:
                    at += ((nloop * nreg + 1) // 2) * 16
                else:
                    pending = [nloop * 16, bytearray(), (bitblt >> 32) & 0x3FFF, (bitblt >> 56) & 0x3F,
                               trxreg & 0xFFF, (trxreg >> 32) & 0xFFF]
        elif cmd == 0x30 or cmd == 0x31:
            pos += 16
        elif cmd == 0x20:
            pos += 4
        elif cmd == 0x4A:
            pos += (num or 256) * 8
        elif cmd & 0x60 == 0x60:
            vn, vl = (cmd >> 2) & 3, cmd & 3
            size = ((num or 256) * ((32 >> vl) * (vn + 1)) // 8) if vl != 3 else (num or 256) * 2
            pos += (size + 3) & ~3
    for i, (dbp, dpsm, w, h, size) in enumerate(summary):
        print("upload %2d: dbp 0x%04x psm 0x%02x %dx%d, %d bytes" % (i, dbp, dpsm, w, h, size))
    print("%d uploads, %d saved as BMP" % (len(summary), saved))


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
