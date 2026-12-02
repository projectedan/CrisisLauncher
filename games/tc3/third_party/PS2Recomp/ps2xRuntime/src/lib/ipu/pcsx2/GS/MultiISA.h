// [tc3-recomp] Stand-in for PCSX2's GS/MultiISA.h: one build, no per-ISA copies. The IPU's per-ISA code goes
// into namespace isa_native, as PCSX2 does (keeps IPU.cpp's IPUWorker pointer apart from the worker function).
#pragma once

#define MULTI_ISA_COMPILE_ONCE 1
#define MULTI_ISA_DEF(...)     \
    namespace isa_native        \
    {                           \
        __VA_ARGS__             \
    }
#define MULTI_ISA_UNSHARED_START \
    namespace isa_native          \
    {
#define MULTI_ISA_UNSHARED_END }
#define MULTI_ISA_SELECT(fn) (isa_native::fn)
