r"""Splits one generated VU1 file (third_party/vu1_codegen/vu1_recomp.py output, e.g. tc3_vu1_compiled.cpp) into parts
that compile on their own, so the player's PC compiles them in parallel: today one file is one translation unit of
up to 2 million lines, 9 minutes on one core.

[cz-recomp] 2026-11-26 (build from disc). The generated file is: a prologue (includes, the float_control pragma,
macros, declarations), then `namespace {` holding the programs' functions (static) and their tables (code, entry
functions, pair shapes), the pieces lists and the registrar, then an epilogue (#undef, pragma pop). Each part gets
the prologue, declarations of every function, a share of the functions (in their order, whole), and the epilogue;
one more part gets the tables, the registrar and everything else after the functions, in their order. The functions
lose `static` and the namespace gets a name (with `using namespace` after it, as an anonymous one has), so the tables
can reach functions in other parts. The function bodies are not touched: the same code, compiled with the same
switches, one function at a time either way.

    python -I split_vu1.py <generated .cpp> <output folder> <namespace name> [lines per part, default 30000]
Prints the parts written. Writes only into the output folder (its old parts of this name are removed first)."""
import re, sys
from pathlib import Path

source, out, ns = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3]
target = int(sys.argv[4]) if len(sys.argv) > 4 else 30000
if not re.fullmatch(r'[A-Za-z_]\w*', ns):
    sys.exit('namespace name must be an identifier')
text = source.read_text(encoding='utf-8')
lines = text.splitlines(keepends=True)

# The anonymous namespace: `namespace` then `{` on the next line, both at column 0.
ns_at = next((i for i, l in enumerate(lines) if l.rstrip() == 'namespace' and lines[i + 1].rstrip() == '{'), None)
if ns_at is None:
    sys.exit('no top-level anonymous namespace in ' + str(source))
prologue = lines[:ns_at]
# The epilogue: from the first `#undef VU1C_EXIT` at column 0 after the namespace to the end.
epi_at = next((i for i in range(ns_at, len(lines)) if lines[i].startswith('#undef VU1C_EXIT')), None)
if epi_at is None:
    sys.exit('no epilogue (#undef VU1C_EXIT) in ' + str(source))
epilogue = lines[epi_at:]

# Top-level items inside the namespace start at column 0 with one of these; a function item is a static function.
item_start = re.compile(r'(static |const |struct |bool |int |uint\w+ |extern )')
fn_start = re.compile(r'static ((?:Vu1CompiledResult|Vu1CompiledFn)\s+(\w+)\s*\([^()]*\))')
items = []  # [kind, first line, lines]
for i in range(ns_at + 2, epi_at):
    line = lines[i]
    if item_start.match(line):
        items.append(['fn' if fn_start.match(line) else 'data', i, []])
    if not items:
        if line.strip():
            sys.exit('text before the first item in the namespace, line %d: %s' % (i + 1, line.strip()[:80]))
        continue
    items[-1][2].append(line)

# Anything else at column 0 would mean the generator's layout changed: stop rather than guess.
known_data = re.compile(r'(const (uint32_t|Vu1CompiledFn|Vu1PairShape|Vu1CompiledPiece) vu1c_\w+\[\] = \{'
                        r'|struct Vu1CompiledRegistrar\w*\s*$|bool vu1c_tracked_registered = false;'
                        r'|bool vu1CompiledTracksMemory\(\))')
for kind, at, body in items:
    if kind == 'data' and not known_data.match(body[0]):
        sys.exit('unexpected top-level item at line %d: %s' % (at + 1, body[0].strip()[:100]))

functions = [it for it in items if it[0] == 'fn']
# Every function must come before every table: the parts keep the functions' order and put the rest after them.
last_fn = max(i for i, it in enumerate(items) if it[0] == 'fn')
decls = []
for it in functions:
    m = fn_start.match(it[2][0])
    decls.append(m.group(1) + ';\n')
    it[2][0] = it[2][0][len('static '):]  # external linkage: the tables (another part) take their address

header_note = ('// Part of %s, split by ps2xRuntime/guest/tools/split_vu1.py for the game code DLL (built on the player\'s\n'
               '// PC from their own disc): generated code, do not edit, do not commit.\n') % source.name
# `using namespace`: what the anonymous namespace did, its names usable after it closes (vu1CompiledTracksMemory).
decl_block = ['namespace %s\n' % ns, '{\n'] + decls + ['}\n', 'using namespace %s;\n' % ns]

out.mkdir(parents=True, exist_ok=True)
for old in out.glob('%s_*.cpp' % ns):
    old.unlink()
parts, current, size = [], [], 0
for it in functions:
    current.append(it)
    size += len(it[2])
    if size >= target:
        parts.append(current)
        current, size = [], 0
if current:
    parts.append(current)

written = []
for n, part in enumerate(parts):
    body = [header_note] + prologue + decl_block + ['namespace %s\n' % ns, '{\n']
    for it in part:
        body += it[2]
    body += ['}\n'] + epilogue
    path = out / ('%s_%03d.cpp' % (ns, n))
    path.write_text(''.join(body), encoding='utf-8', newline='')
    written.append((path.name, sum(len(it[2]) for it in part), len(part)))

# The tables part: everything that is not a function, in order (code / entry / shape tables, the pieces lists, the
# registrar, the namespace's closing brace and what follows it up to the epilogue).
rest = [it for it in items if it[0] != 'fn']
body = [header_note] + prologue + decl_block + ['namespace %s\n' % ns, '{\n']
for it in rest:
    body += it[2]
body += epilogue
path = out / ('%s_tables.cpp' % ns)
path.write_text(''.join(body), encoding='utf-8', newline='')
written.append((path.name, sum(len(it[2]) for it in rest), len(rest)))

interleaved = sum(1 for it in items[:last_fn] if it[0] != 'fn')
print('%s: %d functions in %d parts + tables (%d table items, %d of them between functions)' %
      (source.name, len(functions), len(parts), len(rest), interleaved))
for name, n_lines, n_items in written:
    print('  %s  %d lines, %d items' % (name, n_lines, n_items))
