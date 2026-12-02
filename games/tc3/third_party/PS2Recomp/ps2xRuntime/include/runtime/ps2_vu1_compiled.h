// [tc3-recomp] Faster VU1 from BigDaddyJRich/PS2Recomp hctp, 217b8d96f5a6 (GPL-3.0).
// Local adaptations documented in docs/PS2RECOMP_PATCHES.md; TC3_VU1_FAST=0 selects queued reference.
#ifndef PS2_VU1_COMPILED_H
#define PS2_VU1_COMPILED_H

// VU1 microprograms recompiled ahead of time into C++: a game's VU1 code, generated at build time (e.g.
// def-jam-vendetta-recomp's tools/vu1_recomp.py) and linked into the runner, which registers it with
// vu1RegisterCompiledPieces(). A piece is one block of VU code at a fixed VU address; VU1Interpreter runs it only while
// VU1 code memory holds exactly those bytes (checked whenever the code changes) and only in fast mode with no MAC /
// status flag reads in VU memory. The compiled code keeps the interpreter's fast-mode model exactly: the same stalls
// (the generator's per-pair stall reads / write marks are checked against the interpreter's own decode before a
// piece is used), the same Q / clip / store / XGKICK pipelines and the same cycle count; only the instruction work is
// specialised (registers, lanes, latencies and branch targets as constants, branches as jumps).
// TC3_VU1_VERIFY=1 compares every program with the original model; TC3_VU1_COMPILED=0 turns it off.

#include "runtime/ps2_vu1.h"
#include "ps2_host_api.h" // [cz-recomp] PS2_HOST_API: what the game code DLL calls in the executable (PS2X_SPLIT_GAME)

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#if defined(__AVX2__)
#include <immintrin.h>
#endif

enum class Vu1CompiledResult : uint8_t // (declared in ps2_vu1.h, with Vu1CompiledFn)
{
    Continue,     // left the compiled code at m_state.pc (not compiled here, or out of budget); the loop goes on there
    ProgramEnded, // ran the E-bit delay slot: the program is over
};

// What the generator assumed about one pair (from its own decode); the piece is used only if every pair matches the
// interpreter's decode of the same words.
struct Vu1PairShape
{
    uint8_t stallVf[4][2]; // VF reads that can stall: (register, lanes)
    uint8_t stallVfCount;
    uint16_t stallVi;      // VI registers 1-15 read
    uint8_t stallAcc;      // ACC lanes read
    uint8_t lowerPipeline; // VU1Interpreter's Pipeline value of the lower instruction
    uint8_t flags;         // kShape* below
    uint8_t markLowerVf[2];
    uint8_t markLowerVfLatency;
    uint8_t markUpperVf[2];
    uint8_t markUpperVfLatency;
    uint16_t markVi;
    uint8_t markViLatency;
    uint8_t markAcc;
    uint8_t lowerViWriteReg;
    uint8_t upperVfShadowReg;
    uint8_t suppressedLowerVf;
};
constexpr uint8_t kShapeWaitQ = 0x01u, kShapeWaitP = 0x02u, kShapeIBit = 0x04u, kShapeEBit = 0x08u,
                  kShapeDBit = 0x10u, kShapeTBit = 0x20u, kShapeReserved = 0x40u, kShapeDelaysBranchRead = 0x80u;

struct Vu1CompiledPiece
{
    uint32_t vuAddress;         // byte address in VU1 code memory
    uint32_t pairCount;         // 64-bit instruction pairs
    const uint32_t *code;       // the pairs as they sit in VU memory (lower word, upper word)
    const Vu1CompiledFn *fns;   // per pair: the function to enter there (nullptr = not compiled, the interpreter runs it)
    const Vu1PairShape *shapes; // per pair
    const char *name;
    // [tc2-recomp] the piece tests the MAC flags, and its code computes exactly the flags those tests see
    // (vu1_recomp.py flag_plan): it may run compiled although the program in memory reads flags
    bool keepsFlags = false;
};

// Called by the generated code's static initialiser.
PS2_HOST_API void vu1RegisterCompiledPieces(const Vu1CompiledPiece *pieces, size_t count);
// [tc2-recomp] the lean variant with its memory notes (tc3_vu1_compiled_tracked.cpp): used only by units that
// asked for it (VU1Interpreter::tc2UseTrackedCode, the helper threads of PS2Memory::tc2Vif1RunParallel)
PS2_HOST_API void vu1RegisterCompiledPiecesTracked(const Vu1CompiledPiece *pieces, size_t count);

