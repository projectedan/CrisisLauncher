#include <chrono>
#include <map>
#include "Common.h"
#include "Audio.h"
#include "raylib.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <vector>

#include "runtime/tc3_spu2_hooks.h"
Tc3Spu2Hooks g_tc3Spu2; // [tc3-recomp] set by src/game/tc3_spu2_pcsx2.cpp (TC3_SPU2_PCSX2); see the libsd layer below

// [tc3-recomp] SPU2 core-input stream player (libsd BlockTrans). The game streams 16-bit PCM, left and right in
// alternating 512-byte blocks, into a looping IOP-RAM buffer; the SPU2 plays it at 48 kHz. Here a raylib audio
// stream pulls frames from that IOP buffer on the audio thread, and BlockTransStatus reports the real playback
// position (upstream faked it, advancing 1 KB per status call). TC3_AUDIO_CAPTURE=1 also writes the output to
// ..\..\logs\audio_out.raw (48 kHz stereo 16-bit) for measurement.
namespace
{
    constexpr uint32_t kCoreInputBlock = 512u;  // bytes per channel block (256 samples)
    constexpr uint32_t kCoreInputPair = 1024u;  // left + right block

    struct CoreInputStream
    {
        std::atomic<bool> active{false};
        std::atomic<uint32_t> base{0};
        std::atomic<uint32_t> size{0};
        std::atomic<bool> loop{false};
        std::atomic<uint64_t> frame{0}; // stereo frames played since the start of the buffer
    };

    CoreInputStream g_coreInput[2];
    // [tc2-recomp] The SPU2's sound-data-input volume (BVOLL / BVOLR, libsd parameters 0x0F / 0x10), per core and
    // side. The stream used to be played at full scale whatever the game set. Time Crisis II sets 0x6CCB (85%)
    // for its movies, whose sound is mastered to the ceiling: at 100% both channels peaked at -0.1 dBFS for the
    // whole intro (user, 2026-11-16: "audio peaking"). 0x7FFF until the game sets one.
    std::atomic<int32_t> g_coreInputVolume[2][2] = {{0x7FFF, 0x7FFF}, {0x7FFF, 0x7FFF}};
    std::atomic<bool> g_coreInputVolumeSet[2] = {false, false};
    PS2Runtime *g_coreInputRuntime = nullptr;
    std::atomic<bool> g_coreInputStreamStarted{false};
    std::vector<uint8_t> g_coreInputScratch[2];
    FILE *g_coreInputCapture = nullptr;

    uint32_t coreInputByteOffset(uint64_t frame, uint32_t size)
    {
        const uint64_t framesInBuffer = size / 4u;
        const uint64_t pos = framesInBuffer ? (frame % framesInBuffer) : 0u;
        return static_cast<uint32_t>((pos / 256u) * kCoreInputPair + (pos % 256u) * 2u);
    }

    void coreInputCallback(void *buffer, unsigned int frames)
    {
        int16_t *out = static_cast<int16_t *>(buffer);
        std::fill(out, out + frames * 2u, static_cast<int16_t>(0));
        for (int core = 0; core < 2; ++core)
        {
            CoreInputStream &s = g_coreInput[core];
            if (!s.active.load(std::memory_order_acquire) || !g_coreInputRuntime)
                continue;
            const uint32_t base = s.base.load(std::memory_order_relaxed);
            const uint32_t size = s.size.load(std::memory_order_relaxed);
            if (size < kCoreInputPair)
                continue;
            std::vector<uint8_t> &mem = g_coreInputScratch[core];
            mem.resize(size);
            // [cz-recomp] 2026-11-21: peek, not readIopMemory: that first hands the IOP its pending cycles, i.e. ran the
            // IOP on this audio thread beside the game thread (Crisis Zone's music keeps a stream on all the time:
            // 19% of frames late)
            if (!g_coreInputRuntime->peekIopMemory(base, mem.data(), size))
                continue;
            uint64_t frame = s.frame.load(std::memory_order_relaxed);
            const uint64_t framesInBuffer = size / 4u;
            // [tc3-recomp] TC3_MOVIE_AUDIO_NTSC=1. The console's VSync is 59.94 Hz and this runtime's is 16,667
            // microseconds (60.00 Hz), so the movie's pictures run 0.1% fast against a stream played at exactly
            // 48 kHz. Time Crisis 3 switches the stream between its two clip buffers by counting stream data and the
            // pictures by counting VSyncs; over the 100 s opening the pictures gain six VSyncs, and near the end a
            // buffer is reloaded while the stream still reads it (wrong sound for the last two clips, the last
            // clip's sound never played). Here the stream is consumed faster by the same ratio (linear
            // interpolation; 0.1% in pitch), which keeps sound and pictures in the console's proportion.
            static const double extraPerFrame = []
            {
                const char *value = std::getenv("TC3_MOVIE_AUDIO_NTSC");
                return value && value[0] == '1' ? (1001.0 / 60000.0) / 16667.0e-6 - 1.0 : 0.0;
            }();
            static double phase[2] = {0.0, 0.0}; // audio thread only
            // The game mutes the input (volume 0) around a stream's start and end; a volume of 0 before it has
            // set any other value is the reset state, and is taken as "not set" so nothing goes silent by mistake.
            static const bool applyVolume = [] { const char *v = std::getenv("TC3_STREAM_VOLUME"); return !(v && v[0] == '0'); }();
            const bool volumeSet = applyVolume && g_coreInputVolumeSet[core].load(std::memory_order_relaxed);
            const int32_t volL = volumeSet ? g_coreInputVolume[core][0].load(std::memory_order_relaxed) : 0x8000;
            const int32_t volR = volumeSet ? g_coreInputVolume[core][1].load(std::memory_order_relaxed) : 0x8000;
            for (unsigned int i = 0; i < frames; ++i, ++frame)
            {
                if (!s.loop.load(std::memory_order_relaxed) && frame >= framesInBuffer)
                {
                    s.active.store(false, std::memory_order_release);
                    break;
                }
                const uint32_t off = coreInputByteOffset(frame, size);
                int16_t l = 0, r = 0;
                std::memcpy(&l, mem.data() + off, 2);
                std::memcpy(&r, mem.data() + off + kCoreInputBlock, 2);
                if (extraPerFrame != 0.0)
                {
                    const uint64_t following = (s.loop.load(std::memory_order_relaxed) || frame + 1u < framesInBuffer) ? frame + 1u : frame;
                    const uint32_t next = coreInputByteOffset(following, size);
                    int16_t l1 = 0, r1 = 0;
                    std::memcpy(&l1, mem.data() + next, 2);
                    std::memcpy(&r1, mem.data() + next + kCoreInputBlock, 2);
                    l = static_cast<int16_t>(l + (l1 - l) * phase[core]);
                    r = static_cast<int16_t>(r + (r1 - r) * phase[core]);
                    phase[core] += extraPerFrame;
                    if (phase[core] >= 1.0)
                    {
                        phase[core] -= 1.0;
                        ++frame; // one stream frame more than output frames, about once in a thousand
                    }
                }
                const int32_t ml = out[i * 2u] + ((l * volL) >> 15);
                const int32_t mr = out[i * 2u + 1u] + ((r * volR) >> 15);
                out[i * 2u] = static_cast<int16_t>(std::clamp(ml, -32768, 32767));
                out[i * 2u + 1u] = static_cast<int16_t>(std::clamp(mr, -32768, 32767));
            }
            s.frame.store(frame, std::memory_order_relaxed);
        }
        if (g_tc3Spu2.mix)
            g_tc3Spu2.mix(out, frames); // [tc3-recomp] the SPU2 voices (PCSX2's core), added to the stream
        if (g_coreInputCapture)
            std::fwrite(out, 4u, frames, g_coreInputCapture);
    }

    void ensureCoreInputStream(PS2Runtime *runtime)
    {
        g_coreInputRuntime = runtime;
        if (g_coreInputStreamStarted.exchange(true) || !IsAudioDeviceReady())
            return;
        if (std::getenv("TC3_AUDIO_CAPTURE"))
            g_coreInputCapture = std::fopen("..\\..\\logs\\audio_out.raw", "wb");
        SetAudioStreamBufferSizeDefault(1024);
        static AudioStream stream = LoadAudioStream(48000, 16, 2);
        SetAudioStreamCallback(stream, coreInputCallback);
        PlayAudioStream(stream);
    }
}

