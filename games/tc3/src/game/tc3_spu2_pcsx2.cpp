// In-game sound through PCSX2's SPU2 core. TC3_SPU2_PCSX2=<folder> loads tc3-pcsx2-spu2.dll from that folder
// (third_party/pcsx2_spu2_bridge, built by tools\build_pcsx2_spu2.bat: PCSX2 2.8.2's SPU2 unmodified behind
// Fukami's rrv_pcsx2_spu2 interface, GPL-3) and gives the libsd command layer in the runtime
// (Kernel/Stubs/Audio.cpp) the register, upload and mixing hooks of runtime/tc3_spu2_hooks.h.
//
// Clock. The core is told the time in IOP cycles (768 a 48 kHz frame) with every call. Here the audio device is
// the clock: each audio callback advances the core by exactly the frames it is about to play, so the core never
// runs ahead of or behind the output and nothing has to be resampled. A command from the game between two
// callbacks is stamped with the time of the last callback plus the host time since, held below the next
// callback's end, so key-ons land on the right sample and not on a 21 ms grid. If no callback has come for
// 200 ms (no audio device) the stamps follow host time, so uploads still finish.
//
// Uploads. sceSdVoiceTrans is a DMA into SPU2 RAM that takes real time on the console (24 IOP cycles a
// halfword), and a second one must not start on the same core before the first is done. They are queued here per
// core and started one after another on the core's own "DMA done" event; the core's ATTR DMA bits are set and
// cleared around each as libsd does. sceSdVoiceTransStatus reports done when the queue is empty.
#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "../../third_party/pcsx2_spu2_bridge/rrv_pcsx2_spu2.h"
#include "ps2_runtime.h"
#include "runtime/tc3_spu2_hooks.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace
{
    struct Api
    {
        decltype(&rrv_spu2_create) create = nullptr;
        decltype(&rrv_spu2_destroy) destroy = nullptr;
        decltype(&rrv_spu2_write16) write16 = nullptr;
        decltype(&rrv_spu2_read16) read16 = nullptr;
        decltype(&rrv_spu2_dma_write) dmaWrite = nullptr;
        decltype(&rrv_spu2_advance) advance = nullptr;
        decltype(&rrv_spu2_sync) sync = nullptr;
        decltype(&rrv_spu2_pull_output) pullOutput = nullptr;
        decltype(&rrv_spu2_get_stats) getStats = nullptr;
    } api;

    using Clock = std::chrono::steady_clock;
    constexpr uint64_t kCyclesPerFrame = 768u;
    constexpr double kCyclesPerMicrosecond = 36.864;
    constexpr uint32_t kAttr = 0x19Au;

    rrv_spu2 *g_spu = nullptr;
    std::mutex g_lock;                   // every core call but pull_output and get_stats
    uint64_t g_chipEnd = 0;              // the core's own position after the last audio callback
    uint64_t g_outEnd = 0;               // core time at the end of all the sound handed to the output (issue 11)
    uint64_t g_lastStamp = 0;            // newest time given to the core
    uint64_t g_span = 1024u * kCyclesPerFrame; // how far ahead of g_outEnd a command may be stamped: one callback group
    uint64_t g_group = 0, g_lastGroup = 0;     // frames in the callbacks that came together now, and in the last group
    Clock::time_point g_callbackHost = Clock::now();
    bool g_callbackSeen = false;

    struct Upload
    {
        uint32_t wordAddress;
        std::vector<uint16_t> data;
    };
    std::deque<Upload> g_uploads[2];
    bool g_dmaBusy[2]{};
    uint64_t g_uploadCount = 0, g_uploadBytes = 0, g_mixedFrames = 0, g_realFrames = 0;

    uint64_t stampLocked()
    {
        const double us = std::chrono::duration<double, std::micro>(Clock::now() - g_callbackHost).count();
        uint64_t ahead = static_cast<uint64_t>(std::max(0.0, us) * kCyclesPerMicrosecond);
        if (g_callbackSeen && us < 200000.0)
            ahead = std::min<uint64_t>(ahead, g_span - 1u);
        g_lastStamp = std::max(g_outEnd + ahead, g_lastStamp);
        return g_lastStamp;
    }

    void write16Locked(uint64_t t, uint32_t reg, uint16_t value) { api.write16(g_spu, t, 0x1F900000u | reg, value); }
    uint16_t read16Locked(uint64_t t, uint32_t reg) { return api.read16(g_spu, t, 0x1F900000u | reg); }

    // Runs the core to t, takes its DMA-done events, starts the next queued upload on a free core.
    void pumpLocked(uint64_t t)
    {
        rrv_spu2_event events[16];
        size_t count = 0;
        do
        {
            count = api.sync(g_spu, t, events, 16);
            for (size_t i = 0; i < count; ++i)
            {
                const int core = events[i].kind == RRV_SPU2_EVENT_DMA4_DONE ? 0 : events[i].kind == RRV_SPU2_EVENT_DMA7_DONE ? 1 : -1;
                if (core < 0)
                    continue; // SPU2 IRQ: the game registers no IRQ callback
                const uint32_t attr = kAttr + (core ? 0x400u : 0u);
                write16Locked(t, attr, static_cast<uint16_t>(read16Locked(t, attr) & ~0x30u)); // libsd's DMA handler
                g_dmaBusy[core] = false;
            }
        } while (count == 16);
        for (int core = 0; core < 2; ++core)
        {
            if (g_dmaBusy[core] || g_uploads[core].empty())
                continue;
            Upload upload = std::move(g_uploads[core].front());
            g_uploads[core].pop_front();
            const uint32_t attr = kAttr + (core ? 0x400u : 0u);
            write16Locked(t, attr, static_cast<uint16_t>((read16Locked(t, attr) & ~0x30u) | 0x20u)); // DMA write mode
            api.dmaWrite(g_spu, t, core, upload.wordAddress, upload.data.data(), static_cast<uint32_t>(upload.data.size()));
            g_dmaBusy[core] = true;
        }
    }

    // [cz-recomp] Diagnostic, TC3_SPU2_TRACE=1: sound-memory uploads, key on / key off and voice start addresses,
    // each stamped with the output's own time (frames mixed / 48000: the same clock as TC3_SPU2_CAPTURE's file).
    const bool g_trace = [] { const char *v = std::getenv("TC3_SPU2_TRACE"); return v && v[0] == '1'; }();
    void traceWrite(uint32_t reg, uint16_t value)
    {
        const uint32_t core = (reg >> 10) & 1u, r = reg & 0x3FFu;
        const double s = g_mixedFrames / 48000.0;
        if (r < 0x180u && ((r & 0xFu) == 0u || (r & 0xFu) == 2u || (r & 0xFu) == 4u || (r & 0xFu) == 6u || (r & 0xFu) == 8u))
            std::fprintf(stderr, "[spu2-trace] %8.3f core %u voice %2u %s %04x\n", s, core, r >> 4,
                         (r & 0xFu) == 0u ? "VOLL" : (r & 0xFu) == 2u ? "VOLR" : (r & 0xFu) == 4u ? "PITCH" : (r & 0xFu) == 6u ? "ADSR1" : "ADSR2", value);
        else if (r == 0x760u || r == 0x762u || r == 0x764u || r == 0x766u || r == 0x188u || r == 0x18Au || r == 0x18Cu || r == 0x18Eu || r == 0x190u || r == 0x192u || r == 0x194u || r == 0x196u)
            std::fprintf(stderr, "[spu2-trace] %8.3f core %u reg %03x %04x\n", s, core, r, value);   // master volume, mix switches
        else if (r >= 0x1A0u && r <= 0x1A6u)
            std::fprintf(stderr, "[spu2-trace] %8.3f core %u %s%s %04x\n", s, core, r <= 0x1A2u ? "KON" : "KOFF", (r & 2u) ? "1" : "0", value);
        else if (r >= 0x1C0u && r < 0x1C0u + 24u * 0xCu && ((r - 0x1C0u) % 0xCu) < 4u)   // SSA high, SSA low
        {
            const uint32_t voice = (r - 0x1C0u) / 0xCu, field = (r - 0x1C0u) % 0xCu;
            std::fprintf(stderr, "[spu2-trace] %8.3f core %u voice %2u SSA%s %04x\n", s, core, voice, field == 0u ? "hi" : "lo", value);
        }
    }

    void hookWrite16(uint32_t reg, uint16_t value)
    {
        std::lock_guard<std::mutex> lock(g_lock);
        if (g_trace)
            traceWrite(reg, value);
        const uint64_t t = stampLocked();
        pumpLocked(t);
        write16Locked(t, reg, value);
    }

    uint16_t hookRead16(uint32_t reg)
    {
        std::lock_guard<std::mutex> lock(g_lock);
        const uint64_t t = stampLocked();
        pumpLocked(t);
        return read16Locked(t, reg);
    }

    void hookUpload(int core, uint32_t spuByteAddress, const uint8_t *data, uint32_t bytes)
    {
        if (!data || bytes < 2u)
            return;
        core &= 1;
        std::lock_guard<std::mutex> lock(g_lock);
        if (g_trace)
        {
            std::fprintf(stderr, "[spu2-trace] %8.3f core %d upload to %06x, %u bytes (to %06x)\n", g_mixedFrames / 48000.0, core,
                         spuByteAddress, bytes, spuByteAddress + bytes);
            // a picture of sound memory as uploaded (2 MB, rewritten each upload): logs\spu2_ram.bin
            static std::vector<uint8_t> ram(2u * 1024u * 1024u);
            for (uint32_t i = 0; i < bytes; ++i)
                ram[(spuByteAddress + i) & (ram.size() - 1u)] = data[i];
            if (FILE *f = std::fopen("..\\..\\logs\\spu2_ram.bin", "wb"))
            {
                std::fwrite(ram.data(), 1, ram.size(), f);
                std::fclose(f);
            }
        }
        // the interface takes at most 0x80000 halfwords a DMA
        for (uint32_t done = 0; done < bytes / 2u;)
        {
            const uint32_t count = std::min<uint32_t>(bytes / 2u - done, 0x40000u);
            Upload upload;
            upload.wordAddress = ((spuByteAddress >> 1u) + done) & 0xFFFFFu;
            upload.data.resize(count);
            std::memcpy(upload.data.data(), data + static_cast<size_t>(done) * 2u, static_cast<size_t>(count) * 2u);
            g_uploads[core].push_back(std::move(upload));
            done += count;
        }
        ++g_uploadCount;
        g_uploadBytes += bytes;
        pumpLocked(stampLocked());
    }

    bool hookUploadBusy(int core)
    {
        core &= 1;
        std::lock_guard<std::mutex> lock(g_lock);
        pumpLocked(stampLocked());
        return g_dmaBusy[core] || !g_uploads[core].empty();
    }

    void hookMix(int16_t *out, unsigned frames)
    {
        static std::vector<float> scratch;
        if (frames == 0u)
            return;
        {
            std::lock_guard<std::mutex> lock(g_lock);
            // Callbacks within 1 ms of each other are one group (a device at another rate than 48 kHz: raylib asks
            // for its converted pieces at once, 256 and 224 frames together at 96 kHz, then nothing for 10 ms).
            // Commands are stamped from the end of what has been handed out, up to one whole group ahead; the core
            // may run past that end by a stamp, and the sound it made ahead waits in the ring for the next piece.
            // (GitHub issue 11, 2026-12-06: with the last piece taken as the whole, a 96 kHz output had the game's
            // commands in the rest of each 10 ms held to one sample, and streamed voice lines cut out.)
            const Clock::time_point hostNow = Clock::now();
            const bool together = g_callbackSeen && std::chrono::duration<double, std::milli>(hostNow - g_callbackHost).count() < 1.0;
            if (together)
                g_group += frames;
            else
            {
                g_lastGroup = g_group;
                g_group = frames;
                g_callbackHost = hostNow;
            }
            g_outEnd += static_cast<uint64_t>(frames) * kCyclesPerFrame;
            const uint64_t t = std::max(g_outEnd, g_lastStamp);
            pumpLocked(t);
            g_chipEnd = g_lastStamp = t;
            g_span = std::max(g_group, g_lastGroup) * kCyclesPerFrame;
            g_callbackSeen = true;
        }
        scratch.resize(static_cast<size_t>(frames) * 2u);
        // Latency guard. The ring should hold what this callback is about to play and little more. Anything
        // beyond that is sound that would be heard late (the core ran on host time before the first callback,
        // or a callback was skipped): it is thrown away, oldest first.
        static uint64_t taken = 0, discarded = 0, worstFill = 0;
        {
            rrv_spu2_stats stats{};
            api.getStats(g_spu, &stats);
            const uint64_t produced = stats.frames_mixed - stats.overrun_frames;
            uint64_t fill = produced > taken ? produced - taken : 0u;
            worstFill = std::max(worstFill, fill);
            const uint64_t hold = std::max<uint64_t>(frames, std::max(g_group, g_lastGroup));   // one whole group may wait
            while (fill > hold + 64u)
            {
                const size_t drop = static_cast<size_t>(std::min<uint64_t>(fill - frames, frames));
                const size_t got = api.pullOutput(g_spu, scratch.data(), drop);
                taken += got;
                discarded += got;
                fill -= drop;
                if (got < drop)
                    break;
            }
        }
        const size_t real = api.pullOutput(g_spu, scratch.data(), frames);
        taken += real;
        g_mixedFrames += frames;
        g_realFrames += real;
        if ((g_mixedFrames / 48000u) != ((g_mixedFrames - frames) / 48000u) && (g_mixedFrames / 48000u) % 10u == 0u)
        {
            std::fprintf(stderr, "[spu2-pcsx2] latency: callback %u frames, worst ring fill %llu frames (%.0f ms), discarded %llu frames\n", frames,
                         static_cast<unsigned long long>(worstFill), worstFill / 48.0, static_cast<unsigned long long>(discarded));
            worstFill = 0;
        }
        for (size_t i = 0; i < static_cast<size_t>(frames) * 2u; ++i)
        {
            const long sample = out[i] + std::lround(scratch[i] * 32767.0f);
            out[i] = static_cast<int16_t>(std::clamp<long>(sample, -32768, 32767));
        }
        // [cz-recomp] TC3_SPU2_CAPTURE=<file>: the whole output as played (before the master volume, so a muted
        // test run records it too), raw 48 kHz stereo 16-bit. A diagnostic: written on this audio thread.
        static FILE *capture = [] { const char *p = std::getenv("TC3_SPU2_CAPTURE"); return p && p[0] ? std::fopen(p, "wb") : nullptr; }();
        if (capture)
            std::fwrite(out, sizeof(int16_t) * 2u, frames, capture);
        if ((g_mixedFrames / 48000u) != ((g_mixedFrames - frames) / 48000u) && (g_mixedFrames / 48000u) % 10u == 0u)
        {
            rrv_spu2_stats stats{};
            api.getStats(g_spu, &stats);
            std::fprintf(stderr, "[spu2-pcsx2] %llu s: silence filled in %llu of %llu frames, ring overruns %llu, uploads %llu (%llu KB), time clamps %llu\n",
                         static_cast<unsigned long long>(g_mixedFrames / 48000u), static_cast<unsigned long long>(g_mixedFrames - g_realFrames),
                         static_cast<unsigned long long>(g_mixedFrames), static_cast<unsigned long long>(stats.overrun_frames),
                         static_cast<unsigned long long>(g_uploadCount), static_cast<unsigned long long>(g_uploadBytes / 1024u),
                         static_cast<unsigned long long>(stats.clamp_violations));
        }
    }
}

