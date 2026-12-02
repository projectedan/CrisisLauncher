// Time Crisis: Crisis Zone (SLUS-20927) game overrides: native replacements for recompiled functions.
//
// Each replacement says what the original does and why it is replaced (see HANDOVER.md, "Address map").
// Started 2026-11-20 from Time Crisis II's file (src/game/reference/tc2_overrides.cpp, not compiled) with only the
// installers kept. That game's replacements (the movie player's busy-wait delay, the gun's wait for timer T0, the
// shot flash) and Time Crisis 3's (src/game/reference/tc3_overrides.cpp) are the kinds of thing to look for here,
// but each must be found again in this game: the last port is a reference, not a template.

#include "tc3_settings.h"
#include "game_overrides.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "ps2_recompiled_functions.h"
#include "runtime/ee_scheduler.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

void tc3InstallCrashCapture(PS2Runtime *runtime); // tc3_crash.cpp
void tc3InstallBenchInput(PS2Runtime &runtime);
void tc3InstallGsBackend(PS2Runtime &runtime); // selectable native Vulkan backend
void tc3InstallGsPcsx2(PS2Runtime &runtime);   // PCSX2's GS through the bridge DLL (TC3_GS_PCSX2)
void tc3InstallVif1Worker(PS2Runtime &runtime); // VIF1/VU1 on their own thread (TC3_VIF1_ASYNC)
void tc3InstallSpu2Pcsx2(PS2Runtime &runtime);  // in-game voices through PCSX2's SPU2 core (TC3_SPU2_PCSX2)
void tc3InstallDl(PS2Runtime &runtime);         // Time Crisis 3's rebuilt draw path (TC3_DL); off unless asked for
void tc3InstallGsCapture(PS2Runtime &runtime); // tc3_gs_capture.cpp (TC3_GS_CAPTURE)
void tc3InstallWatch(PS2Runtime &runtime);     // tc3_watch.cpp (TC3_WATCH, diagnostic)

// One clock for the diagnostics (seconds since the overrides were applied): the word watch and the gun script
// (tc3_guncon.cpp) print it, so a scripted press can be timed against the game's own words changing.
std::chrono::steady_clock::time_point g_czClock = std::chrono::steady_clock::now();
double czSeconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_czClock).count(); }
uint64_t tc3Spu2MixedFrames(); // tc3_spu2_pcsx2.cpp
bool tc3GsPcsx2ReadBack(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg, uint8_t *dst, uint32_t bytes); // tc3_gs_pcsx2.cpp

namespace
{
    // Diagnostic: TC2_RAMDUMP_AT=<s>|<s>|... writes the guest's 32 MB of RAM to logs\ram_<s>.bin at those seconds
    // after start (for finding state words by comparing dumps, e.g. the gun calibration's). Read from another
    // thread while the game runs: values that change every frame may be torn, steady ones are exact.
    void startRamDumps(PS2Runtime &runtime)
    {
        const char *v = std::getenv("TC2_RAMDUMP_AT");
        if (!v || !*v)
            return;
        std::vector<double> at;
        for (const char *p = v; *p;)
        {
            char *end = nullptr;
            const double s = std::strtod(p, &end);
            if (end == p)
                break;
            at.push_back(s);
            p = (*end == '|' || *end == ';' || *end == ',') ? end + 1 : end;   // run_pcsx2_gs.ps1 turns | into ,
        }
        const uint8_t *ram = runtime.memory().getRDRAM();
        std::thread([at, ram] {
            const auto start = std::chrono::steady_clock::now();
            for (const double s : at)
            {
                std::this_thread::sleep_until(start + std::chrono::milliseconds(static_cast<int64_t>(s * 1000.0)));
                char path[96];
                std::snprintf(path, sizeof(path), "..\\..\\logs\\ram_%g.bin", s);
                if (std::FILE *f = std::fopen(path, "wb"))
                {
                    std::fwrite(ram, 1, 0x2000000u, f);
                    std::fclose(f);
                    std::fprintf(stderr, "[cz] RAM dumped at %g s\n", s);
                }
            }
        }).detach();
    }

