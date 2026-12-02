// [cz-recomp] 2026-11-26: the game code DLL's checks, for the executable that loads it (ps2_game_code.cpp; the list
// of entry points is in ps2_game_code_abi.h): which executable it was built for and how it lays out the state both
// sides share.
#include "ps2_runtime.h"
#include "ps2_game_code_abi.h"

#ifndef PS2_GAME_CODE_HOST_STAMP
#error "PS2_GAME_CODE_HOST_STAMP: the executable's link time stamp (build_game_code.py reads it from the executable)"
#endif

extern "C" __declspec(dllexport) uint32_t ps2GameCodeBuiltFor()
{
    return static_cast<uint32_t>(PS2_GAME_CODE_HOST_STAMP);
}

extern "C" __declspec(dllexport) uint64_t ps2GameCodeLayout()
{
    return ps2GameCodeLayoutFingerprint();
}