// [cz-recomp] the output's own clock (frames mixed at 48 kHz), for the clock probe in cz_overrides.cpp
uint64_t tc3Spu2MixedFrames() { return g_mixedFrames; }

void tc3InstallSpu2Pcsx2(PS2Runtime &runtime)
{
    (void)runtime;
    const char *folder = std::getenv("TC3_SPU2_PCSX2");
    if (!folder || !folder[0])
        return;
    const std::string path = std::string(folder) + "\\tc3-pcsx2-spu2.dll";
    HMODULE dll = LoadLibraryExA(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!dll)
    {
        std::fprintf(stderr, "[spu2-pcsx2] cannot load %s (error %lu); in-game voices stay off\n", path.c_str(), GetLastError());
        return;
    }
#define TC3_SPU2_GET(field, name) \
    api.field = reinterpret_cast<decltype(api.field)>(GetProcAddress(dll, name)); \
    if (!api.field) { std::fprintf(stderr, "[spu2-pcsx2] %s is missing from the DLL\n", name); return; }
    TC3_SPU2_GET(create, "rrv_spu2_create")
    TC3_SPU2_GET(destroy, "rrv_spu2_destroy")
    TC3_SPU2_GET(write16, "rrv_spu2_write16")
    TC3_SPU2_GET(read16, "rrv_spu2_read16")
    TC3_SPU2_GET(dmaWrite, "rrv_spu2_dma_write")
    TC3_SPU2_GET(advance, "rrv_spu2_advance")
    TC3_SPU2_GET(sync, "rrv_spu2_sync")
    TC3_SPU2_GET(pullOutput, "rrv_spu2_pull_output")
    TC3_SPU2_GET(getStats, "rrv_spu2_get_stats")
#undef TC3_SPU2_GET
    rrv_spu2_config config{};
    config.threaded = 0;              // the core runs on whichever thread holds g_lock
    config.output_ring_frames = 16384;
    g_spu = api.create(&config);
    if (!g_spu)
    {
        std::fprintf(stderr, "[spu2-pcsx2] the SPU2 core could not be created\n");
        return;
    }
    g_callbackHost = Clock::now();
    g_tc3Spu2.write16 = hookWrite16;
    g_tc3Spu2.read16 = hookRead16;
    g_tc3Spu2.upload = hookUpload;
    g_tc3Spu2.uploadBusy = hookUploadBusy;
    g_tc3Spu2.mix = hookMix;
    std::fprintf(stderr, "[spu2-pcsx2] PCSX2 SPU2 core loaded from %s\n", path.c_str());
}
#else
class PS2Runtime;
void tc3InstallSpu2Pcsx2(PS2Runtime &) {}
#endif
