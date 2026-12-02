#!/usr/bin/env python3
"""Build config/cz.toml for ps2_recomp from the two analysis passes (after gta-vcs-recomp's make_config.py).

- Ghidra (tools/ghidra_export.bat): function boundaries and the kernel syscall wrappers' names.
- ps2_analyzer: Sony SDK library identification (stubs, entry points), MMIO access sites and jump tables.
- config/overrides.toml: our own changes on top (stubs added or dropped, instruction patches, skips).

Rules:
- Where both name a function, Ghidra's syscall wrappers win (the analyzer can put the name on the C wrapper around
  the syscall, and stubbing that would skip game-side bookkeeping).
- No stub is bound to a runtime handler that is only TODO_NAMED (it throws when called): the game's own copy is
  recompiled instead.
- The analyzer's instruction patches are NOT used. On Time Crisis 3 all 55 were ordinary stores (`sw`) it took for
  self-modifying code, one inside sceCdSearchFile; turning them into nops would break the game. Patches come only
  from overrides.toml.
- Jump tables whose targets fall outside the code are dropped (four "tables" at 0x3C0000 held small numbers).
- Ghidra's label records (entry_*, caseD_*, ...) inside a function are dropped from the function map: ps2_recomp
  finds the internal entry points it needs, and recompiling them as functions duplicates code (gta-vcs-recomp: 67k
  files). Label records that no function covers are kept: they are code on their own (TC3 boot stopped at one).

    python -I tools/make_config.py ghidra/export/cz.toml build/analyzer/analyzer.toml
"""
import bisect
import glob
import os
import re
import sys
import tomllib

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
CONFIG_OUT = os.path.join(ROOT, "config", "cz.toml")
CSV_OUT = os.path.join(ROOT, "config", "functions.csv")
OVERRIDES = os.path.join(ROOT, "config", "overrides.toml")
RUNTIME_KERNEL = os.path.join(ROOT, "third_party", "PS2Recomp", "ps2xRuntime", "src", "lib", "Kernel")
LABEL_PREFIXES = ("entry_", "caseD_", "default", "LAB_", "switchD_")


def selectors(lst):
    out = {}
    for sel in lst:
        name, _, addr = sel.partition("@")
        if addr:
            out[int(addr, 16)] = name
    return out


def q(s):
    return '"' + s.replace("\\", "\\\\") + '"'


def filter_csv(src, not_code):
    rows, labels = [], []
    with open(src, encoding="utf-8") as f:
        header = f.readline()
        for line in f:
            if line.split(",")[0] in not_code:
                continue
            (labels if line.startswith(LABEL_PREFIXES) else rows).append(line)
    # A label record that no function covers is real code standing on its own (TC3: 939 of them, e.g.
    # entry_001009bc, which boot jumps to); keep those as functions, the rest are branch targets inside functions.
    rows.sort(key=lambda line: int(line.split(",")[1], 16))
    rows, outside = drop_outside_text(rows)
    labels, outside_labels = drop_outside_text(labels)
    outside += outside_labels
    rows, clamped = clamp_far_ends(rows)   # before the label test: a far end would swallow the labels after it
    spans = sorted((int(r.split(",")[1], 16), int(r.split(",")[2], 16)) for r in rows)
    starts = [s for s, _ in spans]
    kept_labels = 0
    for line in sorted(labels, key=lambda l: int(l.split(",")[1], 16)):
        s, e = int(line.split(",")[1], 16), int(line.split(",")[2], 16)
        i = bisect.bisect_right(starts, s) - 1
        if i >= 0 and spans[i][0] <= s < spans[i][1]:
            continue
        rows.append(line)
        spans.insert(i + 1, (s, e))
        starts.insert(i + 1, s)
        kept_labels += 1
    dropped = len(labels) - kept_labels
    rows.sort(key=lambda line: int(line.split(",")[1], 16))
    print("dropped %d records outside .text (data and VU code Ghidra labelled as executable); "
          "%d functions cut back to the next function's start (a far tail-jump target counted as their body)"
          % (outside, clamped))
    rows, merged_entries = merge_split_loops(rows)
    rows, slot_merges = merge_delay_slot_splits(rows)
    print("%d records that began in a branch's delay slot merged into the record before them" % slot_merges)
    with open(CSV_OUT, "w", newline="\n", encoding="utf-8") as out:
        out.write(header)
        out.writelines(rows)
    starts = [int(r.split(",")[1], 16) for r in rows]
    ends = [int(r.split(",")[2], 16) for r in rows]
    print("wrote config/functions.csv: %d functions, %d of them label records outside any function "
          "(%d label records inside functions dropped); %d split loops merged" % (
              len(rows), kept_labels, dropped, len(merged_entries)))
    return min(starts), max(ends), merged_entries