// The VU float rules of the fast path, shared by the interpreter (execUpperFast) and the compiled code. Forced
// inline: the generated functions are huge and the compiler's own inlining gave up on them (a call per operand).
#if defined(_MSC_VER)
#define VU1_FORCEINLINE __forceinline
#else
#define VU1_FORCEINLINE inline __attribute__((always_inline))
#endif
namespace vu1fast
{
    // = VU1Interpreter::normalizeOperand: denormals -> signed zero, Inf / NaN -> signed max
    VU1_FORCEINLINE float operand(float value)
    {
        uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        const uint32_t exponent = bits & 0x7F800000u;
        if (exponent == 0u)
            bits &= 0x80000000u;
        else if (exponent == 0x7F800000u)
            bits = (bits & 0x80000000u) | 0x7F7FFFFFu;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    // A sum / difference / product of two VU floats: clamping the float result gives the same value as the
    // interpreter's exact (long double) check — the result is zero / denormal / overflowing exactly when the exact
    // one is, with the same sign (round toward zero).
    VU1_FORCEINLINE float plainResult(float value)
    {
        return operand(value);
    }

    // acc ± a·b: the float result can differ from the exact one near zero, so decide as
    // normalizeFmacExactResult does, on the exact value (long double = double here).
    VU1_FORCEINLINE float exactResult(float value, double exact)
    {
        uint32_t bits;
        const double magnitude = exact < 0.0 ? -exact : exact;
        uint64_t exactBits;
        std::memcpy(&exactBits, &exact, sizeof(exactBits));
        const uint32_t sign = (exactBits >> 63u) != 0u ? 0x80000000u : 0u; // = std::signbit, without a library call
        if (magnitude == 0.0 || magnitude < static_cast<double>(std::numeric_limits<float>::min()))
            bits = sign;
        else if (magnitude > static_cast<double>(std::numeric_limits<float>::max()))
            bits = sign | 0x7F7FFFFFu;
        else
            return value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    // = VU1Interpreter::normalizeResult without the flags
    VU1_FORCEINLINE float result(float value)
    {
        uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        const uint32_t exponent = (bits >> 23) & 0xFFu;
        if ((bits & 0x7FFFFFFFu) != 0u && exponent == 0u)
            bits &= 0x80000000u;
        else if (exponent == 0xFFu)
            bits = (bits & 0x80000000u) | 0x7F7FFFFFu;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    VU1_FORCEINLINE float fromBits(uint32_t bits)
    {
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    VU1_FORCEINLINE int32_t floatToInt(float value, float scale)
    {
        const double scaled = static_cast<double>(value) * static_cast<double>(scale);
        if (scaled >= static_cast<double>(std::numeric_limits<int32_t>::max()))
            return std::numeric_limits<int32_t>::max();
        if (scaled <= static_cast<double>(std::numeric_limits<int32_t>::min()))
            return std::numeric_limits<int32_t>::min();
        return static_cast<int32_t>(scaled);
    }

    // A register's four ready cycles (a row of VU1Interpreter::m_vfReady, or m_accReady): which of the Lanes (bit c =
    // component c, x = bit 0) are not ready at cycle, and the write marks. With AVX2 a row is one 256-bit load /
    // compare / store; a partly marked row is blended and stored whole, so the next whole-row load is forwarded from a
    // single store (a load spanning several narrower stores stalls).
    template <unsigned Lanes>
    VU1_FORCEINLINE unsigned lanesAfter(const uint64_t *ready, uint64_t cycle)
    {
#if defined(__AVX2__)
        const __m256i late = _mm256_cmpgt_epi64(_mm256_loadu_si256(reinterpret_cast<const __m256i *>(ready)),
                                                _mm256_set1_epi64x(static_cast<int64_t>(cycle)));
        return static_cast<unsigned>(_mm256_movemask_pd(_mm256_castsi256_pd(late))) & Lanes;
#else
        unsigned late = 0u;
        for (unsigned component = 0; component < 4u; ++component)
        {
            if ((Lanes & (1u << component)) != 0u && ready[component] > cycle)
                late |= 1u << component;
        }
        return late;
#endif
    }

    template <unsigned Lanes>
    VU1_FORCEINLINE void markReady(uint64_t *ready, uint64_t value)
    {
#if defined(__AVX2__)
        const __m256i marked = _mm256_set1_epi64x(static_cast<int64_t>(value));
        if constexpr (Lanes == 0xFu)
            _mm256_storeu_si256(reinterpret_cast<__m256i *>(ready), marked);
        else
        {
            constexpr int dwords = ((Lanes & 1u) ? 0x03 : 0) | ((Lanes & 2u) ? 0x0C : 0) |
                                   ((Lanes & 4u) ? 0x30 : 0) | ((Lanes & 8u) ? 0xC0 : 0);
            const __m256i old = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(ready));
            _mm256_storeu_si256(reinterpret_cast<__m256i *>(ready), _mm256_blend_epi32(old, marked, dwords));
        }
#else
        for (unsigned component = 0; component < 4u; ++component)
        {
            if ((Lanes & (1u << component)) != 0u)
                ready[component] = value;
        }
#endif
    }

    // CLIP's flags (x+ x- y+ y- z+ z-) for vs against |vt.w|, exactly as VU1Interpreter::execUpper computes them
    VU1_FORCEINLINE uint32_t clipFlags(const float *vs, const float *vt)
    {
        uint32_t wBits = 0u;
        std::memcpy(&wBits, &vt[3], sizeof(wBits));
        const int32_t limit = (wBits & 0x7F800000u) != 0u ? static_cast<int32_t>(wBits & 0x7FFFFFFFu) : 0x007FFFFF;
        const auto exceeds = [limit](float value, uint32_t signMask)
        {
            uint32_t bits = 0u;
            std::memcpy(&bits, &value, sizeof(bits));
            bits ^= signMask;
            int32_t ordered = 0;
            std::memcpy(&ordered, &bits, sizeof(ordered));
            return ordered > limit;
        };
        uint32_t flags = 0u;
        if (exceeds(vs[0], 0x00000000u))
            flags |= 0x01u;
        if (exceeds(vs[0], 0x80000000u))
            flags |= 0x02u;
        if (exceeds(vs[1], 0x00000000u))
            flags |= 0x04u;
        if (exceeds(vs[1], 0x80000000u))
            flags |= 0x08u;
        if (exceeds(vs[2], 0x00000000u))
            flags |= 0x10u;
        if (exceeds(vs[2], 0x80000000u))
            flags |= 0x20u;
        return flags;
    }
}

// The same rules on all four lanes of a register at once (SSE / AVX2): per lane exactly the operations of the
// vu1fast helpers above, in the same order. Results are stored as whole registers (store<Dest> blends the lanes that
// aren't written), so a later whole-register load is forwarded from one store. Dest / Lanes: bit c = component c
// (x = bit 0). Without AVX2, V is four floats and each helper runs the vu1fast helper per lane.
namespace vu1v
{
#if defined(__AVX2__)
    using V = __m128;
    using VI = __m128i;

    VU1_FORCEINLINE V load(const float *p) { return _mm_loadu_ps(p); }
    VU1_FORCEINLINE V loadBytes(const uint8_t *p) { return _mm_loadu_ps(reinterpret_cast<const float *>(p)); }
    VU1_FORCEINLINE V splat(float value) { return _mm_set1_ps(value); }
    VU1_FORCEINLINE V add(V a, V b) { return _mm_add_ps(a, b); }
    VU1_FORCEINLINE V sub(V a, V b) { return _mm_sub_ps(a, b); }
    VU1_FORCEINLINE V mul(V a, V b) { return _mm_mul_ps(a, b); }
    // (a > b) ? a : b and (a < b) ? a : b per lane — MAXPS / MINPS return the second operand when equal (no NaN
    // reaches them: operands are clamped)
    VU1_FORCEINLINE V max(V a, V b) { return _mm_max_ps(a, b); }
    VU1_FORCEINLINE V min(V a, V b) { return _mm_min_ps(a, b); }

    // = vu1fast::operand per lane: denormals -> signed zero, Inf / NaN -> signed max
    VU1_FORCEINLINE V operand(V value)
    {
        const __m128i bits = _mm_castps_si128(value);
        const __m128i exponentMask = _mm_set1_epi32(0x7F800000);
        const __m128i exponent = _mm_and_si128(bits, exponentMask);
        const __m128i sign = _mm_and_si128(bits, _mm_set1_epi32(static_cast<int>(0x80000000u)));
        __m128i out = _mm_blendv_epi8(bits, sign, _mm_cmpeq_epi32(exponent, _mm_setzero_si128()));
        out = _mm_blendv_epi8(out, _mm_or_si128(sign, _mm_set1_epi32(0x7F7FFFFF)), _mm_cmpeq_epi32(exponent, exponentMask));
        return _mm_castsi128_ps(out);
    }

    VU1_FORCEINLINE V abs(V value) { return _mm_andnot_ps(_mm_set1_ps(-0.0f), value); }

    // acc ± a·b = vu1fast::exactResult(c ± a * b, (double)c ± (double)a * (double)b) per written lane: the float
    // result unless the exact one is zero / below the smallest normal / above the largest float, which take the
    // scalar rule (rare)
    // First a test in float lanes: a result in [2^-100, 2^126] with |fl(a * b)| <= 2^20 |result| has its exact value
    // within ~7% of it (the float result is off by at most 2^-24 of |c ± fl(a·b)| plus 2^-24 of |a·b|), so the exact
    // value is in [FLT_MIN, FLT_MAX] and not zero — the double test below would keep the float result too. Only the
    // other lanes need the double test (a standalone check against the double-only version: 12 billion lane results
    // from random and edge-case operands — near zero, the bottom and the top of the range, zero operands — 0 differences).
    template <unsigned Dest, bool Subtract>
    VU1_FORCEINLINE V fused(V c, V a, V b)
    {
        const V floatProduct = _mm_mul_ps(a, b);
        const V value = Subtract ? _mm_sub_ps(c, floatProduct) : _mm_add_ps(c, floatProduct);
        {
            const V sign = _mm_set1_ps(-0.0f);
            const V magnitude = _mm_andnot_ps(sign, value);
            const V inRange = _mm_and_ps(_mm_and_ps(_mm_cmp_ps(magnitude, _mm_set1_ps(0x1p-100f), _CMP_GE_OQ),
                                                    _mm_cmp_ps(magnitude, _mm_set1_ps(0x1p126f), _CMP_LE_OQ)),
                                         _mm_cmp_ps(_mm_andnot_ps(sign, floatProduct),
                                                    _mm_mul_ps(magnitude, _mm_set1_ps(0x1p20f)), _CMP_LE_OQ));
            // a zero operand (common: matrix entries, w = 0): the product is an exact signed zero, so the exact sum is
            // c (clean: normal or zero) or a signed zero by the same IEEE rules as the float sum — the float result too
            const V zeroOperand = _mm_or_ps(_mm_cmp_ps(a, _mm_setzero_ps(), _CMP_EQ_OQ), _mm_cmp_ps(b, _mm_setzero_ps(), _CMP_EQ_OQ));
            if ((~static_cast<unsigned>(_mm_movemask_ps(_mm_or_ps(inRange, zeroOperand))) & Dest) == 0u)
                return value;
        }
        const __m256d product = _mm256_mul_pd(_mm256_cvtps_pd(a), _mm256_cvtps_pd(b));
        const __m256d exact = Subtract ? _mm256_sub_pd(_mm256_cvtps_pd(c), product)
                                       : _mm256_add_pd(_mm256_cvtps_pd(c), product);
        const __m256d magnitude = _mm256_andnot_pd(_mm256_set1_pd(-0.0), exact);
        const __m256d special = _mm256_or_pd(
            _mm256_cmp_pd(magnitude, _mm256_set1_pd(static_cast<double>(std::numeric_limits<float>::min())), _CMP_LT_OQ),
            _mm256_cmp_pd(magnitude, _mm256_set1_pd(static_cast<double>(std::numeric_limits<float>::max())), _CMP_GT_OQ));
        const unsigned lanes = static_cast<unsigned>(_mm256_movemask_pd(special)) & Dest;
        if (lanes == 0u)
            return value;
        alignas(16) float values[4];
        alignas(32) double exacts[4];
        _mm_store_ps(values, value);
        _mm256_store_pd(exacts, exact);
        for (unsigned component = 0; component < 4u; ++component)
        {
            if ((lanes & (1u << component)) != 0u)
                values[component] = vu1fast::exactResult(values[component], exacts[component]);
        }
        return _mm_load_ps(values);
    }

    // = vu1fast::floatToInt(value, scale) per lane: (double)value * scale, clamped to int32, truncated
    VU1_FORCEINLINE V floatToInt(V value, float scale)
    {
        __m256d scaled = _mm256_mul_pd(_mm256_cvtps_pd(value), _mm256_set1_pd(static_cast<double>(scale)));
        scaled = _mm256_min_pd(_mm256_max_pd(scaled, _mm256_set1_pd(static_cast<double>(std::numeric_limits<int32_t>::min()))),
                               _mm256_set1_pd(static_cast<double>(std::numeric_limits<int32_t>::max())));
        return _mm_castsi128_ps(_mm256_cvttpd_epi32(scaled));
    }

    // static_cast<float>(int32 lane bits) / divisor (ITOF4 / 12 / 15; ITOF0 = intToFloat(v))
    VU1_FORCEINLINE V intToFloat(V bits) { return _mm_cvtepi32_ps(_mm_castps_si128(bits)); }
    VU1_FORCEINLINE V intToFloat(V bits, float divisor) { return _mm_div_ps(_mm_cvtepi32_ps(_mm_castps_si128(bits)), _mm_set1_ps(divisor)); }

    // MR32: (y, z, w, x)
    VU1_FORCEINLINE V rotate(V value) { return _mm_shuffle_ps(value, value, _MM_SHUFFLE(0, 3, 2, 1)); }
    // [tc2-recomp] OPMULA / OPMSUB's operands: (y, z, x, w) and (z, x, y, w)
    VU1_FORCEINLINE V yzx(V value) { return _mm_shuffle_ps(value, value, _MM_SHUFFLE(3, 0, 2, 1)); }
    VU1_FORCEINLINE V zxy(V value) { return _mm_shuffle_ps(value, value, _MM_SHUFFLE(3, 1, 0, 2)); }
    // an integer's bits in every lane (MFIR)
    VU1_FORCEINLINE V splatBits(int32_t bits) { return _mm_castsi128_ps(_mm_set1_epi32(bits)); }

    template <unsigned Dest>
    VU1_FORCEINLINE void store(float *p, V value)
    {
        if constexpr (Dest == 0xFu)
            _mm_storeu_ps(p, value);
        else
            _mm_storeu_ps(p, _mm_blend_ps(_mm_loadu_ps(p), value, static_cast<int>(Dest)));
    }
#else
    struct V
    {
        float f[4];
    };

    VU1_FORCEINLINE V load(const float *p) { V out; std::memcpy(out.f, p, 16); return out; }
    VU1_FORCEINLINE V loadBytes(const uint8_t *p) { V out; std::memcpy(out.f, p, 16); return out; }
    VU1_FORCEINLINE V splat(float value) { return V{{value, value, value, value}}; }
    template <typename F>
    VU1_FORCEINLINE V each(V a, V b, F f) { return V{{f(a.f[0], b.f[0]), f(a.f[1], b.f[1]), f(a.f[2], b.f[2]), f(a.f[3], b.f[3])}}; }
    VU1_FORCEINLINE V add(V a, V b) { return each(a, b, [](float x, float y) { return x + y; }); }
    VU1_FORCEINLINE V sub(V a, V b) { return each(a, b, [](float x, float y) { return x - y; }); }
    VU1_FORCEINLINE V mul(V a, V b) { return each(a, b, [](float x, float y) { return x * y; }); }
    VU1_FORCEINLINE V max(V a, V b) { return each(a, b, [](float x, float y) { return x > y ? x : y; }); }
    VU1_FORCEINLINE V min(V a, V b) { return each(a, b, [](float x, float y) { return x < y ? x : y; }); }
    VU1_FORCEINLINE V operand(V v) { return V{{vu1fast::operand(v.f[0]), vu1fast::operand(v.f[1]), vu1fast::operand(v.f[2]), vu1fast::operand(v.f[3])}}; }
    VU1_FORCEINLINE V abs(V v) { return V{{std::fabs(v.f[0]), std::fabs(v.f[1]), std::fabs(v.f[2]), std::fabs(v.f[3])}}; }

    template <unsigned Dest, bool Subtract>
    VU1_FORCEINLINE V fused(V c, V a, V b)
    {
        V out;
        for (unsigned k = 0; k < 4u; ++k)
        {
            const double exact = Subtract ? static_cast<double>(c.f[k]) - static_cast<double>(a.f[k]) * static_cast<double>(b.f[k])
                                          : static_cast<double>(c.f[k]) + static_cast<double>(a.f[k]) * static_cast<double>(b.f[k]);
            out.f[k] = vu1fast::exactResult(Subtract ? c.f[k] - a.f[k] * b.f[k] : c.f[k] + a.f[k] * b.f[k], exact);
        }
        return out;
    }

    VU1_FORCEINLINE V floatToInt(V v, float scale)
    {
        V out;
        for (unsigned k = 0; k < 4u; ++k)
        {
            const int32_t i = vu1fast::floatToInt(v.f[k], scale);
            std::memcpy(&out.f[k], &i, 4);
        }
        return out;
    }

    VU1_FORCEINLINE V intToFloat(V bits)
    {
        V out;
        for (unsigned k = 0; k < 4u; ++k)
        {
            int32_t i;
            std::memcpy(&i, &bits.f[k], 4);
            out.f[k] = static_cast<float>(i);
        }
        return out;
    }

    VU1_FORCEINLINE V intToFloat(V bits, float divisor)
    {
        V out = intToFloat(bits);
        for (unsigned k = 0; k < 4u; ++k)
            out.f[k] = out.f[k] / divisor;
        return out;
    }

    VU1_FORCEINLINE V rotate(V v) { return V{{v.f[1], v.f[2], v.f[3], v.f[0]}}; }
    VU1_FORCEINLINE V yzx(V v) { return V{{v.f[1], v.f[2], v.f[0], v.f[3]}}; }
    VU1_FORCEINLINE V zxy(V v) { return V{{v.f[2], v.f[0], v.f[1], v.f[3]}}; }
    VU1_FORCEINLINE V splatBits(int32_t bits) { float f; std::memcpy(&f, &bits, 4); return splat(f); }

    template <unsigned Dest>
    VU1_FORCEINLINE void store(float *p, V value)
    {
        for (unsigned k = 0; k < 4u; ++k)
        {
            if ((Dest & (1u << k)) != 0u)
                p[k] = value.f[k];
        }
    }
#endif

    // [tc2-recomp] A register and its clamped copy (VU1Interpreter::m_clamped) written together: `storeClean` for a
    // value that is already clamped (an arithmetic result), `storeRaw` for one that may not be (loaded, copied).
    template <unsigned Dest>
    VU1_FORCEINLINE void storeClean(float *p, float *copy, V value)
    {
        store<Dest>(p, value);
        store<Dest>(copy, value);
    }
    template <unsigned Dest>
    VU1_FORCEINLINE void storeRaw(float *p, float *copy, V value)
    {
        store<Dest>(p, value);
        store<Dest>(copy, operand(value));
    }
}

// The compiled code's access to the interpreter (a friend of VU1Interpreter). The generated functions take
// references to these once and then use them as plain variables.
struct Vu1Compiled
{
#ifdef PS2_GUEST_CODE
    // [cz-recomp] 2026-11-26: the game code DLL (PS2_GUEST_CODE) has no C++ library for the two diagnostics below
    // (copies of the unit, vectors): it calls the executable's (PS2_HOST_API, exported with PS2X_SPLIT_GAME).
    PS2_HOST_API static bool testSchedulingSpecialisation(VU1Interpreter& live,Vu1CompiledFn baseline,Vu1CompiledFn candidate);
    PS2_HOST_API static bool sameAsBaseline(VU1Interpreter& live,uint64_t budgetEnd,Vu1CompiledFn baseline,Vu1CompiledFn candidate);
#else
    // Diagnostic only: compare compiled controls without submitting any packets or mutating the live VU.
    PS2_HOST_API static bool testSchedulingSpecialisation(VU1Interpreter& live,Vu1CompiledFn baseline,Vu1CompiledFn candidate) {
        uint32_t rng=0x13b958a7;auto random=[&] {rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;};
        const uint32_t edge[]={0u,0x80000000u,1u,0x80000001u,0x007fffffu,0x00800000u,0x7f7fffffu,0xff7fffffu,0x7f800000u,0xff800000u,0x7fc00001u,0x3f800000u};
        const uint32_t budgets[]={1,2,3,7,31,128,512,4096};
        for(uint32_t trial=0;trial<256;++trial) {
            auto a=std::make_unique<VU1Interpreter>(live);auto b=std::make_unique<VU1Interpreter>(live);
            std::vector<uint8_t> da(live.m_activeVuData,live.m_activeVuData+live.m_activeVuDataSize);
            for(uint32_t reg=1;reg<32;++reg) for(uint32_t lane=0;lane<4;++lane) {
                uint32_t bits=(trial&1)?edge[random()%std::size(edge)]:random();std::memcpy(&a->m_state.vf[reg][lane],&bits,4);
            }
            for(float& lane:a->m_state.acc) {uint32_t bits=edge[random()%std::size(edge)];std::memcpy(&lane,&bits,4);}
            // Sparse data perturbation exercises loaded operands; packet output stays private and bounded.
            if(trial&2) for(size_t at=0;at+4<=da.size();at+=64) {uint32_t bits=edge[random()%std::size(edge)];std::memcpy(da.data()+at,&bits,4);}
            // Unknown ready times at entry are part of the contract; perturb all lanes.
            for(auto& row:a->m_vfReady)for(auto& value:row)value=a->m_cycle+random()%40;
            for(auto& value:a->m_viReady)value=a->m_cycle+random()%40;
            for(auto& value:a->m_accReady)value=a->m_cycle+random()%40;
            b->m_vfReady=a->m_vfReady;b->m_viReady=a->m_viReady;b->m_accReady=a->m_accReady;
            a->m_clampDirty=~0ull;b->m_clampDirty=~0ull;b->m_state=a->m_state;auto db=da;std::vector<std::vector<uint8_t>> ka,kb;
            a->m_activeVuData=da.data();b->m_activeVuData=db.data();a->m_kickCapture=&ka;b->m_kickCapture=&kb;
            uint64_t pa=0,pb=0;const uint64_t end=live.m_cycle+budgets[trial%std::size(budgets)];
            const auto ra=baseline(*a,end,pa),rb=candidate(*b,end,pb);
            if(ra!=rb||pa!=pb||a->m_cycle!=b->m_cycle||std::memcmp(&a->m_state,&b->m_state,sizeof(VU1State))||da!=db||ka!=kb||
               a->m_vfReady!=b->m_vfReady||a->m_viReady!=b->m_viReady||a->m_accReady!=b->m_accReady||a->m_nextCommitCycle!=b->m_nextCommitCycle) {
                std::fprintf(stderr,"[tc3:vu1-ready-test] pc=%x trial=%u budget=%u DIFFERED\n",live.m_state.pc,trial,budgets[trial%std::size(budgets)]);return false;
            }
        }
        std::fprintf(stderr,"[tc3:vu1-ready-test] pc=%x 256 perturbed state/data +budget cases matched\n",live.m_state.pc);return true;
    }

    // [tc2-recomp] Diagnostic only (TC3_VU1_P30_VERIFY=1): run `baseline` and `candidate` on two copies of the live
    // unit and its data, with the same budget, packets captured; true when results, pairs, cycles, the whole register
    // state, VU memory, packets and the pipeline timing all match. The live unit is not touched.
    PS2_HOST_API static bool sameAsBaseline(VU1Interpreter& live,uint64_t budgetEnd,Vu1CompiledFn baseline,Vu1CompiledFn candidate) {
        auto a=std::make_unique<VU1Interpreter>(live);auto b=std::make_unique<VU1Interpreter>(live);
        std::vector<uint8_t> da(live.m_activeVuData,live.m_activeVuData+live.m_activeVuDataSize),db=da;
        std::vector<std::vector<uint8_t>> ka,kb;
        a->m_activeVuData=da.data();b->m_activeVuData=db.data();a->m_kickCapture=&ka;b->m_kickCapture=&kb;
        uint64_t pa=0,pb=0;
        const auto ra=baseline(*a,budgetEnd,pa),rb=candidate(*b,budgetEnd,pb);
        const bool same=ra==rb&&pa==pb&&a->m_cycle==b->m_cycle&&std::memcmp(&a->m_state,&b->m_state,sizeof(VU1State))==0&&da==db&&ka==kb&&
            a->m_nextCommitCycle==b->m_nextCommitCycle&&a->m_workingClip==b->m_workingClip&&a->m_xgkick.active==b->m_xgkick.active;
        static unsigned shown=0;
        if(!same&&shown<8) {
            ++shown;
            std::fprintf(stderr,"[tc2:p30-verify] pc=%x top=%x DIFFERS: result %d/%d pairs %llu/%llu cycle %llu/%llu data %d packets %zu/%zu same=%d\n",
                live.m_state.pc,live.m_state.top,int(ra),int(rb),(unsigned long long)pa,(unsigned long long)pb,(unsigned long long)a->m_cycle,
                (unsigned long long)b->m_cycle,int(da==db),ka.size(),kb.size(),int(ka==kb));
            const VU1State& x=a->m_state;const VU1State& y=b->m_state;
            for(int r=0;r<32;++r) if(std::memcmp(x.vf[r],y.vf[r],16)) std::fprintf(stderr,"[tc2:p30-verify]   vf%d %08x %08x %08x %08x / %08x %08x %08x %08x\n",r,
                std::bit_cast<uint32_t>(x.vf[r][0]),std::bit_cast<uint32_t>(x.vf[r][1]),std::bit_cast<uint32_t>(x.vf[r][2]),std::bit_cast<uint32_t>(x.vf[r][3]),
                std::bit_cast<uint32_t>(y.vf[r][0]),std::bit_cast<uint32_t>(y.vf[r][1]),std::bit_cast<uint32_t>(y.vf[r][2]),std::bit_cast<uint32_t>(y.vf[r][3]));
            for(int r=0;r<16;++r) if(x.vi[r]!=y.vi[r]) std::fprintf(stderr,"[tc2:p30-verify]   vi%d %d / %d\n",r,int(x.vi[r]),int(y.vi[r]));
            if(std::memcmp(x.acc,y.acc,16)) std::fprintf(stderr,"[tc2:p30-verify]   acc differs\n");
            std::fprintf(stderr,"[tc2:p30-verify]   q %08x/%08x clip %x/%x status %x/%x mac %x/%x pc %x/%x\n",std::bit_cast<uint32_t>(x.q),std::bit_cast<uint32_t>(y.q),
                x.clip,y.clip,x.status,y.status,x.mac,y.mac,x.pc,y.pc);
        }
        return same;
    }
#endif

    // [cz-recomp] 2026-11-26: the layout the compiled code relies on: every data member of VU1Interpreter (offset and
    // size, in order), the unit's whole size and the nested records it reads. Computed by this same code in the
    // executable and in the game code DLL, whose std::array stand-in must lay out as the C++ library's; the
    // executable compares the two when it loads the DLL (ps2_game_code.cpp) and refuses a DLL that differs.
    static uint64_t layoutFingerprint()
    {
        uint64_t h = 0xcbf29ce484222325ull;
        const auto mix = [&h](uint64_t v) { h = (h ^ v) * 0x100000001b3ull; };
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winvalid-offsetof"
#endif
#define VU1_LAYOUT(m) mix(offsetof(VU1Interpreter, m)), mix(sizeof(VU1Interpreter::m))
        mix(sizeof(VU1Interpreter)), mix(alignof(VU1Interpreter)), mix(sizeof(VU1State)), mix(sizeof(Vu1CompiledPiece)),
            mix(sizeof(Vu1PairShape));
        VU1_LAYOUT(m_tc2), VU1_LAYOUT(m_tc2TrackedCode), VU1_LAYOUT(m_unit), VU1_LAYOUT(m_state),
            VU1_LAYOUT(m_decodedCodeCache), VU1_LAYOUT(m_cachedVuCode), VU1_LAYOUT(m_cachedMemory),
            VU1_LAYOUT(m_cachedCodeSize), VU1_LAYOUT(m_cachedCodeGeneration), VU1_LAYOUT(m_decodedCodeCacheValid),
            VU1_LAYOUT(m_codeReadsMacStatus), VU1_LAYOUT(m_compiledFnAt), VU1_LAYOUT(m_compiledKeepsFlags),
            VU1_LAYOUT(m_compiledEnabled), VU1_LAYOUT(m_flagPipeline), VU1_LAYOUT(m_fdiv), VU1_LAYOUT(m_efu),
            VU1_LAYOUT(m_storePipeline), VU1_LAYOUT(m_flagSlotsUsed), VU1_LAYOUT(m_storeSlotsUsed),
            VU1_LAYOUT(m_vfSlotsUsed), VU1_LAYOUT(m_viSlotsUsed), VU1_LAYOUT(m_accSlotsUsed),
            VU1_LAYOUT(m_registerWritesQueued), VU1_LAYOUT(m_clamped), VU1_LAYOUT(m_clampDirty),
            VU1_LAYOUT(m_sparsePipelines), VU1_LAYOUT(m_vfWritePipeline), VU1_LAYOUT(m_viWritePipeline),
            VU1_LAYOUT(m_accWritePipeline), VU1_LAYOUT(m_xgkick), VU1_LAYOUT(m_vfReady), VU1_LAYOUT(m_viReady),
            VU1_LAYOUT(m_accReady), VU1_LAYOUT(m_vfLatestWrite), VU1_LAYOUT(m_viLatestWrite),
            VU1_LAYOUT(m_accLatestWrite), VU1_LAYOUT(m_cycle), VU1_LAYOUT(m_nextWriteSequence),
            VU1_LAYOUT(m_efuResourceReady), VU1_LAYOUT(m_nextCommitCycle), VU1_LAYOUT(m_workingClip),
            VU1_LAYOUT(m_currentUpperInstruction), VU1_LAYOUT(m_viBranchBackupValue), VU1_LAYOUT(m_viBranchBackupReg),
            VU1_LAYOUT(m_viBranchBackupValid), VU1_LAYOUT(m_activeVuData), VU1_LAYOUT(m_activeVuDataSize),
            VU1_LAYOUT(m_activeGs), VU1_LAYOUT(m_activeMemory), VU1_LAYOUT(m_stopRequested), VU1_LAYOUT(m_pendingHaltD),
            VU1_LAYOUT(m_pendingHaltT), VU1_LAYOUT(m_fastMode), VU1_LAYOUT(m_verifying),
            VU1_LAYOUT(m_registerWritesSettleCycle), VU1_LAYOUT(m_kickCapture), VU1_LAYOUT(m_decodeScratch);
#undef VU1_LAYOUT
        using Pair = VU1Interpreter::DecodedInstructionPair;
        mix(sizeof(Pair)), mix(offsetof(Pair, lower)), mix(offsetof(Pair, upper)), mix(offsetof(Pair, lowerUsage)),
            mix(offsetof(Pair, upperUsage)), mix(offsetof(Pair, iBit)), mix(offsetof(Pair, stallReads)),
            mix(offsetof(Pair, markAccWrites)), mix(sizeof(VU1Interpreter::InstructionUsage));
        mix(offsetof(VU1Interpreter::XgkickPipeline, active)), mix(offsetof(VU1Interpreter::ScalarPipelineEntry, valid)),
            mix(sizeof(VU1Interpreter::FlagPipelineEntry)), mix(offsetof(VU1Interpreter::FlagPipelineEntry, valid)),
            mix(sizeof(VU1Interpreter::Tc2Track)), mix(offsetof(VU1Interpreter::Tc2Track, written)),
            mix(offsetof(VU1Interpreter::Tc2Track, clipN));
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
        return h;
    }

    static VU1State &state(VU1Interpreter &vu) { return vu.m_state; }
    static uint64_t &cycle(VU1Interpreter &vu) { return vu.m_cycle; }
    static const uint64_t &nextCommitCycle(VU1Interpreter &vu) { return vu.m_nextCommitCycle; }
    static const bool &xgkickActive(VU1Interpreter &vu) { return vu.m_xgkick.active; }
    static const bool &stopRequested(VU1Interpreter &vu) { return vu.m_stopRequested; }
    static auto &vfReady(VU1Interpreter &vu) { return vu.m_vfReady; }
    static auto &viReady(VU1Interpreter &vu) { return vu.m_viReady; }
    static auto &accReady(VU1Interpreter &vu) { return vu.m_accReady; }
    // the same as plain arrays (register r's row at + r * 4): no std::array calls left in the huge generated functions
    static uint64_t *vfReadyData(VU1Interpreter &vu) { return vu.m_vfReady[0].data(); }
    static uint64_t *viReadyData(VU1Interpreter &vu) { return vu.m_viReady.data(); }
    static uint64_t *accReadyData(VU1Interpreter &vu) { return vu.m_accReady.data(); }
    static uint64_t &settleCycle(VU1Interpreter &vu) { return vu.m_registerWritesSettleCycle; }
    static bool &branchBackupValid(VU1Interpreter &vu) { return vu.m_viBranchBackupValid; }
    static int32_t &branchBackupValue(VU1Interpreter &vu) { return vu.m_viBranchBackupValue; }
    static uint8_t &branchBackupReg(VU1Interpreter &vu) { return vu.m_viBranchBackupReg; }
    static const auto &fdiv(VU1Interpreter &vu) { return vu.m_fdiv; }
    static const auto &efu(VU1Interpreter &vu) { return vu.m_efu; }
    static const uint64_t &efuResourceReady(VU1Interpreter &vu) { return vu.m_efuResourceReady; }
    static uint8_t *vuData(VU1Interpreter &vu) { return vu.m_activeVuData; }
    static const auto *decodedPairs(VU1Interpreter &vu) { return vu.m_decodedCodeCache.data(); }

    // [tc3-recomp] For hand-written native programs (src/game/tc3_vu1_p31.cpp): true when nothing is in flight in
    // any timed pipeline (Q, P, clip/flags, XGKICK), and the clip accumulator CLIP shifts into.
    static bool pipelinesIdle(VU1Interpreter &vu)
    {
        if (vu.m_fdiv.valid || vu.m_xgkick.active)
            return false;
        for (const auto &entry : vu.m_flagPipeline)
            if (entry.valid)
                return false;
        for (const auto &entry : vu.m_efu)
            if (entry.valid)
                return false;
        return true;
    }
    static uint32_t &workingClip(VU1Interpreter &vu) { return vu.m_workingClip; }
    // [tc3-recomp] TC3_DL=1 (src/game/tc3_dl.cpp): may a batch of the direct program (program 31) be done outside
    // the unit right now? The checks of VU1Interpreter::tc3RunDirect, for a unit that is between programs.
    // Defined in ps2_vu1_core.cpp.
    static int dlReady(VU1Interpreter &vu, PS2Memory &memory); // 0 = ready, else a reason code
    static int dlReadyUnit(VU1Interpreter &vu);                // the same without the program-31 test

    static void commit(VU1Interpreter &vu) { vu.commitReadyPipelines(); }
    // [tc2-recomp] the clamped copies (VU1Interpreter::m_clamped) for the lean code
    static float (*clamped(VU1Interpreter &vu))[4] { return vu.m_clamped; }
    static uint64_t &clampDirty(VU1Interpreter &vu) { return vu.m_clampDirty; }
    static void refreshClamps(VU1Interpreter &vu)
    {
        if (vu.m_clampDirty != 0u) [[unlikely]]
            vu.tc2RefreshClamps();
    }
    static void checkClamps(VU1Interpreter &vu, const char *where) { vu.tc2CheckClamps(where); }
    static void commitLean(VU1Interpreter &vu)
    {
        vu.commitReadyPipelines();
        refreshClamps(vu);
    }
    // an instruction left to the interpreter, from lean code: the rows it can have written are refreshed
    static void runUpperLean(VU1Interpreter &vu, uint32_t instr)
    {
        vu.runUpper(instr);
        vu.m_clampDirty |= (1ull << ((instr >> 6) & 31u)) | (1ull << ((instr >> 16) & 31u)) | (1ull << 32);
        vu.tc2RefreshClamps();
    }
    static void execLowerLean(VU1Interpreter &vu, uint32_t instr, uint32_t upper)
    {
        vu.execLower(instr, vu.m_activeVuData, vu.m_activeVuDataSize, *vu.m_activeGs, vu.m_activeMemory, upper);
        vu.m_clampDirty |= (1ull << ((instr >> 11) & 31u)) | (1ull << ((instr >> 16) & 31u));
        vu.tc2RefreshClamps();
    }
    static void progressXgkick(VU1Interpreter &vu) { vu.progressXgkick(); }

    // the interpreter's stall loop for a pair; false = the budget ran out first (the pair does not run)
    template <typename Pair>
    static bool stall(VU1Interpreter &vu, const Pair &decoded, uint64_t budgetEnd)
    {
        uint64_t ready = vu.calculatePairReadyCycle(decoded);
        while (ready > vu.m_cycle)
        {
            if (ready >= budgetEnd)
            {
                vu.advanceTo(budgetEnd);
                break;
            }
            vu.advanceTo(ready);
            ready = vu.calculatePairReadyCycle(decoded);
        }
        return vu.m_cycle < budgetEnd;
    }

    static void queueStore(VU1Interpreter &vu, uint32_t address, const uint32_t words[4], uint8_t laneMask)
    {
        vu.queueStore(address, words, laneMask);
    }
    static void queueClip(VU1Interpreter &vu, uint32_t clip) { vu.queueClip(clip); }
    static void efu(VU1Interpreter &vu, uint32_t op, const float *vs) { vu.tc2Efu(op, vs); } // [tc2-recomp]
    static void queueFcset(VU1Interpreter &vu, uint32_t clip) { vu.queueFcset(clip); }
    static void startXgkick(VU1Interpreter &vu, uint32_t qwordAddress) { vu.startXgkick(qwordAddress); }

    // DIV / SQRT / RSQRT as VU1Interpreter::execLower does them
    static void div(VU1Interpreter &vu, float numRaw, float denRaw)
    {
        const float num = vu1fast::operand(numRaw);
        const float den = vu1fast::operand(denRaw);
        uint32_t statusDi = 0u;
        float value = 0.0f;
        if (den == 0.0f)
        {
            statusDi = num == 0.0f ? 0x10u : 0x20u;
            value = std::signbit(num) != std::signbit(den) ? -std::numeric_limits<float>::max()
                                                           : std::numeric_limits<float>::max();
        }
        else
        {
            value = num / den;
        }
        vu.queueQ(vu1fast::result(value), 7u, statusDi);
    }
    // [tc2-recomp] vu1_recomp.py now_plan took a jump through a register to be a return (to the pair after some
    // call's delay slot). Said in the log if one ever lands elsewhere: results stored at once could then be early.
    static void checkReturn(VU1Interpreter &vu, uint32_t target)
    {
        const auto &call = vu.m_decodedCodeCache[((target - 16u) & 0x3FFFu) >> 3];
        const uint32_t op = (call.lower >> 25) & 0x7Fu;
        if (call.iBit || (op != 0x21u && op != 0x25u)) [[unlikely]]
            vu.tc2OddJump(target);
    }
    // [tc2-recomp] the same three with Q stored at once (vu1_recomp.py now_plan, VU1Interpreter::tc2QNow)
    static void divNow(VU1Interpreter &vu, float numRaw, float denRaw)
    {
        const float num = vu1fast::operand(numRaw);
        const float den = vu1fast::operand(denRaw);
        uint32_t statusDi = 0u;
        float value = 0.0f;
        if (den == 0.0f)
        {
            statusDi = num == 0.0f ? 0x10u : 0x20u;
            value = std::signbit(num) != std::signbit(den) ? -std::numeric_limits<float>::max()
                                                           : std::numeric_limits<float>::max();
        }
        else
        {
            value = num / den;
        }
        vu.tc2QNow(vu1fast::result(value), 7u, statusDi);
    }
    static void sqrtNow(VU1Interpreter &vu, float valueRaw)
    {
        const float value = vu1fast::operand(valueRaw);
        vu.tc2QNow(std::sqrt(std::fabs(value)), 7u, value < 0.0f ? 0x10u : 0u);
    }
    static void rsqrtNow(VU1Interpreter &vu, float numRaw, float radicandRaw)
    {
        const float num = vu1fast::operand(numRaw);
        const float radicand = vu1fast::operand(radicandRaw);
        const float den = std::sqrt(std::fabs(radicand));
        uint32_t statusDi = radicand < 0.0f ? 0x10u : 0u;
        float value = 0.0f;
        if (den != 0.0f)
            value = num / den;
        else
        {
            statusDi = num == 0.0f ? 0x10u : 0x20u;
            value = std::signbit(num) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
        }
        vu.tc2QNow(vu1fast::result(value), 13u, statusDi);
    }
    static void sqrt(VU1Interpreter &vu, float valueRaw)
    {
        const float value = vu1fast::operand(valueRaw);
        vu.queueQ(std::sqrt(std::fabs(value)), 7u, value < 0.0f ? 0x10u : 0u);
    }
    static void rsqrt(VU1Interpreter &vu, float numRaw, float radicandRaw)
    {
        const float num = vu1fast::operand(numRaw);
        const float radicand = vu1fast::operand(radicandRaw);
        const float den = std::sqrt(std::fabs(radicand));
        uint32_t statusDi = radicand < 0.0f ? 0x10u : 0u;
        float value = 0.0f;
        if (den != 0.0f)
            value = num / den;
        else
        {
            statusDi = num == 0.0f ? 0x10u : 0x20u;
            value = std::signbit(num) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
        }
        vu.queueQ(vu1fast::result(value), 13u, statusDi);
    }

    // the instructions the generator leaves to the interpreter
    static void runUpper(VU1Interpreter &vu, uint32_t instr) { vu.runUpper(instr); }
    static void execLower(VU1Interpreter &vu, uint32_t instr, uint32_t upper)
    {
        vu.execLower(instr, vu.m_activeVuData, vu.m_activeVuDataSize, *vu.m_activeGs, vu.m_activeMemory, upper);
    }
};

#endif
