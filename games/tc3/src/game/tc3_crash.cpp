// Crash capture: when the process dies of an unhandled exception, keep what is needed to find out why.
//   logs\crash.txt        exception code, address, module and offset, thread, seconds since the start
//   logs\crash_ram.bin    the guest's 32 MB of RAM
//   logs\crash_chain0.bin the VIF1 chain the worker was running or had just run; crash_chain1.bin the one before
// (the renderer runs a frame or so behind the worker, so the data that upset it can be in either).
// stderr is flushed first: redirected to a file it is block-buffered, and a crash used to lose its last 30 s.
// Always on; it does nothing until the crash. tools: tools/vif1_chain_gif.py reads the chains.

#include "ps2_runtime.h"

#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>

// tc3_vif1_worker.cpp: the last two chains (0 = newest)
std::atomic<const uint8_t *> g_tc3CrashChainData[2];
std::atomic<size_t> g_tc3CrashChainSize[2];

namespace
{
    const uint8_t *g_ram = nullptr;
    const auto g_start = std::chrono::steady_clock::now();
    std::atomic<bool> g_done{false};

    void writeFile(const char *path, const void *data, size_t size)
    {
        if (!data || !size)
            return;
        if (std::FILE *f = std::fopen(path, "wb"))
        {
            std::fwrite(data, 1, size, f);
            std::fclose(f);
        }
    }

    LONG WINAPI onCrash(EXCEPTION_POINTERS *info)
    {
        if (g_done.exchange(true))
            return EXCEPTION_CONTINUE_SEARCH;
        std::fflush(nullptr);
        const void *address = info->ExceptionRecord->ExceptionAddress;
        char module[MAX_PATH] = "?";
        HMODULE handle = nullptr;
        uintptr_t offset = 0;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCSTR>(address), &handle) && handle)
        {
            GetModuleFileNameA(handle, module, MAX_PATH);
            offset = reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(handle);
        }
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
        if (std::FILE *f = std::fopen("..\\..\\logs\\crash.txt", "w"))
        {
            std::fprintf(f, "exception 0x%08lx at %p\nmodule %s offset 0x%llx\nthread %lu, %.1f s after the start\n",
                         info->ExceptionRecord->ExceptionCode, address, module, static_cast<unsigned long long>(offset),
                         GetCurrentThreadId(), seconds);
            for (DWORD i = 0; i < info->ExceptionRecord->NumberParameters && i < 4; ++i)
                std::fprintf(f, "parameter %lu: 0x%llx\n", i, static_cast<unsigned long long>(info->ExceptionRecord->ExceptionInformation[i]));
            std::fprintf(f, "chain0 %zu bytes, chain1 %zu bytes\n", g_tc3CrashChainSize[0].load(), g_tc3CrashChainSize[1].load());
            std::fclose(f);
        }
        std::fprintf(stderr, "[tc3:crash] exception 0x%08lx in %s + 0x%llx at %.1f s; see logs\\crash.txt\n",
                     info->ExceptionRecord->ExceptionCode, module, static_cast<unsigned long long>(offset), seconds);
        std::fflush(stderr);
        writeFile("..\\..\\logs\\crash_chain0.bin", g_tc3CrashChainData[0].load(), g_tc3CrashChainSize[0].load());
        writeFile("..\\..\\logs\\crash_chain1.bin", g_tc3CrashChainData[1].load(), g_tc3CrashChainSize[1].load());
        writeFile("..\\..\\logs\\crash_ram.bin", g_ram, 32u << 20);
        return EXCEPTION_CONTINUE_SEARCH;
    }
}

// Called at start and again now and then: a library loaded later may have put its own filter in.
void tc3InstallCrashCapture(PS2Runtime *runtime)
{
    if (runtime)
        g_ram = runtime->memory().getRDRAM();
    SetUnhandledExceptionFilter(onCrash);
    // Divide by zero and illegal instruction are never handled by anyone here, so take them at first chance too
    // (the crash this was written for was a divide by zero inside the renderer DLL).
    static const PVOID firstChance = AddVectoredExceptionHandler(0, [](EXCEPTION_POINTERS *info) -> LONG {
        const DWORD code = info->ExceptionRecord->ExceptionCode;
        if (code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_ILLEGAL_INSTRUCTION)
            onCrash(info);
        return EXCEPTION_CONTINUE_SEARCH;
    });
    (void)firstChance;
    // TC3_CRASH_TEST=<seconds>: divide by zero on a thread of its own after that long, to test the capture.
    static const bool testStarted = [] {
        const char *v = std::getenv("TC3_CRASH_TEST");
        if (!v)
            return false;
        const int after = std::atoi(v);
        std::thread([after] {
            std::this_thread::sleep_for(std::chrono::seconds(after < 0 ? -after : after));
            std::fprintf(stderr, "[tc3:crash] test: dividing by zero now\n");
            std::fflush(stderr);
            volatile int zero = 0;
            if (after < 0)
                *reinterpret_cast<volatile int *>(static_cast<uintptr_t>(zero)) = 1; // a negative time: write to address 0 instead
            volatile int result = 1 / zero;
            (void)result;
        }).detach();
        return true;
    }();
    (void)testStarted;
}
