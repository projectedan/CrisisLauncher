#!/bin/bash
# Crisis Launcher on Linux: the runner. It carries its own Proton (the folder "proton" beside this file) and makes
# every setting the launcher and the games need, so nothing has to be set up in Steam, PortProton or anywhere else:
#     ./crisis-launcher.sh
# What it sets:
#   - PROTON_ENABLE_HIDRAW for the Switch Pro controller (057E:2009) and the Wii Remote, also behind a DolphinBar
#     (057E:0306, 057E:0330): Proton otherwise hides a gamepad's raw device, and the gyroscope and the Wii Remote
#     are only reachable through it;
#   - a Proton prefix of its own beside the launcher (proton-prefix), so nothing else's settings are touched;
#   - says, before starting, whether this user may open those devices, and the one command that allows it if not.
# It downloads nothing itself (the launcher's CHECK FOR UPDATES does, when the player presses it; see the end of
# this file for how an update is put in). Its messages also go to crisis-launcher.log beside it.
#   PROTON=<folder holding the file "proton">   to use another Proton instead of the one carried
HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
# (started again after an update: added to the log, whose first part the earlier run's logger may still be writing)
exec > >(tee ${CRISIS_LAUNCHER_UPDATED:+-a} "$HERE/crisis-launcher.log") 2>&1
unset CRISIS_LAUNCHER_UPDATED
PROTON="${PROTON:-$HERE/proton}"
if [ ! -f "$PROTON/proton" ]; then
  echo "The folder \"proton\" is missing beside this file ($HERE). Unpack the whole archive again,"
  echo "or run:  PROTON=/path/to/a/Proton ./crisis-launcher.sh"
  exit 1
fi
echo "Proton: $PROTON ($(cut -d' ' -f2 "$PROTON/version" 2>/dev/null))"

# For the log: every raw input device as this system presents it (name, ids, who may open it, what it says it sends)
echo "-- raw input devices"
for sys in /sys/class/hidraw/hidraw*; do
  [ -e "$sys/device/uevent" ] || continue
  dev="/dev/$(basename "$sys")"
  echo "$dev  $(grep -E '^HID_(ID|NAME)=' "$sys/device/uevent" | tr '\n' ' ') $(ls -l "$dev" 2>&1 | cut -d' ' -f1,3,4)"
  case "$(grep -i '^HID_ID=' "$sys/device/uevent" | tr 'a-f' 'A-F')" in
    *0000057E:*|*00000079:*) echo "   descriptor: $(od -An -tx1 "$sys/device/report_descriptor" 2>/dev/null | tr -d '\n')" ;;
  esac
done
command -v lsusb >/dev/null && lsusb | grep -iE '0079|057e'
echo "--"

# May this user open the devices? Each /dev/hidrawN belongs to a device whose id is in /sys.
need_rule=""
for sys in /sys/class/hidraw/hidraw*; do
  [ -e "$sys/device/uevent" ] || continue
  id="$(grep -i '^HID_ID=' "$sys/device/uevent" | tr 'a-f' 'A-F')"
  case "$id" in
    *0000057E:00002009*) what="Switch Pro controller" ;;
    *0000057E:00000306*|*0000057E:00000330*) what="Wii Remote" ;;
    *00000079:00001803*) what="DolphinBar (as a Mayflash adapter, not as Wii Remotes)" ;;
    *) continue ;;
  esac
  dev="/dev/$(basename "$sys")"
  if [ -r "$dev" ] && [ -w "$dev" ]; then echo "$what: $dev, access allowed"
  else echo "$what: $dev, ACCESS NOT ALLOWED for $(id -un)"; need_rule=1; fi
done
if [ -n "$need_rule" ]; then
  cat <<'EOF'

To allow it (once; it asks for your password), run these two lines, then unplug and replug the device:
  printf '%s\n' 'KERNEL=="hidraw*", ATTRS{idVendor}=="057e", MODE="0660", TAG+="uaccess"' 'KERNEL=="hidraw*", KERNELS=="*057E:*", MODE="0660", TAG+="uaccess"' | sudo tee /etc/udev/rules.d/70-crisis-launcher.rules
  sudo udevadm control --reload-rules && sudo udevadm trigger
Starting anyway: the pad's buttons and the mouse work without it.

EOF
fi