    // Diagnostic: CZ_PROBE_CALLS=<hex address>,... wraps those game functions; for the first eight calls, then once a
    // second (at the next call), each prints how often it was called and a guessed call chain: the words above the stack pointer
    // that are return addresses into the game's code (the instruction two before them a jal or jalr). Remove the
    // switch once it has answered; it costs nothing when unset.
    struct ProbeState
    {
        PS2Runtime::RecompiledFunction original = nullptr;
        uint64_t calls = 0;
        std::chrono::steady_clock::time_point next{};
    };
    std::unordered_map<uint32_t, ProbeState> g_probes;

    bool isReturnAddress(PS2Memory &memory, uint32_t v)
    {
        if (v < 0x00100008u || v >= 0x0028DBFCu || (v & 3u))
            return false;
        const uint32_t call = memory.read32(v - 8u);
        return (call >> 26) == 3u || ((call >> 26) == 0u && (call & 0x3Fu) == 9u);
    }

    void probeWrapper(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t address = ctx->pc;
        auto it = g_probes.find(address);
        if (it == g_probes.end())
            return;
        ProbeState &probe = it->second;
        const auto now = std::chrono::steady_clock::now();
        // CZ_PROBE_AFTER=<seconds>: count and print nothing until then (for a screen reached later)
        static const auto started = now;
        static const double after = [] { const char *v = std::getenv("CZ_PROBE_AFTER"); return v ? std::strtod(v, nullptr) : 0.0; }();
        if (after > 0.0 && std::chrono::duration<double>(now - started).count() < after)
        {
            probe.original(rdram, ctx, runtime);
            return;
        }
        ++probe.calls;
        // CZ_PROBE_FIRST=<n>: print the first n calls in full (default 8). CZ_PROBE_ARGS=<reg>:<words>,...: also print
        // a0-a3 and that many 32-bit words (as hex and float) at the address in each listed register (4-7 = a0-a3),
        // when the call is printed and that address is in main RAM.
        static const uint64_t first = [] { const char *v = std::getenv("CZ_PROBE_FIRST"); return v ? std::strtoull(v, nullptr, 10) : 8ull; }();
        static const std::vector<std::pair<int, int>> dumps = []
        {
            std::vector<std::pair<int, int>> out;
            if (const char *v = std::getenv("CZ_PROBE_ARGS"))
            {
                int reg = 0, words = 0, used = 0;
                for (const char *p = v; std::sscanf(p, "%d:%d%n", &reg, &words, &used) == 2; p += used + (p[used] ? 1 : 0))
                {
                    out.emplace_back(reg, words);
                    if (!p[used])
                        break;
                }
            }
            return out;
        }();
        if (probe.calls <= first || now >= probe.next)
        {
            if (!dumps.empty())
            {
                std::fprintf(stderr, "[cz-probe] %06x call %llu a0 %08x a1 %08x a2 %08x a3 %08x\n", address,
                             static_cast<unsigned long long>(probe.calls), GPR_U32(ctx, 4), GPR_U32(ctx, 5), GPR_U32(ctx, 6), GPR_U32(ctx, 7));
                for (const auto &[reg, words] : dumps)
                {
                    const uint32_t base = GPR_U32(ctx, reg) & 0x1FFFFFFFu;
                    if (base >= 0x02000000u || base + words * 4u > 0x02000000u)
                        continue;
                    std::string line;
                    char item[48];
                    for (int i = 0; i < words; ++i)
                    {
                        uint32_t bits;
                        std::memcpy(&bits, rdram + base + i * 4, 4);
                        float f;
                        std::memcpy(&f, &bits, 4);
                        std::snprintf(item, sizeof(item), "%s+%02x %08x(%g)", i % 4 == 0 ? (i ? "\n[cz-probe]     " : "") : " ", i * 4, bits, f);
                        line += item;
                    }
                    std::fprintf(stderr, "[cz-probe]   r%d at %08x:\n[cz-probe]     %s\n", reg, base, line.c_str());
                }
            }
            probe.next = now + std::chrono::seconds(1);
            PS2Memory &memory = runtime->memory();
            const uint32_t sp = GPR_U32(ctx, 29);
            char chain[512];
            int n = std::snprintf(chain, sizeof(chain), "ra %06x |", GPR_U32(ctx, 31));
            int found = 0;
            const uint32_t regionEnd = (sp >= 0x70000000u && sp < 0x70004000u) ? 0x70004000u : 0x02000000u;
            const uint32_t stop = (sp + 0x800u < regionEnd) ? sp + 0x800u : regionEnd;
            try
            {
                for (uint32_t at = sp; at < stop && found < 12 && n < 480; at += 4u)
                {
                    const uint32_t v = memory.read32(at);
                    if (isReturnAddress(memory, v))
                    {
                        n += std::snprintf(chain + n, sizeof(chain) - n, " %06x", v);
                        ++found;
                    }
                }
            }
            catch (...)
            {
            }
            std::fprintf(stderr, "[cz-probe] %06x calls %llu sp %08x %s\n", address,
                         static_cast<unsigned long long>(probe.calls), sp, chain);
        }
        probe.original(rdram, ctx, runtime);
    }

