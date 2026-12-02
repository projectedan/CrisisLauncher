// Time Crisis 3 (SLUS-20645) game overrides: native replacements for recompiled functions.
// Registered with PS2Recomp's game-override mechanism; applied at boot when the executable matches.
// Each replacement says what the original does and why it is replaced (see HANDOVER.md, "Address map").

#include "tc3_settings.h"
#include "tc3_recorder.h"
#include "game_overrides.h"
#include "ps2_runtime.h"
#include "ps2_recompiled_functions.h"

#include <filesystem>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>

void tc3InstallCrashCapture(PS2Runtime *runtime); // tc3_crash.cpp
bool tc3GsPcsx2Active();                       // tc3_gs_pcsx2.cpp
void tc3GsPcsx2HoldNextField();
void tc3GsPcsx2ReleaseField(const GSRegisters &regs);
extern std::atomic<uint64_t> g_tc3MoviePictures; // pictures the movie decoder has delivered
extern int g_tc3NoCheckpoint;                   // EeScheduler.cpp
void tc3InstallBenchInput(PS2Runtime &runtime);
void tc3InstallGsBackend(PS2Runtime &runtime); // selectable native Vulkan backend
void tc3InstallGsPcsx2(PS2Runtime &runtime);   // trial: PCSX2's GS through the bridge DLL (TC3_GS_PCSX2)
void tc3InstallVif1Worker(PS2Runtime &runtime); // trial: VIF1/VU1 on their own thread (TC3_VIF1_ASYNC)
void tc3InstallSpu2Pcsx2(PS2Runtime &runtime);  // in-game voices through PCSX2's SPU2 core (TC3_SPU2_PCSX2)
void tc3InstallDl(PS2Runtime &runtime);         // the rebuilt draw path (TC3_DL, src/game/tc3_dl.cpp)
void tc3InstallGsCapture(PS2Runtime &runtime); // tc3_gs_capture.cpp (TC3_GS_CAPTURE)
void tc3InstallWatch(PS2Runtime &runtime);     // tc3_watch.cpp (TC3_WATCH, diagnostic)
int tc3HitStripMode();                         // tc3_vu0_native.cpp: the hit-test loop with its VU0 calls in place
bool tc3HitStrip(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);

namespace
{
    // A guest function called from a native override normally returns when it is finished, but the runtime may
    // send it back to the dispatcher at a checkpoint (an event is due) with the rest still to run. Overrides
    // that carry on after such a call, or undo something after it, hold one of these for its length.
    struct NoCheckpoint
    {
        NoCheckpoint() { ++g_tc3NoCheckpoint; }
        ~NoCheckpoint() { --g_tc3NoCheckpoint; }
    };

    // 0x16B440: busy-wait delay, `while (a0 != 0) a0--;` with four nops in the body: 8 instructions a pass, so about
    // 8 EE cycles (27 ns on a PS2). The opening-movie player paces its frames with it (delay(0x124F80) ~ 33 ms).
    // Recompiled, each pass was charged as 32 cycles and ran the runtime's per-checkpoint bookkeeping, so the
    // emulated clock crawled (VSync at ~25 Hz during the movie). Here the cycles a PS2 would spend are charged in
    // one go; the scheduler then waits out the matching real time before the next VSync.
    void tc3Delay(uint8_t * /*rdram*/, R5900Context *ctx, PS2Runtime *runtime)
    {
        uint64_t remaining = static_cast<uint64_t>(getRegU32(ctx, 4)) * 8u;
        SET_GPR_U32(ctx, 4, 0u);
        ctx->pc = getRegU32(ctx, 31);
        while (remaining != 0u)
        {
            const uint32_t chunk = static_cast<uint32_t>(std::min<uint64_t>(remaining, 0x10000000u));
            runtime->eeCheckpointDue(chunk);
            remaining -= chunk;
        }
    }