namespace ps2_stubs
{
    namespace
    {
        constexpr uint32_t kLibSdCmdSetParam = 0x8010u;
        constexpr uint32_t kLibSdCmdVoiceTrans = 0x80D0u;
        constexpr uint32_t kLibSdCmdBlockTrans = 0x80E0u;
        constexpr uint32_t kLibSdCmdVoiceTransStatus = 0x80F0u;
        constexpr uint32_t kLibSdCmdBlockTransStatus = 0x8100u;
        constexpr uint32_t kAudioPositionMask = 0x00FFFFFFu;
        constexpr uint32_t kAudioTransferUnit = 1024u;
        constexpr uint32_t kLibSdCoreCount = 2u;
        constexpr uint32_t kLibSdTransModeIo = 0x08u;
        constexpr uint32_t kLibSdTransDirectionMask = 0x03u;
        constexpr uint32_t kLibSdTransStop = 0x02u;
        constexpr uint32_t kLibSdTransLoop = 0x10u;

        struct VoiceTransferState
        {
            uint32_t sourceAddress = 0u;
            uint32_t destinationAddress = 0u;
            uint32_t size = 0u;
            uint16_t mode = 0u;
            bool completed = true;
        };

        struct BlockTransferState
        {
            uint32_t base = 0u;
            uint32_t size = 0u;
            uint32_t pauseBase = 0u;
            uint32_t offset = 0u;
            uint32_t statusTraceCount = 0u;
            uint16_t mode = 0u;
            bool active = false;
            bool loop = false;
        };

        struct AudioStubState
        {
            bool initialized = false;
            std::array<VoiceTransferState, kLibSdCoreCount> voiceTransfers{};
            std::array<BlockTransferState, kLibSdCoreCount> blockTransfers{};
        };

        std::mutex g_audio_stub_mutex;
        AudioStubState g_audio_stub_state;

        void resetAudioStubStateUnlocked()
        {
            g_audio_stub_state = {};
        }

        uint32_t currentBlockStatus(const BlockTransferState &transfer)
        {
            const uint32_t position = (transfer.base + transfer.offset) & kAudioPositionMask;
            const uint32_t halfSize = transfer.size / 2u;
            const uint32_t bank = (transfer.loop && halfSize != 0u && transfer.offset >= halfSize) ? 1u : 0u;
            return (bank << 24u) | position;
        }
    }

    void resetAudioStubState()
    {
        std::lock_guard<std::mutex> lock(g_audio_stub_mutex);
        resetAudioStubStateUnlocked();
    }

    void sceSdCallBack(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSdCallBack", rdram, ctx, runtime);
    }

    // ---------------------------------------------------------------------------------------------------------
    // [tc3-recomp] libsd on an external SPU2 core (runtime/tc3_spu2_hooks.h; PCSX2's SPU2 for Time Crisis 3).
    // What Sony's libsd does with each call, as register writes. References: ps2sdk's open libsd
    // (iop/sound/libsd: register table, sceSdInit sequence, core attribute bits, address shifts, batch codes,
    // effect attributes) and Fukami's rspu2_driver.cpp (GPL-3: the reverb presets and work-area sizes, which
    // are libsd's). Register offsets as PCSX2's SPU2/regs.h. Only what the game was seen to use is exercised:
    // Init, Set/Get Param, Switch, Addr, CoreAttr, SetEffectAttr, ProcBatch, VoiceTrans (write) and its status.
    // ---------------------------------------------------------------------------------------------------------
    namespace
    {
        bool sdCoreActive()
        {
            return g_tc3Spu2.write16 != nullptr && g_tc3Spu2.read16 != nullptr;
        }
        void spuW(uint32_t reg, uint16_t value) { g_tc3Spu2.write16(reg, value); }
        uint16_t spuR(uint32_t reg) { return g_tc3Spu2.read16(reg); }
        constexpr uint32_t sdC(uint32_t core) { return core ? 0x400u : 0u; } // voice block of core 1
        constexpr uint32_t sdX(uint32_t core) { return core ? 0x28u : 0u; }  // 0x760 block of core 1
        constexpr uint32_t kSdNoRegister = 0xFFFFFFFFu;

        // entry = (register group << 8) | flags | (voice << 1) | core
        uint32_t sdParamRegister(uint32_t entry)
        {
            const uint32_t group = (entry >> 8u) & 0xFFu, core = entry & 1u, voice = (entry >> 1u) & 0x1Fu;
            if (group <= 7u)
                return voice < 24u ? group * 2u + voice * 16u + sdC(core) : kSdNoRegister; // VOLL .. VOLXR
            if (group == 8u)
                return 0x198u + sdC(core); // MMIX
            if (group <= 0x12u)
                return 0x760u + (group - 9u) * 2u + sdX(core); // MVOLL .. MVOLXR
            return kSdNoRegister;
        }
        uint32_t sdSwitchRegister(uint32_t entry)
        {
            static constexpr uint16_t table[9] = {0x180, 0x184, 0x1A0, 0x1A4, 0x340, 0x188, 0x18C, 0x190, 0x194}; // PMON NON KON KOFF ENDX VMIXL VMIXEL VMIXR VMIXER
            const uint32_t group = (entry >> 8u) & 0xFFu;
            return group >= 0x13u && group <= 0x1Bu ? table[group - 0x13u] + sdC(entry & 1u) : kSdNoRegister;
        }
        uint32_t sdAddrRegister(uint32_t entry)
        {
            const uint32_t group = (entry >> 8u) & 0xFFu, core = entry & 1u, voice = (entry >> 1u) & 0x1Fu;
            switch (group)
            {
            case 0x1C: return 0x2E0u + sdC(core); // ESA
            case 0x1D: return 0x33Cu + sdC(core); // EEA (upper part only)
            case 0x1E: return 0x1A8u + sdC(core); // TSA
            case 0x1F: return 0x19Cu + sdC(core); // IRQA
            case 0x20: case 0x21: case 0x22:      // SSA, LSAX, NAX
                return voice < 24u ? 0x1C0u + (group - 0x20u) * 4u + voice * 12u + sdC(core) : kSdNoRegister;
            default: return kSdNoRegister;
            }
        }

        void sdSetParam(uint32_t entry, uint32_t value)
        {
            if (const uint32_t group = (entry >> 8u) & 0xFFu; group == 0x0Fu || group == 0x10u)
            {
                const int32_t volume = static_cast<int16_t>(value & 0xFFFFu);
                g_coreInputVolume[entry & 1u][group - 0x0Fu].store(volume, std::memory_order_relaxed);
                if (volume != 0)
                    g_coreInputVolumeSet[entry & 1u].store(true, std::memory_order_relaxed);
            }
            // [tc2-recomp] TC3_SD_VOLUMES=1: every change of the master, effect, CD-input and sound-data-input
            // volumes (parameter groups 0x09..0x10), to see what level the game asks for its streamed sound.
            {
                static const bool show = std::getenv("TC3_SD_VOLUMES") != nullptr;
                const uint32_t group = (entry >> 8u) & 0xFFu;
                if (show && group >= 0x09u && group <= 0x10u)
                {
                    static uint32_t last[2][8];
                    static bool have[2][8];
                    const uint32_t core = entry & 1u, slot = group - 0x09u;
                    if (!have[core][slot] || last[core][slot] != value)
                    {
                        static const char *const names[8] = {"MVOLL", "MVOLR", "EVOLL", "EVOLR", "AVOLL", "AVOLR", "BVOLL", "BVOLR"};
                        have[core][slot] = true;
                        last[core][slot] = value;
                        std::fprintf(stderr, "[sd:volume] core %u %s = 0x%04x\n", core, names[slot], value & 0xFFFFu);
                    }
                }
            }
            if (const uint32_t reg = sdParamRegister(entry); reg != kSdNoRegister)
                spuW(reg, static_cast<uint16_t>(value));
        }
        uint32_t sdGetParam(uint32_t entry)
        {
            const uint32_t reg = sdParamRegister(entry);
            return reg != kSdNoRegister ? spuR(reg) : 0u;
        }
        void sdSetSwitch(uint32_t entry, uint32_t value)
        {
            if (const uint32_t reg = sdSwitchRegister(entry); reg != kSdNoRegister)
            {
                spuW(reg, static_cast<uint16_t>(value));
                spuW(reg + 2u, static_cast<uint16_t>((value >> 16u) & 0xFFu));
            }
        }
        uint32_t sdGetSwitch(uint32_t entry)
        {
            const uint32_t reg = sdSwitchRegister(entry);
            return reg != kSdNoRegister ? (spuR(reg) | (static_cast<uint32_t>(spuR(reg + 2u) & 0xFFu) << 16u)) : 0u;
        }
        // value: a byte address in SPU2 RAM; the registers hold it in words, upper part then lower part
        void sdSetAddr(uint32_t entry, uint32_t value)
        {
            const uint32_t reg = sdAddrRegister(entry);
            if (reg == kSdNoRegister)
                return;
            spuW(reg, static_cast<uint16_t>(value >> 17u));
            if (((entry >> 8u) & 0xFFu) != 0x1Du)
                spuW(reg + 2u, static_cast<uint16_t>((value >> 1u) & 0xFFF8u));
        }
        uint32_t sdGetAddr(uint32_t entry)
        {
            const uint32_t reg = sdAddrRegister(entry);
            if (reg == kSdNoRegister)
                return 0u;
            const uint32_t high = static_cast<uint32_t>(spuR(reg)) << 17u;
            return ((entry >> 8u) & 0xFFu) == 0x1Du ? high : (high | (static_cast<uint32_t>(spuR(reg + 2u)) << 1u));
        }

