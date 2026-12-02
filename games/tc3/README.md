# Time Crisis 3: PC port

An unofficial PC port of Namco's *Time Crisis 3* for the PlayStation 2. The game's own code is recompiled for the PC
with [PS2Recomp](https://github.com/ran-j/PS2Recomp) and its picture is drawn by PCSX2's GS renderer. It is one of
three ports (Time Crisis II, Time Crisis 3, Crisis Zone) that share one engine.

**To play, get [Crisis Launcher](https://github.com/projectedan/CrisisLauncher).** It installs the game from your own
disc image and starts it; its README covers installing, controls, the Quick Menu, Steam and Linux. This folder is the
port's source code.

**No game is included.** Nothing here comes from the game's disc; the port is built on your PC from your own copy.

| Supported disc | Executable | SHA-1 |
|---|---|---|
| USA, SLUS-20645 (DVD) | `SLUS_206.45` | `e25227495b600086423ed9182a0484655b552c47` |

## What is here

| Folder | Holds |
|---|---|
| `src\game` | The port's own code: the hooks into the game, the Quick Menu, the pointer in place of the light gun, sound, movies, the link to the renderer. |
| `src\gs`, `src\rhi` | Code between the game's drawing commands and the renderer (frame packets, a Vulkan session) and its tests. |
| `config` | The recompiler's settings for this game (`tc3.toml`, `overrides.toml`) and the list of shader pipelines prepared at install. |
| `third_party\PS2Recomp` | PS2Recomp with this project's changes (`docs\PS2RECOMP_PATCHES.md`). The same in all three ports. |
| `third_party\pcsx2_gs_bridge`, `pcsx2_spu2_bridge` | The patches and glue that wrap PCSX2's GS renderer and SPU2 sound core as DLLs. |
| `third_party\vu1_codegen`, `vu0_codegen` | Generators for the game's vector-unit programs. |
| `tools` | Build, install and measuring scripts. |

## Building

The build scripts were written for the author's PC and name its folders (Visual Studio, a shared folder of
libraries, the Vulkan SDK, a PCSX2 source tree), so they need those paths changed before they run anywhere else.
Building from this published layout has not been tested.

- `tools\build_game.bat`: the day-to-day build, with the recompiled game code linked in.
- `tools\build_game_split.bat`: the runtime as it ships, without game code (that is built on the player's PC).
- `tools\rebuild_pcsx2_bridge.bat`: the renderer DLL, from PCSX2's source with `third_party\pcsx2_gs_bridge`'s patches.
- `tools\make_kit.ps1`: the folder Crisis Launcher packages; `tools\install_from_disc.py` is what the launcher runs
  to build the game from a disc image.

You need Visual Studio's clang and CMake, Python 3, and your own disc of the game.

## Credits and licence

Built on [PS2Recomp](https://github.com/ran-j/PS2Recomp) by ran-j and on [PCSX2](https://github.com/PCSX2/pcsx2)'s
GS renderer and SPU2 core, through the GS bridge of the Fukami project. Crisis Launcher's `THIRD_PARTY.md` lists
everything a release carries, with its licence.

This port is free software under the GNU General Public License, version 3 (`LICENSE`).

Unofficial and not affiliated with Bandai Namco. Time Crisis and Crisis Zone are trademarks of Bandai Namco
Entertainment Inc.
