// [cz-recomp] 2026-11-26: the game code DLL (PS2X_SPLIT_GAME). The recompiled game code is not part of this
// executable: it is built on the player's PC from their own disc into a DLL (ps2xRuntime/guest, the player-side build:
// clang and lld, no Visual Studio) and loaded here, on the first look into the function table (ps2_runtime.cpp,
// functionTable), so it does not matter which start-up code asks first. The DLL imports the functions this executable
// exports (ps2_host_api.h) and hands over its function table; its entry points are listed in ps2_game_code_abi.h.
//   PS2X_GAME_CODE=<path>   the DLL (default: game_code.dll beside this executable)
#ifdef PS2X_SPLIT_GAME
#include "ps2_runtime.h"
#include "ps2_game_code_abi.h"

// after the runtime's headers: windows.h's macros (EXCEPTION_BREAKPOINT) would rename PS2Exception's values
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

// Published once the table is loaded: the function table's hot path reads only this (ps2_runtime.cpp).
std::atomic<const PS2GameCodeTable *> g_ps2GameCodeLoaded{nullptr};

// (The game code's getenv and printing are the shared C runtime's own, imported by the DLL from the same Windows DLLs
// as this executable's: the same environment and the same log stream. ps2xRuntime/guest/include/std, guest/lib.)

namespace
{
    // The table as the DLL built it, before any override replaced an entry: ps2OriginalGameFunction.
    std::vector<PS2Runtime::RecompiledFunction> g_originalSlots;

    [[noreturn]] void gameCodeFailed(const std::wstring &message)
    {
        std::fwprintf(stderr, L"[game-code] %ls\n", message.c_str());
        std::fflush(stderr);
        MessageBoxW(nullptr, message.c_str(), L"Game code", MB_OK | MB_ICONERROR);
        std::exit(1);
    }

    std::wstring defaultGameCodePath()
    {
        wchar_t exe[MAX_PATH] = {};
        const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring path(exe, length);
        const size_t slash = path.find_last_of(L"\\/");
        return (slash == std::wstring::npos ? std::wstring() : path.substr(0, slash + 1)) + L"game_code.dll";
    }

    // This executable's link time stamp (its PE header), which the player-side build bakes into the DLL.
    uint32_t ownLinkStamp()
    {
        const auto *base = reinterpret_cast<const uint8_t *>(GetModuleHandleW(nullptr));
        const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
        const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
        return nt->FileHeader.TimeDateStamp;
    }

    template <typename Fn>
    Fn entry(HMODULE dll, const char *name, const std::wstring &path)
    {
        auto fn = reinterpret_cast<Fn>(GetProcAddress(dll, name));
        if (!fn)
            gameCodeFailed(path + L" is not this game's code DLL (no " + std::wstring(name, name + std::strlen(name)) +
                           L"). Build it again from your disc.");
        return fn;
    }

    PS2GameCodeTable loadGameCode()
    {
        std::wstring path = defaultGameCodePath();
        if (const wchar_t *v = _wgetenv(L"PS2X_GAME_CODE"); v && *v)
            path = v;
        HMODULE dll = LoadLibraryW(path.c_str());
        if (!dll)
            gameCodeFailed(L"The game code could not be loaded: " + path + L" (error " + std::to_wstring(GetLastError()) +
                           L"). It is built from your own disc when the game is installed.");
        const uint32_t builtFor = entry<uint32_t (*)()>(dll, "ps2GameCodeBuiltFor", path)();
        if (builtFor != ownLinkStamp())
            gameCodeFailed(path + L" was built for another version of this program. Build it again from your disc.");
        const uint64_t layout = entry<uint64_t (*)()>(dll, "ps2GameCodeLayout", path)();
        if (layout != ps2GameCodeLayoutFingerprint())
            gameCodeFailed(path + L" does not lay out the shared state as this program does (a fault in its build).");
        entry<void (*)()>(dll, "ps2GameCodeStart", path)();
        PS2GameCodeTable result{};
        entry<void (*)(PS2GameCodeTable *)>(dll, "ps2GameCodeInit", path)(&result);
        if (result.version != PS2_GAME_CODE_INTERFACE_VERSION || result.slots == nullptr || result.slotCount == 0u)
            gameCodeFailed(path + L" handed over no usable function table. Build it again from your disc.");
        g_originalSlots.assign(result.slots, result.slots + result.slotCount);
        std::fprintf(stderr, "[game-code] loaded %ls: %u table slots from 0x%x\n", path.c_str(), result.slotCount, result.base);
        std::fflush(stderr);
        return result;
    }
}

const PS2GameCodeTable &ps2GameCodeTable()
{
    static const PS2GameCodeTable table = loadGameCode();
    g_ps2GameCodeLoaded.store(&table, std::memory_order_release);
    return table;
}

PS2Runtime::RecompiledFunction ps2OriginalGameFunction(uint32_t address)
{
    const PS2GameCodeTable &table = ps2GameCodeTable();
    const uint32_t slot = (address - table.base) >> 2;
    if ((address & 3u) != 0u || address < table.base || address >= table.end || slot >= table.slotCount ||
        g_originalSlots[slot] == nullptr)
    {
        std::fprintf(stderr, "[game-code] no game function at 0x%x\n", address);
        std::fflush(stderr);
        std::abort();
    }
    return g_originalSlots[slot];
}
#endif