    // 0x105750: the hit-test loop, with its VU0 program calls made in place (tc3_vu0_native.cpp tc3HitStrip;
    // TC3_HIT_STRIP=0 off). TC3_HIT_STRIP=2: every call runs both ways from the same start, with no checkpoints, and
    // the whole EE context, the 32 result bytes at a2 and VU0's data memory are compared; the game's own result stays.
    void tc3HitStripOverride(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const int mode = tc3HitStripMode();
        if (mode == 1 && tc3HitStrip(rdram, ctx, runtime))
            return;
        if (mode != 2)
        {
            PS2_GAME_FUNCTION(FUN_00105750_0x105750, 0x105750u)(rdram, ctx, runtime);
            return;
        }
        const NoCheckpoint whole;
        static uint64_t calls = 0, taken = 0, differ = 0;
        uint8_t *const result = rdram + (getRegU32(ctx, 6) & 0x01FFFFE0u);
        uint8_t *const vuData = runtime->memory().getVU0Data();
        const R5900Context before = *ctx;
        uint8_t resultBefore[64], dataBefore[PS2_VU0_DATA_SIZE];
        std::memcpy(resultBefore, result, sizeof(resultBefore));
        std::memcpy(dataBefore, vuData, sizeof(dataBefore));
        const bool ran = tc3HitStrip(rdram, ctx, runtime);
        ++calls;
        if (ran)
        {
            ++taken;
            const R5900Context mine = *ctx;
            uint8_t resultMine[64], dataMine[PS2_VU0_DATA_SIZE];
            std::memcpy(resultMine, result, sizeof(resultMine));
            std::memcpy(dataMine, vuData, sizeof(dataMine));
            *ctx = before;
            std::memcpy(result, resultBefore, sizeof(resultBefore));
            std::memcpy(vuData, dataBefore, sizeof(dataBefore));
            PS2_GAME_FUNCTION(FUN_00105750_0x105750, 0x105750u)(rdram, ctx, runtime);
            const bool contextDiffers = std::memcmp(&mine, ctx, sizeof(mine)) != 0;
            const bool resultDiffers = std::memcmp(resultMine, result, sizeof(resultMine)) != 0;
            const bool dataDiffers = std::memcmp(dataMine, vuData, sizeof(dataMine)) != 0;
            if ((contextDiffers || resultDiffers || dataDiffers) && ++differ <= 8)
            {
                size_t at = 0;
                if (contextDiffers)
                    while (reinterpret_cast<const uint8_t *>(&mine)[at] == reinterpret_cast<const uint8_t *>(ctx)[at])
                        ++at;
                std::fprintf(stderr, "[tc3:hit-strip] DIFFERENT: context %d (first at byte %zu of %zu; vu0_vf at %zu), result %d, VU0 data %d; entry pc %x, a1 %d\n",
                             int(contextDiffers), at, sizeof(mine), static_cast<size_t>(reinterpret_cast<const uint8_t *>(&ctx->vu0_vf[0]) - reinterpret_cast<const uint8_t *>(ctx)),
                             int(resultDiffers), int(dataDiffers), before.pc, static_cast<int>(getRegU32(&before, 5)));
            }
        }
        else
            PS2_GAME_FUNCTION(FUN_00105750_0x105750, 0x105750u)(rdram, ctx, runtime);
        if ((calls & 0x3FFFu) == 0u)
        {
            std::fprintf(stderr, "[tc3:hit-strip] verify: %llu calls, %llu run in place, %llu differed\n", static_cast<unsigned long long>(calls),
                         static_cast<unsigned long long>(taken), static_cast<unsigned long long>(differ));
            std::fflush(stderr);
        }
    }

    // Probe (temporary): FUN_00165ba0 sets up an IPU image decode from a file whose 3rd byte is 'E' (still) or 'S'
    // (animated). Once in a while it gets something else, zeroes its state, and its caller decodes from address 0
    // anyway (IPU_TO MADR 0x3F94B6D0). Log those calls, then run the original.
    void tc3ImageSetupProbe(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t a0 = getRegU32(ctx, 4) & 0x01FFFFFFu;
        const uint32_t a1 = getRegU32(ctx, 5);
        const uint8_t kind = rdram[a0 + 2u];
        if (kind != 'E' && kind != 'S')
        {
            static int logged = 0;
            if (logged++ < 20)
            {
                uint32_t w[6];
                std::memcpy(w, rdram + a0, sizeof(w));
                std::fprintf(stderr, "[tc3] bad image setup a0=0x%08x a1=0x%x ra=0x%x sp=0x%x hdr=%08x %08x %08x %08x %08x %08x",
                             a0, a1, getRegU32(ctx, 31), getRegU32(ctx, 29), w[0], w[1], w[2], w[3], w[4], w[5]);
                for (uint32_t i = 0; i < 16u; ++i)
                {
                    const uint32_t s = 0x1910E80u + i * 0xB8u;
                    uint32_t flags, src, type;
                    std::memcpy(&flags, rdram + s + 0x24u, 4);
                    std::memcpy(&src, rdram + s + 0x28u, 4);
                    std::memcpy(&type, rdram + s + 0xB0u, 4);
                    if ((src & 0x01FFFFFFu) == a0 || (flags & 2u))
                        std::fprintf(stderr, " | slot%u flags=%x src=%x type=%u", i, flags, src, type);
                }
                std::fprintf(stderr, "\n");
                std::fflush(stderr);
            }
        }
        PS2_GAME_FUNCTION(FUN_00165ba0_0x165ba0, 0x165BA0u)(rdram, ctx, runtime);
    }

    // Probe (temporary): FUN_001c9f80 flips the display list (two 2 MB buffers at 0x1AA7B00 / 0x1CA7B00, pointer at
    // gp-0x7020 = 0x43B0D0). After the title one frame's list grows by megabytes, past 32 MB, and wraps over game
    // data. Log frames whose list is over 1 MB.
    // TC3_EARLY_KICK=1: one frame less from pad to picture (beyond what the console does).
    // The main loop (FUN_00100120) builds a frame's display list, waits for the VSync (func_2655D8), and only then
    // calls the flip (FUN_001c9f80), which points the display at the buffer that list will be drawn into, sends
    // the list to VIF1 (func_1C6370), swaps the two list buffers and starts the next list (func_1CE880). So a
    // frame built in one tick is drawn in the next and seen at the VSync after that.
    // Here the second half of the flip (send, swap, start the next list) runs just before the VSync wait: the
    // worker draws the list while the game idles. After the wait the first half runs as written (counter, draw
    // buffer for the next list, display registers), and the field that was held is handed to the renderer
    // (tc3_gs_pcsx2.cpp), now showing the frame built in the tick that just ended.
    // The small list at 0x1A47B00 that func_1C9D60 sends for screen grabs now goes after the main list, not before.
    const bool g_earlyKick = [] { const char *v = std::getenv("TC3_EARLY_KICK"); return v && v[0] == '1'; }();
    bool g_listSentEarly = false;
    constexpr uint32_t kGp = 0x004420F0u;
    uint32_t gpWord(const uint8_t *rdram, uint32_t below) { uint32_t v; std::memcpy(&v, rdram + kGp - below, 4); return v; }
    void setGpWord(uint8_t *rdram, uint32_t below, uint32_t v) { std::memcpy(rdram + kGp - below, &v, 4); }

