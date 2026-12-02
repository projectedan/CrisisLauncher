#!/bin/bash
# Makes the Linux archive: the Windows package, the start file and a Proton, in one folder that runs by itself.
# Run inside Linux (WSL), so the start file and Proton keep their "may be run" marks:
#   bash tools/package_linux.sh <windows package zip> <unpacked Proton folder> <output .tar.gz>
# Layout of the archive:
#   CrisisLauncher/crisis-launcher.sh     the way in
#   CrisisLauncher/proton/                the Proton it runs on (its own licence files inside)
#   CrisisLauncher/...                    everything the Windows package has
set -eu
ZIP="$1"; PROTON="$2"; OUT="$3"
HERE="$(cd "$(dirname "$0")/.." && pwd)"
[ -f "$PROTON/proton" ] || { echo "not a Proton folder: $PROTON"; exit 1; }
STAGE="$(mktemp -d "$HOME/crisis-stage.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT
python3 -I -c "import zipfile,sys; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])" "$ZIP" "$STAGE"
top="$STAGE/CrisisLauncher"
[ -f "$top/CrisisLauncher.exe" ] || { echo "the zip has no CrisisLauncher/CrisisLauncher.exe"; exit 1; }
tr -d '\r' < "$HERE/linux/crisis-launcher.sh" > "$top/crisis-launcher.sh"
chmod 755 "$top/crisis-launcher.sh"
# a test archive records a report of every start (the start file's report mode); a release does not
case "$OUT" in *draft*) echo 0 > "$top/record-report"; echo "report mode: on (a draft archive)" ;; esac
# the program icons as PNG files, for Steam's shortcuts on Linux: the 256-pixel picture out of each .ico (tools/icon.py
# stores them as PNG; the first is the largest)
PORTS="$(cd "$HERE/.." && pwd)"
mkdir -p "$top/icons"
python3 -I - "$top/icons" "launcher=$HERE/assets/launcher.ico" "tc2=$PORTS/TimeCrisis2-Recomp/src/game/res/game.ico" \
  "tc3=$PORTS/TimeCrisis3-Recomp/src/game/res/game.ico" "cz=$PORTS/CrisisZone-Recomp/src/game/res/game.ico" <<'EOF'
import struct, sys
for item in sys.argv[2:]:
    name, path = item.split('=', 1)
    d = open(path, 'rb').read()
    w, h, _, _, _, _, size, at = struct.unpack_from('<BBBBHHII', d, 6)
    png = d[at:at + size]
    if w != 0 or png[:8] != b'\x89PNG\r\n\x1a\n': raise SystemExit('%s: its first picture is not a 256-pixel PNG' % path)
    open('%s/%s.png' % (sys.argv[1], name), 'wb').write(png)
    print('icon: %s.png, %d bytes' % (name, size))
EOF
cp -a "$PROTON" "$top/proton"
echo "$(cut -d' ' -f2 "$top/proton/version")" > "$top/proton-version.txt"
echo "staged: $(du -sh "$top" | cut -f1), $(find "$top" -type f | wc -l) files"
# no user name of the build machine in the archive
tar -C "$STAGE" --owner=0 --group=0 --numeric-owner -czf "$OUT" CrisisLauncher
echo "archive: $(du -h "$OUT" | cut -f1)  $OUT"
tar -tzvf "$OUT" | grep -E 'CrisisLauncher/(crisis-launcher.sh|proton/proton|proton/files/bin/wine)$' | cut -c1-120