        uint16_t g_sdSpdifMode = 0;
        // entry = (attribute << 1) | core: 1 effect enable, 2 IRQ enable, 3 mute enable, 4 noise clock, 5 S/PDIF mode
        void sdSetCoreAttr(uint32_t entry, uint32_t value)
        {
            const uint32_t core = entry & 1u, which = entry & 0xEu, reg = 0x19Au + sdC(core);
            if (which == 0xAu)
            {
                g_sdSpdifMode = static_cast<uint16_t>(value); // digital output: nothing to drive here
                return;
            }
            uint16_t attr = spuR(reg);
            if (which == 0x8u)
                attr = static_cast<uint16_t>((attr & 0xC0FFu) | ((value & 0x3Fu) << 8u));
            else if (which == 0x2u || which == 0x4u || which == 0x6u)
            {
                static constexpr uint32_t shift[3] = {7u, 6u, 14u};
                const uint32_t bit = shift[(which >> 1u) - 1u];
                attr = static_cast<uint16_t>((attr & ~(1u << bit)) | ((value & 1u) << bit));
            }
            else
                return;
            spuW(reg, attr);
        }
        uint32_t sdGetCoreAttr(uint32_t entry)
        {
            const uint32_t which = entry & 0xEu;
            const uint16_t attr = spuR(0x19Au + sdC(entry & 1u));
            switch (which)
            {
            case 0x2: return (attr >> 7u) & 1u;
            case 0x4: return (attr >> 6u) & 1u;
            case 0x6: return (attr >> 14u) & 1u;
            case 0x8: return (attr >> 8u) & 0x3Fu;
            case 0xA: return g_sdSpdifMode;
            default: return 0u;
            }
        }

        uint32_t sdEffectEnd(uint32_t core) { return (static_cast<uint32_t>(spuR(0x33Cu + sdC(core))) << 17u) | 0x1FFFFu; }
        void sdSetEffectStart(uint32_t core, uint32_t byteAddress)
        {
            spuW(0x2E0u + sdC(core), static_cast<uint16_t>(byteAddress >> 17u));
            spuW(0x2E2u + sdC(core), static_cast<uint16_t>(byteAddress >> 1u));
        }

        // sceSdInit: flag 0 = cold start (the full reset), 1 = hot.
        void sdInit(uint32_t flag)
        {
            flag &= 1u;
            spuW(0x7C6u, 0x0900u); // S/PDIF mode, media, 0x7CA
            spuW(0x7C8u, 0x0200u);
            spuW(0x7CAu, 0x0008u);
            spuW(0x7C0u, 0x0000u);
            spuW(0x7C0u, 0x8000u);
            for (uint32_t core = 0; core < 2u; ++core)
            {
                spuW(0x1B0u + sdC(core), 0u);
                spuW(0x19Au + sdC(core), 0u);
                spuW(0x19Au + sdC(core), 0x8000u); // SPU2 on
                spuW(0x760u + sdX(core), 0u);
                spuW(0x762u + sdX(core), 0u);
                spuW(0x1A4u + sdC(core), 0xFFFFu); // key off
                spuW(0x1A6u + sdC(core), 0xFFFFu);
            }
            spuW(0x580u, 0u); // PMON and NON of core 1
            spuW(0x582u, 0u);
            spuW(0x584u, 0u);
            spuW(0x586u, 0u);

            // The block every voice is parked on: 16 words at word address 0x2800 (a looping silent ADPCM block
            // and an empty one).
            static constexpr uint8_t parked[32] = {7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7};
            if (g_tc3Spu2.upload)
                g_tc3Spu2.upload(0, 0x5000u, parked, sizeof(parked));
            for (uint32_t core = 0; core < 2u; ++core)
                for (uint32_t voice = 0; voice < 24u; ++voice)
                {
                    const uint32_t vp = voice * 16u + sdC(core), va = 0x1C0u + voice * 12u + sdC(core);
                    spuW(vp + 0x0u, 0u);      // VOLL
                    spuW(vp + 0x2u, 0u);      // VOLR
                    spuW(vp + 0x4u, 0x3FFFu); // PITCH
                    spuW(vp + 0x6u, 0u);      // ADSR1
                    spuW(vp + 0x8u, 0u);      // ADSR2
                    spuW(va, 0u);             // SSA
                    spuW(va + 2u, 0x2800u);
                }
            for (uint32_t core = 0; core < 2u; ++core)
            {
                spuW(0x1A0u + sdC(core), 0xFFFFu); // key on all
                spuW(0x1A2u + sdC(core), 0x00FFu);
            }
            for (uint32_t core = 0; core < 2u; ++core)
            {
                spuW(0x1A4u + sdC(core), 0xFFFFu); // key off all
                spuW(0x1A6u + sdC(core), 0x00FFu);
            }
            spuW(0x340u, 0u); // ENDX of core 0
            spuW(0x342u, 0u);

            spuW(0x7C0u, 0xC032u);
            spuW(0x19Au, static_cast<uint16_t>(0xC000u | (flag ? 0x80u : 0u)));         // on, not muted (+ effects)
            spuW(0x59Au, static_cast<uint16_t>(0xC000u | (flag ? 0x80u : 0u) | 0x01u)); // core 1 also takes core 0's output
            for (uint32_t core = 0; core < 2u; ++core)
                for (uint32_t reg : {0x188u, 0x190u, 0x18Cu, 0x194u}) // VMIXL, VMIXR, VMIXEL, VMIXER
                {
                    spuW(reg + sdC(core), 0xFFFFu);
                    spuW(reg + 2u + sdC(core), 0x00FFu);
                }
            spuW(0x198u, 0x0FF0u); // MMIX
            spuW(0x598u, 0x0FFCu);
            if (!flag)
            {
                for (uint32_t core = 0; core < 2u; ++core)
                {
                    spuW(0x760u + sdX(core), 0u); // MVOL
                    spuW(0x762u + sdX(core), 0u);
                    spuW(0x764u + sdX(core), 0u); // EVOL
                    spuW(0x766u + sdX(core), 0u);
                }
                spuW(0x33Cu, 0x000Eu); // EEA
                spuW(0x73Cu, 0x000Fu);
            }
            spuW(0x768u, 0u);      // AVOL: external input (core 0's output into core 1)
            spuW(0x76Au, 0u);
            spuW(0x790u, 0x7FFFu);
            spuW(0x792u, 0x7FFFu);
            for (uint32_t core = 0; core < 2u; ++core)
            {
                spuW(0x76Cu + sdX(core), 0u); // BVOL: sound data input
                spuW(0x76Eu + sdX(core), 0u);
            }
            if (!flag)
                for (uint32_t core = 0; core < 2u; ++core)
                    sdSetEffectStart(core, sdEffectEnd(core) - 14u); // effect mode "off": a 16-byte work area
        }