def text_range():
    """Start and end of the executable's .text section (None if it has no section named .text)."""
    import struct
    data = open(os.path.join(ROOT, "build", "elf", "SLUS_209.27"), "rb").read()
    shoff, = struct.unpack_from("<I", data, 32)
    shentsize, shnum, shstr = struct.unpack_from("<HHH", data, 46)
    secs = [struct.unpack_from("<10I", data, shoff + i * shentsize) for i in range(shnum)]
    names = secs[shstr][4]
    for s in secs:
        if data[names + s[0]:names + s[0] + 6] == b".text\0":
            return s[3], s[3] + s[5]
    return None


def code_ranges():
    """[(start, end)] where the executable's code is: its .text section, or, for an executable without section names
    (Crisis Zone: one unnamed section over the whole segment), config/overrides.toml's code_ranges ("0xSTART-0xEND"
    strings). None if neither is known."""
    rng = text_range()
    if rng:
        return [rng]
    try:
        ov = tomllib.load(open(OVERRIDES, "rb"))
    except FileNotFoundError:
        return None
    out = []
    for item in ov.get("code_ranges", []):
        lo, _, hi = item.partition("-")
        out.append((int(lo, 16), int(hi, 16)))
    return out or None


def in_code(addr, ranges):
    return ranges is None or any(lo <= addr < hi for lo, hi in ranges)


def drop_outside_text(rows):
    """Time Crisis II's one program segment is read/write/execute, so Ghidra exports labels in .data, .vutext and
    .rodata as executable (first recompile: a 222 KB "function" at 0x445DD8). Keep only records that start in the
    code (code_ranges: .text, or the ranges given in config/overrides.toml)."""
    ranges = code_ranges()
    if not ranges:
        return rows, 0
    kept = [r for r in rows if in_code(int(r.split(",")[1], 16), ranges)]
    return kept, len(rows) - len(kept)


def clamp_far_ends(rows):
    """Ghidra's End is the highest address of a function's body, and the body can include the target of a tail
    jump far away: FUN_0013de80 is `lui; addiu; j 0x2AB9B0; sw` (16 bytes) with End 0x2AB9B8 and Size 24, and the
    recompiler then emitted everything in between as one 117 MB function. Where End - Start is more than Size and
    the range runs into the next record, the function ends at the next record's start."""
    out, clamped = [], 0
    for i, line in enumerate(rows):
        name, start, end, size = line.rstrip("\r\n").split(",")[:4]
        s, e = int(start, 16), int(end, 16)
        if i + 1 < len(rows):
            nxt = int(rows[i + 1].split(",")[1], 16)
            if e - s > int(size) and nxt < e:
                e = nxt
                line = "%s,0x%08X,0x%08X,%d\n" % (name, s, e, e - s)
                clamped += 1
        out.append(line)
    return out, clamped


