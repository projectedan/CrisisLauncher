#ifndef PS2_HOST_API_H
#define PS2_HOST_API_H

// [cz-recomp] 2026-11-26: the runtime's functions that the recompiled game code calls. Built normally, the game code
// is linked into the runtime's executable and this is nothing. With PS2X_SPLIT_GAME the game code is a DLL, built on
// the player's PC from their disc without Visual Studio (ps2xRuntime/guest): the executable exports these and the DLL
// (PS2_GUEST_CODE) imports them.
// In the DLL they are plain declarations, not dllimport: its calls stay direct calls, which the import library's
// thunks (jmp through the import table) take to the executable. With dllimport, clang loads the import table's
// pointer into a saved register in a function that calls an import often (`mov rsi, [__imp_Store32]` ... `call rsi`),
// which changes the register allocation of 1,709 of the 3,777 EE functions compared (2026-11-26); without it, the
// DLL's game code is the executable's instruction for instruction (logs\split, compare_asm.py). Functions only:
// data cannot be reached through a thunk (and none is shared).
#if defined(PS2_GUEST_CODE)
#define PS2_HOST_API
#elif defined(PS2X_SPLIT_GAME) && defined(_WIN32)
#define PS2_HOST_API __declspec(dllexport)
#else
#define PS2_HOST_API
#endif

// [cz-recomp] 2026-11-26: the executable's variables the game code writes (the VU1 code's direct-program hooks,
// g_tc3Vu1Direct*; the VU0 programs' g_tc3Vu0*: set once, by their registrars). A thunk cannot carry data, so these
// stay dllimport in the DLL; only registration code touches them, never the per-frame code.
#if defined(PS2_GUEST_CODE)
#define PS2_HOST_DATA __declspec(dllimport)
#elif defined(PS2X_SPLIT_GAME) && defined(_WIN32)
#define PS2_HOST_DATA __declspec(dllexport)
#else
#define PS2_HOST_DATA
#endif

#endif // PS2_HOST_API_H
