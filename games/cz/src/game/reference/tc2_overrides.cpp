// Time Crisis II (SLUS-20219) game overrides: native replacements for recompiled functions.
//
// Each replacement says what the original does and why it is replaced (see HANDOVER.md, "Address map").
// Time Crisis 3's file is kept as the pattern in src/game/reference/tc3_overrides.cpp (not compiled): its delay
// loop, early kick, flip, shot flash, multitap and gun-delay replacements have no counterpart here yet. None of
// its game functions matched this executable (tools/match_tc3.py), so each must be found again in this game.

#include "tc3_settings.h"
#include "game_overrides.h"
#include "ps2_runtime.h"
#include "ps2_recompiled_functions.h"

#include <chrono>
#include <cstring>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <thread>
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

namespace
{
    // 0x157908: busy-wait delay, `while (a0 != 0) a0--;` with four nops in the body: 7 instructions a pass
    // (addiu, four nops, bnez, its delay slot), so about 7 EE cycles. The same routine as Time Crisis 3's at
    // 0x16B440, and the movie player (FUN_001548e8) paces its pictures with it: delay(0x124F80), delay(0xAAE60),
    // delay(0x30D40). Recompiled, each pass is charged as 32 cycles and runs the runtime's per-checkpoint
    // bookkeeping, so the wait lasted several times too long: the intro movie delivered 12 pictures a second with
    // the main thread sitting at 0x157910 (play run of 2026-11-16), and its sound, fed from the same loop, broke
    // up. Here the cycles a PS2 would spend are charged in one go; the scheduler waits out the matching real time.
    void tc2Delay(uint8_t * /*rdram*/, R5900Context *ctx, PS2Runtime *runtime)
    {
        uint64_t remaining = static_cast<uint64_t>(getRegU32(ctx, 4)) * 7u;
        SET_GPR_U32(ctx, 4, 0u);
        ctx->pc = getRegU32(ctx, 31);
        while (remaining != 0u)
        {
            const uint32_t chunk = static_cast<uint32_t>(std::min<uint64_t>(remaining, 0x10000000u));
            runtime->eeCheckpointDue(chunk);
            remaining -= chunk;
        }
    }

    // 0x2A7840 (two callers, 0x210628 and 0x214470, both in the gun code, both with a1 = 158): spins until EE timer
    // T0 has counted 158 lines on from its value at the start of the frame (pointer table 0x3D0570, timer index
    // [gp-0x2250] = 0), so that on the console the gun is read after the picture has been drawn far enough for it
    // to see. Nothing in the game starts T0; here it never counts (probe of 2026-11-16: T0 read 9,000 times a second,
    // mode 0, count 0), so with a GunCon connected the game hung on a black screen at boot. The pretend gun needs no
    // such wait, and a 10 ms spin a frame would cost frames, so it returns at once. Time Crisis 3 has the same
    // library routine (its FUN_001d0220) and the same fix.
    void tc2GunDelaySkip(uint8_t * /*rdram*/, R5900Context *ctx, PS2Runtime * /*runtime*/)
    {
        ctx->pc = getRegU32(ctx, 31);
    }

    // 0x120328 (view 0 or 1): the white flash on a shot, so that a real light gun can see the screen. It stores the
    // view's rectangle and the flash colour [gp-0x2100] (0x8C8C8C, set by FUN_001202c0) in the table at 0x590488 and
    // registers the draw callback 0x120468 for one frame. Called by the gun code (FUN_0020fec0 at 0x2103AC,
    // FUN_00214798 at 0x214A44) and by two small helpers that tail-jump into it (0x120408, 0x120454). Time Crisis 3's
    // FUN_001ac7f0, with the same colour. The pretend gun needs no light, so with the Quick Menu's SHOT FLASH off
    // (the port's default) it returns without drawing; the gun's own counters are set by the callers, not here.
    void tc2ShotFlash(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static bool logged = false;
        const bool on = tc3Settings().shotFlash.load(std::memory_order_relaxed) != 0;
        if (!logged)
        {
            logged = true;
            std::fprintf(stderr, "[tc2] shot flash requested (view %u, ra 0x%x): %s\n", getRegU32(ctx, 4),
                         getRegU32(ctx, 31), on ? "drawn" : "skipped (SHOT FLASH off)");
        }
        if (!on)
        {
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        FUN_00120328_0x120328(rdram, ctx, runtime);
    }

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
                    std::fprintf(stderr, "[tc2] RAM dumped at %g s\n", s);
                }
            }
        }).detach();
    }

    void applyTc2Overrides(PS2Runtime &runtime)
    {
        startRamDumps(runtime);
        const bool delayOk = runtime.replaceFunction(0x00157908u, &tc2Delay);
        std::cerr << "[tc2] overrides applied: delay@0x157908=" << delayOk << std::endl;
        const bool flashOk = runtime.replaceFunction(0x00120328u, &tc2ShotFlash);
        std::cerr << "[tc2] shot flash follows the Quick Menu@0x120328=" << flashOk << std::endl;
        if (const char *gun = std::getenv("TC3_GUNCON"); gun && gun[0] == '1')
        {
            const bool gunOk = runtime.replaceFunction(0x002A7840u, &tc2GunDelaySkip);
            std::cerr << "[tc2] gun read wait skipped@0x2A7840=" << gunOk << std::endl;
        }
        // The memory card: a folder of the player's own files beside the port (saves\mc0 for slot 1), not in the
        // build folder, which a clean build removes. TC3_SAVES=<folder> puts it elsewhere.
        {
            PS2Runtime::IoPaths paths = PS2Runtime::getIoPaths();
            const char *saves = std::getenv("TC3_SAVES");
            paths.mcRoot = std::filesystem::path(saves && *saves ? saves : "..\\..\\saves") / "mc0";
            PS2Runtime::setIoPaths(paths);
            std::cerr << "[tc2] memory card folder: " << PS2Runtime::getIoPaths().mcRoot.string() << std::endl;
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

PS2_REGISTER_GAME_OVERRIDE("Time Crisis II (USA)", "SLUS_202.19", 0x00100008u, 0u, applyTc2Overrides)

// stderr's 64 KB buffer is set in tc3_log_writer.cpp, which also moves the writing to a thread of its own.
