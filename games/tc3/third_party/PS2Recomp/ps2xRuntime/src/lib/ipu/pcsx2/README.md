# PCSX2 IPU

`IPU/` holds PCSX2's IPU (MPEG decoder chip) emulation, copied from
[PCSX2](https://github.com/PCSX2/pcsx2) `pcsx2/IPU/` at commit `3f617368c23ea163900fa7ad84170aaba44d9720`
(2026-11-09). Licence: GPL-3.0-or-later (`IPU_MultiISA.cpp`: GPL-2.0-or-later, partly based on mpeg2dec by Michel
Lespinasse and Aaron Holtzman). Copyright the PCSX2 Dev Team; see each file's header.

Files are unchanged except where marked `[tc3-recomp]`. Not copied: `IPUdma.cpp` (PCSX2's timed DMA), replaced by
`ipu_bridge.cpp`, which runs the IPU synchronously against PS2Recomp's memory and DMA registers.

The other files here (`Common.h`, `Config.h`, `GS/MultiISA.h`, `common/Pcsx2Defs.h`) are small stand-ins for the
PCSX2 headers the IPU includes. The runtime uses the IPU through `include/runtime/ps2_ipu.h`.