        // sceSdSetEffectAttr. Work-area sizes are in 16-byte units; presets are 32 register fields a mode
        // (0 off, 1 room, 2-4 studio A-C, 5 hall, 6 space, 7 echo, 8 delay, 9 pipe).
        constexpr uint32_t kSdEffectSize[10] = {0x1, 0x26C, 0x1F4, 0x484, 0x6FE, 0xADE, 0xF6C, 0x1804, 0x1804, 0x3C0};
        constexpr uint16_t kSdEffectPreset[10][32] = {
            {0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0001, 0x0001, 0x0000, 0x0000, 0x0000, 0x0000,
             0x0000, 0x0000, 0x0001, 0x0001, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000},
            {0x007d, 0x005b, 0x6d80, 0x54b8, 0xbed0, 0x0000, 0x0000, 0xba80, 0x5800, 0x5300, 0x04d6, 0x0333, 0x03f0, 0x0227, 0x0374, 0x01ef,
             0x0336, 0x01b7, 0x0335, 0x01b6, 0x0334, 0x01b5, 0x0334, 0x01b5, 0x0334, 0x01b5, 0x01b4, 0x0136, 0x00b8, 0x005c, 0x8000, 0x8000},
            {0x0033, 0x0025, 0x70f0, 0x4fa8, 0xbce0, 0x4410, 0xc0f0, 0x9c00, 0x5280, 0x4ec0, 0x03e4, 0x031b, 0x03a4, 0x02af, 0x0372, 0x0266,
             0x031c, 0x025d, 0x025c, 0x018e, 0x022f, 0x0135, 0x01d2, 0x00b7, 0x018f, 0x00b5, 0x00b4, 0x0080, 0x004c, 0x0026, 0x8000, 0x8000},
            {0x00b1, 0x007f, 0x70f0, 0x4fa8, 0xbce0, 0x4510, 0xbef0, 0xb4c0, 0x5280, 0x4ec0, 0x0904, 0x076b, 0x0824, 0x065f, 0x07a2, 0x0616,
             0x076c, 0x05ed, 0x05ec, 0x042e, 0x050f, 0x0305, 0x0462, 0x02b7, 0x042f, 0x0265, 0x0264, 0x01b2, 0x0100, 0x0080, 0x8000, 0x8000},
            {0x00e3, 0x00a9, 0x6f60, 0x4fa8, 0xbce0, 0x4510, 0xbef0, 0xa680, 0x5680, 0x52c0, 0x0dfb, 0x0b58, 0x0d09, 0x0a3c, 0x0bd9, 0x0973,
             0x0b59, 0x08da, 0x08d9, 0x05e9, 0x07ec, 0x04b0, 0x06ef, 0x03d2, 0x05ea, 0x031d, 0x031c, 0x0238, 0x0154, 0x00aa, 0x8000, 0x8000},
            {0x01a5, 0x0139, 0x6000, 0x5000, 0x4c00, 0xb800, 0xbc00, 0xc000, 0x6000, 0x5c00, 0x15ba, 0x11bb, 0x14c2, 0x10bd, 0x11bc, 0x0dc1,
             0x11c0, 0x0dc3, 0x0dc0, 0x09c1, 0x0bc4, 0x07c1, 0x0a00, 0x06cd, 0x09c2, 0x05c1, 0x05c0, 0x041a, 0x0274, 0x013a, 0x8000, 0x8000},
            {0x033d, 0x0231, 0x7e00, 0x5000, 0xb400, 0xb000, 0x4c00, 0xb000, 0x6000, 0x5400, 0x1ed6, 0x1a31, 0x1d14, 0x183b, 0x1bc2, 0x16b2,
             0x1a32, 0x15ef, 0x15ee, 0x1055, 0x1334, 0x0f2d, 0x11f6, 0x0c5d, 0x1056, 0x0ae1, 0x0ae0, 0x07a2, 0x0464, 0x0232, 0x8000, 0x8000},
            {0x0003, 0x0003, 0x7fff, 0x7fff, 0x0000, 0x0000, 0x0000, 0x8100, 0x0000, 0x0000, 0x1ffd, 0x0ffd, 0x1009, 0x0009, 0x0000, 0x0000,
             0x1009, 0x0009, 0x1fff, 0x1fff, 0x1ffe, 0x1ffe, 0x1ffe, 0x1ffe, 0x1ffe, 0x1ffe, 0x1008, 0x1004, 0x0008, 0x0004, 0x8000, 0x8000},
            {0x0003, 0x0003, 0x7fff, 0x7fff, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x1ffd, 0x0ffd, 0x1009, 0x0009, 0x0000, 0x0000,
             0x1009, 0x0009, 0x1fff, 0x1fff, 0x1ffe, 0x1ffe, 0x1ffe, 0x1ffe, 0x1ffe, 0x1ffe, 0x1008, 0x1004, 0x0008, 0x0004, 0x8000, 0x8000},
            {0x0017, 0x0013, 0x70f0, 0x4fa8, 0xbce0, 0x4510, 0xbef0, 0x8500, 0x5f80, 0x54c0, 0x0371, 0x02af, 0x02e5, 0x01df, 0x02b0, 0x01d7,
             0x0358, 0x026a, 0x01d6, 0x011e, 0x012d, 0x00b1, 0x011f, 0x0059, 0x01a0, 0x00e3, 0x0058, 0x0040, 0x0028, 0x0014, 0x8000, 0x8000},
        };

        struct SdEffectAttr // sceSdEffectAttr
        {
            int32_t core;
            int32_t mode;
            int16_t depthL;
            int16_t depthR;
            int32_t delay;
            int32_t feedback;
        };
        SdEffectAttr g_sdEffect[2]{};

        void sdEffectAddressPair(uint32_t reg, uint32_t value) // in 8-byte units: upper part, lower part
        {
            spuW(reg, static_cast<uint16_t>(value >> 14u));
            spuW(reg + 2u, static_cast<uint16_t>(value << 2u));
        }

        int32_t sdSetEffectAttr(uint32_t core, const SdEffectAttr &attr)
        {
            core &= 1u;
            uint32_t mode = static_cast<uint32_t>(attr.mode);
            const bool clear = (mode & 0x100u) != 0u;
            mode &= ~0x100u;
            if (mode > 9u)
                return -1;
            const uint32_t bytes = kSdEffectSize[mode] << 4u;
            const uint32_t start = sdEffectEnd(core) - (bytes - 2u);
            uint16_t field[32];
            std::memcpy(field, kSdEffectPreset[mode], sizeof(field));
            g_sdEffect[core] = attr;
            g_sdEffect[core].core = static_cast<int32_t>(core);
            g_sdEffect[core].delay = (mode == 7u || mode == 8u) ? 0x80 : 0;
            g_sdEffect[core].feedback = mode == 7u ? 0x80 : 0;
            if (mode == 7u || mode == 8u)
            {
                const uint16_t delay = static_cast<uint16_t>((attr.delay + 1) * 32);
                field[7] = static_cast<uint16_t>(attr.feedback * 258);
                field[10] = static_cast<uint16_t>(2u * delay - field[0]);
                field[11] = static_cast<uint16_t>(delay - field[1]);
                field[16] = static_cast<uint16_t>(field[17] + delay);
                field[12] = static_cast<uint16_t>(field[13] + delay);
                field[27] = static_cast<uint16_t>(field[29] + delay);
                field[26] = static_cast<uint16_t>(field[28] + delay);
            }
            const uint32_t attrReg = 0x19Au + sdC(core);
            const bool wasOn = (spuR(attrReg) & 0x80u) != 0u;
            if (wasOn)
                spuW(attrReg, static_cast<uint16_t>(spuR(attrReg) & ~0x80u));
            spuW(0x764u + sdX(core), static_cast<uint16_t>(attr.depthL));
            spuW(0x766u + sdX(core), static_cast<uint16_t>(attr.depthR));
            for (uint32_t n = 0; n < 32u; ++n)
            {
                if (n < 2u)
                    sdEffectAddressPair(0x2E4u + 4u * n + sdC(core), field[n]);
                else if (n < 10u)
                    spuW(0x774u + 2u * (n - 2u) + sdX(core), field[n]);
                else if (n < 30u)
                    sdEffectAddressPair(0x2ECu + 4u * (n - 10u) + sdC(core), field[n]);
                else
                    spuW(0x784u + 2u * (n - 30u) + sdX(core), field[n]);
            }
            sdSetEffectStart(core, start);
            if (clear && mode != 0u && g_tc3Spu2.upload)
            {
                const std::vector<uint8_t> zeros(bytes, 0u);
                g_tc3Spu2.upload(static_cast<int>(core), start, zeros.data(), bytes); // the work area, zeroed
            }
            if (wasOn)
                spuW(attrReg, static_cast<uint16_t>(spuR(attrReg) | 0x80u));
            return 0;
        }

        // TC3_SD_COUNT=1: batch entries by (function, entry), and switch writes with a non-zero value, for the census.
        const bool g_tc3SdCensus = std::getenv("TC3_SD_COUNT") != nullptr;
        std::map<uint32_t, uint32_t> g_tc3SdBatch;
        std::map<uint32_t, uint32_t> g_tc3SdSwitchOn;

