// [cz-recomp] 2026-11-26: the only C runtime pieces the game code DLL defines itself (PS2_GUEST_CODE). The DLL is
// linked with no C runtime library (lld-link /dll /noentry /nodefaultlib: the player's PC has no Visual Studio);
// besides the executable's own exports, the compiled game code asks for these names (2026-11-26, all 4,307 Crisis
// Zone EE files and the VU1 code: llvm-nm of the objects) and for a few C runtime functions it imports from Windows'
// own C runtime DLLs, as the executable does (guest/lib/*.def). Anything else would fail to link, which is the check
// that nothing else crept in.
#include <immintrin.h>

// The static initialisers (the VU1 code's registrars and the entry tables that pick a variant from the environment).
// As in the C runtime: the compiler lists them in .CRT$XCU, which the linker puts between .CRT$XCA and .CRT$XCZ
// (sections of one name are ordered by what follows the $). There is no DLL entry point, so the executable runs them
// through ps2GameCodeStart, once, right after loading the DLL (ps2_game_code.cpp). Function-local statics are built
// with /Zc:threadSafeInit- (no C runtime for the thread-safe kind): a plain guard flag, which only the VU1 code's
// diagnostics switches use (the same value whichever thread sets it first).
using Ps2GuestInit = void (*)();
#pragma section(".CRT$XCA", read)
#pragma section(".CRT$XCZ", read)
extern "C" __declspec(allocate(".CRT$XCA")) Ps2GuestInit ps2GuestInitFirst[] = {nullptr};
extern "C" __declspec(allocate(".CRT$XCZ")) Ps2GuestInit ps2GuestInitLast[] = {nullptr};

__declspec(noinline) static void ps2GuestRunInitialisers(Ps2GuestInit *first, Ps2GuestInit *last)
{
    for (Ps2GuestInit *at = first; at < last; ++at) // (the linker may pad between entries: nulls, skipped)
        if (*at)
            (*at)();
}

extern "C" __declspec(dllexport) void ps2GameCodeStart()
{
    static bool started = false;
    if (started)
        return;
    started = true;
    ps2GuestRunInitialisers(ps2GuestInitFirst + 1, ps2GuestInitLast);
}

extern "C"
{
    // MSVC ABI: every object that uses floating point refers to this (the CRT defines it).
    int _fltused = 0;

    // (sqrtf, _dsign and the rest of the maths the game code may call come from Windows' C runtime, as the
    // executable's do: guest/include/std/cmath, guest/lib/crt_math.def.)

    // Stack probe for frames over a page (13 game functions): touches each 4 KB page from the caller's stack pointer
    // down to RSP - RAX, so the guard page moves down in order. Preserves every register; the caller then subtracts
    // RAX from RSP itself (MSVC x64 convention). Same code as compiler-rt's ___chkstk_ms (x86_64/chkstk.S).
    __attribute__((naked)) void __chkstk()
    {
        __asm__ volatile(
            "pushq %rcx\n\t"
            "pushq %rax\n\t"
            "cmpq $0x1000, %rax\n\t"
            "leaq 24(%rsp), %rcx\n\t"
            "jb 1f\n"
            "2:\n\t"
            "subq $0x1000, %rcx\n\t"
            "testq %rcx, (%rcx)\n\t"
            "subq $0x1000, %rax\n\t"
            "cmpq $0x1000, %rax\n\t"
            "ja 2b\n"
            "1:\n\t"
            "subq %rax, %rcx\n\t"
            "testq %rcx, (%rcx)\n\t"
            "popq %rax\n\t"
            "popq %rcx\n\t"
            "retq");
    }
}
