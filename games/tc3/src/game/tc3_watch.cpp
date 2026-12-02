// Memory write watch (diagnostic, Windows only): finds which game code writes a range of guest RAM.
//
// TC3_WATCH="addr,size"            guest RAM range to watch (hex), e.g. "0x1910E80,0xB80"
// TC3_WATCH_ARM="addr=value"       optional: start watching once the guest word at addr equals value (hex)
// TC3_WATCH_ARM_AT=seconds         optional: start watching after this many seconds
// TC3_WATCH_JUMP=threshold         optional (hex): watch the first 32-bit word only and record writes that change it
//                                  by more than the threshold (lo/hi in the report = old/new value)
// TC3_WATCH_READS=1                optional: record reads as well as writes (the pages are made no-access instead of
//                                  read-only; every access to them faults, so the game runs slower while armed). Not
//                                  with TC3_WATCH_JUMP or TC3_WATCH_TRACE. [tc2] 2026-11-27, to find what reads a word.
//
// Once armed, the host pages holding the range are made read-only. A vectored exception handler records each write
// that lands in the range (guest pc and ra from the EE context, guest address, host instruction), lets it through by
// unprotecting the pages and single-stepping one host instruction, then protects them again. Writes to the same
// pages outside the range pass through unrecorded. Results go to logs\watch.txt once a second: one line per guest
// pc with its count and the lowest/highest guest address it wrote. Writes from other host threads while a page is
// briefly unprotected can slip through.

#include "ps2_runtime.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include <thread>

namespace
{
    struct Hit
    {
        uint64_t count = 0;
        uint32_t lo = 0xFFFFFFFFu;
        uint32_t hi = 0;
        uint32_t ra = 0;
        uintptr_t rip = 0;
        uint32_t firstOrder = 0;
        uint32_t pc = 0;
        DWORD tid = 0;
        bool read = false;        // TC3_WATCH_READS: this host instruction reads the range (else it writes)
        uintptr_t stack[14] = {}; // return addresses above the writing instruction, at its first hit: the recompiled
                                  // functions are host functions, so this is the guest call chain (tools/watch_names.py)
    };