        // sceSdProcBatch: entries of { u16 function; u16 entry; u32 value }. Returns the number done, or
        // -1 - index at a function it does not know. The batch and the results are in IOP memory (the game
        // sends the batch there itself before the call; seen: batch 0x167ac0, results 0x1682c0).
        int32_t sdProcBatch(uint8_t *rdram, PS2Runtime *runtime, uint32_t batchAddress, uint32_t returnsAddress, uint32_t count)
        {
            if (count > 4096u || !runtime)
                return -1;
            std::vector<uint8_t> batch(static_cast<size_t>(count) * 8u);
            if (count != 0u && !runtime->readIopMemory(batchAddress, batch.data(), batch.size()))
                return -1;
            std::vector<uint32_t> results(count, 0u);
            for (uint32_t i = 0; i < count; ++i)
            {
                const uint8_t *raw = batch.data() + static_cast<size_t>(i) * 8u;
                uint16_t function = 0, entry = 0;
                uint32_t value = 0;
                std::memcpy(&function, raw, 2);
                std::memcpy(&entry, raw + 2, 2);
                std::memcpy(&value, raw + 4, 4);
                if (g_tc3SdCensus)
                {
                    ++g_tc3SdBatch[(static_cast<uint32_t>(function) << 16) | entry];
                    if (function == 0x02u && value != 0u)
                        ++g_tc3SdSwitchOn[entry];
                }
                switch (function)
                {
                case 0x01: sdSetParam(entry, value); break;
                case 0x02: sdSetSwitch(entry, value); break;
                case 0x03: sdSetAddr(entry, value); break;
                case 0x04: sdSetCoreAttr(entry, value); break;
                case 0x05: // a word into IOP memory
                {
                    const uint32_t word = entry;
                    runtime->writeIopMemory(value, &word, 4u);
                    break;
                }
                case 0x06: // a word into EE memory
                    if (uint8_t *destination = getMemPtr(rdram, value))
                    {
                        const uint32_t word = entry;
                        std::memcpy(destination, &word, 4u);
                    }
                    break;
                case 0x07: // the results so far into EE memory
                    if (uint8_t *destination = getMemPtr(rdram, value))
                        std::memcpy(destination, results.data(), std::min<size_t>(entry, results.size() * 4u));
                    break;
                case 0x10: results[i] = sdGetParam(entry); break;
                case 0x12: results[i] = sdGetSwitch(entry); break;
                case 0x13: results[i] = sdGetAddr(entry); break;
                case 0x14: results[i] = sdGetCoreAttr(entry); break;
                default:
                {
                    static uint32_t unknownLogged = 0;
                    if (unknownLogged++ < 8u)
                        std::fprintf(stderr, "[tc3:sd] batch function %04x not handled (entry %04x value %08x)\n", function, entry, value);
                    return -1 - static_cast<int32_t>(i);
                }
                }
            }
            if (returnsAddress != 0u && count != 0u)
                runtime->writeIopMemory(returnsAddress, results.data(), results.size() * 4u);
            return static_cast<int32_t>(count);
        }
    }