def merge_split_loops(rows):
    """Merge loops Ghidra cut into pieces.

    A while-loop compiles to `b test; nop; body...; test: bnez body`. Ghidra takes the leading branch for a thunk
    (thunk_FUN_<test function>) and splits the rest at the labels, so every pass through the loop went through the
    runtime's address lookup (TC3's delay loop at 0x16B440 made the opening movie run in slow motion). A thunk whose
    target starts at most 0x20 bytes after its own end is merged with everything up to the end of that target into
    one function; the merged-away starts stay registered as entry points (returned) in case anything calls them.
    """
    parsed = [(line.split(",")[0], int(line.split(",")[1], 16), int(line.split(",")[2], 16)) for line in rows]
    by_start = {s: (n, s, e) for n, s, e in parsed}
    remove, add, entries = set(), [], []
    for n, s, e in parsed:
        if not n.startswith("thunk_FUN_") or s in remove:
            continue
        try:
            target = int(n.rsplit("_", 1)[1], 16)
        except ValueError:
            continue
        if not (e <= target <= e + 0x20) or target not in by_start:
            continue
        end = by_start[target][2]
        pieces = [p for p in parsed if s <= p[1] < end]
        if any(p[2] > end for p in pieces):
            continue
        for p in pieces:
            remove.add(p[1])
            if p[1] != s:
                entries.append("%s@0x%08X" % (p[0], p[1]))
        add.append("FUN_%08x,0x%08X,0x%08X,%d\n" % (s, s, end, end - s))
    out = [line for line in rows if int(line.split(",")[1], 16) not in remove] + add
    out.sort(key=lambda line: int(line.split(",")[1], 16))
    return out, entries


def merge_delay_slot_splits(rows):
    """Merge a record that begins in a branch's delay slot into the record that ends there.

    Ghidra's label records in code it never analysed can cut a function between a branch and its delay slot
    (Time Crisis II: entry_001a3fc0 ends at 0x1A4000 with `beqz` at 0x1A3FFC, entry_001a4000 begins with its delay
    slot). ps2_recomp then drops the delay-slot instruction and leaves with pc = 0x1A4004, which is no entry point:
    the first stage froze at "missing-target ... EE scheduler ... pc=0x1a4004". tools/delay_slot_splits.py lists
    them (one in this game)."""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from delay_slot_splits import has_delay_slot
    from elfpeek import load_segments, word
    data, segs = load_segments(os.path.join(ROOT, "build", "elf", "SLUS_209.27"))
    out, merges = [], 0
    for line in rows:
        name, start, end = line.split(",")[0], int(line.split(",")[1], 16), int(line.split(",")[2], 16)
        if out:
            pname, pstart, pend = out[-1].split(",")[0], int(out[-1].split(",")[1], 16), int(out[-1].split(",")[2], 16)
            if pend == start and has_delay_slot(word(data, segs, start - 4)):
                out[-1] = "%s,0x%08X,0x%08X,%d\n" % (pname, pstart, end, end - pstart)
                merges += 1
                continue
        out.append(line)
    return out, merges


def todo_handlers():
    """Runtime stub handlers whose body is only TODO_NAMED (they throw when called)."""
    todo = set()
    for f in glob.glob(os.path.join(RUNTIME_KERNEL, "**", "*.cpp"), recursive=True):
        src = open(f, encoding="utf-8", errors="replace").read()
        for m in re.finditer(r"void\s+(\w+)\s*\(uint8_t\s*\*\s*rdram[^)]*\)\s*\{(.*?)\n    \}", src, re.S):
            body = m.group(2)
            if "TODO_NAMED" in body and body.count(";") <= 2:
                todo.add(m.group(1))
    return todo