    void tc3SendListEarly(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const NoCheckpoint whole;
        const uint32_t ra = getRegU32(ctx, 31), a0 = getRegU32(ctx, 4);
        uint32_t half = gpWord(rdram, 0x703Cu);
        const uint32_t base = (0x01AA7B00u + (half << 21)) | 0x30000000u;
        if (gpWord(rdram, 0x7020u) != base)
        {
            SET_GPR_U32(ctx, 4, base);
            PS2_GAME_FUNCTION(FUN_001c6370_0x1c6370, 0x1C6370u)(rdram, ctx, runtime); // D1_TADR = the list, D1_CHCR = start
        }
        half ^= 1u;
        setGpWord(rdram, 0x703Cu, half);
        setGpWord(rdram, 0x7020u, (0x01AA7B00u + (half << 21)) | 0x30000000u);
        PS2_GAME_FUNCTION(FUN_001ce880_0x1ce880, 0x1CE880u)(rdram, ctx, runtime); // the next list's first tags
        SET_GPR_U32(ctx, 4, a0);
        SET_GPR_U32(ctx, 31, ra);
        g_listSentEarly = true;
        tc3GsPcsx2HoldNextField();
    }

    // func_2655D8: the VSync wait. Only the main loop's call (returning to 0x10018C) sends the list first.
    void tc3SyncV(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // PROBE (2026-11-15, the user's slowdowns in area 2): the game's own frame rate, once a second. The main
        // loop comes here once a frame; a frame that took longer than one VSync shows as a period over 25 ms.
        // (Periods under 2 ms are this function being entered again for the same frame, and are not counted.)
        if (getRegU32(ctx, 31) == 0x0010018Cu)
        {
            static auto last = std::chrono::steady_clock::now(), reported = last;
            static int frames = 0, slow = 0;
            static double worst = 0.0;
            const auto now = std::chrono::steady_clock::now();
            const double period = std::chrono::duration<double, std::milli>(now - last).count();
            if (period >= 2.0)
            {
                last = now;
                ++frames;
                if (period > 25.0) ++slow;
                if (period > worst) worst = period;
                uint32_t state = 0;
                std::memcpy(&state, rdram + 0x43AC6Cu, 4);
                // For the recorder: which of the two views the frame just built drew. FUN_00194960 as the main loop
                // asks it: with the screen mode at gp-0x7A08 zero every view is drawn; otherwise a view is drawn only
                // when its bit (table at 0x409668) is among the buffers the last flip changed (gp-0x7038), which
                // is every other frame. And the game's frame counter at gp-0x756C (stands still while gp-0x7570 is set).
                const uint32_t screen = gpWord(rdram, 0x7A08u), changed = gpWord(rdram, 0x7038u), counter = gpWord(rdram, 0x756Cu);
                uint32_t bit[2]; std::memcpy(bit, rdram + 0x00409668u, 8);
                const uint32_t views = screen ? ((bit[0] & changed) ? 1u : 0u) | ((bit[1] & changed) ? 2u : 0u) : 3u;
                static uint32_t lastCounter = counter;
                tc3RecFrame(period, state, screen, views, counter - lastCounter);
                lastCounter = counter;
                tc3RecTestStall(0);
            }
            if (now - reported >= std::chrono::seconds(1))
            {
                std::fprintf(stderr, "[tc3:frames] game frames=%d longer than one VSync=%d worst=%.1f ms\n", frames, slow, worst);
                reported = now; frames = 0; slow = 0; worst = 0.0;
            }
        }
        if (g_earlyKick && getRegU32(ctx, 31) == 0x0010018Cu && tc3GsPcsx2Active())
        {
            // Not while a movie plays (pictures were decoded in the last half second): latency does not matter
            // there, and its decoder runs at each VSync before the main loop gets to the flip, which would send
            // the held field out a millisecond or two late. (The state word at 0x43AC6C is no use for this: it
            // is 4 for the whole attract loop, demos included.)
            static uint64_t pictures = 0;
            static auto lastPicture = std::chrono::steady_clock::now() - std::chrono::seconds(10);
            const auto now = std::chrono::steady_clock::now();
            if (const uint64_t seen = g_tc3MoviePictures.load(std::memory_order_relaxed); seen != pictures)
            {
                pictures = seen;
                lastPicture = now;
            }
            if (now - lastPicture > std::chrono::milliseconds(500))
                tc3SendListEarly(rdram, ctx, runtime);
        }
        PS2_GAME_FUNCTION(FUN_002655d8_0x2655d8, 0x2655D8u)(rdram, ctx, runtime);
    }

