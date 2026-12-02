// [tc3-recomp] SPU2 voices through an external SPU2 core (PCSX2's, loaded by src/game/tc3_spu2_pcsx2.cpp when
// TC3_SPU2_PCSX2 names the folder of tc3-pcsx2-spu2.dll). The libsd command layer in Kernel/Stubs/Audio.cpp calls
// these when they are set; when they are not, in-game voices stay silent as before.
#ifndef TC3_SPU2_HOOKS_H
#define TC3_SPU2_HOOKS_H

#include <cstdint>

struct Tc3Spu2Hooks
{
    // SPU2 register write / read; reg is the offset from 0x1F900000 (core 1 voice block at +0x400).
    void (*write16)(uint32_t reg, uint16_t value) = nullptr;
    uint16_t (*read16)(uint32_t reg) = nullptr;
    // Sound data into SPU2 RAM through the core's DMA, as sceSdVoiceTrans does it. Uploads to one core run one
    // after another; uploadBusy is true until that core's uploads have all finished.
    void (*upload)(int core, uint32_t spuByteAddress, const uint8_t *data, uint32_t bytes) = nullptr;
    bool (*uploadBusy)(int core) = nullptr;
    // Audio thread: advances the core by `frames` 48 kHz frames and adds its output to the interleaved buffer.
    void (*mix)(int16_t *interleavedStereo, unsigned frames) = nullptr;
};

extern Tc3Spu2Hooks g_tc3Spu2;

#endif
