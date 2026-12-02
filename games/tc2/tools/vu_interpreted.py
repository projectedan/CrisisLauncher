# Reads logs\vu_interpreted_profile.txt (TC3_VU_INTERPRETED_PROFILE=1: the VU pairs that ran in the interpreter,
# with counts) and lists them by address with their names, marking the instructions that read the MAC / status flags.
# Usage: python -I tools\vu_interpreted.py [file] [--flags]   (--flags: only the flag readers and the pairs before each)
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'third_party', 'vu1_codegen'))
import vu1_recomp as R

FLAG_OPS = {0x14: 'FSEQ', 0x16: 'FSAND', 0x17: 'FSOR', 0x18: 'FMEQ', 0x1A: 'FMAND', 0x1B: 'FMOR'}


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    path = args[0] if args else os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'logs', 'vu_interpreted_profile.txt')
    rows = {}
    for line in open(path):
        unit, pc, upper, lower, compiled, flags, count = line.split()
        if unit != '1':
            continue
        key = (int(pc, 16), int(upper, 16), int(lower, 16))
        rows[key] = rows.get(key, 0) + int(count)
    ordered = sorted(rows.items())
    only_flags = '--flags' in sys.argv
    flag_at = [i for i, ((pc, upper, lower), _) in enumerate(ordered)
               if not (upper & 0x80000000) and ((lower >> 25) & 0x7F) in FLAG_OPS]
    show = set(range(len(ordered)))
    if only_flags:
        show = set()
        for i in flag_at:
            show.update(range(max(i - 8, 0), min(i + 3, len(ordered))))
    last = None
    for i, ((pc, upper, lower), count) in enumerate(ordered):
        if i not in show:
            continue
        if last is not None and i != last + 1:
            print('   ...')
        last = i
        try:
            up = R.upper_name(upper)
        except Exception:
            up = '%08x' % upper
        try:
            lo = 'LOI' if upper & 0x80000000 else R.lower_name(lower)
        except Exception:
            lo = '%08x' % lower
        mark = '  <<< reads flags' if i in flag_at else ''
        print('%04x  %10d  %08x %08x  %-10s %-10s fs=%2d ft=%2d fd=%2d dest=%x | lower rs=%2d rt=%2d imm=%03x%s' % (
            pc, count, upper, lower, up, lo, (upper >> 11) & 31, (upper >> 16) & 31, (upper >> 6) & 31, (upper >> 21) & 15,
            (lower >> 11) & 15, (lower >> 16) & 15, lower & 0x7FF, mark))
    print('%d pairs, %d interpreted in all, %d flag readers' % (len(ordered), sum(rows.values()), len(flag_at)))


main()
