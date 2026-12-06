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

If a game closes again within a few seconds of **Play**, the launcher says so in red on its page; the reason is in
`logs\play.err.log` in the game's folder.

## Playing

- The games are played with a pointer in place of the light gun: the mouse, a controller's stick or gyroscope, or a
  Wii Remote.
- **Mouse and keyboard:** left button fires, right button or Space is the action button (take cover and reload),
  W A S D are the gun's d-pad, Esc is Start, Tab is Select.
- **Controller:** RB or RT fires, X or Y is the action button, Start and Back are Start and Select.
- **Wii Remote:** B fires, A is the action button, Plus and Minus are Start and Select.
- **Quick Menu:** F1, Back + Start on a controller, or Home on a Wii Remote. Changes are saved. Its tabs:
  - **Display:** window or whole screen, resolution, V-Sync, and the picture: **4:3** as the console showed it, or
    **Fill**, the same picture stretched to the window's shape (16:9, ultrawide, any screen).
  - **Players** (Guns in the games with a second gun for one player): who plays with what. A second player or gun
    joins by pressing Start on another device.
  - **Controls:** how a device aims. A controller's stick and gyroscope; a Wii Remote's connection and aim
    calibration.
  - **Rebind:** every button above can be changed, for the keyboard and mouse, the controller and the Wii Remote,
    the Quick Menu's own button included (F1 always opens it as well). Each action takes two buttons. Shoot a slot,
    then press the button for it; shoot a waiting slot again to empty it. **Gun 1 / Gun 2** (Player 1 / Player 2)
    at its top: each has its own buttons, so two light guns that send different keys can each be set up. Gun 2 starts
    as a copy of gun 1.
  - **Crosshair:** size, style, trail, colours.
- A first start opens on the whole screen at your screen's resolution; the Quick Menu's Display tab changes it.

### Two light guns or two mice (Windows)

Two devices that both appear to Windows as mice (two light guns, or two ordinary mice) can play as two players. With
both plugged in and moved once, the Players tab lists each by the name the device gives itself (up to eight); each
chosen one then has its own crosshair and its own buttons. **Apply** remembers which device plays as which player,
and at the next start each takes its seat as soon as the game can see it. One player alone uses the Windows pointer
as before, unless a device of its own was chosen. This is not available on Linux, where
every mouse reaches the game as one device. It was built and tried with two ordinary mice; a light gun that reports
positions is expected to work but had not been tried when this was written.

### A controller held in one hand

With **Gyro Aim** on, **Gyro Hold** on the Controls tab turns the gyroscope for a controller held upright in one
hand, like a spray can: choose Right Hand or Left Hand for the end that points up. R1 and R2 then sit under the index
finger as the trigger; the Rebind tab can move the other actions to the buttons under the thumb.

## Playing in VR (Windows)

**Play in VR** appears on an installed game's page when the PC has VR software that speaks OpenXR (Meta's, SteamVR
and others). The game stays the flat picture it is: it is shown on a large screen in a dark room, and the controller
in your hand is the light gun. Point at the screen and pull the trigger; point away to take cover and reload.

- Start your headset's software first, then press **Play in VR**. Without a headset the game starts as usual.
- **Set your headset to 120 Hz if it has it.** The games draw 60 pictures a second, which looks smoothest at 120.
  At 72, 80 or 90 motion is a little uneven; the Quick Menu's Display tab has **Smooth Motion**, which evens it out at
  the price of slightly doubled edges.
- The Quick Menu in a headset has its own tabs. **VR**: the screen's size, distance and curve, the gun's angle in
  your hand, Auto Cover (aiming at the screen steps out, aiming away takes cover), Double Gun and which hand holds
  the gun. **Rebind**: the VR controller's buttons. Open it with the thumbstick's click or the left controller's
  menu button.
- Default buttons: trigger fires; grip, A or X is the action button; B or Y is Start; the thumbstick is the gun's
  d-pad.
- The game's window stays on the desktop as a mirror. Closing the game in the headset closes it there too.
- Built and tried on an Oculus Rift S with Touch controllers. Other headsets that speak OpenXR should show the
  picture; controllers other than Touch may have no buttons until their layouts are added.

## Your own saves

**Import Save** on an installed game's page takes a PlayStation 2 save file (`.max` or `.psu`) and puts it on that
game's memory card; dropping the file on the launcher's window does the same. The save must be for the same release
as the game (the USA discs above). A save you already have is asked about first and kept in `saves\backup <date>` in
the game's folder if you replace it. No saves are included.

## Shortcuts: Steam and the desktop

**Add to Steam** on a game's page adds that game to your Steam library as its own entry (it starts the game through
the launcher, with no launcher window). **Add Launcher to Steam** adds the launcher itself. Steam reads its list of
shortcuts when it starts, so restart Steam to see a new entry. The launcher keeps a copy of your list as it was
(`shortcuts.before-crisis-launcher.vdf`, beside Steam's own) the first time it changes it.

**Add to Desktop** (Windows) puts a shortcut on your desktop that starts the game the same way, without the
launcher's window. For a shortcut or script of your own, the command is `CrisisLauncher.exe --run tc2` (or `tc3`,
`cz`).

## Updates

The launcher's version is beside its title. **Check for updates** next to it asks GitHub for the newest release (only
when you press it). If there is one, it shows the version and the download's size; **Download and install** fetches
it, checks it against the checksum published with the release, installs it and restarts the launcher (on Linux the
launcher closes and opens again by itself). Your installed games, saves and settings stay, and so do `env` lines you
added to a game's `config\launch.txt`. Each game then shows **Updated · Install again**: press it to build that game
for the new version from your disc (about two minutes each). Versions before 1.2.0 have no button: update those by
hand once.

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

## Known issues

- **A game's window opens and closes at once when you press Play (NVIDIA cards).** The launcher then says the game
  stopped as it started, and `logs\play.pcsx2.log` in the game's folder has the line
  `VK_ERROR_NATIVE_WINDOW_IN_USE_KHR`. The fix: add the line `env TC3_GS_CHILD_WINDOW=1` to the end of
  `config\launch.txt` in each game's folder (OPEN FOLDER on the game's tab). The game then draws into a window of
  its own, which the driver accepts whatever its settings. The driver's **Vulkan/OpenGL present method** set to
  **Prefer native** (NVIDIA Control Panel, Manage 3D settings) cured it on one PC but not for every player.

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