    void captureStack(const CONTEXT &at, uintptr_t *out, int capacity)
    {
        CONTEXT c = at;
        for (int i = 0; i < capacity; ++i)
        {
            DWORD64 imageBase = 0;
            RUNTIME_FUNCTION *fn = RtlLookupFunctionEntry(c.Rip, &imageBase, nullptr);
            if (!fn)
            {
                if (c.Rsp == 0)
                    break;
                c.Rip = *reinterpret_cast<DWORD64 *>(c.Rsp); // a leaf: the return address is on top of the stack
                c.Rsp += 8;
            }
            else
            {
                void *handlerData = nullptr;
                DWORD64 frame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, c.Rip, fn, &c, &handlerData, &frame, nullptr);
            }
            if (c.Rip == 0)
                break;
            out[i] = static_cast<uintptr_t>(c.Rip);
        }
    }

    uint8_t *g_ram = nullptr;
    R5900Context *g_ctx = nullptr;
    uint32_t g_lo = 0, g_size = 0;
    uintptr_t g_pageLo = 0, g_pageHi = 0;
    std::mutex g_hitsMutex;
    std::map<uintptr_t, Hit> g_hits; // by host instruction (the EE pc is only meaningful on the EE thread)
    std::atomic<uint32_t> g_order{0};
    thread_local bool t_stepping = false;
    // Jump mode (TC3_WATCH_JUMP=threshold, hex): watch one 32-bit word and record only writes that change it by more
    // than the threshold; Hit.lo/hi then hold the old/new value of the first such write.
    uint32_t g_jump = 0;
    thread_local bool t_inRange = false;
    thread_local uint32_t t_old = 0;
    thread_local uintptr_t t_rip = 0;

    // Trace mode (TC3_WATCH_TRACE=1; Crisis Zone, 2026-11-21, for a 16-byte block that damages loaded model data):
    // every write in the range has the 16-byte blocks it touches compared before and after. Recorded: every change
    // to the block at TC3_WATCH_FOCUS (hex), and every write that turns a block into the fingerprint {0xFFC0, 0x100,
    // 0, 0}. At the first fingerprint write: the EE's 32 registers (low words), the guest call chain (return
    // addresses on the guest stack), the host stack, and the RAM to logs\ram_fpwrite.bin. All to logs\watch_trace.txt.
    struct TraceRecord
    {
        double t;
        uint32_t block, pc, ra;
        uintptr_t rip;
        uint8_t before[16], after[16];
        bool fingerprint;
    };
    bool g_trace = false;
    uint32_t g_focus = 0xFFFFFFFFu;
    PS2Runtime *g_runtime = nullptr;
    const auto g_traceStart = std::chrono::steady_clock::now();
    std::vector<TraceRecord> g_records;
    uint64_t g_traceWrites = 0, g_traceDropped = 0;
    std::atomic<bool> g_traceCaptured{false};
    std::string g_capture;
    thread_local uint32_t t_block = 0;
    thread_local uint8_t t_before[32];
    constexpr uint32_t kFingerprint[4] = {0xFFC0u, 0x100u, 0u, 0u};

    void traceCapture(const CONTEXT *host, uint32_t block, double t)
    {
        std::string s;
        char line[256];
        std::snprintf(line, sizeof(line), "FINGERPRINT WRITE at %.3f s to %08x: host exe+%llx, ee pc %08x ra %08x\nregisters:", t, block,
                      static_cast<unsigned long long>(host->Rip - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))), g_ctx->pc, getRegU32(g_ctx, 31));
        s += line;
        static const char *const kNames[32] = {"zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
                                               "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};
        for (int i = 0; i < 32; ++i)
        {
            std::snprintf(line, sizeof(line), "%s %s=%08x", i % 8 == 0 ? "\n " : "", kNames[i], getRegU32(g_ctx, i));
            s += line;
        }
        s += "\nguest call chain (words above sp that follow a jal/jalr):";
        const uint32_t sp = getRegU32(g_ctx, 29);
        try
        {
            PS2Memory &m = g_runtime->memory();
            int found = 0;
            for (uint32_t at = sp; at < sp + 0x1000u && found < 24; at += 4u)
            {
                const uint32_t v = m.read32(at);
                if (v < 0x100008u || v >= 0x28DC00u || (v & 3u))
                    continue;
                const uint32_t ins = m.read32(v - 8u);
                if ((ins >> 26) == 3u || ((ins >> 26) == 0u && (ins & 0x3Fu) == 9u))
                {
                    std::snprintf(line, sizeof(line), " %06x(@sp+%x)", v, at - sp);
                    s += line;
                    ++found;
                }
            }
        }
        catch (...)
        {
            s += " (stack not readable)";
        }
        uintptr_t stack[24] = {};
        captureStack(*host, stack, 24);
        s += "\nhost stack:";
        for (uintptr_t a : stack)
            if (a)
            {
                std::snprintf(line, sizeof(line), " exe+%llx", static_cast<unsigned long long>(a - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))));
                s += line;
            }
        s += "\n";
        if (FILE *f = std::fopen("..\\..\\logs\\ram_fpwrite.bin", "wb"))
        {
            std::fwrite(g_ram, 1, 0x2000000u, f);
            std::fclose(f);
            s += "RAM written to logs\\ram_fpwrite.bin (just after the write)\n";
        }
        std::lock_guard<std::mutex> lock(g_hitsMutex);
        g_capture = s;
    }

    void traceAfterWrite(const CONTEXT *host)
    {
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_traceStart).count();
        for (uint32_t k = 0; k < 2; ++k)
        {
            const uint32_t block = t_block + k * 16u;
            if (block < (g_lo & ~15u) || block >= g_lo + g_size)
                continue;
            const uint8_t *after = g_ram + block;
            const uint8_t *before = t_before + k * 16u;
            if (std::memcmp(before, after, 16) == 0)
                continue;
            const bool fp = std::memcmp(after, kFingerprint, 16) == 0 && std::memcmp(before, kFingerprint, 16) != 0;
            const bool focus = block == (g_focus & ~15u);
            if (!fp && !focus)
                continue;
            TraceRecord r{t, block, g_ctx->pc, getRegU32(g_ctx, 31), host->Rip, {}, {}, fp};
            std::memcpy(r.before, before, 16);
            std::memcpy(r.after, after, 16);
            {
                std::lock_guard<std::mutex> lock(g_hitsMutex);
                if (g_records.size() < 20000)
                    g_records.push_back(r);
                else
                    ++g_traceDropped;
            }
            if (fp && !g_traceCaptured.exchange(true))
                traceCapture(host, block, t);
        }
    }

    void writeTraceReport()
    {
        FILE *f = std::fopen("..\\..\\logs\\watch_trace.txt", "w");
        if (!f)
            return;
        const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        std::lock_guard<std::mutex> lock(g_hitsMutex);
        std::fprintf(f, "trace %08x+%x, focus %08x; %llu writes in the range, %zu recorded, %llu not kept\n", g_lo, g_size, g_focus,
                     static_cast<unsigned long long>(g_traceWrites), g_records.size(), static_cast<unsigned long long>(g_traceDropped));
        if (!g_capture.empty())
            std::fprintf(f, "%s", g_capture.c_str());
        for (const TraceRecord &r : g_records)
        {
            std::fprintf(f, "%9.3f %s %08x host exe+%llx ee pc %08x ra %08x  ", r.t, r.fingerprint ? "FP   " : "focus", r.block,
                         static_cast<unsigned long long>(r.rip - base), r.pc, r.ra);
            for (int i = 0; i < 16; ++i)
                std::fprintf(f, "%02x", r.before[i]);
            std::fprintf(f, " -> ");
            for (int i = 0; i < 16; ++i)
                std::fprintf(f, "%02x", r.after[i]);
            std::fprintf(f, "\n");
        }
        std::fclose(f);
    }

    uint32_t watchedWord()
    {
        uint32_t v;
        std::memcpy(&v, g_ram + g_lo, 4);
        return v;
    }

    bool g_reads = false;   // TC3_WATCH_READS=1

    void protect(bool readOnly)
    {
        DWORD old = 0;
        VirtualProtect(reinterpret_cast<void *>(g_pageLo), g_pageHi - g_pageLo,
                       readOnly ? (g_reads ? PAGE_NOACCESS : PAGE_READONLY) : PAGE_READWRITE, &old);
    }

    LONG CALLBACK handler(EXCEPTION_POINTERS *e)
    {
        const DWORD code = e->ExceptionRecord->ExceptionCode;
        if (code == EXCEPTION_ACCESS_VIOLATION && e->ExceptionRecord->NumberParameters >= 2 &&
            (e->ExceptionRecord->ExceptionInformation[0] == 1 || (g_reads && e->ExceptionRecord->ExceptionInformation[0] == 0)))
        {
            const uintptr_t addr = static_cast<uintptr_t>(e->ExceptionRecord->ExceptionInformation[1]);
            if (addr < g_pageLo || addr >= g_pageHi)
                return EXCEPTION_CONTINUE_SEARCH;
            const uint32_t guest = static_cast<uint32_t>(addr - reinterpret_cast<uintptr_t>(g_ram));
            t_inRange = false;
            if (g_jump != 0u && guest >= g_lo && guest < g_lo + 4u)
            {
                t_inRange = true;
                t_old = watchedWord();
                t_rip = static_cast<uintptr_t>(e->ContextRecord->Rip);
            }
            else if (g_jump == 0u && guest >= g_lo && guest < g_lo + g_size)
            {
                const uintptr_t rip = static_cast<uintptr_t>(e->ContextRecord->Rip);
                if (g_trace)
                {
                    t_inRange = true;
                    t_rip = rip;
                    t_block = guest & ~15u;
                    std::memcpy(t_before, g_ram + t_block, (t_block + 32u <= 0x2000000u) ? 32u : 16u);
                    ++g_traceWrites;
                }
                std::lock_guard<std::mutex> lock(g_hitsMutex);
                Hit &h = g_hits[rip];
                if (h.count == 0)
                {
                    h.firstOrder = g_order.fetch_add(1);
                    h.rip = rip;
                    h.pc = g_ctx ? g_ctx->pc : 0u;
                    h.tid = GetCurrentThreadId();
                    h.ra = g_ctx ? getRegU32(g_ctx, 31) : 0u;
                    h.read = e->ExceptionRecord->ExceptionInformation[0] == 0;
                    captureStack(*e->ContextRecord, h.stack, 14);
                }
                ++h.count;
                h.lo = std::min(h.lo, guest);
                h.hi = std::max(h.hi, guest);
            }
            protect(false);
            e->ContextRecord->EFlags |= 0x100; // trap after this one instruction
            t_stepping = true;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (code == EXCEPTION_SINGLE_STEP && t_stepping)
        {
            t_stepping = false;
            if (t_inRange && g_trace)
            {
                t_inRange = false;
                CONTEXT at = *e->ContextRecord;
                at.Rip = t_rip;   // the writing instruction, for the record and the host stack
                traceAfterWrite(&at);
            }
            else if (t_inRange)
            {
                t_inRange = false;
                const uint32_t now = watchedWord();
                const uint32_t delta = now > t_old ? now - t_old : t_old - now;
                if (delta > g_jump)
                {
                    std::lock_guard<std::mutex> lock(g_hitsMutex);
                    Hit &h = g_hits[t_rip];
                    if (h.count == 0)
                    {
                        h.firstOrder = g_order.fetch_add(1);
                        h.rip = t_rip;
                        h.pc = g_ctx ? g_ctx->pc : 0u;
                        h.tid = GetCurrentThreadId();
                        h.ra = g_ctx ? getRegU32(g_ctx, 31) : 0u;
                        h.lo = t_old;
                        h.hi = now;
                    }
                    ++h.count;
                }
            }
            protect(true);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }

    void writeReport()
    {
        FILE *f = std::fopen("..\\..\\logs\\watch.txt", "w");
        if (!f)
            return;
        const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        std::fprintf(f, "base %llx watch %08x+%x\n", static_cast<unsigned long long>(base), g_lo, g_size);
        std::lock_guard<std::mutex> lock(g_hitsMutex);
        std::multimap<uint32_t, Hit> byOrder;
        for (const auto &[rip, h] : g_hits)
            byOrder.emplace(h.firstOrder, h);
        for (const auto &[order, h] : byOrder)
            std::fprintf(f, "#%u tid %lu host exe+%llx %s count %llu guest %08x..%08x (ee pc %08x ra %08x)\n", order,
                         static_cast<unsigned long>(h.tid), static_cast<unsigned long long>(h.rip - base),
                         h.read ? "read" : "write", static_cast<unsigned long long>(h.count), h.lo, h.hi, h.pc, h.ra);
        for (const auto &[order, h] : byOrder)
        {
            std::fprintf(f, "stack #%u", order);
            for (uintptr_t address : h.stack)
                if (address)
                    std::fprintf(f, " exe+%llx", static_cast<unsigned long long>(address - base));
            std::fprintf(f, "\n");
        }
        std::fclose(f);
    }
}

// Called from applyTc3Overrides (tc3_overrides.cpp).
void tc3InstallWatch(PS2Runtime &runtime)
{
    const char *env = std::getenv("TC3_WATCH");
    if (!env || !*env)
        return;
    unsigned lo = 0, size = 0;
    // "addr:size" as well: tools\run_pcsx2_gs.ps1 splits its -Set list on commas
    if ((std::sscanf(env, "%x,%x", &lo, &size) != 2 && std::sscanf(env, "%x:%x", &lo, &size) != 2) || size == 0u)
    {
        std::cerr << "[tc3] watch: TC3_WATCH wants \"addr,size\" (hex)" << std::endl;
        return;
    }
    unsigned armAddr = 0, armValue = 0;
    bool hasArm = false;
    if (const char *jump = std::getenv("TC3_WATCH_JUMP"))
        g_jump = static_cast<uint32_t>(std::strtoul(jump, nullptr, 16));
    double armAt = 0.0;
    if (const char *at = std::getenv("TC3_WATCH_ARM_AT"))
        armAt = std::atof(at);
    if (const char *arm = std::getenv("TC3_WATCH_ARM"))
        hasArm = std::sscanf(arm, "%x=%x", &armAddr, &armValue) == 2;
    // TC3_WATCH_ARM_AFTER="addr=value" (Crisis Zone, 2026-11-21): TC3_WATCH_ARM is looked for only after this word has
    // held this value (e.g. the main menu's scene, then the loading scene).
    unsigned afterAddr = 0, afterValue = 0;
    bool hasAfter = false;
    if (const char *after = std::getenv("TC3_WATCH_ARM_AFTER"))
        hasAfter = std::sscanf(after, "%x=%x", &afterAddr, &afterValue) == 2;

    g_ram = runtime.memory().getRDRAM();
    g_ctx = &runtime.cpu();
    g_runtime = &runtime;
    if (const char *trace = std::getenv("TC3_WATCH_TRACE"))
        g_trace = trace[0] == '1' && g_jump == 0u;
    if (const char *reads = std::getenv("TC3_WATCH_READS"))
        g_reads = reads[0] == '1' && g_jump == 0u && !g_trace;
    if (const char *focus = std::getenv("TC3_WATCH_FOCUS"))
        g_focus = static_cast<uint32_t>(std::strtoul(focus, nullptr, 16)) & 0x01FFFFFFu;
    g_lo = lo & 0x01FFFFFFu;
    g_size = size;
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    const uintptr_t page = si.dwPageSize;
    g_pageLo = (reinterpret_cast<uintptr_t>(g_ram) + g_lo) & ~(page - 1);
    g_pageHi = (reinterpret_cast<uintptr_t>(g_ram) + g_lo + g_size + page - 1) & ~(page - 1);
    AddVectoredExceptionHandler(1, handler);

    std::thread([hasArm, armAddr, armValue, armAt, hasAfter, afterAddr, afterValue]() {
        if (armAt > 0.0)
            std::this_thread::sleep_for(std::chrono::duration<double>(armAt));
        while (hasAfter)
        {
            uint32_t v = 0;
            std::memcpy(&v, g_ram + (afterAddr & 0x01FFFFFFu), 4);
            if (v == afterValue)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (hasAfter)
            std::cerr << "[tc3] watch: " << std::hex << afterAddr << " held " << afterValue << std::dec << ", waiting for the arm condition" << std::endl;
        if (hasArm)
        {
            for (;;)
            {
                uint32_t v = 0;
                std::memcpy(&v, g_ram + (armAddr & 0x01FFFFFFu), 4);
                if (v == armValue)
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        protect(true);
        std::cerr << "[tc3] watch armed" << std::endl;
        for (;;)
        {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            writeReport();
            if (g_trace)
                writeTraceReport();
        }
    }).detach();
    std::cerr << "[tc3] watch installed: " << std::hex << g_lo << "+" << g_size << std::dec << std::endl;
}