# Proton wants to know where Steam is; it runs without one, given any folder
STEAM="${STEAM_COMPAT_CLIENT_INSTALL_PATH:-$HOME/.steam/steam}"
[ -d "$STEAM" ] || STEAM="$HOME/.local/share/Steam"
[ -d "$STEAM" ] || { STEAM="$HERE/proton-prefix/no-steam"; mkdir -p "$STEAM"; }
export STEAM_COMPAT_CLIENT_INSTALL_PATH="$STEAM"
# for ADD TO STEAM: the shortcut is this file, and the list it goes into is the real Steam's
export LAUNCHER_LINUX_START="$HERE/crisis-launcher.sh"
[ -d "$STEAM/userdata" ] && export LAUNCHER_LINUX_STEAM="$(readlink -f "$STEAM")"
export STEAM_COMPAT_DATA_PATH="$HERE/proton-prefix"
mkdir -p "$STEAM_COMPAT_DATA_PATH"
export PROTON_ENABLE_HIDRAW="0x057E/0x2009,0x057E/0x0306,0x057E/0x0330"
# this is not a Steam game: no per-game fixes, and (UMU_ID) Proton starts the program without its Steam helper,
# which stops with "Assertion failed ... !status" on a system that has no Steam
export SteamAppId=0 SteamGameId=0 PROTONFIXES_DISABLE=1 UMU_ID=crisis-launcher
# Steam, when it is open, may hold the Pro controller for itself; SDL inside the game must not be told to skip it
unset SDL_GAMECONTROLLER_IGNORE_DEVICES SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT
[ -d "$STEAM_COMPAT_DATA_PATH/pfx" ] || echo "First start: setting up (about a minute)..."
cd "$HERE" || exit 1

# The games' display lock off (the launcher lays LAUNCHER_GAME_ENV over each game's own settings). On Windows the
# lock lines the game's frames up with the screen's refresh; under Proton the system's answer about the screen is
# a stand-in (a perfect 60 Hz from Proton's own clock), so the lock steers to a display that is not there. On the
# BC250 the player judged the run with the lock off the smoothest of three (2026-12-01, Time Crisis 3).
#
# TC3_VSYNC_LOCK=present (2026-12-01) is the same lock run from a clock that is real here: the graphics driver's own
# word on when each picture reached the screen (the method DXVK uses under gamescope). The game checks that word
# behaves as a display clock before it steers by it, and says so in its log ("[tc3:lock] present lock ..."); where
# it does not, the game runs on its free timer exactly as with TC3_VSYNC_LOCK=0.
# TC3_LIMITER_HOLD_US (the games' "limiter hold") is NOT set: on the BC250 it did not do what it was built for
# (2026-12-01: SteamOS's limiter held 3% of the pictures with it, 56% in the run before without it).
#
# TC3_HANDOVER_US=3500: each picture is handed to the screen at a set time after the game's tick, not the moment it
# happens to be ready. The screen took the pictures evenly either way (BC250, 2026-12-01: 99.8% on screen for exactly
# one refresh), but SteamOS's frame-time graph times the hand-overs when the limiter is off, and those wobbled.
export LAUNCHER_GAME_ENV="TC3_VSYNC_LOCK=present;TC3_HANDOVER_US=3500"

