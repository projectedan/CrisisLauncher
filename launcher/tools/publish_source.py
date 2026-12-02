"""Assembles the public source repository from the four working ones (this launcher and the three ports).

    python -I tools\\publish_source.py [--out E:\\Download\\CrisisLauncher-public]

The working repositories keep their own histories and stay on this PC; the public one is a snapshot of what each has
committed (HEAD, not the working folder), so each release is one commit there. Layout:
    README.md, LICENSE, THIRD_PARTY.md, licenses/, docs/   from the launcher (docs/ holds the README's pictures)
    launcher/                                         the rest of the launcher
    games/tc2, games/tc3, games/cz                    the ports
Left out: working notes (CLAUDE.md, GOALS.md, handovers) and the PS Vita system files PS2Recomp's source carries.
Everything in --out except its .git is replaced. Refuses when a working repository has uncommitted changes, and when
the result holds a file it must not (notes, disc files, a private word, a user folder of this PC).
Nothing is committed or pushed here."""
import argparse, io, os, re, shutil, subprocess, sys, tarfile

HERE = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
PORTS = os.path.dirname(HERE)
SOURCES = [('launcher', HERE), ('games/tc2', os.path.join(PORTS, 'TimeCrisis2-Recomp')),
           ('games/tc3', os.path.join(PORTS, 'TimeCrisis3-Recomp')), ('games/cz', os.path.join(PORTS, 'CrisisZone-Recomp'))]
TOP = ('README.md', 'LICENSE', 'THIRD_PARTY.md')            # the launcher's, at the top of the public repository
LEFT_OUT = re.compile(r'(^|/)(CLAUDE(\.local)?\.md|GOALS\.md|HANDOVER[^/]*\.md)$|^docs/history/|/vita/module/[^/]+\.suprx$', re.I)
MUST_NOT = re.compile(r'(^|/)(CLAUDE|HANDOVER|GOALS)[^/]*\.md$|\.(suprx|iso|irx|img|elf|cue|chd)$|(^|/)(SLUS_|FGI\.BIN|CZ\.BIN)', re.I)
PRIVATE = os.path.join(PORTS, 'Porting', 'private_words.txt')   # one word a line; never in a repository


def git(repo, *args):
    return subprocess.run(['git', '-C', repo, *args], capture_output=True, check=True).stdout


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', default=os.path.join(PORTS, 'CrisisLauncher-public'))
    out = ap.parse_args().out
    if not os.path.isfile(PRIVATE): sys.exit('missing %s (the words that must never be published, one a line)' % PRIVATE)
    home = os.path.basename(os.path.expanduser('~')).encode()
    inside = [w.strip().encode() for w in open(PRIVATE, encoding='utf-8') if w.strip()] + [b'Users\\' + home, b'Users/' + home]
    for _, repo in SOURCES:
        if git(repo, 'status', '--porcelain').strip(): sys.exit('uncommitted changes in %s: commit them first' % repo)
    os.makedirs(out, exist_ok=True)
    for name in os.listdir(out):
        if name == '.git': continue
        path = os.path.join(out, name)
        shutil.rmtree(path) if os.path.isdir(path) and not os.path.islink(path) else os.remove(path)
    lines, total = [], 0
    for sub, repo in SOURCES:
        kept = left = 0
        with tarfile.open(fileobj=io.BytesIO(git(repo, 'archive', '--format=tar', 'HEAD'))) as tar:
            for member in tar:
                if not member.isfile(): continue
                if LEFT_OUT.search(member.name): left += 1; continue
                top = sub == 'launcher' and (member.name in TOP or member.name.startswith(('licenses/', 'docs/')))
                target = os.path.join(out, *(member.name if top else sub + '/' + member.name).split('/'))
                os.makedirs(os.path.dirname(target), exist_ok=True)
                with open(target, 'wb') as f: f.write(tar.extractfile(member).read())
                kept += 1
        total += kept
        lines.append('%s  %s  %s' % (sub, git(repo, 'rev-parse', '--short', 'HEAD').decode().strip(), os.path.basename(repo)))
        print('%-10s %4d files, %d left out, from %s' % (sub, kept, left, repo))
    with open(os.path.join(out, 'SOURCES.txt'), 'w', newline='\n') as f:
        f.write('This snapshot was assembled from these commits of the working repositories:\n' + '\n'.join(lines) + '\n')
    with open(os.path.join(out, '.gitattributes'), 'w', newline='\n') as f:
        f.write('# files are stored exactly as they are: no line-ending changes\n* -text\n')
    bad = []
    for base, dirs, files in os.walk(out):
        if '.git' in dirs: dirs.remove('.git')
        for name in files:
            path = os.path.join(base, name); rel = os.path.relpath(path, out).replace('\\', '/')
            if MUST_NOT.search(rel): bad.append('must not be published: ' + rel)
            data = open(path, 'rb').read()
            for word in inside:
                if word in data: bad.append('%s holds %r' % (rel, word.decode()))
    for line in bad: print('REFUSED: ' + line)
    if bad: sys.exit('%d problems: the snapshot must not be published as it is' % len(bad))
    print('snapshot: %d files in %s; nothing committed or pushed' % (total + 2, out))


if __name__ == '__main__':
    main()
