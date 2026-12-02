"""The MIPS listing of an IOP module (.IRX), with calls to its import stubs named library:ordinal.
Addresses are offsets from the module's load base (relocations are not applied).
   python tools/irx_asm.py <module.irx> > listing.txt"""
import struct, sys
import capstone

d = open(sys.argv[1], 'rb').read()
shoff, = struct.unpack_from('<I', d, 0x20)
shentsize, shnum, shstrndx = struct.unpack_from('<HHH', d, 0x2E)
secs = [struct.unpack_from('<IIIIIIIIII', d, shoff + i * shentsize) for i in range(shnum)]
strtab = secs[shstrndx]
def sname(off):
    s = strtab[4] + off
    return d[s:d.index(b'\0', s)].decode()
text = next(s for s in secs if sname(s[0]) == '.text')
addr, off, size = text[3], text[4], text[5]
code = d[off:off + size]

stubs = {}
i = 0
while i + 20 <= len(code):
    if struct.unpack_from('<I', code, i)[0] == 0x41E00000:
        name = code[i + 12:i + 20].rstrip(b'\0').decode('ascii', 'replace')
        j = i + 20
        while j + 8 <= len(code) and struct.unpack_from('<I', code, j)[0] == 0x03E00008:
            stubs[addr + j] = f'{name}:{struct.unpack_from("<I", code, j + 4)[0] & 0xFFFF}'
            j += 8
        i = j
    else:
        i += 4

md = capstone.Cs(capstone.CS_ARCH_MIPS, capstone.CS_MODE_MIPS32 + capstone.CS_MODE_LITTLE_ENDIAN)
for at in range(0, len(code) - 3, 4):
    word, = struct.unpack_from('<I', code, at)
    ins = next(md.disasm(code[at:at + 4], addr + at), None)
    line = f'{ins.mnemonic} {ins.op_str}' if ins else f'.word {word:#010x}'
    if word >> 26 == 3:
        target = (word & 0x03FFFFFF) << 2
        line += f'    ; {stubs.get(target, "")}'
    if addr + at in stubs:
        line += f'    ; stub {stubs[addr + at]}'
    print(f'{addr + at:05x} {line}')