# ---- report mode ------------------------------------------------------------------------------------------------
# On while the file "record-report" is beside this file (a test archive carries it; delete it to turn this off).
# Every start then leaves one file, report-<date_time>.tar.gz, with everything about that start:
# the system (system.txt), the processor's and graphics chip's speed and load once a second while it ran
# (samples.txt), and each game's logs with a line for every frame and field (frames.txt, fields.txt: the ports'
# profiling session, tools/session_report.py). Nothing has to be typed or copied by hand but that one file.
# Every start runs the games as shipped; the recording changes nothing else. (Until 2026-12-01 starts took turns
# through three settings; the player chose the display lock off, and that is now simply how the runner starts.)
REPORT=""
if [ -e "$HERE/record-report" ]; then
  STAMP="$(date +%Y%m%d_%H%M%S)"
  n="$(cat "$HERE/record-report" 2>/dev/null | tr -cd '0-9')"; n="${n:-0}"
  echo "$((n + 1))" > "$HERE/record-report"
  # {stamp} is each game start's own date and time (the launcher fills it in and keeps that start's logs there too),
  # so a second start of a game never writes over the first one's recording. The recorder's folder is given from
  # the game's working folder (build\disc): its file names have room for 160 characters only.
  GAME_ENV='TC3_VSYNC_LOCK=present;TC3_HANDOVER_US=3500;TC3_VIF1_TRACE={root}\logs\session\{stamp}\frames.txt;TC3_GS_FIELD_TRACE={root}\logs\session\{stamp}\fields.txt;TC3_PCSX2_GS_LOG={root}\logs\session\{stamp}\play.pcsx2.log;TC3_RECORDER_DIR=..\..\logs\session\{stamp}\incidents;TC3_RECORDER_MAX=120;RRV_PCSX2_GS_PERF=1'
  export LAUNCHER_GAME_ENV="$GAME_ENV"
  REPORT="$HERE/report-$STAMP"; mkdir -p "$REPORT"
  echo "report mode: start $((n + 1))"
  touch "$REPORT/.started"
  for g in "$HERE"/games/*/; do rm -rf "$g/logs/session"; done
  {
    echo "start $((n + 1))  $(date)  unix ms $(date +%s%3N)"
    echo "games get: $LAUNCHER_GAME_ENV   NTSync off: ${PROTON_NO_NTSYNC:-no}"
    echo "arguments: $*"
    echo "-- system"; uname -a; grep -E '^(PRETTY_NAME|VERSION_ID|BUILD_ID)=' /etc/os-release 2>/dev/null
    # which gamescope and overlay: what the frame-time graph measures differs between gamescope versions
    echo "-- gamescope"; (pacman -Q gamescope mangohud 2>/dev/null) || true; (timeout 2 gamescope --version 2>&1 | head -n 3) || true
    echo "session: ${XDG_SESSION_TYPE:-?} desktop: ${XDG_CURRENT_DESKTOP:-?} gamescope: ${GAMESCOPE_WAYLAND_DISPLAY:-no} wayland: ${WAYLAND_DISPLAY:-no} x: ${DISPLAY:-no}"
    echo "steam running: $(pgrep -x steam >/dev/null && echo yes || echo no)   ntsync device: $([ -e /dev/ntsync ] && echo yes || echo no)   mangohud: $(command -v mangohud || echo no)"
    echo "-- processor"; grep -m1 'model name' /proc/cpuinfo; nproc
    for c in /sys/devices/system/cpu/cpu[0-9]*/cpufreq; do [ -d "$c" ] && echo "$(basename "$(dirname "$c")"): governor $(cat "$c/scaling_governor" 2>/dev/null) driver $(cat "$c/scaling_driver" 2>/dev/null) min $(cat "$c/scaling_min_freq" 2>/dev/null) max $(cat "$c/scaling_max_freq" 2>/dev/null) epp $(cat "$c/energy_performance_preference" 2>/dev/null)"; done
    echo "-- memory"; grep -E '^(MemTotal|MemAvailable|SwapTotal|SwapFree)' /proc/meminfo
    echo "-- graphics"
    for d in /sys/class/drm/card[0-9]/device; do
      [ -e "$d/vendor" ] || continue
      echo "$d: vendor $(cat "$d/vendor") device $(cat "$d/device") driver $(basename "$(readlink -f "$d/driver")") level $(cat "$d/power_dpm_force_performance_level" 2>/dev/null)"
      [ -e "$d/pp_dpm_sclk" ] && { echo "clock steps:"; cat "$d/pp_dpm_sclk"; }
    done
    command -v vulkaninfo >/dev/null && vulkaninfo --summary 2>/dev/null | grep -E 'deviceName|driverName|driverInfo|apiVersion|deviceType'
    command -v xrandr >/dev/null && { echo "-- displays"; xrandr --current 2>/dev/null | grep -E ' connected|\*'; }
    echo "-- services that set speeds"; systemctl list-units --type=service --state=running --no-legend 2>/dev/null | grep -iE 'governor|skillfish|power|tuned|gamemode|oberon' | cut -c1-120
    echo "-- the launcher's own log so far"; cat "$HERE/crisis-launcher.log" 2>/dev/null
  } > "$REPORT/system.txt" 2>&1
  # once a second while it runs, as a process of its own: speeds, load, heat, the busiest programs
  (
    while [ -e "$REPORT/.started" ]; do
      echo "t $(date +%s%3N)"
      echo "freq $(cat /sys/devices/system/cpu/cpu[0-9]*/cpufreq/scaling_cur_freq 2>/dev/null | tr '\n' ' ')"
      grep '^cpu' /proc/stat | tr '\n' '|'; echo
      echo "load $(cat /proc/loadavg)  available_kb $(grep MemAvailable /proc/meminfo | tr -s ' ' | cut -d' ' -f2)"
      for d in /sys/class/drm/card[0-9]/device; do
        [ -e "$d/gpu_busy_percent" ] && echo "gpu busy $(cat "$d/gpu_busy_percent" 2>/dev/null) clock $(grep '\*' "$d/pp_dpm_sclk" 2>/dev/null | tr -d '\n') vram $(cat "$d/mem_info_vram_used" 2>/dev/null)"
      done
      echo "temp $(cat /sys/class/hwmon/hwmon*/temp1_input 2>/dev/null | tr '\n' ' ')"
      # the game's threads: processor time used so far (user and system ticks) and the core each last ran on; the
      # difference between two samples is that second's use. One thread at a full core shows here, not in an average.
      for pid in $(pgrep -f 'ps2EntryRunner' 2>/dev/null); do
        for s in /proc/$pid/task/*/stat; do
          [ -r "$s" ] && sed -E 's/^([0-9]+) \((.*)\) (.*)$/\1 \2|\3/' "$s" 2>/dev/null | awk -F'|' '{ split($2, f, " "); printf "thread %s u %s s %s core %s\n", $1, f[12], f[13], f[37] }'
        done
      done
      sleep 1
    done
  ) > "$REPORT/samples.txt" 2>&1 &
fi

"$PROTON/proton" run "$HERE/CrisisLauncher.exe" "$@"
code=$?
echo "launcher ended with $code"

if [ -n "$REPORT" ]; then
  rm -f "$REPORT/.started"; wait 2>/dev/null
  for g in "$HERE"/games/*/; do
    id="$(basename "$g")"
    # only a game that ran in this start: logs/session was emptied as this start began, and holds one folder for
    # each time the game was started since (its traces, its incidents and its own logs)
    [ -n "$(ls -A "$g/logs/session" 2>/dev/null)" ] || continue
    mkdir -p "$REPORT/$id"
    cp -r "$g/logs/session/." "$REPORT/$id/" 2>/dev/null
    echo "$id: $(ls "$g/logs/session" | wc -l) game start(s) recorded"
    cp "$g/config/launch.txt" "$REPORT/$id/" 2>/dev/null
    find "$g" -maxdepth 3 -name 'tc3_settings.ini' -exec cp {} "$REPORT/$id/" \; 2>/dev/null
  done
  cp "$HERE/crisis-launcher.log" "$REPORT/" 2>/dev/null
  tar -C "$HERE" -czf "$REPORT.tar.gz" "$(basename "$REPORT")" && rm -rf "$REPORT"
  echo "report: $REPORT.tar.gz"
fi

# ---- an update the launcher downloaded (CHECK FOR UPDATES, 2026-12-05) ------------------------------------------
# The launcher has checked the download against the checksum GitHub publishes and left update/pending.txt naming it,
# then closed. It is unpacked here rather than inside Proton, so the files keep Linux's "may be run" marks; then the
# launcher starts again. Kept: everything the archive does not carry (installed games, saves, settings, the Proton
# prefix), and the env lines a player added to a game's config/launch.txt (carried into the new one when it has no
# line of that name). All of it is one { } block: bash reads the whole block before running it, so replacing this
# very file inside it cannot change what runs; the block ends by starting the new start file.
if [ -f "$HERE/update/pending.txt" ]; then {
  asset="$(head -n 1 "$HERE/update/pending.txt" | tr -d '\r\n')"
  case "$asset" in ""|*[!A-Za-z0-9._-]*) asset="" ;; esac
  stage="$HERE/update/staged"
  if [ -n "$asset" ] && [ -f "$HERE/update/$asset" ]; then
    echo "installing the update: $asset"
    rm -rf "$stage"; mkdir -p "$stage"
    if tar -xzf "$HERE/update/$asset" -C "$stage" && [ -f "$stage/CrisisLauncher/CrisisLauncher.exe" ] && [ -f "$stage/CrisisLauncher/crisis-launcher.sh" ]; then
      for new in "$stage"/CrisisLauncher/games/*/config/launch.txt; do
        [ -f "$new" ] || continue
        id="$(basename "$(dirname "$(dirname "$new")")")"
        old="$HERE/games/$id/config/launch.txt"
        [ -f "$old" ] || continue
        grep -E '^env [A-Za-z0-9_]+=' "$old" | tr -d '\r' | while IFS= read -r line; do
          name="${line#env }"; name="${name%%=*}"
          grep -q "^env $name=" "$new" || { printf '%s\r\n' "$line" >> "$new"; echo "kept in $id's launch.txt: $line"; }
        done
      done
      if cp -a --remove-destination "$stage/CrisisLauncher/." "$HERE/"; then echo "update installed"; else echo "the update was only partly copied: unpack the archive again by hand"; fi
    else
      echo "the update could not be unpacked: nothing was changed"
    fi
  else
    echo "update/pending.txt names no download that is here: nothing was changed"
  fi
  rm -rf "$HERE/update"
  export CRISIS_LAUNCHER_UPDATED=1
  exec "$HERE/crisis-launcher.sh" "$@"
}; fi
exit $code
