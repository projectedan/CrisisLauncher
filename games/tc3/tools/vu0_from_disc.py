r"""The VU0 programs (generated/vu0/tc3_vu0_hot.inc) from the player's own disc, for the game code DLL built on the
player's PC (build from disc, 2026-11-26).

tools/generate_vu0.py makes them from code images captured in a run of the game (logs/vu0_*.bin), which a player's
PC does not have. Every generated program's bytes are in the game's executable (Time Crisis II and 3, 2026-11-26:
each found exactly once), so config/vu0_programs.json lists, for each program the generator made, where its bytes
are in the executable, their hash and the generator's own numbers; from the executable alone this makes the same
file, byte for byte (the --make-list run checks that before it writes the list). No bytes of the game are in the
list.
    python -I tools/vu0_from_disc.py               generated/vu0/tc3_vu0_hot.inc from the executable and the list
    python -I tools/vu0_from_disc.py --make-list   the list, from the current generated file, the captured images
                                                   and the executable (development tree only)
"""
import importlib.util, json, re, sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
LIST = root / 'config' / 'vu0_programs.json'
OUT = root / 'generated' / 'vu0' / 'tc3_vu0_hot.inc'
ROW = re.compile(r'\{(\d+)u, (\d+)u, (\d+)u, (\d+)u, (\d+)ull, &(\w+)\},')


def elf_path():
    toml = next((p for p in sorted((root / 'config').glob('*.toml')) if p.name != 'overrides.toml'), None)
    m = re.search(r'(?m)^input\s*=\s*"([^"]+)"', toml.read_text(encoding='utf-8')) if toml else None
    if not m:
        sys.exit('no executable named in config/*.toml (input = ...)')
    return root / m.group(1)


def compiler():
    spec = importlib.util.spec_from_file_location('vu0gen', root / 'third_party' / 'vu0_codegen' / 'vu0native.py')
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def fnv(b):
    h = 0xcbf29ce484222325
    for x in b:
        h = ((h ^ x) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


def generate(programs, elf):
    """The file's text, as tools/generate_vu0.py writes it, for these programs (their bytes from the executable)."""
    m = compiler()
    out, table = ['// Generated from player microcode. Never commit.'], []
    for p in programs:
        code = bytearray(4096)
        piece = elf[p['elf_offset']:p['elf_offset'] + p['length']]
        if fnv(piece) != p['hash']:
            raise SystemExit('%s: the executable has other bytes there (not the supported release?)' % p['name'])
        code[p['start']:p['start'] + p['length']] = piece
        c = m.Compiler(bytes(code), p['entry'])
        name, lo, length, h, fn = c.run()
        cycles = 256 if c.branched else c.total
        if (lo, length, h, cycles) != (p['start'], p['length'], p['hash'], p['cycles']):
            raise SystemExit('%s: the generator made another program from these bytes' % p['name'])
        fn = [re.sub(r'\b%s\b' % re.escape(name), p['name'], line) for line in fn]
        out += fn + ['']
        table.append('    {%du, %du, %du, %du, %dull, &%s},' % (p['entry'], lo, length, cycles, h, p['name']))
    out += ['struct HotProgram {uint32_t pc,start,length,cycles;uint64_t hash;void (*fn)(VU1State&,uint8_t*);};',
            'const HotProgram kHotPrograms[]={'] + table + ['};']
    return '\n'.join(out) + '\n'


def make_list():
    elf = elf_path().read_bytes()
    text = OUT.read_text(encoding='utf-8')
    images = sorted((root / 'logs').glob('vu0_code_*.bin')) + sorted((root / 'logs').glob('vu0_miss_*.bin')) + \
        sorted((root / 'logs').glob('vu0_profile_code.bin'))
    programs = []
    for entry, start, length, cycles, h, name in ROW.findall(text):
        entry, start, length, cycles, h = int(entry), int(start), int(length), int(cycles), int(h)
        piece = next((img.read_bytes()[start:start + length] for img in images
                      if fnv(img.read_bytes()[start:start + length]) == h), None)
        if piece is None:
            sys.exit('%s: no captured image has its bytes' % name)
        at = [mt.start() for mt in re.finditer(re.escape(piece), elf)]
        if len(at) != 1:
            sys.exit('%s: its bytes are in the executable %d times' % (name, len(at)))
        programs.append({'name': name, 'entry': entry, 'start': start, 'length': length, 'cycles': cycles, 'hash': h,
                         'elf_offset': at[0]})
    again = generate(programs, elf)
    if again != text.replace('\r\n', '\n'):
        sys.exit('the list does not give back the same file: not written')
    LIST.write_text(json.dumps({'about': 'tools/vu0_from_disc.py: where each VU0 program is in the executable',
                                'programs': programs}, indent=1) + '\n', encoding='utf-8')
    print('%d programs; the list gives back the same file byte for byte: %s' % (len(programs), LIST))


def from_disc():
    if not LIST.is_file():
        print('no VU0 programs for this game (%s): nothing to do' % LIST.name)
        return
    programs = json.loads(LIST.read_text(encoding='utf-8'))['programs']
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text(generate(programs, elf_path().read_bytes()))  # text mode: the line endings generate_vu0.py writes
    print('%d VU0 programs written to %s' % (len(programs), OUT.relative_to(root)))


if __name__ == '__main__':
    make_list() if '--make-list' in sys.argv else from_disc()
