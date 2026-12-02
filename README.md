![Crisis Launcher: Time Crisis II, Time Crisis 3 and Crisis Zone on PC](docs/images/banner.png)

# Crisis Launcher

One launcher for three unofficial PC ports of Namco's PlayStation 2 light-gun games:

| Game | Supported disc | Executable (SHA-1) |
|---|---|---|
| Time Crisis II | USA, SLUS-20219 (CD) | `SLUS_202.19` `58701d473942ea38e0dc3a394a1762b867f39588` |
| Time Crisis 3 | USA, SLUS-20645 (DVD) | `SLUS_206.45` `e25227495b600086423ed9182a0484655b552c47` |
| Time Crisis: Crisis Zone | USA, SLUS-20927 (DVD), version 1.01 | `SLUS_209.27` `c600d73f693e2cfee2f32c19dea0f1cfab8db781` |

**No game is included.** You need your own disc of each game you want to play, as a disc image (`.iso`, or `.bin` with
its `.cue` for the CD). The launcher builds the game for your PC from that image; nothing is downloaded.

## Installing a game

1. Unpack the zip anywhere you can write to (it grows by about 0.5 to 3.5 GB a game once installed) and start
   `CrisisLauncher.exe`.
2. Pick a game on the left.
3. Give it your disc image: drop the file on the window, press **Choose File**, or press **Scan a Folder** to have
   the launcher look through a folder for all three. Images are recognised by what is on them, so an image dropped
   on the wrong game goes to the right one.
4. Press **Install**. The launcher checks the image is the supported release, rebuilds the game's code for your PC
   (a few minutes; it uses every processor core) and prepares the game's shaders (a few seconds).
5. Press **Play**.

**Cancel** stops an install; nothing half-built is left in use. **Open Folder** shows the game's folder: its saves
(`saves`), settings (`tc3_settings.ini`) and logs (`logs`) are all in there.

## Playing

- The games are played with a pointer in place of the light gun: the mouse, a controller's stick or gyroscope, or a
  Wii Remote.
- **Mouse and keyboard:** left button fires, right button or Space is the action button (take cover and reload),
  W A S D are the gun's d-pad, Esc is Start, Tab is Select. All of these can be changed.
- **Controller:** RB or RT fires, X or Y is the action button, Start and Back are Start and Select.
- **Quick Menu:** F1, or Back + Start on a controller. Display (window or whole screen, resolution, picture shape,
  V-Sync), Controls, Guns (who plays with what; a second gun joins by pressing Start on another device) and
  Crosshair (size, style, trail, colours). Changes are saved.
- A first start opens on the whole screen at your screen's resolution; the Quick Menu's Display page changes it.

## Steam

**Add to Steam** on a game's page adds that game to your Steam library as its own entry (it starts the game through
the launcher, with no launcher window). **Add Launcher to Steam** adds the launcher itself. Steam reads its list of
shortcuts when it starts, so restart Steam to see a new entry. The launcher keeps a copy of your list as it was
(`shortcuts.before-crisis-launcher.vdf`, beside Steam's own) the first time it changes it.

## Linux and SteamOS

The Linux archive is the same launcher with its own copy of Proton, so nothing has to be set up in Steam or anywhere
else. Unpack it and run `crisis-launcher.sh` in its folder. The first start takes about a minute while it sets itself
up; everything it makes stays in that folder.

- **Even frames on SteamOS:** leave V-Sync on in the game's Quick Menu and turn SteamOS's frame limiter **off** in
  the performance overlay. The games time themselves to the screen; the limiter adds nothing at 60 on a 60 Hz
  screen and holds every picture back by one refresh (about 17 ms of extra delay).
- **Controllers:** a Switch Pro controller's gyroscope and a Wii Remote through a DolphinBar (mode 4) work; the start
  file switches on what they need. If it finds one of them but may not open it, it prints the two commands that
  allow it. If a DolphinBar is not found at all, try another USB port.
- **Steam:** Add to Steam works as on Windows, with each game's own icon. Close Steam and open it again to see a new
  entry. The entries also start from Game Mode.
- `crisis-launcher.log` in the launcher's folder says what the start file found each time.

## Requirements

- Windows 10 or 11, 64-bit, a graphics card with Vulkan; or a 64-bit Linux with Vulkan (the Linux archive).
- About 1 GB for the launcher (about 2 GB for the Linux archive), plus each installed game.

Tested on Windows 11, and on a BC250 with SteamOS in desktop mode and Game Mode.

## Building from source

The source is at https://github.com/projectedan/CrisisLauncher: the launcher in `launcher\`, the three ports in
`games\tc2`, `games\tc3` and `games\cz`, each with its own README.

`launcher\tools\build.bat` builds the launcher (Visual Studio's clang and CMake, and raylib's source; see the file).
`launcher\tools\package.ps1` makes the release folder from the launcher and the three ports' kits. The scripts were
written for the author's PC and name its folders; building from the published layout has not been tested.

## Credits and licences

The ports are built on [PS2Recomp](https://github.com/ran-j/PS2Recomp) and draw with PCSX2's GS renderer. The
launcher uses raylib and SDL. `THIRD_PARTY.md` lists everything this package carries with its licence, and
`licenses\` holds the licence texts. Source code: https://github.com/projectedan/CrisisLauncher.

The launcher is free software under the GNU General Public License, version 3 (`LICENSE`).

Unofficial and not affiliated with Bandai Namco. Time Crisis and Crisis Zone are trademarks of Bandai Namco
Entertainment Inc.
