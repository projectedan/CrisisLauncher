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
        PS2_GAME_FUNCTION(FUN_00120328_0x120328, 0x120328u)(rdram, ctx, runtime);
    }

    // The wait before a shot is read (from Crisis Zone, 2026-11-22: shots trailed the crosshair there; its commit
    // e52e889). FUN_00214798, once a frame for each gun object (a0), works out this frame's aim (+0x20/+0x24); with
    // the timer at +0xC running it takes [gp-0x1B60] off and at 0 reads the shot (0x2149FC: +0xC = 0, the shot flag
    // +0x8 = 1, the shot's place +0x0/+0x4 = the aim); otherwise, on a pull (+0x10 == 1), it loads the timer from
    // [gp-0x282C] (the calibration's 13 minus its counter, 0x212CF0: 1 or 2 frames) and calls the flash FUN_00120328
    // last. A real gun needs those frames to see its flash; the pretend gun knows its aim at every moment, so a
    // running timer is read as soon as the update returns: the same stores, in the update that sees the pull (a timer
    // of 0 would never fire). The timer and the aim are set before the flash call, the update's last call, so this
    // holds even when the scheduler suspends the update inside the flash. In play, only for a pull booked as a shot
    // (ShotPairing below).
    //
    // A pull and its shot kept together (2026-11-24; the user: one extra shot during a "Wait", and the first real
    // shot after it did nothing). A player's shot object (+0x0 flags, +0x4 its gun object, +0x1C rounds left) goes
    // through two functions each frame, in this order (measured with a probe in play):
    //   FUN_001B6F80 (a1 = what a pull means now: 1 fire at 0x1B73B8, 2 ignore at 0x1B7358 during a Wait and as play
    //     begins, 0 nothing in cover at 0x1B745C) books the pull the gun update saw in the frame before: flags 0x1 =
    //     the gun's pull (+0x10), 0x2 = held; with 1 and a round left it arms the shot (0x44) and takes the round,
    //     with 2 it sets 0x100;
    //   FUN_001B83A0 runs the gun update (FUN_00210580), sets 0x20 on a shot, and resolves it only when armed (0x24:
    //     the hit test, then 0x125 cleared); with 0x100 it drops it (0x120). Bit 4 of [0x19CD184] holds a shot over.
    // On the console the shot comes an update after the pull, after its booking. The early read brought it in the
    // pull's own update, before the booking, so each shot met the previous pull's booking: a pull during a Wait fired
    // on the last real pull's arm, and the next real shot found no arm (or a 0x100) and did nothing. Now the early
    // read happens inside FUN_001B83A0 only when the object's last booking was "fire" with a round left: the shot is
    // armed for it there (the arm the game would give it), and the arm or 0x100 the game's booking then sets for that
    // same pull is taken off again. Any other pull is read by the game itself an update later, as on the console (a
    // pull that is not a shot needs no hurry). Checked in play: 376 shots in action all read on the pull and hit
    // tested with their own booking; cover pulls and one pull as play began dropped as on the console.
    // TC2_SHOT_PAIRING=0 turns it off (the early read on every pull, as before).
    struct ShotPairing
    {
        uint32_t obj = 0;
        int32_t mode = -1;          // a1 of the object's last booking
        bool earlyRead = false;     // this FUN_001B83A0 call got an early shot
        bool armedByUs = false;     // ... and we armed it
        bool prebooked = false;     // the next booking's arm (or 0x100) belongs to a pull already shot
    };
    ShotPairing g_pairing[8];
    uint32_t g_receiverObj = 0;     // the shot object whose FUN_001B83A0 is running (0: none)

    bool shotPairingOn()
    {
        static const bool on = [] { const char *v = std::getenv("TC2_SHOT_PAIRING"); return !(v && *v == '0'); }();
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

    // 0x1B6F80: the booking, with the arm (or 0x100) it sets for a pull already shot taken off again.
    void tc2PullBooking(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t obj = getRegU32(ctx, 4) & 0x1FFFFFFu;
        const uint32_t mode = getRegU32(ctx, 5);
        if (obj == 0u || obj + 0x20u > 0x2000000u)
        {
            PS2_GAME_FUNCTION(FUN_001b6f80_0x1b6f80, 0x1B6F80u)(rdram, ctx, runtime);
            return;
        }
        const uint32_t before = readWord(rdram, obj);
        const uint32_t gun = readWord(rdram, obj + 4u) & 0x1FFFFFFu;
        const bool pull = gun && gun + 0x14u < 0x2000000u && readWord(rdram, gun + 0x10u) != 0u;
        PS2_GAME_FUNCTION(FUN_001b6f80_0x1b6f80, 0x1B6F80u)(rdram, ctx, runtime);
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

    // 0x1B83A0: the shot's receiver, run with g_receiverObj set so the gun update knows whose shot it reads.
    void tc2ShotReceiver(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t obj = getRegU32(ctx, 4) & 0x1FFFFFFu;
        if (obj == 0u || obj + 0x20u > 0x2000000u)
        {
            PS2_GAME_FUNCTION(FUN_001b83a0_0x1b83a0, 0x1B83A0u)(rdram, ctx, runtime);
            return;
        }
        const uint32_t outer = g_receiverObj;
        g_receiverObj = obj;
        PS2_GAME_FUNCTION(FUN_001b83a0_0x1b83a0, 0x1B83A0u)(rdram, ctx, runtime);
        g_receiverObj = outer;
        ShotPairing *p = shotPairing(obj);
        if (!p || !p->earlyRead)
            return;
        const uint32_t flags = readWord(rdram, obj);
        if (flags & 0x20u)
        {
            // held over (bit 4 of [0x19CD184]): the game's own booking arms it next frame, as on the console
            if (p->armedByUs)
                writeWord(rdram, obj, flags & ~0x4u);
        }
        else
            p->prebooked = true;
        p->earlyRead = p->armedByUs = false;
    }

    // The extra games' pull and shot kept together (2026-11-27; the user: in Agent Trainer the first shot did nothing
    // though it sounded and flashed, a shot fired after the ammo was gone, and its menus lost the first shot). The
    // extra games and their menus have a pair of their own with the same scheme. Their input object: +0x0 flags (0x1 a
    // pull booked, 0x80 armed, 0x10 a shot on the screen, 0x20 one off it, 0x40 the aim valid), +0x4 1 = rounds not
    // used up, +0x8 its gun object, +0x14 rounds left, +0x18 a cooldown counted down each frame (while it runs nothing
    // is armed), +0x1C its value after a pull. Each frame:
    //   FUN_00256368 (a2 = what a pull means: 3 fire, 0 and 2 nothing) books the pull the gun update saw the frame
    //     before: with 3, no cooldown and a round left it arms (0x81), takes the round and returns 2 (4 when empty);
    //   FUN_00256498 runs the gun update (FUN_00210580, returning to 0x2564C0, the object in s0) and resolves a shot
    //     only when armed: the arm taken off, 0x10 or 0x20 set.
    // With the shot read in the pull's own frame, before its booking, each shot met the arm of the pull before: the
    // first did nothing and one fired after the last round. As for story mode above: the early read inside
    // FUN_00256498 only for a pull its booking will arm (mode 3, no cooldown, a round left), armed there, and the arm
    // the booking then sets for that same pull taken off; any other pull is read by the game itself an update later.
    // FUN_00256498 is reached by tail jumps too (the menus' second object, the Agent Trainer round), which the
    // recompiler makes direct calls that skip a replacement, so the hook is on its call to FUN_00210580 instead.
    // The round is taken with the arm: Agent Trainer's hit test (FUN_00255310, after the receiver) numbers the shot
    // 5 - rounds left (FUN_00254518) for its record (FUN_0027B388) and the hole, which on the console runs after the
    // booking took the round. Read before it, the first shot was number -1 (no hole, a record outside the six and two
    // words of the object written) and each later one a number early (spread shots in a muted run: holes for shots
    // 2-6 only; console timing all six). The round is given back just before that pull's booking, so the booking still
    // takes it itself (its sound, its empty click, its cooldown).
    // TC2_SHOT_PAIRING=0 turns this off with story mode's.
    struct ExtraPairing
    {
        uint32_t obj = 0;
        int32_t mode = -1;          // a2 of the object's last booking
        bool earlyRead = false;     // this frame's gun update got an early shot, armed here
        bool prebooked = false;     // the next booking's arm belongs to a pull already shot
        bool roundTaken = false;    // ... and its round was taken with the early shot
        uint64_t shotAt = 0;        // g_gunUpdates at that early shot
        uint64_t lastUse = 0;
    };
    uint64_t g_gunUpdates = 0;      // calls of the gun update (FUN_00214798), a clock for "the next booking"
    ExtraPairing g_extraPairing[8];
    uint32_t g_extraReceiverObj = 0;   // the input object whose FUN_00256498 is running the gun update (0: none)
    uint64_t g_extraUses = 0;

    // Menus may make their input objects anew: past eight, the one unused longest is taken over.
    ExtraPairing *extraPairing(uint32_t obj)
    {
        ExtraPairing *oldest = &g_extraPairing[0];
        for (ExtraPairing &p : g_extraPairing)
        {
            if (p.obj == obj)
            {
                p.lastUse = ++g_extraUses;
                return &p;
            }
            if (p.lastUse < oldest->lastUse)
                oldest = &p;
        }
        *oldest = ExtraPairing{};
        oldest->obj = obj;
        oldest->lastUse = ++g_extraUses;
        return oldest;
    }

    // 0x256368: the extra games' booking, with the arm it sets for a pull already shot taken off again.
    void tc2ExtraBooking(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t obj = getRegU32(ctx, 4) & 0x1FFFFFFu;
        const int32_t mode = static_cast<int32_t>(getRegU32(ctx, 6));
        if (obj == 0u || obj + 0x24u > 0x2000000u)
        {
            PS2_GAME_FUNCTION(FUN_00256368_0x256368, 0x256368u)(rdram, ctx, runtime);
            return;
        }
        const uint32_t before = readWord(rdram, obj);
        const uint32_t gun = readWord(rdram, obj + 8u) & 0x1FFFFFFu;
        const bool pull = gun && gun + 0x14u < 0x2000000u && readWord(rdram, gun + 0x10u) != 0u;
        ExtraPairing *p = extraPairing(obj);
        // A pull shot early is booked in the next frame, before that frame's gun update: anything later is stale.
        if (p->prebooked && g_gunUpdates - p->shotAt > 4u)
            p->prebooked = p->roundTaken = false;
        const bool prebooked = p->prebooked;
        const bool giveBack = prebooked && p->roundTaken;
        const int32_t roundsBefore = static_cast<int32_t>(readWord(rdram, obj + 0x14u));
        if (giveBack)
            writeWord(rdram, obj + 0x14u, static_cast<uint32_t>(roundsBefore + 1));   // the count it sees on the console
        p->prebooked = p->roundTaken = false;
        PS2_GAME_FUNCTION(FUN_00256368_0x256368, 0x256368u)(rdram, ctx, runtime);
        p->mode = mode;
        if (giveBack && static_cast<int32_t>(readWord(rdram, obj + 0x14u)) == roundsBefore + 1)
            writeWord(rdram, obj + 0x14u, static_cast<uint32_t>(roundsBefore));      // it did not take one: ours stands
        const uint32_t after = readWord(rdram, obj);
        if (!prebooked)
            return;
        const uint32_t added = after & ~before & 0x80u;
        if (pull && added)
            writeWord(rdram, obj, after & ~added);
    }

    // 0x210580 (the gun update's caller), called from FUN_00256498 (return address 0x2564C0): run with
    // g_extraReceiverObj set to that receiver's input object (its s0) so the gun update knows whose shot it reads.
    void tc2ExtraGunCall(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t obj = getRegU32(ctx, 16) & 0x1FFFFFFu;
        if (getRegU32(ctx, 31) != 0x2564C0u || obj == 0u || obj + 0x24u > 0x2000000u)
        {
            PS2_GAME_FUNCTION(FUN_00210580_0x210580, 0x210580u)(rdram, ctx, runtime);
            return;
        }
        const uint32_t outer = g_extraReceiverObj;
        g_extraReceiverObj = obj;
        PS2_GAME_FUNCTION(FUN_00210580_0x210580, 0x210580u)(rdram, ctx, runtime);
        g_extraReceiverObj = outer;
        ExtraPairing *p = extraPairing(obj);
        if (p->earlyRead)
        {
            p->prebooked = true;
            p->earlyRead = false;
        }
    }

    void tc2GunUpdate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t gun = getRegU32(ctx, 4) & 0x1FFFFFFu;
        ++g_gunUpdates;
        PS2_GAME_FUNCTION(FUN_00214798_0x214798, 0x214798u)(rdram, ctx, runtime);
        if (gun == 0u || gun + 0x28u > 0x2000000u)
            return;
        int32_t timer;
        std::memcpy(&timer, rdram + gun + 0xCu, 4);
        if (timer <= 0)
            return;
        // Inside a player's FUN_001B83A0: only a pull booked as a shot is read early, armed for the hit test now
        // (see ShotPairing); any other is left to the game's own read an update later.
        if (g_receiverObj && shotPairingOn())
        {
            const uint32_t obj = g_receiverObj;
            ShotPairing *p = shotPairing(obj);
            const int32_t rounds = static_cast<int32_t>(readWord(rdram, obj + 0x1Cu));
            if (!p || p->mode != 1 || rounds <= 0 || (readWord(rdram, obj + 4u) & 0x1FFFFFFu) != gun)
                return;
            const uint32_t flags = readWord(rdram, obj);
            if (!(flags & 0x4u))
            {
                writeWord(rdram, obj, flags | 0x4u);
                p->armedByUs = true;
            }
            p->earlyRead = true;
        }
        else if (g_extraReceiverObj && shotPairingOn())
        {
            // Inside an extra game's FUN_00256498: only a pull its booking will arm is read early, armed now (see
            // ExtraPairing); any other is left to the game's own read an update later.
            const uint32_t obj = g_extraReceiverObj;
            ExtraPairing *p = extraPairing(obj);
            const int32_t rounds = static_cast<int32_t>(readWord(rdram, obj + 0x14u));
            const uint32_t cooldown = readWord(rdram, obj + 0x18u);
            if (p->mode != 3 || rounds <= 0 || cooldown != 0u || (readWord(rdram, obj + 8u) & 0x1FFFFFFu) != gun)
                return;
            writeWord(rdram, obj, readWord(rdram, obj) | 0x80u);           // the arm its booking gives this pull
            p->roundTaken = readWord(rdram, obj + 4u) != 1u;                 // ... and the round it takes (see ExtraPairing)
            if (p->roundTaken)
                writeWord(rdram, obj + 0x14u, static_cast<uint32_t>(rounds - 1));
            p->shotAt = g_gunUpdates;
            p->earlyRead = true;
        }
        static int told = 0;
        if (told < 3)
        {
            ++told;
            std::fprintf(stderr, "[tc2] gun: shot read on the pull (gun %06x, timer %d)\n", gun, timer);
        }
        const uint32_t one = 1u, zero = 0u;
        std::memcpy(rdram + gun + 0xCu, &zero, 4);
        std::memcpy(rdram + gun + 0x8u, &one, 4);
        std::memcpy(rdram + gun + 0x0u, rdram + gun + 0x20u, 4);
        std::memcpy(rdram + gun + 0x4u, rdram + gun + 0x24u, 4);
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
        // the pretend GunCon: on by default since 2026-11-27 (the user); TC3_GUNCON=0, the game's own controller support
        if (const char *gun = std::getenv("TC3_GUNCON"); !(gun && gun[0] == '0'))
        {
            const bool readOk = runtime.replaceFunction(0x00214798u, &tc2GunUpdate);
            std::cerr << "[tc2] gun: a shot is read in the update that sees the pull@0x214798=" << readOk << std::endl;
            const bool gunOk = runtime.replaceFunction(0x002A7840u, &tc2GunDelaySkip);
            std::cerr << "[tc2] gun read wait skipped@0x2A7840=" << gunOk << std::endl;
            const bool recvOk = runtime.replaceFunction(0x001B83A0u, &tc2ShotReceiver);
            const bool bookOk = runtime.replaceFunction(0x001B6F80u, &tc2PullBooking);
            std::cerr << "[tc2] gun: a pull and its shot kept together@0x1B83A0=" << recvOk << " @0x1B6F80=" << bookOk
                      << (shotPairingOn() ? "" : " (off: TC2_SHOT_PAIRING=0)") << std::endl;
            const bool extraRecvOk = runtime.replaceFunction(0x00210580u, &tc2ExtraGunCall);
            const bool extraBookOk = runtime.replaceFunction(0x00256368u, &tc2ExtraBooking);
            std::cerr << "[tc2] gun: the extra games' pull and shot kept together@0x210580=" << extraRecvOk
                      << " @0x256368=" << extraBookOk << (shotPairingOn() ? "" : " (off: TC2_SHOT_PAIRING=0)") << std::endl;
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