    void startProbes(PS2Runtime &runtime)
    {
        const char *v = std::getenv("CZ_PROBE_CALLS");
        if (!v || !*v)
            return;
        for (const char *p = v; *p;)
        {
            char *end = nullptr;
            const uint32_t address = static_cast<uint32_t>(std::strtoul(p, &end, 16));
            if (end == p)
                break;
            ProbeState probe;
            probe.original = runtime.lookupFunction(address);
            if (probe.original && runtime.replaceFunction(address, &probeWrapper))
            {
                g_probes[address] = probe;
                std::fprintf(stderr, "[cz-probe] watching %06x\n", address);
            }
            p = (*end == ',' || *end == '|' || *end == ';') ? end + 1 : end;
        }
    }

    // Diagnostic: CZ_WATCH_WORDS=<hex address>|... prints every change of those 32-bit guest words with the time since
    // start (a thread reading RAM every 2 ms: torn or very short-lived values can be missed). For following a state
    // machine against scripted input (TC3_PAD_SCRIPT uses the same clock to within the start-up).
    void startWordWatch(PS2Runtime &runtime)
    {
        const char *v = std::getenv("CZ_WATCH_WORDS");
        if (!v || !*v)
            return;
        std::vector<uint32_t> words;
        for (const char *p = v; *p;)
        {
            char *end = nullptr;
            const uint32_t address = static_cast<uint32_t>(std::strtoul(p, &end, 16)) & 0x1FFFFFCu;
            if (end == p)
                break;
            words.push_back(address);
            p = (*end == ',' || *end == '|' || *end == ';') ? end + 1 : end;
        }
        const uint8_t *ram = runtime.memory().getRDRAM();
        std::thread([words, ram] {
            std::vector<uint32_t> last(words.size(), 0xDEADBEEFu);
            for (;;)
            {
                for (size_t i = 0; i < words.size(); ++i)
                {
                    uint32_t value;
                    std::memcpy(&value, ram + words[i], 4);
                    if (value != last[i])
                    {
                        const double t = czSeconds();
                        std::fprintf(stderr, "[cz-watch] %8.3f %07x %08x -> %08x (%d)\n", t, words[i], last[i], value, static_cast<int32_t>(value));
                        last[i] = value;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }).detach();
    }

    // Diagnostic: CZ_EE_THREADS=1 prints the EE scheduler's snapshot every 5 s: each thread's state, what it waits on,
    // its pc / ra / priority, and the semaphores and event flags that have waiters (the debug panel's data). For a
    // game that stops with every thread waiting.
    void startEeThreadDump(PS2Runtime &runtime)
    {
        const char *v = std::getenv("CZ_EE_THREADS");
        if (!v || v[0] != '1')
            return;
        PS2Runtime *rt = &runtime;
        std::thread([rt] {
            static const char *const status[] = {"running", "ready", "waiting", "wait+susp", "suspended", "dormant"};
            static const char *const reason[] = {"-", "sleep", "sema", "eventflag", "vsync", "external", "mpeg"};
            const auto start = std::chrono::steady_clock::now();
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::seconds(5));
                const EeKernelSnapshot s = rt->eeScheduler().snapshot();
                const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                std::fprintf(stderr, "[cz-ee] %.1f s: %zu threads, running %d\n", t, s.threads.size(), s.runningThreadId);
                for (const EeThreadSnapshot &th : s.threads)
                    std::fprintf(stderr, "[cz-ee]   %2d %-9s %-9s id %-3d pc %06x ra %06x entry %06x prio %d wakeups %u\n", th.id,
                                 status[static_cast<int>(th.status) % 6], reason[static_cast<int>(th.waitReason) % 7], th.waitId, th.pc,
                                 th.ra, th.entry, th.currentPriority, th.wakeupCount);
                for (const EeSemaphoreSnapshot &sem : s.semaphores)
                    if (sem.waiters)
                        std::fprintf(stderr, "[cz-ee]   semaphore %d: %d of %d, %u waiting\n", sem.id, sem.count, sem.maxCount, sem.waiters);
                for (const EeEventFlagSnapshot &f : s.eventFlags)
                    if (f.waiters)
                        std::fprintf(stderr, "[cz-ee]   event flag %d: bits 0x%x, %u waiting\n", f.id, f.bits, f.waiters);
            }
        }).detach();
    }

    // Diagnostic: CZ_CLOCK_PROBE=1 prints every 5 s how fast the emulated clocks run against the host's: EE cycles
    // (the IOP and its timers are stepped by them), the game's VBlank count ([0x79D760]) and the sound output's frames.
    void startClockProbe(PS2Runtime &runtime)
    {
        const char *v = std::getenv("CZ_CLOCK_PROBE");
        if (!v || v[0] != '1')
            return;
        PS2Runtime *rt = &runtime;
        std::thread([rt] {
            const uint8_t *ram = rt->memory().getRDRAM();
            auto lastHost = std::chrono::steady_clock::now();
            uint64_t lastCycle = rt->eeScheduler().snapshot().eeCycle, lastAudio = tc3Spu2MixedFrames();
            uint32_t lastVblank;
            std::memcpy(&lastVblank, ram + 0x79D760u, 4);
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::seconds(5));
                const auto host = std::chrono::steady_clock::now();
                const uint64_t cycle = rt->eeScheduler().snapshot().eeCycle, audio = tc3Spu2MixedFrames();
                uint32_t vblank;
                std::memcpy(&vblank, ram + 0x79D760u, 4);
                const double s = std::chrono::duration<double>(host - lastHost).count();
                std::fprintf(stderr, "[cz-clock] %.1f s: EE %.4f emulated s per s, VBlank %.3f a s, sound %.4f s per s\n", czSeconds(),
                             (cycle - lastCycle) / 294912000.0 / s, (vblank - lastVblank) / s, (audio - lastAudio) / 48000.0 / s);
                lastHost = host, lastCycle = cycle, lastAudio = audio, lastVblank = vblank;
            }
        }).detach();
    }

    // The light-gun aids on a shot (compared with the user's PS2 captures, 2026-11-22). On every frame a player fires,
    // the game loop FUN_00133D10 draws two things, back to back (0x134040/48, 0x1341C8/D0, 0x1344E4/EC, 0x134514/1C,
    // 0x1345E4/EC):
    //   FUN_00126EF0(players, ...): a flat full-screen colour per player (white on a trigger pull): the SHOT FLASH,
    //     one white frame on each pull, in play and on menu selections;
    //   FUN_00126FB0(mode): a textured smoke sprite over the screen for the player's weapon type, scrolled a little
    //     each call, its strength from the brightness calibration ([gp-0x5B1C]): the SHOT HAZE.
    // The menus draw their selection flash from FUN_001DAEF0 (0x1DB234/3C), when the gun driver's shot bit is set.
    // A setting turned off skips that draw. FUN_00126FB0 has no other caller; FUN_00126EF0 also draws the boot
    // calibration's black frame (0x195EAC) and other screens, so only the six shot calls are skipped.
    void skipCall(R5900Context *ctx) { ctx->pc = getRegU32(ctx, 31); }

    void czShotFlash(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t ra = getRegU32(ctx, 31);
        const bool onShot = ra == 0x134048u || ra == 0x1341D0u || ra == 0x1344ECu || ra == 0x13451Cu || ra == 0x1345ECu ||
                            ra == 0x1DB23Cu;
        if (onShot && tc3Settings().shotFlash.load(std::memory_order_relaxed) == 0)
            return skipCall(ctx);
        PS2_GAME_FUNCTION(FUN_00126ef0_0x126ef0, 0x126EF0u)(rdram, ctx, runtime);
    }

    void czShotHaze(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (tc3Settings().shotHaze.load(std::memory_order_relaxed) == 0)
            return skipCall(ctx);
        PS2_GAME_FUNCTION(FUN_00126fb0_0x126fb0, 0x126FB0u)(rdram, ctx, runtime);
    }

    // The wait before a shot is read (the user, 2026-11-22: shots trail the crosshair). Each player's gun record
    // (0x7FFC30 + player * 0x3C) has a countdown at +0x10: on a pull (FUN_001964C0) and on each machine-gun round
    // (FUN_0015FEA0) the game loads it with the gun's delay ([gp-0x56D8], 2 from the calibration) plus a fixed
    // [gp-0x56DC] (2), frames for a real gun to see its flash on the TV. FUN_001964C0, the per-frame update, counts
    // it down and at 0 reads the aim of that frame as the shot. The pretend gun knows its aim at every moment, so the
    // shot is read in the same update that starts the countdown (or the first update after a machine-gun round
    // starts it): the game's own read (0x196650-0x19666C: +0xC = 1, +4/+8 = this update's aim +0x1C/+0x20, the
    // countdown 0) done here, since a countdown of 0 never fires. The game runs this update last in each frame
    // (menus 0x1DB3B0, play 0x1346A0), so its logic sees the shot on the next frame, the flash's frame: 4 frames
    // sooner than the game's own wait. FUN_001964C0 has no calls and no loops, so it always runs to its end here.
    void czGunUpdate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t record = getRegU32(ctx, 4);
        PS2_GAME_FUNCTION(FUN_001964c0_0x1964c0, 0x1964C0u)(rdram, ctx, runtime);
        if (record >= 0x7FFC30u && record < 0x7FFC30u + 4u * 0x3Cu)
        {
            uint32_t countdown;
            std::memcpy(&countdown, rdram + record + 0x10u, 4);
            if (static_cast<int32_t>(countdown) > 0)
            {
                const uint32_t one = 1u, zero = 0u;
                std::memcpy(rdram + record + 0xCu, &one, 4);
                std::memcpy(rdram + record + 0x4u, rdram + record + 0x1Cu, 4);
                std::memcpy(rdram + record + 0x8u, rdram + record + 0x20u, 4);
                std::memcpy(rdram + record + 0x10u, &zero, 4);
            }
        }
    }

    // The display list's "store image" entries (2026-11-23; the user's profiling sessions). FUN_00143ED0 runs the
    // game's display list: each entry starts a DMA and the DMA's end calls it again for the next entry. A store-image
    // pair reads a 32x32 block of the picture back into memory: FUN_00142060 masks the GS FINISH interrupt
    // (FUN_00103150/FUN_00103110, the old mask kept at 0x7B5CA8), clears FINISH, DMAs a 7-quadword GS packet
    // (BITBLTBUF, TRXPOS, TRXREG, FINISH, TRXDIR = 1: GS to memory), spins until FINISH, sets VIF1_STAT.FDR and
    // BUSDIR, then starts the GS-to-memory DMA ([a0+0x84] quadwords to [a0+0x80]) with its end interrupt on; FUN_00142280, run from that interrupt, puts VIF1_STAT, BUSDIR, the mask and FINISH back.
    // In this port no pixels ever come back (the PCSX2 GS path hands the runtime no local-to-host data, and the
    // channel-1 DMA does not look at the direction bit), so all of that bought nothing but the spin, which waited for
    // the whole frame's drawing (6-7 ms in the tank boss; 547 of 577 late frames in the session of 2026-11-23).
    // Here the start keeps only what the display list needs to go on: the same DMA, started the same way (QWC,
    // MADR with the scratchpad bit as the game sets it, D_STAT's channel-1 status cleared and its mask turned on,
    // CHCR 0x100), so the end interrupt comes as before; the end only clears FINISH, as the game's does.
    // 2026-11-26/27: the pixels now come back. The block is a light's visibility test (FUN_0021D870: a 32x32 square of
    // alpha 0xEE drawn depth-tested at the light's screen point; the share of 0xEE pixels read back = how visible
    // the light is; FUN_0021DC30 keeps it as the light's visibility, 0..1, which sizes its glow). The packet's
    // BITBLTBUF, TRXPOS and TRXREG go to tc3GsPcsx2ReadBack (tc3_gs_pcsx2.cpp), which reads the block on the renderer
    // thread in its place in the drawing order (after the test square, before the rest of the frame) and writes it
    // to [a0+0x80]; the game reads that buffer right after asking, i.e. the previous read-back, as on a console.
    // The DMA's DIR = 0 no longer feeds the buffer to VIF1 (ps2_memory.cpp).
    // On by default since 2026-11-27 (CZ_READBACK=0, launch word noreadback, turns it off). Measured 2026-11-27 in the
    // opening's sun shot: 1024 of 1024 pixels
    // marked in every read (the sun in open sky), the sun's glow as large and bright as the game draws a visible sun
    // (off: small and dim, the game seeing it hidden; logs\readback_sun_on_off.png). The read is started without
    // waiting and collected a field later (tc3_gs_pcsx2.cpp, the bridge's tc3-pcsx2-async-read.patch): 0.025 ms of
    // renderer time a read, the renderer's time per field as with the read-back off; the old waiting read cost 3-4 ms
    // a frame mid-frame (CZ_READBACK_SYNC=1 still takes it; logs\readback_sun_wait_new_off.png). Until 2026-11-27
    // the read ran after the whole frame's drawing and found the alpha of a later full-screen sprite (0x1F-0x23 in
    // every pixel), never the marks: the frame's order in a GS dump, logs\gs_find_marks.py / gs_block_draws.py.
    void czStoreImageStart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        constexpr uint32_t kD1Chcr = 0x10009000u, kD1Madr = 0x10009010u, kD1Qwc = 0x10009020u, kDStat = 0x1000E010u;
        if (READ32(kD1Chcr) & 0x100u)   // channel still busy: never seen in this port, so leave it to the game
        {
            PS2_GAME_FUNCTION(FUN_00142060_0x142060, 0x142060u)(rdram, ctx, runtime);
            return;
        }
        const uint32_t params = getRegU32(ctx, 4) + 0x10u;
        const uint32_t qwc = READ32(params + 0x74u), dest = READ32(params + 0x70u);
        // On by default since 2026-11-27 (the user, once the read stopped costing renderer time); CZ_READBACK=0, the
        // launch word noreadback, leaves the pixels out as before.
        static const bool readBack = [] { const char *v = std::getenv("CZ_READBACK"); return !(v && v[0] == '0'); }();
        if (readBack && qwc && (dest & 0x70000000u) != 0x70000000u)
        {
            // The packet's A+D quadwords: register number in the low byte of the upper half, value in the lower half.
            uint64_t regs[4] = {};
            bool found[4] = {};
            for (uint32_t q = 0; q < 7; ++q)
            {
                const uint32_t reg = READ32(params + q * 16u + 8u) & 0xFFu;
                if (reg >= 0x50u && reg <= 0x53u)
                {
                    regs[reg - 0x50u] = READ64(params + q * 16u);
                    found[reg - 0x50u] = true;
                }
            }
            const uint32_t phys = dest & 0x01FFFFF0u, bytes = qwc * 16u;
            if (found[0] && found[1] && found[2] && found[3] && (regs[3] & 3u) == 1u && phys + bytes <= 0x02000000u)
                tc3GsPcsx2ReadBack(regs[0], regs[1], regs[2], rdram + phys, bytes);
        }
        WRITE32(kD1Qwc, qwc);
        WRITE32(kD1Madr, (dest & 0x70000000u) == 0x70000000u ? ((dest & 0x0FFFFFFFu) | 0x80000000u) : (dest & 0x0FFFFFFFu));
        WRITE32(kDStat, (READ32(kDStat) & 0x20000u) ? 2u : 0x20002u);
        WRITE32(kD1Chcr, 0x100u);
        ctx->pc = getRegU32(ctx, 31);
    }

    void czStoreImageEnd(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        WRITE64(0x12001000u, 2u);   // CSR: FINISH cleared, as the game's FUN_00142280 ends
        ctx->pc = getRegU32(ctx, 31);
    }

    void applyCzOverrides(PS2Runtime &runtime)
    {
        startClockProbe(runtime);
        {   // CZ_STORE_IMAGE=0: the game's own store-image pair (with its wait for the whole frame's drawing)
            const char *v = std::getenv("CZ_STORE_IMAGE");
            if (!(v && v[0] == '0') && runtime.replaceFunction(0x00142060u, &czStoreImageStart) &&
                runtime.replaceFunction(0x00142280u, &czStoreImageEnd))
                std::cerr << "[cz] store-image entries without the wait for drawing (FUN_00142060/00142280)" << std::endl;
        }
        if (runtime.replaceFunction(0x001964C0u, &czGunUpdate))
            std::cerr << "[cz] gun: a shot is read in the update that sees the pull (FUN_001964C0)" << std::endl;
        if (runtime.replaceFunction(0x00126EF0u, &czShotFlash) && runtime.replaceFunction(0x00126FB0u, &czShotHaze))
            std::cerr << "[cz] SHOT FLASH gates FUN_00126EF0 (game loop, menus), SHOT HAZE gates FUN_00126FB0" << std::endl;
        g_czClock = std::chrono::steady_clock::now();
        startRamDumps(runtime);
        startWordWatch(runtime);
        startEeThreadDump(runtime);
        startProbes(runtime);
        std::cerr << "[cz] overrides applied: installers" << std::endl;
        // The memory card: a folder of the player's own files beside the port (saves\mc0 for slot 1), not in the
        // build folder, which a clean build removes. TC3_SAVES=<folder> puts it elsewhere.
        {
            PS2Runtime::IoPaths paths = PS2Runtime::getIoPaths();
            const char *saves = std::getenv("TC3_SAVES");
            paths.mcRoot = std::filesystem::path(saves && *saves ? saves : "..\\..\\saves") / "mc0";
            PS2Runtime::setIoPaths(paths);
            std::cerr << "[cz] memory card folder: " << PS2Runtime::getIoPaths().mcRoot.string() << std::endl;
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

PS2_REGISTER_GAME_OVERRIDE("Time Crisis: Crisis Zone (USA)", "SLUS_209.27", 0x00100008u, 0u, applyCzOverrides)

// stderr's 64 KB buffer is set in tc3_log_writer.cpp, which also moves the writing to a thread of its own.
