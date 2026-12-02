#pragma once

// [cz-recomp] 2026-11-26: the game code DLL has no function-entry log (PS2_FUNCTION_LOG_TRACKER is a debugging build
// of the whole runtime); this stands in for ps2xRuntime/include/ps2_log.h, which needs the C++ library.
#define PS_LOG_ENTRY(name) ((void)0)