    void sceSdRemote(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {

        const uint32_t cmd = getRegU32(ctx, 5);
        const uint32_t cmdArg0 = getRegU32(ctx, 6);
        const uint32_t cmdArg1 = getRegU32(ctx, 7);
        const uint32_t sp = getRegU32(ctx, 29);
        const uint32_t arg4Reg = getRegU32(ctx, 8);
        const uint32_t arg5Reg = getRegU32(ctx, 9);
        const uint32_t arg6Reg = getRegU32(ctx, 10);
        const uint32_t arg4Stk = FAST_READ32(sp + 0x10u);
        const uint32_t arg5Stk = FAST_READ32(sp + 0x14u);
        const uint32_t arg6Stk = FAST_READ32(sp + 0x18u);
        const uint32_t arg4 = (arg4Reg != 0u) ? arg4Reg : arg4Stk;
        const uint32_t arg5 = (arg5Reg != 0u) ? arg5Reg : arg5Stk;
        const uint32_t arg6 = (arg6Reg != 0u) ? arg6Reg : arg6Stk;

        std::lock_guard<std::mutex> lock(g_audio_stub_mutex);
        g_audio_stub_state.initialized = true;
        {
            // [tc3-recomp] A libsd command this stub has no case for is reported once (the demo uses 8000,
            // 8010, 8030, 8050, 8070, 80b0, 80d0, 80e0, 80f0, 8100 and 8130; gameplay may use more).
            static uint32_t reported[16]{}, reportedCount = 0;
            static constexpr uint32_t known[] = {0x8000u, 0x8010u, 0x8020u, 0x8030u, 0x8040u, 0x8050u, 0x8060u, 0x8070u,
                                                 0x8080u, 0x80B0u, 0x80D0u, 0x80E0u, 0x80F0u, 0x8100u, 0x8130u, 0x8140u};
            if (std::find(std::begin(known), std::end(known), cmd) == std::end(known) &&
                std::find(reported, reported + reportedCount, cmd) == reported + reportedCount && reportedCount < 16u)
            {
                reported[reportedCount++] = cmd;
                std::fprintf(stderr, "[tc3:sd] libsd command %04x is not handled (a0=%08x a1=%08x a4=%08x)\n", cmd, cmdArg0, cmdArg1, arg4);
            }
        }
        {
            // [tc3-recomp] TC3_SD_COUNT=1: which libsd commands the game sends, every five seconds (to see what a
            // silent screen is, or is not, asking for).
            static const bool census = std::getenv("TC3_SD_COUNT") != nullptr;
            if (census)
            {
                static std::map<uint32_t, uint32_t> counts;
                static auto last = std::chrono::steady_clock::now();
                static const auto first = last;
                ++counts[cmd];
                const auto now = std::chrono::steady_clock::now();
                if (now - last >= std::chrono::seconds(5))
                {
                    std::fprintf(stderr, "[tc3:sd-count] %3.0f s:", std::chrono::duration<double>(now - first).count());
                    for (const auto &[command, count] : counts)
                        std::fprintf(stderr, " %04x x%u", command, count);
                    std::fprintf(stderr, "\n[tc3:sd-count]     batch entries (function:entry x count):");
                    for (const auto &[key, count] : g_tc3SdBatch)
                        std::fprintf(stderr, " %x:%04x x%u", key >> 16, key & 0xFFFFu, count);
                    std::fprintf(stderr, "\n[tc3:sd-count]     switches written non-zero:");
                    for (const auto &[entry, count] : g_tc3SdSwitchOn)
                        std::fprintf(stderr, " %04x x%u", entry, count);
                    std::fprintf(stderr, "\n");
                    g_tc3SdBatch.clear();
                    g_tc3SdSwitchOn.clear();
                    counts.clear();
                    last = now;
                }
            }
        }
        const uint32_t core = cmdArg0 & (kLibSdCoreCount - 1u);
        VoiceTransferState &voiceTransfer = g_audio_stub_state.voiceTransfers[core];
        BlockTransferState &blockTransfer = g_audio_stub_state.blockTransfers[core];
        uint32_t returnValue = 0u;

        // [tc3-recomp] With an SPU2 core attached, libsd's calls become register writes on it (the layer above).
        // BlockTrans and its status stay with the stream player below.
        if (sdCoreActive())
        {
            ensureCoreInputStream(runtime); // the output stream that also carries the voices
            bool handled = true;
            switch (cmd)
            {
            case 0x8000u: sdInit(cmdArg0); break;
            case 0x8010u: sdSetParam(cmdArg0, cmdArg1); break;
            case 0x8020u: returnValue = sdGetParam(cmdArg0); break;
            case 0x8030u: sdSetSwitch(cmdArg0, cmdArg1); break;
            case 0x8040u: returnValue = sdGetSwitch(cmdArg0); break;
            case 0x8050u: sdSetAddr(cmdArg0, cmdArg1); break;
            case 0x8060u: returnValue = sdGetAddr(cmdArg0); break;
            case 0x8070u: sdSetCoreAttr(cmdArg0, cmdArg1); break;
            case 0x8080u: returnValue = sdGetCoreAttr(cmdArg0); break;
            case 0x80B0u: returnValue = static_cast<uint32_t>(sdProcBatch(rdram, runtime, cmdArg0, cmdArg1, arg4)); break;
            case 0x8130u: // sceSdSetEffectAttr(core, attr)
                if (const uint8_t *raw = getConstMemPtr(rdram, cmdArg1))
                {
                    SdEffectAttr attr{};
                    std::memcpy(&attr, raw, sizeof(attr));
                    returnValue = static_cast<uint32_t>(sdSetEffectAttr(cmdArg0, attr));
                }
                break;
            case 0x8140u: // sceSdGetEffectAttr(core, attr)
                if (uint8_t *raw = getMemPtr(rdram, cmdArg1))
                    std::memcpy(raw, &g_sdEffect[cmdArg0 & 1u], sizeof(SdEffectAttr));
                break;
            case kLibSdCmdVoiceTrans: // (core, mode, IOP address, SPU2 address, size)
            {
                voiceTransfer.sourceAddress = arg4;
                voiceTransfer.destinationAddress = arg5;
                voiceTransfer.size = arg6;
                voiceTransfer.mode = static_cast<uint16_t>(cmdArg1);
                voiceTransfer.completed = true;
                if (g_tc3SdCensus)
                    std::fprintf(stderr, "[tc3:sd-count] VoiceTrans core %u mode %x iop %x spu %x size %x ra %x\n", core, cmdArg1, arg4, arg5, arg6, getRegU32(ctx, 31));
                if ((cmdArg1 & kLibSdTransDirectionMask) == 0u && arg6 != 0u && arg6 <= 0x200000u && runtime && g_tc3Spu2.upload)
                {
                    std::vector<uint8_t> data(arg6);
                    if (runtime->readIopMemory(arg4, data.data(), data.size()))
                        g_tc3Spu2.upload(static_cast<int>(core), arg5, data.data(), arg6);
                }
                returnValue = ((cmdArg1 & kLibSdTransModeIo) != 0u) ? 0u : arg6;
                break;
            }
            case kLibSdCmdVoiceTransStatus:
                returnValue = (g_tc3Spu2.uploadBusy && g_tc3Spu2.uploadBusy(static_cast<int>(core))) ? 0u : 1u;
                break;
            default:
                handled = false;
                break;
            }
            if (handled)
            {
                setReturnU32(ctx, returnValue);
                return;
            }
        }

        if (cmd == kLibSdCmdVoiceTrans)
        {
            voiceTransfer.sourceAddress = arg4;
            voiceTransfer.destinationAddress = arg5;
            voiceTransfer.size = arg6;
            voiceTransfer.mode = static_cast<uint16_t>(cmdArg1);
            voiceTransfer.completed = true;

            // sceSdVoiceTrans returns the transferred byte count for DMA
            // mode and zero for its synchronous programmed-I/O mode.
            returnValue = ((voiceTransfer.mode & kLibSdTransModeIo) != 0u)
                              ? 0u
                              : voiceTransfer.size;

            PS2_IF_AGRESSIVE_LOGS({
                std::cerr << "[Audio:VoiceTrans] core=" << core
                          << " src=0x" << std::hex << voiceTransfer.sourceAddress
                          << " dest=0x" << voiceTransfer.destinationAddress
                          << " size=0x" << voiceTransfer.size
                          << " mode=0x" << voiceTransfer.mode
                          << std::dec << std::endl;
            });
        }
        else if (cmd == kLibSdCmdBlockTrans)
        {
            const uint32_t direction = cmdArg1 & kLibSdTransDirectionMask;
            if (direction == kLibSdTransStop)
            {
                returnValue = currentBlockStatus(blockTransfer);
                blockTransfer = {};
                g_coreInput[core].active.store(false, std::memory_order_release); // [tc3-recomp]
            }
            else if (arg4 != 0u && arg5 != 0u)
            {
                blockTransfer.base = arg4 & kAudioPositionMask;
                blockTransfer.size = arg5;
                blockTransfer.pauseBase =
                    ((arg6 != 0u) ? arg6 : arg4) & kAudioPositionMask;
                blockTransfer.mode = static_cast<uint16_t>(cmdArg1);
                blockTransfer.loop = (cmdArg1 & kLibSdTransLoop) != 0u;

                const uint32_t pauseOffset =
                    (blockTransfer.pauseBase - blockTransfer.base) & kAudioPositionMask;
                blockTransfer.offset = (pauseOffset < blockTransfer.size) ? pauseOffset : 0u;
                blockTransfer.statusTraceCount = 0u;
                blockTransfer.active = true;
                returnValue = 0u;

                // [tc3-recomp] play it: frames start at the pause offset (whole L/R block pairs)
                CoreInputStream &s = g_coreInput[core];
                s.active.store(false, std::memory_order_release);
                s.base.store(blockTransfer.base, std::memory_order_relaxed);
                s.size.store(blockTransfer.size, std::memory_order_relaxed);
                s.loop.store(blockTransfer.loop, std::memory_order_relaxed);
                s.frame.store(static_cast<uint64_t>(blockTransfer.offset / kCoreInputPair) * 256u,
                              std::memory_order_relaxed);
                ensureCoreInputStream(runtime);
                s.active.store(true, std::memory_order_release);
            }
            else
            {
                returnValue = std::numeric_limits<uint32_t>::max();
            }

            PS2_IF_AGRESSIVE_LOGS({
                std::cerr << "[Audio:BlockTrans] core=" << core
                          << " active=" << blockTransfer.active
                          << " base=0x" << std::hex << blockTransfer.base
                          << " size=0x" << blockTransfer.size
                          << " pause=0x" << blockTransfer.pauseBase
                          << " offset=0x" << blockTransfer.offset
                          << std::dec << std::endl;
            });
        }
        else if (cmd == kLibSdCmdVoiceTransStatus)
        {
            returnValue = voiceTransfer.completed ? 1u : 0u;
        }
        else if (cmd == kLibSdCmdBlockTransStatus)
        {
            if (blockTransfer.active && blockTransfer.size != 0u && g_coreInputStreamStarted.load())
            {
                // [tc3-recomp] the real playback position (the transfer runs in whole L/R block pairs)
                const uint32_t played = coreInputByteOffset(g_coreInput[core].frame.load(std::memory_order_relaxed),
                                                            blockTransfer.size);
                blockTransfer.offset = (played / kCoreInputPair) * kCoreInputPair;
            }
            else if (blockTransfer.active && blockTransfer.size != 0u)
            {
                blockTransfer.offset = (blockTransfer.offset + kAudioTransferUnit) % blockTransfer.size;
                if (blockTransfer.statusTraceCount < 32u)
                {
                    PS2_IF_AGRESSIVE_LOGS({
                        std::cerr << "[Audio:BlockStatus] core=" << core
                                  << " status=0x" << std::hex << currentBlockStatus(blockTransfer)
                                  << " offset=0x" << blockTransfer.offset
                                  << " size=0x" << blockTransfer.size
                                  << std::dec << std::endl;
                    });
                    ++blockTransfer.statusTraceCount;
                }
            }
            returnValue = currentBlockStatus(blockTransfer);
        }
        else if (cmd == kLibSdCmdSetParam)
        {
            (void)cmdArg0;
            (void)cmdArg1;
            returnValue = 0u;
        }

        setReturnU32(ctx, returnValue);
    }

    // [cz-recomp] 2026-11-21: a module's sceSdBlockTrans on the IOP: a ring in IOP memory played into a core's
    // sound-data input (Crisis Zone's music: YGYSND streams it from the disc through a 64 KB ring, BlockTrans mode
    // 0x13 = write from a start address, looping). It is played by the same core input stream as the EE's block
    // transfers (g_coreInput). On the console an interrupt comes each time half the ring has been transferred and the
    // module's handler (sceSdSetTransIntrHandler) refills that half; here the halves played are counted from the
    // stream's position (iopLibsdTransInterrupts) and the IOP calls the handler when the count goes up
    // (IopHost::libsdTransInterrupts). The guest LIBSD's own BlockTrans reached nothing: the module started the
    // stream, got no interrupt and stopped it 3 s later, so there was no music.
    namespace
    {
        struct IopBlockStream
        {
            bool active = false;
            uint32_t base = 0u, size = 0u;
            uint64_t startFrame = 0u;
        };
        IopBlockStream g_iopBlock[2]; // the IOP's thread (the game thread) only
    }

    uint32_t iopLibsdTransInterrupts(int core)
    {
        const IopBlockStream &b = g_iopBlock[core & 1];
        if (!b.active || b.size < 2u * kCoreInputPair)
            return 0u;
        const uint64_t halfFrames = (b.size / 2u) / 4u;
        const uint64_t frame = g_coreInput[core & 1].frame.load(std::memory_order_relaxed);
        return frame > b.startFrame ? static_cast<uint32_t>(frame / halfFrames - b.startFrame / halfFrames) : 0u;
    }

    // [tc3-recomp] libsd as called by a module on the IOP (the music player IOCDVD.IRX streams its track into
    // voices 22 and 23 of core 1 this way). The same register layer as sceSdRemote above, without the RPC.
    bool iopLibsdImport(PS2Runtime *runtime, uint32_t ordinal, const uint32_t *args, uint32_t &result)
    {
        if (!sdCoreActive())
            return false;
        static const bool off = std::getenv("TC3_IOP_MUSIC_OFF") != nullptr; // A/B: the module's calls go to the guest LIBSD again
        if (off)
            return false;
        // [cz-recomp] 2026-11-21: the output stream (which also mixes the SPU2 core's voices) starts here too. It was
        // started only by the EE's libsd calls; Crisis Zone drives its sound from IOP modules alone (MODHSYN,
        // YGYSND), so the core was never mixed and nothing played.
        static bool streamStarted = false;
        if (!streamStarted)
        {
            streamStarted = true;
            ensureCoreInputStream(runtime);
        }
        // [cz-recomp] TC3_SD_TRACE=1: the modules' uploads, voice addresses, pitches and key-ons / -offs, with the time
        // in ms since their first call (about where a TC3_SPU2_CAPTURE recording starts); at most 40,000 lines.
        static const bool sdTrace = std::getenv("TC3_SD_TRACE") != nullptr;
        if (sdTrace)
        {
            static const auto t0 = std::chrono::steady_clock::now();
            static uint32_t lines = 0;
            const uint32_t group = (args[0] >> 8u) & 0xFFu;
            const bool show = ordinal == 4u || ordinal == 9u || ordinal == 17u || ordinal == 18u || ordinal == 26u ||
                              ordinal == 30u || (ordinal == 5u && group == 2u) ||
                              (ordinal == 7u && (group == 0x15u || group == 0x16u) && (args[1] & 0xFFFFFFu) != 0u);
            if (show && lines < 40000u)
            {
                ++lines;
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                uint64_t hash = 0u; // VoiceTrans: FNV-1a of the bytes it sends, to see whether a reused buffer was refilled
                if (ordinal == 17u && args[4] != 0u && args[4] <= 0x200000u && runtime)
                {
                    std::vector<uint8_t> data(args[4]);
                    if (runtime->readIopMemory(args[2], data.data(), data.size()))
                    {
                        hash = 14695981039346656037ull;
                        for (const uint8_t byte : data)
                            hash = (hash ^ byte) * 1099511628211ull;
                    }
                }
                std::fprintf(stderr, "[sd-trace] %10.1f export %2u %08x %08x %08x %08x %08x %016llx\n", ms, ordinal, args[0], args[1],
                             args[2], args[3], args[4], static_cast<unsigned long long>(hash));
            }
        }
        static std::map<uint32_t, uint32_t> counts;
        static auto last = std::chrono::steady_clock::now();
        if (g_tc3SdCensus)
        {
            ++counts[ordinal];
            const auto now = std::chrono::steady_clock::now();
            if (now - last >= std::chrono::seconds(5))
            {
                std::fprintf(stderr, "[tc3:sd-iop] calls by ordinal:");
                for (const auto &[which, count] : counts)
                    std::fprintf(stderr, " %u x%u", which, count);
                std::fprintf(stderr, "\n");
                counts.clear();
                last = now;
            }
        }
        const uint32_t core = args[0] & 1u;
        switch (ordinal)
        {
        case 5u: sdSetParam(args[0], args[1]); result = 0u; return true;
        // [cz-recomp] 2026-11-21: the getters too (LIBSD.IRX's exports 6 and 8, checked in its code). They went to the
        // guest LIBSD, whose register reads see stored values the core never updates: Crisis Zone's synthesizer reads
        // ENDX / ENVX this way about 1,000 times a second to know when its notes have ended.
        case 6u: result = sdGetParam(args[0]); return true;
        case 7u: sdSetSwitch(args[0], args[1]); result = 0u; return true;
        case 8u: result = sdGetSwitch(args[0]); return true;
        case 9u: sdSetAddr(args[0], args[1]); result = 0u; return true;
        case 10u: result = sdGetAddr(args[0]); return true;
        case 11u: sdSetCoreAttr(args[0], args[1]); result = 0u; return true;
        case 17u: // sceSdVoiceTrans(core, mode, IOP address, SPU2 address, size)
            if ((args[1] & kLibSdTransDirectionMask) == 0u && args[4] != 0u && args[4] <= 0x200000u && runtime && g_tc3Spu2.upload)
            {
                std::vector<uint8_t> data(args[4]);
                if (runtime->readIopMemory(args[2], data.data(), data.size()))
                    g_tc3Spu2.upload(static_cast<int>(core), args[3], data.data(), args[4]);
            }
            result = ((args[1] & kLibSdTransModeIo) != 0u) ? 0u : args[4];
            return true;
        case 18u: // [cz-recomp] sceSdBlockTrans(core, mode, IOP address, size, start address): see iopLibsdTransInterrupts
        {
            CoreInputStream &s = g_coreInput[core];
            IopBlockStream &b = g_iopBlock[core];
            const uint32_t direction = args[1] & kLibSdTransDirectionMask;
            // a stream the EE started on this core (sceSdRemote: the Time Crisis games' movie sound) is never touched
            const bool eeStream = s.active.load(std::memory_order_acquire) && !b.active;
            if (direction == kLibSdTransStop)
            {
                if (b.active)
                    s.active.store(false, std::memory_order_release);
                b.active = false;
                result = 0u;
                return true;
            }
            if (eeStream || (direction != 0u && direction != 3u) || args[2] == 0u || args[3] < 2u * kCoreInputPair || args[3] > 0x200000u)
                return false; // the EE's stream, reading from the SPU2, or not a ring: left to the guest LIBSD as before
            b.base = args[2] & kAudioPositionMask;
            b.size = args[3] & ~(kCoreInputPair - 1u);
            const uint32_t from = direction == 3u ? ((args[4] - b.base) & kAudioPositionMask) : 0u;
            b.startFrame = static_cast<uint64_t>((from < b.size ? from : 0u) / kCoreInputPair) * 256u;
            s.active.store(false, std::memory_order_release);
            s.base.store(b.base, std::memory_order_relaxed);
            s.size.store(b.size, std::memory_order_relaxed);
            s.loop.store((args[1] & kLibSdTransLoop) != 0u, std::memory_order_relaxed);
            s.frame.store(b.startFrame, std::memory_order_relaxed);
            b.active = true;
            ensureCoreInputStream(runtime);
            s.active.store(true, std::memory_order_release);
            result = 0u;
            return true;
        }
        case 20u: // [cz-recomp] sceSdBlockTransStatus(core, flag): (half being played << 24) | IOP address
        {
            const IopBlockStream &b = g_iopBlock[core];
            if (!b.active)
            {
                result = 0u;
                return true;
            }
            const uint32_t offset = coreInputByteOffset(g_coreInput[core].frame.load(std::memory_order_relaxed), b.size);
            result = ((offset >= b.size / 2u ? 1u : 0u) << 24u) | ((b.base + offset) & kAudioPositionMask);
            return true;
        }
        case 26u: // [cz-recomp] sceSdSetTransIntrHandler(core, handler, argument): kept by the IOP (it calls it)
            result = 0u;
            return true;
        case 30u: // [cz-recomp] sceSdStopTrans(core): an IOP block stream stops; uploads are taken whole at their call
            if (g_iopBlock[core].active)
                g_coreInput[core].active.store(false, std::memory_order_release);
            g_iopBlock[core].active = false;
            result = 0u;
            return true;
        case 19u: // sceSdVoiceTransStatus(core, flag)
            result = (g_tc3Spu2.uploadBusy && g_tc3Spu2.uploadBusy(static_cast<int>(core))) ? 0u : 1u;
            if (sdTrace)
            {
                static uint32_t shown = 0;
                if (shown++ < 3000u)
                    std::fprintf(stderr, "[sd-trace] status core %u flag %u -> %u\n", core, args[1], result);
            }
            return true;
        default:
            // [cz-recomp] TC3_SD_COUNT=1 also shows the first calls of each export left to the guest LIBSD, with
            // their arguments (to see what a game needs beyond the exports handled here)
            if (g_tc3SdCensus)
            {
                static std::map<uint32_t, uint32_t> shown;
                if (shown[ordinal]++ < 4u)
                    std::fprintf(stderr, "[tc3:sd-iop] export %u left to the guest LIBSD: %08x %08x %08x %08x %08x\n", ordinal,
                                 args[0], args[1], args[2], args[3], args[4]);
            }
            return false;
        }
    }

    void sceSdRemoteInit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)rdram;
        (void)runtime;

