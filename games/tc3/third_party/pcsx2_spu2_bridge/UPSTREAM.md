# PCSX2 SPU2 core for the Time Crisis 3 port

In-game sound (the console's 48 SPU2 voices, envelopes, reverb) is produced by PCSX2's own SPU2 code, not by
code of ours. It is built as a separate DLL from sources outside this repository:

- **PCSX2 2.8.2**, commit `fd9d310ccbb6b8b62c976da8886a3c8fd3a10ff3`, `pcsx2/SPU2/*` compiled unmodified
  (GPL-3.0-or-later). Local checkout: `E:\Download\Porting\tools\downloads\fukami\build-deps\pcsx2-2.8.2`.
- **Fukami's `tools/pcsx2-spu2`** (GPL-3.0-or-later; the Ridge Racer V port, commit `2ecb2810`): the shims
  that let that code build on its own, and the timestamped C interface `rrv_pcsx2_spu2.h` (register writes and
  reads, DMA writes, a clock in IOP cycles, a 48 kHz float output ring). Its `PROVENANCE.md` lists what was
  adapted from `pcsx2/SPU2/spu2.cpp`.

In this folder: `CMakeLists.txt`, `exports.def` and `dll_main.cpp` (ours: wrap that static library as
`tc3-pcsx2-spu2.dll`), and a copy of `rrv_pcsx2_spu2.h` (Fukami's, GPL-3.0-or-later) so the runtime can be
compiled without the checkout. Build: `tools\build_pcsx2_spu2.bat` (also runs the library's own self-test).

The runtime side (what turns the game's libsd commands into SPU2 register writes) is
`third_party/PS2Recomp/ps2xRuntime/src/lib/Kernel/Stubs/Audio.cpp` and `src/game/tc3_spu2_pcsx2.cpp`.
