// [tc3-recomp] Compatibility header for PCSX2's IPU sources (IPU/*.cpp, copied unchanged from PCSX2).
// PCSX2's own Common.h pulls in its whole emulator; the IPU needs only the types, macros and the few emulator
// hooks below. The emulator hooks (DMA channel mirrors, CPU events, INTC) are implemented in ipu_bridge.cpp,
// which connects the IPU to PS2Recomp's memory and DMA. GPL-3.0+ like the files it serves.
#pragma once

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>

#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
#ifndef ARCH_X86
#define ARCH_X86 1
#endif
#ifndef _M_X86
#define _M_X86 1
#endif
#include <emmintrin.h>
#elif defined(_M_ARM64) || defined(__aarch64__)
#ifndef ARCH_ARM64
#define ARCH_ARM64 1
#endif
#endif

#include "GS/MultiISA.h"

// ---- Types (common/Pcsx2Types.h) ----
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s8 = std::int8_t;
using s16 = std::int16_t;
using s32 = std::int32_t;
using s64 = std::int64_t;
using uint = unsigned int;
using uptr = std::uintptr_t;
using sptr = std::intptr_t;

union u128
{
    struct
    {
        u64 lo;
        u64 hi;
    };
    u64 _u64[2];
    u32 _u32[4];
    u16 _u16[8];
    u8 _u8[16];
};
using mem128_t = u128;

// ---- Attributes (common/Pcsx2Defs.h) ----
#if defined(_MSC_VER)
#define __fi __forceinline
#define __ri __forceinline
#define __noinline __declspec(noinline)
#else
#define __fi __attribute__((always_inline)) inline
#define __ri __attribute__((always_inline)) inline
#define __noinline __attribute__((noinline))
#endif

#define pxAssert(cond) ((void)0)
#define pxAssume(cond) ((void)0)
#define pxAssertMsg(cond, msg) ((void)0)
// Used both with and without a trailing semicolon in the IPU sources.
#define jNO_DEFAULT \
    default:        \
        break;
#define IPU_LOG(...) ((void)0)
#define DMA_LOG(...) ((void)0)

static constexpr bool IsDebugBuild = false;

__fi static void CopyQWC(void *dest, const void *src)
{
    std::memcpy(dest, src, 16);
}

// ---- 128-bit helpers (common/SingleRegisterTypes.h), only what the IPU uses ----
#if defined(ARCH_X86)
using r128 = __m128i;
__fi static r128 r128_zero() { return _mm_setzero_si128(); }
__fi static r128 r128_load(const void *p) { return _mm_load_si128(static_cast<const __m128i *>(p)); }
__fi static void r128_store(void *p, r128 v) { _mm_store_si128(static_cast<__m128i *>(p), v); }
__fi static r128 r128_from_u32_dup(u32 v) { return _mm_set1_epi32(static_cast<int>(v)); }
#else
struct alignas(16) r128 { u32 v[4]; };
__fi static r128 r128_zero() { return r128{{0, 0, 0, 0}}; }
__fi static r128 r128_load(const void *p) { r128 r; std::memcpy(&r, p, 16); return r; }
__fi static void r128_store(void *p, r128 v) { std::memcpy(p, &v, 16); }
__fi static r128 r128_from_u32_dup(u32 v) { return r128{{v, v, v, v}}; }
#endif

// ---- Logging ----
struct Tc3IpuConsole
{
    void WriteLn() {}
    void WriteLn(const std::string &s) { std::fprintf(stderr, "[IPU] %s\n", s.c_str()); }
    void WriteLn(const char *fmt, ...)
    {
        std::va_list args;
        va_start(args, fmt);
        std::fprintf(stderr, "[IPU] ");
        std::vfprintf(stderr, fmt, args);
        std::fprintf(stderr, "\n");
        va_end(args);
    }
    void Warning(const char *fmt, ...)
    {
        std::va_list args;
        va_start(args, fmt);
        std::fprintf(stderr, "[IPU:warn] ");
        std::vfprintf(stderr, fmt, args);
        std::fprintf(stderr, "\n");
        va_end(args);
    }
    void Error(const char *fmt, ...)
    {
        std::va_list args;
        va_start(args, fmt);
        std::fprintf(stderr, "[IPU:error] ");
        std::vfprintf(stderr, fmt, args);
        std::fprintf(stderr, "\n");
        va_end(args);
    }
};
inline Tc3IpuConsole Console;
inline Tc3IpuConsole DevCon;

namespace StringUtil
{
    inline std::string StdStringFromFormat(const char *fmt, ...)
    {
        char buf[512];
        std::va_list args;
        va_start(args, fmt);
        std::vsnprintf(buf, sizeof(buf), fmt, args);
        va_end(args);
        return buf;
    }
}

// ---- Save states: not used by the port; the IPU's freeze function compiles against this. ----
class SaveStateBase
{
public:
    bool FreezeTag(const char *) { return true; }
    template <typename T>
    void Freeze(T &) {}
    bool IsOkay() const { return true; }
    bool ipuFreeze();
    bool ipuDmaFreeze();
};

// ---- EE hardware the IPU touches (implemented in ipu_bridge.cpp) ----
// eeHw: the EE hardware register page; the IPU's registers live at 0x2000 (0x10002000).
alignas(16) extern u8 eeHw[0x10000];
#define psHu32(mem) (*reinterpret_cast<u32 *>(&eeHw[(mem) & 0xffff]))
#define psHu64(mem) (*reinterpret_cast<u64 *>(&eeHw[(mem) & 0xffff]))

enum : u32
{
    IPU_CMD = 0x2000,
    IPU_CTRL = 0x2010,
    IPU_BP = 0x2020,
    IPU_TOP = 0x2030,
};

// CPU event slots the IPU schedules. In PCSX2 these are timed events; here any of them asks the bridge's pump to
// run the IPU / DMA again before it returns (the port runs the IPU synchronously).
enum : u32
{
    DMAC_FROM_IPU = 3,
    DMAC_TO_IPU = 4,
    IPU_PROCESS = 20,
};
// PCSX2's EE-cycles-per-bus-cycle multiplier for event delays; delays are ignored here.
static constexpr u32 BIAS = 2;

struct Tc3IpuCpuRegs
{
    u64 cycle = 0;
    u32 interrupt = 0;
    u32 eCycle[32] = {};
};
extern Tc3IpuCpuRegs cpuRegs;
void tc3IpuCpuInt(u32 n, u32 cycles);
#define CPU_INT(n, cycles) tc3IpuCpuInt((n), (cycles))
#define CPU_SET_DMASTALL(n, set) ((void)0)

enum : u32
{
    INTC_IPU = 8,
};
void hwIntcIrq(int n);

// Mirrors of DMA channels 3 (IPU_FROM, "ipu0ch") and 4 (IPU_TO, "ipu1ch"), refreshed by the bridge from the
// channel registers before the IPU runs. Only the fields the IPU reads.
struct Tc3IpuChcr
{
    u32 _u32 = 0;
    u32 STR = 0;
    u32 MOD = 0;
    u32 TIE = 0;
    u32 TTE = 0;
    u32 TAG = 0;
};
struct Tc3IpuDmaChannel
{
    Tc3IpuChcr chcr;
    u32 madr = 0;
    u32 qwc = 0;
    u32 tadr = 0;
};
extern Tc3IpuDmaChannel ipu0ch;
extern Tc3IpuDmaChannel ipu1ch;