def main(ghidra_toml, analyzer_toml):
    g = tomllib.load(open(ghidra_toml, "rb"))
    try:
        ov = tomllib.load(open(OVERRIDES, "rb"))
    except FileNotFoundError:
        ov = {}
    code_lo, code_hi, merged_entries = filter_csv(g["general"]["ghidra_output"], set(ov.get("not_code", [])))
    a = tomllib.load(open(analyzer_toml, "rb"))

    gstubs = selectors(g["general"].get("stubs", []))
    astubs = selectors(a["general"].get("stubs", []))
    gnames = set(gstubs.values())

    stubs, dropped = dict(gstubs), []
    for addr, name in astubs.items():
        if addr in stubs:
            continue
        if name in gnames:
            dropped.append("%s@0x%08X (Ghidra has this name elsewhere)" % (name, addr))
            continue
        stubs[addr] = name
    todo = todo_handlers()
    for addr, name in sorted(stubs.items()):
        if name in todo or name.lstrip("_") in todo:
            dropped.append("%s@0x%08X (runtime handler is TODO)" % (name, addr))
            del stubs[addr]
    for sel in ov.get("drop_stubs", []):
        name, _, addr = sel.partition("@")
        if stubs.pop(int(addr, 16), None) is not None:
            dropped.append("%s (overrides.toml)" % sel)
    for sel in ov.get("stubs", []):
        name, _, addr = sel.partition("@")
        stubs[int(addr, 16)] = name

    # Functions Ghidra lumped into others or left in gaps (reached only through pointers): see
    # tools/find_packed_functions.py. Without an entry point the game stops at a missing-target indirect call.
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from find_packed_functions import find as find_packed
    packed = ["packed_%08x@0x%08X" % (addr, addr)
              for addr, _ in find_packed(os.path.join(ROOT, "build", "elf", "SLUS_209.27"), CSV_OUT)]
    print("found %d functions hidden inside others or in gaps (tools/find_packed_functions.py)" % len(packed))

    # Entry points found by the tools are kept only inside the code (code_ranges); those given by hand always are.
    ranges = code_ranges()
    found = set(a["general"].get("entry_points", [])) | set(merged_entries) | set(packed)
    outside = sorted(e for e in found if not in_code(int(e.partition("@")[2] or e, 16), ranges))
    if outside:
        print("dropped %d entry points outside the code: %s" % (len(outside), ", ".join(outside[:8])))
    entry_points = sorted((found - set(outside)) | set(ov.get("entry_points", [])))
    skip = sorted(set(ov.get("skip", [])))

    lines = [
        "# Generated by tools/make_config.py - edit config/overrides.toml instead.",
        "[general]",
        "input = " + q("build/elf/SLUS_209.27"),
        "output = " + q("generated/ee"),
        "ghidra_output = " + q("config/functions.csv"),
        "single_file_output = false",
        "output_worker_threads = 0",
        "patch_syscalls = false",
        "patch_cop0 = true",
        "patch_cache = true",
        "stubs = [",
    ]
    lines += ["  %s," % q("%s@0x%08X" % (n, addr)) for addr, n in sorted(stubs.items())]
    lines += ["]", "entry_points = ["]
    lines += ["  %s," % q(e) for e in entry_points]
    lines += ["]", "skip = ["]
    lines += ["  %s," % q(e) for e in skip]
    lines += ["]", ""]

    if a.get("mmio"):
        lines.append("[mmio]")
        for k, v in sorted(a["mmio"].items(), key=lambda kv: int(kv[0], 16)):
            lines.append("%s = %s" % (q(k), q(v)))
        lines.append("")

    if ov.get("patches"):
        lines.append("[patches]")
        lines.append("instructions = [")
        for p in ov["patches"]:
            lines.append("  { address = %s, value = %s }," % (q(p["address"]), q(p["value"])))
        lines.append("]")
        lines.append("")

    kept_tables = 0
    for t in a.get("jump_tables", {}).get("table", []):
        targets = [int(e["target"], 16) for e in t["entries"]]
        if not all(code_lo <= x < code_hi for x in targets):
            dropped.append("jump table at %s (targets outside the code)" % t["address"])
            continue
        kept_tables += 1
        lines.append("[[jump_tables.table]]")
        lines.append("address = %s" % q(t["address"]))
        lines.append("entries = [")
        for e in t["entries"]:
            lines.append("  { index = %d, target = %s }," % (e["index"], q(e["target"])))
        lines.append("]")
        lines.append("")

    with open(CONFIG_OUT, "w", newline="\n", encoding="utf-8") as f:
        f.write("\n".join(lines))
    print("wrote config/cz.toml: %d stubs, %d entry points, %d skips, %d patches, %d jump tables, %d MMIO sites"
          % (len(stubs), len(entry_points), len(skip), len(ov.get("patches", [])), kept_tables, len(a.get("mmio", {}))))
    print("not used (%d): %d analyzer instruction patches (see the docstring)" % (
        len(dropped), len(a.get("patches", {}).get("instructions", []))))
    for d in dropped:
        print("  dropped", d)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
