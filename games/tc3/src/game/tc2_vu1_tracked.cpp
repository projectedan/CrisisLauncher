// [tc2-recomp] The lean vertex code with its memory notes, which only the helper threads' units run (drawing on
// several threads, PS2Memory::tc2Vif1RunParallel). Generated locally beside tc3_vu1_compiled.cpp by
// tools\generate_vu1.py from the player's VU microprograms; never commit generated code. Without it the drawing
// stays on one thread.
// [cz-recomp] 2026-11-26: with PS2X_SPLIT_GAME it is in the game code DLL, which registers it when the executable
// starts it; whether it did is then the executable's own registry's answer (ps2_vu1_core.cpp).
#if defined(PS2X_SPLIT_GAME)
bool vu1HasTrackedPieces(); // ps2_vu1_core.cpp
bool vu1CompiledTracksMemory() { return vu1HasTrackedPieces(); }
#elif __has_include("../../generated/vu1/tc3_vu1_compiled_tracked.cpp")
#include "../../generated/vu1/tc3_vu1_compiled_tracked.cpp"
#else
bool vu1CompiledTracksMemory() { return false; }
#endif