        std::lock_guard<std::mutex> lock(g_audio_stub_mutex);
        resetAudioStubStateUnlocked();
        g_audio_stub_state.initialized = true;
        setReturnS32(ctx, 0);
    }

    void sceSdTransToIOP(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSdTransToIOP", rdram, ctx, runtime);
    }

    void sceSSyn_BreakAtick(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSSyn_BreakAtick", rdram, ctx, runtime);
    }

    void sceSSyn_ClearBreakAtick(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSSyn_ClearBreakAtick", rdram, ctx, runtime);
    }

    void sceSSyn_SendExcMsg(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSSyn_SendExcMsg", rdram, ctx, runtime);
    }

    void sceSSyn_SendNrpnMsg(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSSyn_SendNrpnMsg", rdram, ctx, runtime);
    }

    void sceSSyn_SendRpnMsg(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSSyn_SendRpnMsg", rdram, ctx, runtime);
    }

    void sceSSyn_SendShortMsg(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSSyn_SendShortMsg", rdram, ctx, runtime);
    }

    void sceSSyn_SetChPriority(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSSyn_SetChPriority", rdram, ctx, runtime);
    }

    void sceSSyn_SetMasterVolume(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSSyn_SetMasterVolume", rdram, ctx, runtime);
    }

    void sceSSyn_SetOutPortVolume(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSSyn_SetOutPortVolume", rdram, ctx, runtime);
    }

    void sceSSyn_SetOutputAssign(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSSyn_SetOutputAssign", rdram, ctx, runtime);
    }

    void sceSSyn_SetOutputMode(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 0);
    }

    void sceSSyn_SetPortMaxPoly(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSSyn_SetPortMaxPoly", rdram, ctx, runtime);
    }

    void sceSSyn_SetPortVolume(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSSyn_SetPortVolume", rdram, ctx, runtime);
    }

    void sceSSyn_SetTvaEnvMode(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSSyn_SetTvaEnvMode", rdram, ctx, runtime);
    }

    void sceSynthesizerAmpProcI(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerAmpProcI", rdram, ctx, runtime);
    }

    void sceSynthesizerAmpProcNI(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerAmpProcNI", rdram, ctx, runtime);
    }

    void sceSynthesizerAssignAllNoteOff(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerAssignAllNoteOff", rdram, ctx, runtime);
    }

    void sceSynthesizerAssignAllSoundOff(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerAssignAllSoundOff", rdram, ctx, runtime);
    }

    void sceSynthesizerAssignHoldChange(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerAssignHoldChange", rdram, ctx, runtime);
    }

    void sceSynthesizerAssignNoteOff(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerAssignNoteOff", rdram, ctx, runtime);
    }

    void sceSynthesizerAssignNoteOn(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerAssignNoteOn", rdram, ctx, runtime);
    }

    void sceSynthesizerCalcEnv(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerCalcEnv", rdram, ctx, runtime);
    }

    void sceSynthesizerCalcPortamentPitch(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerCalcPortamentPitch", rdram, ctx, runtime);
    }

    void sceSynthesizerCalcTvfCoefAll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerCalcTvfCoefAll", rdram, ctx, runtime);
    }

    void sceSynthesizerCalcTvfCoefF0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerCalcTvfCoefF0", rdram, ctx, runtime);
    }

    void sceSynthesizerCent2PhaseInc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerCent2PhaseInc", rdram, ctx, runtime);
    }

    void sceSynthesizerChangeEffectSend(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangeEffectSend", rdram, ctx, runtime);
    }

    void sceSynthesizerChangeHsPanpot(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangeHsPanpot", rdram, ctx, runtime);
    }

    void sceSynthesizerChangeNrpnCutOff(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangeNrpnCutOff", rdram, ctx, runtime);
    }

    void sceSynthesizerChangeNrpnLfoDepth(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangeNrpnLfoDepth", rdram, ctx, runtime);
    }

    void sceSynthesizerChangeNrpnLfoRate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangeNrpnLfoRate", rdram, ctx, runtime);
    }

    void sceSynthesizerChangeOutAttrib(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangeOutAttrib", rdram, ctx, runtime);
    }

    void sceSynthesizerChangeOutVol(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangeOutVol", rdram, ctx, runtime);
    }

    void sceSynthesizerChangePanpot(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangePanpot", rdram, ctx, runtime);
    }

    void sceSynthesizerChangePartBendSens(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangePartBendSens", rdram, ctx, runtime);
    }

    void sceSynthesizerChangePartExpression(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangePartExpression", rdram, ctx, runtime);
    }

    void sceSynthesizerChangePartHsExpression(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangePartHsExpression", rdram, ctx, runtime);
    }

    void sceSynthesizerChangePartHsPitchBend(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangePartHsPitchBend", rdram, ctx, runtime);
    }

    void sceSynthesizerChangePartModuration(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangePartModuration", rdram, ctx, runtime);
    }

    void sceSynthesizerChangePartPitchBend(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangePartPitchBend", rdram, ctx, runtime);
    }

    void sceSynthesizerChangePartVolume(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangePartVolume", rdram, ctx, runtime);
    }

    void sceSynthesizerChangePortamento(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangePortamento", rdram, ctx, runtime);
    }

    void sceSynthesizerChangePortamentoTime(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerChangePortamentoTime", rdram, ctx, runtime);
    }

    void sceSynthesizerClearKeyMap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerClearKeyMap", rdram, ctx, runtime);
    }

    void sceSynthesizerClearSpr(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerClearSpr", rdram, ctx, runtime);
    }

    void sceSynthesizerCopyOutput(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerCopyOutput", rdram, ctx, runtime);
    }

    void sceSynthesizerDmaFromSPR(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerDmaFromSPR", rdram, ctx, runtime);
    }

    void sceSynthesizerDmaSpr(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerDmaSpr", rdram, ctx, runtime);
    }

    void sceSynthesizerDmaToSPR(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerDmaToSPR", rdram, ctx, runtime);
    }

    void sceSynthesizerGetPartial(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerGetPartial", rdram, ctx, runtime);
    }

    void sceSynthesizerGetPartOutLevel(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerGetPartOutLevel", rdram, ctx, runtime);
    }

    void sceSynthesizerGetSampleParam(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerGetSampleParam", rdram, ctx, runtime);
    }

    void sceSynthesizerHsMessage(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerHsMessage", rdram, ctx, runtime);
    }

    void sceSynthesizerLfoNone(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerLfoNone", rdram, ctx, runtime);
    }

    void sceSynthesizerLfoProc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerLfoProc", rdram, ctx, runtime);
    }

    void sceSynthesizerLfoSawDown(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerLfoSawDown", rdram, ctx, runtime);
    }

    void sceSynthesizerLfoSawUp(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerLfoSawUp", rdram, ctx, runtime);
    }

    void sceSynthesizerLfoSquare(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerLfoSquare", rdram, ctx, runtime);
    }

    void sceSynthesizerReadNoise(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerReadNoise", rdram, ctx, runtime);
    }

    void sceSynthesizerReadNoiseAdd(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerReadNoiseAdd", rdram, ctx, runtime);
    }

    void sceSynthesizerReadSample16(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerReadSample16", rdram, ctx, runtime);
    }

    void sceSynthesizerReadSample16Add(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerReadSample16Add", rdram, ctx, runtime);
    }

    void sceSynthesizerReadSample8(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerReadSample8", rdram, ctx, runtime);
    }

    void sceSynthesizerReadSample8Add(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerReadSample8Add", rdram, ctx, runtime);
    }

    void sceSynthesizerResetPart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerResetPart", rdram, ctx, runtime);
    }

    void sceSynthesizerRestorDma(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerRestorDma", rdram, ctx, runtime);
    }

    void sceSynthesizerSelectPatch(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerSelectPatch", rdram, ctx, runtime);
    }

    void sceSynthesizerSendShortMessage(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerSendShortMessage", rdram, ctx, runtime);
    }

    void sceSynthesizerSetMasterVolume(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerSetMasterVolume", rdram, ctx, runtime);
    }

    void sceSynthesizerSetRVoice(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerSetRVoice", rdram, ctx, runtime);
    }

    void sceSynthesizerSetupDma(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerSetupDma", rdram, ctx, runtime);
    }

    void sceSynthesizerSetupLfo(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerSetupLfo", rdram, ctx, runtime);
    }

    void sceSynthesizerSetupMidiModuration(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerSetupMidiModuration", rdram, ctx, runtime);
    }

    void sceSynthesizerSetupMidiPanpot(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerSetupMidiPanpot", rdram, ctx, runtime);
    }

    void sceSynthesizerSetupNewNoise(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerSetupNewNoise", rdram, ctx, runtime);
    }

    void sceSynthesizerSetupReleaseEnv(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerSetupReleaseEnv", rdram, ctx, runtime);
    }

    void sceSynthesizerSetuptEnv(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerSetuptEnv", rdram, ctx, runtime);
    }

    void sceSynthesizerSetupTruncateTvaEnv(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerSetupTruncateTvaEnv", rdram, ctx, runtime);
    }

    void sceSynthesizerSetupTruncateTvfPitchEnv(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerSetupTruncateTvfPitchEnv", rdram, ctx, runtime);
    }

    void sceSynthesizerTonegenerator(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerTonegenerator", rdram, ctx, runtime);
    }

    void sceSynthesizerTransposeMatrix(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerTransposeMatrix", rdram, ctx, runtime);
    }

    void sceSynthesizerTvfProcI(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerTvfProcI", rdram, ctx, runtime);
    }

    void sceSynthesizerTvfProcNI(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerTvfProcNI", rdram, ctx, runtime);
    }

    void sceSynthesizerWaitDmaFromSPR(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerWaitDmaFromSPR", rdram, ctx, runtime);
    }

    void sceSynthesizerWaitDmaToSPR(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthesizerWaitDmaToSPR", rdram, ctx, runtime);
    }

    void sceSynthsizerGetDrumPatch(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthsizerGetDrumPatch", rdram, ctx, runtime);
    }

    void sceSynthsizerGetMeloPatch(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthsizerGetMeloPatch", rdram, ctx, runtime);
    }

    void sceSynthsizerLfoNoise(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthsizerLfoNoise", rdram, ctx, runtime);
    }

    void sceSynthSizerLfoTriangle(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceSynthSizerLfoTriangle", rdram, ctx, runtime);
    }
}

bool tc3IopLibsdImport(PS2Runtime *runtime, uint32_t ordinal, const uint32_t *args, uint32_t &result)
{
    return ps2_stubs::iopLibsdImport(runtime, ordinal, args, result);
}

// [cz-recomp] halves of an IOP block stream's ring played since its sceSdBlockTrans (IopHost::libsdTransInterrupts)
uint32_t tc3IopLibsdTransInterrupts(int core)
{
    return ps2_stubs::iopLibsdTransInterrupts(core);
}