    void tc3Flip(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!g_listSentEarly)
        {
            PS2_GAME_FUNCTION(FUN_001c9f80_0x1c9f80, 0x1C9F80u)(rdram, ctx, runtime);
            return;
        }
        g_listSentEarly = false;
        const NoCheckpoint whole;
        const uint32_t ra = getRegU32(ctx, 31), field = getRegU32(ctx, 4);
        uint32_t counter = gpWord(rdram, 0x702Cu) + 1u;
        int16_t mode;
        std::memcpy(&mode, rdram + 0x01A47A70u, 2);
        if (mode == 2)
            counter = (counter + 1u) & ~1u;
        setGpWord(rdram, 0x702Cu, counter);
        const uint32_t phase = counter & 3u;
        setGpWord(rdram, 0x7030u, phase >> 1);
        const uint32_t before = gpWord(rdram, 0x7034u);
        uint32_t state;
        std::memcpy(&state, rdram + 0x0040AC70u + phase * 4u, 4);
        setGpWord(rdram, 0x7034u, state);
        setGpWord(rdram, 0x7038u, state ^ before);
        SET_GPR_U32(ctx, 4, before);
        PS2_GAME_FUNCTION(FUN_001c9d60_0x1c9d60, 0x1C9D60u)(rdram, ctx, runtime);
        const uint32_t keep = gpWord(rdram, 0x7038u) & getRegU32(ctx, 2);
        SET_GPR_U32(ctx, 4, gpWord(rdram, 0x7034u) ^ keep);
        PS2_GAME_FUNCTION(FUN_001c99f0_0x1c99f0, 0x1C99F0u)(rdram, ctx, runtime); // the display registers
        SET_GPR_U32(ctx, 4, gpWord(rdram, 0x7034u));
        PS2_GAME_FUNCTION(FUN_001c95a0_0x1c95a0, 0x1C95A0u)(rdram, ctx, runtime);
        setGpWord(rdram, 0x7028u, field & 1u);
        setGpWord(rdram, 0x7024u, 0x01A47B00u | 0x30000000u);
        SET_GPR_U32(ctx, 31, ra);
        ctx->pc = ra;
        tc3GsPcsx2ReleaseField(runtime->memory().gs());
    }

    void tc3FlipProbe(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const auto t0 = std::chrono::steady_clock::now();
        static uint32_t flips = 0;
        uint32_t ptr, half;
        std::memcpy(&ptr, rdram + 0x43B0D0u, 4);
        std::memcpy(&half, rdram + 0x43B0B4u, 4); // gp-0x703c: which buffer this frame used
        const uint32_t base = (half * 0x200000u + 0x1AA7B00u);
        const uint32_t used = (ptr & 0x0FFFFFFFu) - base;
        ++flips;
        static uint32_t bigLists = 0; // a normal frame in a busy scene is over 1 MB: report the first few only
        if (used > 0x100000u && (++bigLists <= 5u || std::getenv("TC3_DLIST_DUMP")))
        {
            const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            std::fprintf(stderr, "[tc3] big display list: flip %u at %.2f s, %u KB (ptr 0x%08x)\n", flips, t, used / 1024u,
                         ptr);
            std::fflush(stderr);
            static bool dumped = false;
            if (!dumped && std::getenv("TC3_DLIST_DUMP"))
            {
                dumped = true;
                if (FILE *f = std::fopen("..\\..\\logs\\dlist.bin", "wb"))
                {
                    // The list can run past 32 MB and wrap (the address is masked), so copy in two parts.
                    const uint32_t first = std::min<uint32_t>(used, 0x2000000u - base);
                    std::fwrite(rdram + base, 1, first, f);
                    if (used > first)
                        std::fwrite(rdram, 1, used - first, f);
                    std::fclose(f);
                }
            }
        }
        // TC3_VU_DUMP=seconds: at the first flip after that, dump VU1 data/code, VU0 data and this frame's display list.
        static bool vuDumped = false;
        if (!vuDumped)
        {
            if (const char *at = std::getenv("TC3_VU_DUMP"))
            {
                const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                if (t >= std::atof(at))
                {
                    vuDumped = true;
                    auto dump = [](const char *path, const uint8_t *p, size_t n) {
                        if (FILE *f = std::fopen(path, "wb"))
                        {
                            std::fwrite(p, 1, n, f);
                            std::fclose(f);
                        }
                    };
                    PS2Memory &mem = runtime->memory();
                    dump("..\\..\\logs\\vu1data.bin", mem.getVU1Data(), 0x4000);
                    dump("..\\..\\logs\\vu1code.bin", mem.getVU1Code(), 0x4000);
                    dump("..\\..\\logs\\vu0data.bin", mem.getVU0Data(), 0x1000);
                    if(std::getenv("TC3_MODEL_RAM")) dump("..\\..\\logs\\character_ram.bin",rdram,0x2000000);
                    dump("..\\..\\logs\\camram.bin", rdram + 0x1EA8000u, 0x2000); // camera matrices (0x1EA8480..)
                    if (used < 0x200000u)
                        dump("..\\..\\logs\\dlist_frame.bin", rdram + base, used);
                    std::fprintf(stderr, "[tc3] VU dump at flip %u (%.2f s), list %u bytes from 0x%08x\n", flips, t, used,
                                 base);
                    std::fflush(stderr);
                }
            }
        }
        tc3Flip(rdram, ctx, runtime);
    }

    // Probe (temporary): FUN_001c9210 stores the camera's world matrix (inverted into the view matrix later). In the
    // demo its X axis comes out wrong. Log matrices whose rotation rows aren't unit length, with the caller.
    void tc3CameraProbe(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static int logged = 0;
        const uint32_t a0 = getRegU32(ctx, 4) & 0x01FFFFFFu;
        float m[16];
        std::memcpy(m, rdram + a0, sizeof(m));
        float len[3];
        for (int r = 0; r < 3; ++r)
            len[r] = std::sqrt(m[r * 4] * m[r * 4] + m[r * 4 + 1] * m[r * 4 + 1] + m[r * 4 + 2] * m[r * 4 + 2]);
        const bool odd = std::fabs(len[0] - 1.0f) > 0.05f || std::fabs(len[1] - 1.0f) > 0.05f || std::fabs(len[2] - 1.0f) > 0.05f;
        if (odd && logged < 12)
        {
            ++logged;
            std::fprintf(stderr, "[tc3] camera matrix ra=0x%x lens %.3f %.3f %.3f\n", getRegU32(ctx, 31), len[0], len[1],
                         len[2]);
            for (int r = 0; r < 4; ++r)
                std::fprintf(stderr, "    %10.5f %10.5f %10.5f %10.5f\n", m[r * 4], m[r * 4 + 1], m[r * 4 + 2], m[r * 4 + 3]);
            std::fflush(stderr);
        }
        PS2_GAME_FUNCTION(FUN_001c9210_0x1c9210, 0x1C9210u)(rdram, ctx, runtime);
    }

    void tc3GunDelaySkip(uint8_t *, R5900Context *ctx, PS2Runtime *) { ctx->pc = getRegU32(ctx, 31); }

    // The wait before a shot is read (from Crisis Zone, 2026-11-22: shots trailed the crosshair there; its commit
    // e52e889). FUN_00128DA0, the shot logic (FUN_001183D0 calls it right after the gun read FUN_00128A40), starts the
    // flash on a pull and loads a timer (state block [gun+0xC4], +0x10) from [gp-0x74E4] (2 by default, the
    // calibration's 13 minus its counter, 0x126E94); each call takes [gp-0x74F0] off and at 0 reads the shot
    // (0x129370: timer 0, flag 0x200, flag 0x40 swapped for 0x400; at the end the shot's place +0x10/+0x14 = the aim
    // +0x8/+0xC). Measured on the calibration shot (2026-11-22): read 2 frames after the pull. A real gun needs those
    // frames to see its flash; the pretend gun knows its aim at every moment, so a running timer is read as soon as
    // the call returns, the same stores, in the call that sees the pull (a timer of 0 would never fire). The game
    // loads the timer after its flash calls: when the scheduler suspends the call inside one, the timer is not set
    // yet here and that shot keeps the game's own wait. A shot in the second-flash mode (+0x28, set only when
    // [gp-0x74E8] is, which the game never does) is left to the game.
    // A pull and its shot kept together (2026-11-24; the user: as a scene starts, a shot, and the first real shot
    // after it did nothing; the same fault as Time Crisis II's extra shot during a Wait, its bb54bf3). A player's
    // shot object (+0x0 flags, +0x8 its gun, +0x20 the weapon, +0x24 + weapon * 4 its rounds; flag 0x40000000 = no
    // rounds needed) goes through two functions each frame, in this order (measured with a probe in play):
    //   FUN_00175CD0 (a1 = what a pull means now: 1 fire at 0x1764FC, 2 ignore at 0x1763E8 as a scene starts, 0
    //     nothing at 0x176594 and the other places) books the pull the gun read saw in the frame before: flags 0x1 =
    //     the gun's pull (gun flags 0x2), 0x2 = held (0x4); with 1 and a round left it arms the shot (0x4, with 0x40)
    //     and may take the round, with 2 it sets 0x100;
    //   FUN_00177440 runs the gun read and shot logic (FUN_001183D0) and, on a shot (gun flags 0x200), clears 0x105
    //     and drops it if 0x100 is set, or hit-tests it if 0x4 is; while bit 4 of FUN_0016E7B0() is set it leaves the
    //     shot alone.
    // On the console the shot comes a frame after the pull, after its booking. The early read below brought it in
    // the pull's own call, before the booking, so each shot met the previous pull's booking: the pull as a scene
    // started was booked "ignore" after its shot, and the next real shot met that mark and did nothing (play run:
    // 54 shots paired right, 4 not). Now the early read happens inside FUN_00177440 only when the object's last
    // booking was "fire" with a round left: the shot is armed for it there, and the arm or 0x100 the game's booking
    // then sets for that same pull is taken off again. Any other pull is read by the game itself a frame later, as on
    // the console. TC3_SHOT_PAIRING=0 turns it off (the early read on every pull, as before).
    struct ShotPairing
    {
        uint32_t obj = 0;
        int32_t mode = -1;          // a1 of the object's last booking
        bool earlyRead = false;     // this FUN_00177440 call got an early shot
        bool armedByUs = false;     // ... and we armed it
        bool prebooked = false;     // the next booking's arm (or 0x100) belongs to a pull already shot
    };
    ShotPairing g_pairing[8];
    uint32_t g_receiverObj = 0;     // the shot object whose FUN_00177440 is running (0: none)

    bool shotPairingOn()
    {
        static const bool on = [] { const char *v = std::getenv("TC3_SHOT_PAIRING"); return !(v && *v == '0'); }();
        return on;
    }
    ShotPairing *shotPairing(uint32_t obj)
    {
        for (ShotPairing &p : g_pairing)
            if (p.obj == obj)
                return &p;
        for (ShotPairing &p : g_pairing)
            if (p.obj == 0u)
            {
                p.obj = obj;
                return &p;
            }
        return nullptr;
    }
    uint32_t readWord(const uint8_t *rdram, uint32_t addr) { uint32_t v; std::memcpy(&v, rdram + addr, 4); return v; }
    void writeWord(uint8_t *rdram, uint32_t addr, uint32_t v) { std::memcpy(rdram + addr, &v, 4); }

    // 0x175CD0: the booking, with the arm (or 0x100) it sets for a pull already shot taken off again.
    void tc3PullBooking(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t obj = getRegU32(ctx, 4) & 0x1FFFFFFu;
        const uint32_t mode = getRegU32(ctx, 5);
        if (obj == 0u || obj + 0x48u > 0x2000000u)
        {
            PS2_GAME_FUNCTION(FUN_00175cd0_0x175cd0, 0x175CD0u)(rdram, ctx, runtime);
            return;
        }
        const uint32_t before = readWord(rdram, obj);
        const uint32_t gun = readWord(rdram, obj + 8u) & 0x1FFFFFFu;
        const bool pull = gun && gun + 4u <= 0x2000000u && (readWord(rdram, gun) & 0x2u) != 0u;
        PS2_GAME_FUNCTION(FUN_00175cd0_0x175cd0, 0x175CD0u)(rdram, ctx, runtime);
        ShotPairing *p = shotPairing(obj);
        if (!p)
            return;
        p->mode = static_cast<int32_t>(mode);
        if (!p->prebooked)
            return;
        p->prebooked = false;
        const uint32_t after = readWord(rdram, obj);
        const uint32_t added = after & ~before & 0x104u;
        if (pull && added)
            writeWord(rdram, obj, after & ~added);
    }

    // 0x177440: the player's shot code, run with g_receiverObj set so the shot logic knows whose shot it reads.
    void tc3ShotReceiver(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t obj = getRegU32(ctx, 4) & 0x1FFFFFFu;
        if (obj == 0u || obj + 0x48u > 0x2000000u)
        {
            PS2_GAME_FUNCTION(FUN_00177440_0x177440, 0x177440u)(rdram, ctx, runtime);
            return;
        }
        const uint32_t outer = g_receiverObj;
        g_receiverObj = obj;
        PS2_GAME_FUNCTION(FUN_00177440_0x177440, 0x177440u)(rdram, ctx, runtime);
        g_receiverObj = outer;
        ShotPairing *p = shotPairing(obj);
        if (!p || !p->earlyRead)
            return;
        const uint32_t flags = readWord(rdram, obj);
        if (flags & 0x4u)
        {
            // not taken (the game was busy): as on the console, the game's own booking arms it next frame
            if (p->armedByUs)
                writeWord(rdram, obj, flags & ~0x4u);
        }
        else
            p->prebooked = true;
        p->earlyRead = p->armedByUs = false;
    }

    void tc3ShotLogic(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t gun = getRegU32(ctx, 4) & 0x1FFFFFFu;
        PS2_GAME_FUNCTION(FUN_00128da0_0x128da0, 0x128DA0u)(rdram, ctx, runtime);
        if (gun == 0u || gun + 0xC8u > 0x2000000u)
            return;
        uint32_t state, second, flags;
        std::memcpy(&state, rdram + gun + 0xC4u, 4);
        std::memcpy(&second, rdram + gun + 0x28u, 4);
        state &= 0x1FFFFFFu;
        if (state == 0u || state + 0x14u > 0x2000000u || second != 0u)
            return;
        int32_t timer;
        std::memcpy(&timer, rdram + state + 0x10u, 4);
        if (timer <= 0)
            return;
        // Inside a player's FUN_00177440: only a pull booked as a shot is read early, armed for the hit test now
        // (see ShotPairing); any other is left to the game's own read a frame later.
        if (g_receiverObj && shotPairingOn())
        {
            const uint32_t obj = g_receiverObj;
            ShotPairing *p = shotPairing(obj);
            const uint32_t objFlags = readWord(rdram, obj);
            const uint32_t weapon = readWord(rdram, obj + 0x20u);
            const int32_t rounds = weapon < 8u ? static_cast<int32_t>(readWord(rdram, obj + 0x24u + weapon * 4u)) : 0;
            const bool roundLeft = rounds > 0 || (objFlags & 0x40000000u) != 0u;
            if (!p || p->mode != 1 || !roundLeft || (readWord(rdram, obj + 8u) & 0x1FFFFFFu) != gun)
                return;
            if (!(objFlags & 0x4u))
            {
                writeWord(rdram, obj, objFlags | 0x4u);
                p->armedByUs = true;
            }
            p->earlyRead = true;
        }
        static int told = 0;
        if (told < 3)
        {
            ++told;
            std::fprintf(stderr, "[tc3] gun: shot read on the pull (gun %06x, timer %d)\n", gun, timer);
        }
        const uint32_t zero = 0u;
        std::memcpy(rdram + state + 0x10u, &zero, 4);
        std::memcpy(&flags, rdram + gun, 4);
        flags |= 0x200u;
        if (flags & 0x40u)
            flags = (flags & ~0x40u) | 0x400u;
        std::memcpy(rdram + gun, &flags, 4);
        std::memcpy(rdram + gun + 0x10u, rdram + gun + 0x8u, 4);
        std::memcpy(rdram + gun + 0x14u, rdram + gun + 0xCu, 4);
    }

    // The memory card check (FUN_0014e2a0, steps in [gp-0x7304]) first asks sceMtapGetConnection(0) (0x2A3118)
    // whether a multitap is on port 1, and gives up with -100 ("There is no Memory Card (PS2) in MEMORY CARD slot
    // 1") if it hears yes eleven times. The runtime has no MTAPMAN service: the call's reply buffer keeps a 1 and
    // the game takes that as a multitap (measured 2026-11-15: check result -100, reply word 1). There is none.
    // TC3_MTAP_REAL=1 leaves the game's own call in place.
    void tc3NoMultitap(uint8_t *, R5900Context *ctx, PS2Runtime *) { setReturnS32(ctx, 0); ctx->pc = getRegU32(ctx, 31); }

    // The white flash on every shot (GOALS.md 5). The gun code (FUN_00128da0, four places) calls FUN_001ac7f0(view)
    // on a trigger pull; it queues a rectangle over the whole view in the colour set by FUN_001ac720 (0x8C8C8C, a
    // light grey), drawn for one frame so that a real light gun can see the screen. Nothing else calls it. Seen in
    // the user's recording (logs\gs_dumps\f9.gs: one field per shot with a 640x224 flat sprite, rgb 140). The
    // pretend gun needs no light, so with the setting off (the default) the call returns without drawing. The
    // gun's own counters are set by the caller and are not touched.
    void tc3ShotFlash(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (tc3Settings().shotFlash.load(std::memory_order_relaxed) == 0)
        {
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        PS2_GAME_FUNCTION(FUN_001ac7f0_0x1ac7f0, 0x1AC7F0u)(rdram, ctx, runtime);
    }

    void tc3ModelTransformProbe(uint8_t* rdram,R5900Context* ctx,PS2Runtime* runtime) {
        static uint64_t calls=0;const uint32_t src=getRegU32(ctx,4)&0x1ffffff,dst=getRegU32(ctx,5)&0x1ffffff;
        if(++calls<=8||calls%1000==0) std::fprintf(stderr,"[tc3:model-transform] call=%llu src=%08x dst=%08x ra=%08x\n",static_cast<unsigned long long>(calls),src,dst,getRegU32(ctx,31));
        PS2_GAME_FUNCTION(FUN_001c70d0_0x1c70d0, 0x1C70D0u)(rdram,ctx,runtime);
    }

    // FUN_002a1d00(def, rect, x, y) draws a 2D sprite at x, y of the 640x448 picture: y is halved into the 224-line
    // field (<< 3 in 12.4 fixed point), so an odd y lands on half a field line. Upscaled, the renderer's half-pixel
    // setting 5 (PCSX2's value for this game, kept for the glow) takes a sprite whose second corner sits on a half
    // pixel for a copy offset and cancels it, so the main menu's background, which scrolls 0.2 line a frame, moved
    // a whole field line every 10 frames. For the background's own calls only, a half line becomes 7/16 of a line,
    // which that rule leaves alone. TC3_MENU_HALF_LINE=0 turns this off.
    void tc3MenuLayerSprite(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const NoCheckpoint whole;
        static const bool keepHalfLine = [] { const char *v = std::getenv("TC3_MENU_HALF_LINE"); return !(v && v[0] == '0'); }();
        const uint32_t ra = getRegU32(ctx, 31);
        const uint32_t rect = getRegU32(ctx, 5) & 0x01FFFFFFu;
        if (!keepHalfLine || ra < 0x00274A00u || ra >= 0x00274CC0u || rect > 0x01FFFFF0u)
        {
            PS2_GAME_FUNCTION(FUN_002a1d00_0x2a1d00, 0x2A1D00u)(rdram, ctx, runtime);
            return;
        }
        // (TC3_MENU_SMOOTH=0 turns this off.) The seven scrolling layers (every call after the grain tiles) show the picture where
        // the game's scroll really is. The game keeps it as floats (x at gp-0x6C7C, y at gp-0x6C78; -0.5 and
        // +0.2 a frame) and places the layers at the whole numbers beside them (gp-0x6A18, gp-0x6A1C), so they
        // moved a pixel every 2 frames across and a line of 448 every 5 frames down. Setting 5 snaps a sprite
        // whose corner has a fraction of half or more, so the sprite itself stays on whole pixels and field
        // lines (the next ones right and down) and its texture coordinates take the remainder instead: one
        // texel a pixel across, two texels a field line down, in sixteenths of a texel.
        static const bool smooth = [] { const char *v = std::getenv("TC3_MENU_SMOOTH"); return !(v && v[0] == '0'); }();
        int32_t box[4];
        std::memcpy(box, rdram + rect, 16);
        const uint32_t def = getRegU32(ctx, 4) & 0x01FFFFFFu;
        if (smooth && ra >= 0x00274BCCu && def <= 0x01FFFFD0u)
        {
            float scrollX, scrollY;
            int32_t wholeX, wholeY;
            std::memcpy(&scrollX, rdram + 0x0043B474u, 4);
            std::memcpy(&scrollY, rdram + 0x0043B478u, 4);
            std::memcpy(&wholeX, rdram + 0x0043B6D8u, 4);
            std::memcpy(&wholeY, rdram + 0x0043B6D4u, 4);
            float partX = scrollX - static_cast<float>(wholeX), partY = scrollY - static_cast<float>(wholeY);
            if (!(partX > -1.0f && partX < 1.0f))
                partX = 0.0f;
            if (!(partY > -1.0f && partY < 1.0f))
                partY = 0.0f;
            const float trueX = static_cast<float>(static_cast<int32_t>(getRegU32(ctx, 6))) + partX;
            const float trueLine = (static_cast<float>(static_cast<int32_t>(getRegU32(ctx, 7))) + partY) * 0.5f;
            const float atX = std::ceil(trueX), atLine = std::ceil(trueLine);
            const int32_t du = static_cast<int32_t>((atX - trueX) * 16.0f + 0.5f);
            const int32_t dv = static_cast<int32_t>((atLine - trueLine) * 32.0f + 0.5f);
            int32_t uv[4], movedUv[4];
            std::memcpy(uv, rdram + def + 0x08u, 16); // u0, v0, u1, v1
            movedUv[0] = uv[0] + du;
            movedUv[1] = uv[1] + dv;
            movedUv[2] = uv[2] + du;
            movedUv[3] = uv[3] + dv;
            std::memcpy(rdram + def + 0x08u, movedUv, 16);
            SET_GPR_U32(ctx, 6, static_cast<uint32_t>(static_cast<int32_t>(atX)));
            SET_GPR_U32(ctx, 7, static_cast<uint32_t>(static_cast<int32_t>(atLine) * 2));
            PS2_GAME_FUNCTION(FUN_002a1d00_0x2a1d00, 0x2A1D00u)(rdram, ctx, runtime);
            std::memcpy(rdram + def + 0x08u, uv, 16);
            return;
        }
        if ((getRegU32(ctx, 7) & 1u) == 0u)
        {
            PS2_GAME_FUNCTION(FUN_002a1d00_0x2a1d00, 0x2A1D00u)(rdram, ctx, runtime);
            return;
        }
        int32_t moved[4] = {box[0], box[1] - 1, box[2], box[3] - 1};
        std::memcpy(rdram + rect, moved, 16);
        PS2_GAME_FUNCTION(FUN_002a1d00_0x2a1d00, 0x2A1D00u)(rdram, ctx, runtime);
        std::memcpy(rdram + rect, box, 16);
    }

    void applyTc3Overrides(PS2Runtime &runtime)
    {        if(std::getenv("TC3_MODEL_PROBE")) runtime.replaceFunction(0x001C70D0u,&tc3ModelTransformProbe);
        runtime.replaceFunction(0x001C9210u, &tc3CameraProbe);
        runtime.replaceFunction(0x00165BA0u, &tc3ImageSetupProbe);
        runtime.replaceFunction(0x001C9F80u, &tc3FlipProbe);
        runtime.replaceFunction(0x001AC7F0u, &tc3ShotFlash);
        if (const char *v = std::getenv("TC3_MTAP_REAL"); !(v && v[0] == '1'))
            runtime.replaceFunction(0x002A3118u, &tc3NoMultitap);
        runtime.replaceFunction(0x002655D8u, &tc3SyncV);
        runtime.replaceFunction(0x002A1D00u, &tc3MenuLayerSprite);
        const bool delayOk = runtime.replaceFunction(0x0016B440u, &tc3Delay);
        if (tc3HitStripMode() != 0)
            std::cerr << "[tc3] hit-test loop in place (mode " << tc3HitStripMode() << "): " << runtime.replaceFunction(0x00105750u, &tc3HitStripOverride) << std::endl;
        std::cerr << "[tc3] overrides applied: delay@0x16B440=" << delayOk << std::endl;
        // Pretend GunCon (on by default since 2026-11-27, the user; TC3_GUNCON=0, the game's own controller support):
        // every frame the game's gun code (FUN_00128a40) calls FUN_001d0220(158),
        // which spins until EE timer 0 has counted 158 on from its value at the start of the frame, and only then
        // reads the gun: on the console that puts the read after the screen has been drawn far enough for the gun to
        // see it. Nothing in the game starts timer 0 and here it never counts, so the game hung on a black screen.
        // The pretend gun needs no such wait (and 10 ms of spinning a frame on the game thread would cost frames),
        // so the wait returns at once.
        if (const char *gun = std::getenv("TC3_GUNCON"); !(gun && gun[0] == '0'))
        {
            runtime.replaceFunction(0x001D0220u, &tc3GunDelaySkip);
            const bool readOk = runtime.replaceFunction(0x00128DA0u, &tc3ShotLogic);
            std::cerr << "[tc3] gun: a shot is read in the call that sees the pull@0x128DA0=" << readOk << std::endl;
            const bool recvOk = runtime.replaceFunction(0x00177440u, &tc3ShotReceiver);
            const bool bookOk = runtime.replaceFunction(0x00175CD0u, &tc3PullBooking);
            std::cerr << "[tc3] gun: a pull and its shot kept together@0x177440=" << recvOk << " @0x175CD0=" << bookOk
                      << (shotPairingOn() ? "" : " (off: TC3_SHOT_PAIRING=0)") << std::endl;
        }
        // The memory card: a folder of the player's own files beside the port (saves\mc0 for slot 1, saves\mc1 for
        // slot 2), not in the build folder, which a clean build removes. TC3_SAVES=<folder> puts it elsewhere.
        {
            PS2Runtime::IoPaths paths = PS2Runtime::getIoPaths();
            const char *saves = std::getenv("TC3_SAVES");
            paths.mcRoot = std::filesystem::path(saves && *saves ? saves : "..\\..\\saves") / "mc0";
            PS2Runtime::setIoPaths(paths);
            std::cerr << "[tc3] memory card folder: " << PS2Runtime::getIoPaths().mcRoot.string() << std::endl;
        }
        tc3InstallCrashCapture(&runtime);
        tc3InstallBenchInput(runtime);
        tc3InstallGsBackend(runtime);
        tc3InstallGsPcsx2(runtime);
        tc3InstallVif1Worker(runtime);
        tc3InstallSpu2Pcsx2(runtime);
        tc3InstallDl(runtime);
        tc3InstallGsCapture(runtime);
        tc3InstallWatch(runtime);
    }
}

PS2_REGISTER_GAME_OVERRIDE("Time Crisis 3 (USA)", "SLUS_206.45", 0x00100008u, 0u, applyTc3Overrides)

// stderr's 64 KB buffer is set in tc3_log_writer.cpp, which also moves the writing to a thread of its own.
