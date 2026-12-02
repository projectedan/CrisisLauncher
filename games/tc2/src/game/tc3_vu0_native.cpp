// GPL-3.0: adapted from yanm1103/War_of_the_Monsters_recomp; see third_party/vu0_codegen/UPSTREAM.md.
// Microprogramas do VU0 do WotM em C++ nativo, no lugar do interpretador (VU1Interpreter, modelo de pipeline exato).
// O corpo de cada programa e gerado por tools/vu0native.py (repo WoTM) a partir do microcodigo no ELF e incluido abaixo;
// sem o .inc a tabela fica vazia e tudo segue no interpretador. Resultado identico bit a bit ao do interpretador
// (mesma aritmetica: operandos normalizados, arredondamento para zero, resultado classificado pelo valor em double, flags
// MAC/status no ciclo em que o pipeline as publicaria); a bancada vu0bench confere contra amostras reais e entradas
// perturbadas. Cada programa so roda se o hash dos seus bytes na memoria de codigo do VU0 bater com o do gerador.
#include "runtime/ps2_vu1.h"
#include "ps2_runtime.h"
#include <cstdint>
#include <limits>
#include <cstdio>

#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <immintrin.h>

// sem contracao em FMA nem reassociacao, mesmo se o arquivo cair num build com /fp:fast (o CMake ja pede /fp:precise)
#ifdef _MSC_VER
#pragma float_control(precise, on)
#pragma fp_contract(off)
#endif

// Cada instrucao do microprograma vira algumas destas: em linha sempre (o MSVC desistia nas funcoes grandes e passava os vetores AVX
// pela pilha a cada conta)
#ifdef _MSC_VER
#define WOTM_VU0_FI __forceinline
#else
#define WOTM_VU0_FI inline __attribute__((always_inline))
#endif

namespace
{
    WOTM_VU0_FI float N(float value)
    {
        uint32_t bits;
        std::memcpy(&bits, &value, 4);
        const uint32_t exponent = (bits >> 23) & 0xFFu;
        if (exponent == 0u)
            bits &= 0x80000000u;
        else if (exponent == 0xFFu)
            bits = (bits & 0x80000000u) | 0x7F7FFFFFu;
        std::memcpy(&value, &bits, 4);
        return value;
    }

    WOTM_VU0_FI float B(uint32_t bits)
    {
        float value;
        std::memcpy(&value, &bits, 4);
        return value;
    }

    // Flags de uma operacao FMAC: mac (ZSUO por lane), cur (ZSUO juntas), ext (sticky extra do produto em madd/msub)
    struct Fm
    {
        uint32_t mac = 0, cur = 0, ext = 0;
    };

    // Z=1 S=2 U=4 O=8 do valor exato; resultado como VU1Interpreter::normalizeFmacExactResult
    WOTM_VU0_FI uint32_t classify(double exact, uint32_t &bits)
    {
        uint32_t flags = std::signbit(exact) ? 2u : 0u;
        const double magnitude = std::fabs(exact);
        bits = flags ? 0x80000000u : 0u;
        if (magnitude == 0.0)
            return flags | 1u;
        if (magnitude > (double)FLT_MAX)
        {
            bits |= 0x7F7FFFFFu;
            return flags | 8u;
        }
        if (magnitude < (double)FLT_MIN)
            return flags | 5u;
        return flags | 0x10u;   // normal: fica o resultado em float
    }

    // lane = 8 (x), 4 (y), 2 (z), 1 (w)
    WOTM_VU0_FI float L(float result, double exact, uint32_t lane, Fm &f)
    {
        uint32_t bits;
        uint32_t flags = classify(exact, bits);
        if (!(flags & 0x10u))
            std::memcpy(&result, &bits, 4);
        flags &= 0xFu;
        f.cur |= flags;
        f.mac |= (flags & 1u ? lane : 0u) | (flags & 2u ? lane << 4 : 0u) | (flags & 4u ? lane << 8 : 0u) | (flags & 8u ? lane << 12 : 0u);
        return result;
    }

    // sticky do produto (calculateFmacProductSticky)
    WOTM_VU0_FI void P(float a, float b, Fm &f)
    {
        uint32_t bits;
        f.ext |= classify((double)a * (double)b, bits) & 0xFu;
    }

    WOTM_VU0_FI void commit(VU1State &s, const Fm &f)
    {
        s.mac = f.mac;
        s.status = (s.status & 0xFF0u) | f.cur | ((f.cur | f.ext) << 6);
    }

    // ---- As mesmas contas nas 4 lanes de uma vez (SSE para o float, AVX para o valor exato em double). D = lanes do dest com
    // x no bit 0; as lanes fora de D sao calculadas e descartadas.
    WOTM_VU0_FI __m128 LD(const float *p) { return _mm_loadu_ps(p); }

    WOTM_VU0_FI __m128 NV(__m128 v)
    {
        const __m128i b = _mm_castps_si128(v);
        const __m128i e = _mm_and_si128(b, _mm_set1_epi32(0x7F800000));
        const __m128i sign = _mm_and_si128(b, _mm_set1_epi32((int)0x80000000u));
        __m128i r = _mm_blendv_epi8(b, sign, _mm_cmpeq_epi32(e, _mm_setzero_si128()));
        r = _mm_blendv_epi8(r, _mm_or_si128(sign, _mm_set1_epi32(0x7F7FFFFF)), _mm_cmpeq_epi32(e, _mm_set1_epi32(0x7F800000)));
        return _mm_castsi128_ps(r);
    }

    // bit c (x = 0) -> bit da lane no MAC (x = 8)
    constexpr uint32_t kRev[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};

    struct Cls
    {
        int z, s, u, o;   // mascaras por lane (x = bit 0), so dentro de D
    };

    template <int D>
    WOTM_VU0_FI Cls classify4(__m256d exact)
    {
        const __m256d m = _mm256_andnot_pd(_mm256_set1_pd(-0.0), exact);
        Cls c;
        c.z = _mm256_movemask_pd(_mm256_cmp_pd(m, _mm256_setzero_pd(), _CMP_EQ_OQ)) & D;
        c.o = _mm256_movemask_pd(_mm256_cmp_pd(m, _mm256_set1_pd((double)FLT_MAX), _CMP_GT_OQ)) & D;
        c.u = _mm256_movemask_pd(_mm256_cmp_pd(m, _mm256_set1_pd((double)FLT_MIN), _CMP_LT_OQ)) & D & ~c.z;
        c.s = _mm256_movemask_pd(exact) & D;
        return c;
    }

    WOTM_VU0_FI uint32_t flagsOf(const Cls &c)
    {
        return ((c.z | c.u) ? 1u : 0u) | (c.s ? 2u : 0u) | (c.u ? 4u : 0u) | (c.o ? 8u : 0u);
    }

    WOTM_VU0_FI __m128i laneMask(int m)
    {
        return _mm_set_epi32(m & 8 ? -1 : 0, m & 4 ? -1 : 0, m & 2 ? -1 : 0, m & 1 ? -1 : 0);
    }

    // resultado como normalizeFmacExactResult (zero/underflow: so o sinal; overflow: +-max) e flags no Fm
    template <int D>
    WOTM_VU0_FI __m128 fin4(__m128 r, __m256d exact, Fm &f)
    {
        const Cls c = classify4<D>(exact);
        f.cur |= flagsOf(c);
        f.mac |= kRev[c.z | c.u] | (kRev[c.s] << 4) | (kRev[c.u] << 8) | (kRev[c.o] << 12);
        if ((c.z | c.u | c.o) == 0)
            return r;
        const __m128i sign = _mm_and_si128(_mm_castps_si128(_mm256_cvtpd_ps(exact)), _mm_set1_epi32((int)0x80000000u));
        __m128i bits = _mm_blendv_epi8(_mm_castps_si128(r), sign, laneMask(c.z | c.u));
        bits = _mm_blendv_epi8(bits, _mm_or_si128(sign, _mm_set1_epi32(0x7F7FFFFF)), laneMask(c.o));
        return _mm_castsi128_ps(bits);
    }

    WOTM_VU0_FI __m256d W(__m128 v) { return _mm256_cvtps_pd(v); }

    template <int D>
    WOTM_VU0_FI __m128 ADD4(__m128 a, __m128 b, Fm &f) { return fin4<D>(_mm_add_ps(a, b), _mm256_add_pd(W(a), W(b)), f); }
    template <int D>
    WOTM_VU0_FI __m128 SUB4(__m128 a, __m128 b, Fm &f) { return fin4<D>(_mm_sub_ps(a, b), _mm256_sub_pd(W(a), W(b)), f); }
    template <int D>
    WOTM_VU0_FI __m128 MUL4(__m128 a, __m128 b, Fm &f) { return fin4<D>(_mm_mul_ps(a, b), _mm256_mul_pd(W(a), W(b)), f); }

    // madd/msub: acc +- a*b (dois arredondamentos no float), e o sticky do produto (calculateFmacProductSticky)
    template <int D>
    WOTM_VU0_FI __m128 MADD4(__m128 c, __m128 a, __m128 b, Fm &f, bool sub)
    {
        const __m256d p = _mm256_mul_pd(W(a), W(b));
        const __m128 pf = _mm_mul_ps(a, b);
        const __m128 r = sub ? _mm_sub_ps(c, pf) : _mm_add_ps(c, pf);
        const __m256d e = sub ? _mm256_sub_pd(W(c), p) : _mm256_add_pd(W(c), p);
        f.ext |= flagsOf(classify4<D>(p));
        return fin4<D>(r, e, f);
    }

    // escreve as lanes de D (x = bit 0)
    template <int D>
    WOTM_VU0_FI void ST(float *dst, __m128 v) { _mm_storeu_ps(dst, _mm_blend_ps(_mm_loadu_ps(dst), v, D)); }

    WOTM_VU0_FI uint32_t addr16(int32_t vi, int32_t imm) { return ((uint32_t)(vi + imm) * 16u) & 0xFFFu; }

    // FTOI0 (vuFloatToInt com escala 1): satura no int32 e trunca
    WOTM_VU0_FI int32_t F2I(float value)
    {
        const double scaled = (double)value;
        if (scaled >= 2147483647.0)
            return 2147483647;
        if (scaled <= -2147483648.0)
            return (int32_t)0x80000000u;
        return (int32_t)scaled;
    }

    WOTM_VU0_FI void finish(VU1State &s, uint32_t pc, uint64_t cycles)
    {
        s.vf[0][0] = 0.0f;
        s.vf[0][1] = 0.0f;
        s.vf[0][2] = 0.0f;
        s.vf[0][3] = 1.0f;
        s.vi[0] = 0;
        s.pc = pc;
        s.cycles = cycles;
    }
}


namespace {
WOTM_VU0_FI float RSQRT(float a,float b,uint32_t& di) {
    const float num=N(a),rad=N(b),den=std::sqrt(std::fabs(rad));di=rad<0?0x10u:0u;
    float result;if(den!=0) result=num/den;else {di=num==0?0x10u:0x20u;result=std::signbit(num)?-FLT_MAX:FLT_MAX;}
    return N(result);
}
// DIV as Vu1Compiled::div / the interpreter's execLower: Q = num / den; a zero divisor gives +-FLT_MAX and the
// invalid (0/0) or divide-by-zero flag.
WOTM_VU0_FI float DIVQ(float a,float b,uint32_t& di) {
    const float num=N(a),den=N(b);di=0;
    float result;if(den!=0) result=num/den;else {di=num==0?0x10u:0x20u;result=std::signbit(num)!=std::signbit(den)?-FLT_MAX:FLT_MAX;}
    return N(result);
}
WOTM_VU0_FI void commitQ(VU1State& s,float q,uint32_t di) {s.q=q;di&=0x30;s.status=(s.status&0xfcf)|di|(di<<6);}
// [cz-recomp] 2026-11-26: the generated VU0 programs are game code: with PS2X_SPLIT_GAME the executable has only the
// stubs below, and the game code DLL compiles this file with them (build_game_code.py --source); the DLL's
// registrar runs after the executable's and sets the hooks to its programs.
#if !defined(PS2X_SPLIT_GAME) && __has_include("../../generated/vu0/tc3_vu0_hot.inc")
#include "../../generated/vu0/tc3_vu0_hot.inc"
uint64_t hash(const uint8_t* p,uint32_t n) {uint64_t h=0xcbf29ce484222325ull;for(uint32_t i=0;i<n;++i) h=(h^p[i])*0x100000001b3ull;return h;}

// [tc3-recomp] TC3_VU0_LEAN=1: the same generated programs with the four vector helpers done in float only.
// The exact helpers above also compute every result in double (AVX) to classify it for the MAC/status flags; that was
// most of this file's 1.4 ms a frame. With rounding toward zero the float result alone gives the same flags and the
// same value whenever no number involved is "risky": zero from non-zero operands, a non-zero magnitude under 2^-75,
// or one of 2^120 and over (which covers +-FLT_MAX, the clamp of infinities and NaNs).
//   single op (mul/add/sub): the float result is the exact one truncated, so zero, sign, underflow and overflow can
//     be read from it; a product that is zero with both operands non-zero underflowed (risky).
//   madd/msub r = c +- trunc(a*b) against the exact e = c +- a*b: |a*b| - |trunc(a*b)| is under one ulp of the
//     product, and two floats that differ do so by at least that ulp, so e and r have the same sign and neither is zero
//     unless both are - except r == 0 from c == -trunc(a*b) with a*b inexact (risky: r zero with c non-zero). With
//     |c| and |product| from 2^-75 up, e is a non-zero multiple of 2^-122 (a product has 48 bits), above FLT_MIN.
// Any risky lane (inside the instruction's destination mask) sets g_bad; the caller then restores the unit and runs
// the exact program. TC3_VU0_LEAN_VERIFY=1 runs both on every call and counts the calls whose state differs.
namespace lean
{
    __m128i g_bad;
    // Its own flag type, so the generated calls pick these helpers (an exact match) over the exact ones (a
    // conversion to the base); everything else (commit, the scalar helpers) takes it as the base.
    using ExactFm = Fm;
    struct Fm : ExactFm {};

    WOTM_VU0_FI __m128i mag(__m128 v) { return _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7FFFFFFF)); }
    WOTM_VU0_FI __m128i zero(__m128 v) { return _mm_cmpeq_epi32(mag(v), _mm_setzero_si128()); }
    WOTM_VU0_FI __m128i risky(__m128 v)
    {
        const __m128i m = mag(v);
        const __m128i tiny = _mm_andnot_si128(_mm_cmpeq_epi32(m, _mm_setzero_si128()), _mm_cmplt_epi32(m, _mm_set1_epi32(0x1A000000))); // 2^-75
        return _mm_or_si128(tiny, _mm_cmpgt_epi32(m, _mm_set1_epi32(0x7B7FFFFF)));                                                    // 2^120
    }
    template <int D>
    WOTM_VU0_FI void guard(__m128i lanes) { g_bad = _mm_or_si128(g_bad, _mm_and_si128(lanes, laneMask(D))); }
    template <int D>
    WOTM_VU0_FI __m128 flags(__m128 r, Fm &f)
    {
        const int z = _mm_movemask_ps(_mm_castsi128_ps(zero(r))) & D, s = _mm_movemask_ps(r) & D;
        f.cur |= (z ? 1u : 0u) | (s ? 2u : 0u);
        f.mac |= kRev[z] | (kRev[s] << 4);
        return r;
    }
    // [tc3-recomp] 2026-11-28: a risky lane used to set g_bad, and the caller then restored the unit and ran the
    // whole exact program: on a third of the calls of the hit test's entry 0x100 in play (a cross product that
    // cancels to zero), 37% of entry 0's second image, 28% of entry 0x080. The exact program differs from this one
    // only in these four helpers, so the one instruction is done by the exact helper instead (the same value and
    // flags the exact program would produce there: its inputs are the same) and the program carries on.
    // TC3_VU0_LEAN_OP=0: the whole-program fallback as before.
    const bool g_opFallback = [] { const char *v = std::getenv("TC3_VU0_LEAN_OP"); return !(v && v[0] == '0'); }();
    // [tc3-recomp] 2026-11-28: the generated text cleans every operand with NV (a denormal becomes a zero of its sign,
    // an infinity or NaN the largest number of its sign): two compares and two blends an operand, sixteen operands in
    // an eight-instruction program. Here the processor does the first part itself (MXCSR's denormals-are-zero, set
    // around every lean program: kLeanCsr) and the second never reaches a result unnoticed: an infinity or NaN
    // operand of an add, subtract, multiply or multiply-add gives an infinity or NaN, which risky() catches, and the
    // instruction is then redone by the exact helper on cleaned operands (clean()). A denormal operand that makes a
    // product zero is caught the same way (zero from non-zero bits). TC3_VU0_DAZ=0: NV on every operand as before.
    // Needs the per-instruction fallback (with the whole-program one the exact program cleans its own operands, but
    // the lean run's other results would already differ).
    const bool g_daz = g_opFallback && [] { const char *v = std::getenv("TC3_VU0_DAZ"); return !(v && v[0] == '0'); }();
    const unsigned kLeanCsr = g_daz ? 0x0040u : 0u;
    // instructions that took the cancel case below, and those of them with an inexact product (the game thread only;
    // printed with the call counts, so a compare run shows the case was met)
    uint64_t g_cancelSeen = 0, g_cancelInexact = 0;
    const bool g_cancelInPlace = g_opFallback && [] { const char *v = std::getenv("TC3_VU0_CANCEL"); return !(v && v[0] == '0'); }();
    WOTM_VU0_FI __m128 NVL(__m128 v) { return g_daz ? v : ::NV(v); }     // NV in the generated lean text (see the include)
    WOTM_VU0_FI __m128 clean(__m128 v) { return g_daz ? ::NV(v) : v; }   // for the exact helper, which expects NV's result
    template <int D>
    WOTM_VU0_FI bool risks(__m128i lanes)
    {
        lanes = _mm_and_si128(lanes, laneMask(D));
        if (_mm_testz_si128(lanes, lanes))
            return false;
        if (g_opFallback)
            return true;
        g_bad = _mm_or_si128(g_bad, lanes);
        return false;
    }
    template <int D>
    WOTM_VU0_FI __m128 ADD4(__m128 a, __m128 b, Fm &f)
    {
        const __m128 r = _mm_add_ps(a, b);
        if (risks<D>(risky(r)))
            return ::ADD4<D>(clean(a), clean(b), static_cast<ExactFm &>(f));
        return flags<D>(r, f);
    }
    template <int D>
    WOTM_VU0_FI __m128 SUB4(__m128 a, __m128 b, Fm &f)
    {
        const __m128 r = _mm_sub_ps(a, b);
        if (risks<D>(risky(r)))
            return ::SUB4<D>(clean(a), clean(b), static_cast<ExactFm &>(f));
        return flags<D>(r, f);
    }
    template <int D>
    WOTM_VU0_FI __m128 MUL4(__m128 a, __m128 b, Fm &f)
    {
        const __m128 r = _mm_mul_ps(a, b);
        if (risks<D>(_mm_or_si128(risky(r), _mm_andnot_si128(_mm_or_si128(zero(a), zero(b)), zero(r)))))
            return ::MUL4<D>(clean(a), clean(b), static_cast<ExactFm &>(f));
        return flags<D>(r, f);
    }
    template <int D>
    WOTM_VU0_FI __m128 MADD4(__m128 c, __m128 a, __m128 b, Fm &f, bool sub)
    {
        const __m128 pf = _mm_mul_ps(a, b);
        const __m128 r = sub ? _mm_sub_ps(c, pf) : _mm_add_ps(c, pf);
        __m128i bad = _mm_or_si128(_mm_or_si128(risky(pf), risky(c)), risky(r));
        bad = _mm_or_si128(bad, _mm_andnot_si128(_mm_or_si128(zero(a), zero(b)), zero(pf)));
        // r zero with c not: c and the truncated product cancel (a cross product of parallel edges: a third of entry
        // 0x100's calls in play). The exact value is then c -+ a*b = -+(a*b - trunc(a*b)), the product's own rounding
        // error: exactly zero when the product was exact, and otherwise a non-zero number of at least 2^-122 (the
        // product has 48 bits and is at least 2^-75: risky(pf)), so never an underflow. [2026-11-28] Decided here
        // (TC3_VU0_CANCEL=0: the exact helper, as before): the value is r (+0) either way; with an inexact product
        // the lane is not zero for the flags and its sign is the error's, opposite to the product's for a subtract
        // and the product's for an add.
        const __m128i cancel = _mm_andnot_si128(zero(c), zero(r));
        if (!g_cancelInPlace)
            bad = _mm_or_si128(bad, cancel);
        if (risks<D>(bad))
            return ::MADD4<D>(clean(c), clean(a), clean(b), static_cast<ExactFm &>(f), sub);
        const int pz = _mm_movemask_ps(_mm_castsi128_ps(zero(pf))) & D, ps = _mm_movemask_ps(pf) & D;
        f.ext |= (pz ? 1u : 0u) | (ps ? 2u : 0u);
        const int cancelled = _mm_movemask_ps(_mm_castsi128_ps(cancel)) & D;
        if (cancelled == 0)
            return flags<D>(r, f);
        // which of those products were inexact: a*b in double (exact: 48 bits) against the truncated float product
        const int inexact = _mm256_movemask_pd(_mm256_cmp_pd(_mm256_mul_pd(_mm256_cvtps_pd(a), _mm256_cvtps_pd(b)), _mm256_cvtps_pd(pf), _CMP_NEQ_OQ)) & cancelled;
        ++g_cancelSeen;
        if (inexact)
            ++g_cancelInexact;
        const int z = (_mm_movemask_ps(_mm_castsi128_ps(zero(r))) & D) & ~inexact;
        const int s = (_mm_movemask_ps(r) & D) | (inexact & (sub ? ~ps : ps));
        f.cur |= (z ? 1u : 0u) | (s ? 2u : 0u);
        f.mac |= kRev[z] | (kRev[s] << 4);
        return r;
    }
#define NV NVL
#include "../../generated/vu0/tc3_vu0_hot.inc"
#undef NV

    // [tc3-recomp] Entry 0 by hand (TC3_VU0_LEAN=1; TC3_VU0_HAND=0 keeps the generated lean one). The program skins
    // one vertex with three bones (rows at vi1, vi2, vi3 in VU0 memory, weights vf3):
    //     vf29..vf31 = bone k's 3x3 * normal (vf2);   vf2.xyz = vf29*w.x + vf30*w.y + vf31*w.z
    //     vf29..vf31 = bone k * position (vf1, w from vf0.w);  vf1.xyz = the same blend
    //     vf4.xyz = vf2*vf2, vf4.w = their sum (through ACC.w with vf0.w);  Q = vf0.w / sqrt(vf4.w);  vf2.xyz *= Q
    // 3,500 calls a frame. The generated code goes through s.vf / s.acc for every one of its 35 operations; here
    // they stay in registers, with the lean helpers' guard (same rule, same lanes) and the same flags: MAC and the
    // low status bits from the last operation, the sticky bits from all of them. Nothing is written unless every
    // lane passed the guard; otherwise the caller runs the exact program on the untouched unit. Results that feed
    // later operations are not put through the operand rule (NV) again, nor tested again as the addend: a value
    // the rule would change (denormal, infinite), or a risky one, has already tripped the guard.
#define TC3_LANE(v, k) _mm_shuffle_ps((v), (v), (k) * 0x55)   /* immediates: not lambdas */
#define TC3_KEEP(old, value, lanes) _mm_blend_ps((old), (value), (lanes))
    WOTM_VU0_FI bool hand0(VU1State &s, const uint8_t *d)
    {
        // The guard, accumulated: over every operand and result, the smallest non-zero magnitude and the largest
        // (as integers), tested once at the end against 2^-60 and 2^120; and every sum that is zero from a non-zero
        // addend. With all operands zero or inside that range a product is zero only from a zero operand, and never
        // denormal, so the lean helpers' "zero product from non-zero operands" test is implied.
        const __m128i ones = _mm_set1_epi32(-1);
        __m128i smallest = ones, largest = _mm_setzero_si128(), cancelled = _mm_setzero_si128(), zAny = _mm_setzero_si128();
        __m128 sAny = _mm_setzero_ps();
        const auto range = [&](__m128 v) { // an input: all lanes
            const __m128i m = mag(v);
            smallest = _mm_min_epu32(smallest, _mm_add_epi32(m, ones)); // zero becomes the largest value: ignored
            largest = _mm_max_epu32(largest, m);
        };
        const auto note = [&](__m128 r, int lanes) { // a result: range and flags, inside the destination lanes
            const __m128i in = laneMask(lanes), m = mag(r), z = _mm_cmpeq_epi32(m, _mm_setzero_si128());
            smallest = _mm_min_epu32(smallest, _mm_or_si128(_mm_add_epi32(m, ones), _mm_xor_si128(in, ones)));
            largest = _mm_max_epu32(largest, _mm_and_si128(m, in));
            zAny = _mm_or_si128(zAny, _mm_and_si128(z, in));
            sAny = _mm_or_ps(sAny, _mm_and_ps(r, _mm_castsi128_ps(in)));
            return z;
        };
        const auto mul = [&](__m128 a, __m128 b, int lanes) {
            const __m128 r = _mm_mul_ps(a, b);
            note(r, lanes);
            return r;
        };
        const auto madd = [&](__m128 c, __m128 a, __m128 b, int lanes) {
            const __m128 pf = _mm_mul_ps(a, b);
            const __m128 r = _mm_add_ps(c, pf);
            note(pf, lanes);
            const __m128i z = note(r, lanes);
            cancelled = _mm_or_si128(cancelled, _mm_and_si128(_mm_andnot_si128(zero(c), z), laneMask(lanes)));
            return r;
        };
        const auto row = [&](int32_t vi, int32_t k) { return _mm_loadu_ps(reinterpret_cast<const float *>(d + addr16(vi, k))); };

        const __m128 b6 = row(s.vi[1], 0), b7 = row(s.vi[1], 1), b8 = row(s.vi[1], 2), b9 = row(s.vi[1], 3);
        const __m128 b10 = row(s.vi[2], 0), b11 = row(s.vi[2], 1), b12 = row(s.vi[2], 2), b13 = row(s.vi[2], 3);
        const __m128 b14 = row(s.vi[3], 0), b15 = row(s.vi[3], 1), b16 = row(s.vi[3], 2), b17 = row(s.vi[3], 3);
        const __m128 m6 = NV(b6), m7 = NV(b7), m8 = NV(b8), m9 = NV(b9), m10 = NV(b10), m11 = NV(b11), m12 = NV(b12), m13 = NV(b13),
                     m14 = NV(b14), m15 = NV(b15), m16 = NV(b16), m17 = NV(b17);
        const __m128 zeroReg = NV(LD(s.vf[0]));
        const __m128 n = NV(LD(s.vf[2])), p = NV(LD(s.vf[1])), w = NV(LD(s.vf[3]));
        const __m128 nx = TC3_LANE(n, 0), ny = TC3_LANE(n, 1), nz = TC3_LANE(n, 2), px = TC3_LANE(p, 0), py = TC3_LANE(p, 1), pz = TC3_LANE(p, 2);
        const __m128 wx = TC3_LANE(w, 0), wy = TC3_LANE(w, 1), wz = TC3_LANE(w, 2), one = TC3_LANE(zeroReg, 3);

        for (const __m128 v : {m6, m7, m8, m9, m10, m11, m12, m13, m14, m15, m16, m17, n, p, w, zeroReg})
            range(v);
        __m128 acc = LD(s.acc);
        acc = mul(m6, nx, 15); acc = madd(acc, m7, ny, 15);
        __m128 r29 = madd(acc, m8, nz, 15);
        acc = mul(m10, nx, 15); acc = madd(acc, m11, ny, 15);
        __m128 r30 = madd(acc, m12, nz, 15);
        acc = mul(m14, nx, 15); acc = madd(acc, m15, ny, 15);
        __m128 r31 = madd(acc, m16, nz, 15);
        acc = TC3_KEEP(acc, mul(r29, wx, 7), 7);
        acc = TC3_KEEP(acc, madd(acc, r30, wy, 7), 7);
        const __m128 normal = TC3_KEEP(LD(s.vf[2]), madd(acc, r31, wz, 7), 7); // vf2
        acc = mul(m6, px, 15); acc = madd(acc, m7, py, 15); acc = madd(acc, m8, pz, 15);
        r29 = madd(acc, m9, one, 15);
        __m128 r4 = TC3_KEEP(LD(s.vf[4]), mul(NV(normal), NV(normal), 7), 7);
        acc = mul(m10, px, 15); acc = madd(acc, m11, py, 15); acc = madd(acc, m12, pz, 15);
        r30 = madd(acc, m13, one, 15);
        acc = TC3_KEEP(acc, mul(zeroReg, TC3_LANE(r4, 0), 8), 8);
        acc = TC3_KEEP(acc, madd(acc, zeroReg, TC3_LANE(r4, 1), 8), 8);
        r4 = TC3_KEEP(r4, madd(acc, zeroReg, TC3_LANE(r4, 2), 8), 8);
        acc = mul(m14, px, 15); acc = madd(acc, m15, py, 15); acc = madd(acc, m16, pz, 15);
        r31 = madd(acc, m17, one, 15);
        alignas(16) float lengthSquared[4];
        _mm_store_ps(lengthSquared, r4);
        uint32_t qDi = 0;
        const float q = RSQRT(s.vf[0][3], lengthSquared[3], qDi);
        acc = TC3_KEEP(acc, mul(r29, wx, 7), 7);
        acc = TC3_KEEP(acc, madd(acc, r30, wy, 7), 7);
        const __m128 position = TC3_KEEP(LD(s.vf[1]), madd(acc, r31, wz, 7), 7); // vf1
        const __m128 unit = mul(NV(normal), _mm_set1_ps(N(q)), 7);                    // the last operation
        {
            const __m128i tiny = _mm_set1_epi32(0x21800000 - 2); // magnitude - 1 at most this: non-zero and under 2^-60
            const __m128i isTiny = _mm_cmpeq_epi32(_mm_min_epu32(smallest, tiny), smallest);
            const __m128i isHuge = _mm_cmpgt_epi32(largest, _mm_set1_epi32(0x7B7FFFFF)); // 2^120 and over
            const __m128i bad = _mm_or_si128(_mm_or_si128(isTiny, isHuge), cancelled);
            if (!_mm_testz_si128(bad, bad))
                return false;
        }

        _mm_storeu_ps(s.vf[6], b6); _mm_storeu_ps(s.vf[7], b7); _mm_storeu_ps(s.vf[8], b8); _mm_storeu_ps(s.vf[9], b9);
        _mm_storeu_ps(s.vf[10], b10); _mm_storeu_ps(s.vf[11], b11); _mm_storeu_ps(s.vf[12], b12); _mm_storeu_ps(s.vf[13], b13);
        _mm_storeu_ps(s.vf[14], b14); _mm_storeu_ps(s.vf[15], b15); _mm_storeu_ps(s.vf[16], b16); _mm_storeu_ps(s.vf[17], b17);
        _mm_storeu_ps(s.vf[29], r29); _mm_storeu_ps(s.vf[30], r30); _mm_storeu_ps(s.vf[31], r31);
        _mm_storeu_ps(s.vf[4], r4);
        _mm_storeu_ps(s.vf[1], position);
        _mm_storeu_ps(s.vf[2], TC3_KEEP(normal, unit, 7));
        _mm_storeu_ps(s.acc, acc);
        s.q = q;
        const int z = _mm_movemask_ps(_mm_castsi128_ps(zero(unit))) & 7, sign = _mm_movemask_ps(unit) & 7;
        const uint32_t sticky = (_mm_testz_si128(zAny, zAny) ? 0u : 1u) | (_mm_movemask_ps(sAny) != 0 ? 2u : 0u);
        const uint32_t di = qDi & 0x30u;
        s.mac = kRev[z] | (kRev[sign] << 4);
        s.status = (s.status & 0xFC0u) | di | (di << 6) | (z ? 1u : 0u) | (sign ? 2u : 0u) | (sticky << 6);
        finish(s, 0x198u, 52u);
        return true;
    }
}
// [cz-recomp] 2026-11-26: the entry points' environment switches, read once as the program starts (or the game code
// DLL, which has this file with the generated programs), not as statics inside them: a function static is guarded on
// every call, by the C runtime's thread-safe check in the executable and by a plain flag in the DLL (no C runtime),
// so the hottest VU0 code differed between the two builds. Read here, both compile to the same code (logs\split,
// compare_asm.py) and no call checks a guard. The launchers set these before the program starts; nothing changes them.
const bool g_vu0Only0=std::getenv("TC3_VU0_NATIVE_ONLY0")!=nullptr;
const int g_vu0Lean=[]{const char* v=std::getenv("TC3_VU0_LEAN_VERIFY");if(v&&v[0]=='1') return 2;v=std::getenv("TC3_VU0_LEAN");return v&&v[0]=='1'?1:0;}();
const bool g_vu0Hand=[]{const char* v=std::getenv("TC3_VU0_HAND");return !(v&&v[0]=='0');}();
const bool g_vu0Direct0=[]{const char* v=std::getenv("TC3_VU0_LEAN");const char* h=std::getenv("TC3_VU0_HAND");return v&&v[0]=='1'&&!(h&&h[0]=='0');}();
const bool g_vu0DirectAll=[]{const char* l=std::getenv("TC3_VU0_LEAN");const char* a=std::getenv("TC3_VU0_DIRECT_ALL");
                            return l&&l[0]=='1'&&a&&a[0]=='1'&&!std::getenv("TC3_VU0_LEAN_VERIFY")&&!std::getenv("TC3_VU0_NATIVE_ONLY0");}();
// One generated function per entry point (tools/generate_vu0.py). Each runs only when the entry matches, the
// budget covers its fixed cycle count and the hash of its own code bytes still matches (checked again whenever the
// VU0 code generation or pointer changes). TC3_VU0_NATIVE_ONLY0=1 keeps just entry 0 (the first prototype).
bool runHot(VU1State& state,uint8_t* data,const uint8_t* code,uint32_t bytes,uint64_t generation,uint32_t pc,uint32_t budget) {
    constexpr size_t kCount=sizeof(kHotPrograms)/sizeof(kHotPrograms[0]);
    const bool only0=g_vu0Only0;
    static uint64_t oldGeneration=~0ull;static const uint8_t* oldCode=nullptr;static bool matched[kCount]{},announced[kCount]{};
    if(generation!=oldGeneration||code!=oldCode) {
        oldGeneration=generation;oldCode=code;
        for(size_t i=0;i<kCount;++i) {const HotProgram& p=kHotPrograms[i];matched[i]=p.start+p.length<=bytes&&hash(code+p.start,p.length)==p.hash;}
    }
    for(size_t i=0;i<kCount;++i) {
        const HotProgram& p=kHotPrograms[i];
        if(p.pc!=pc||!matched[i]) continue; // several images can share an entry point: the loaded one runs
        if((only0&&pc!=0)||budget<p.cycles) return false;
        if(!announced[i]) {std::fprintf(stderr,"[tc3:vu0-native] running entry 0x%03x: %u cycles, %u guarded code bytes\n",p.pc,p.cycles,p.length);announced[i]=true;}
        const unsigned csr=_mm_getcsr();_mm_setcsr((csr&~0x6000u)|0x6000u);
        state.vf[0][0]=state.vf[0][1]=state.vf[0][2]=0;state.vf[0][3]=1;state.vi[0]=0;
        const int lean=g_vu0Lean;
        if(lean) {
            static uint64_t calls=0,fallbacks=0,differ=0;
            // Entry 0 by hand (lean::hand0 writes nothing when its guard trips); TC3_VU0_HAND=0: the generated lean one.
            const bool hand=g_vu0Hand;
            if(hand&&i==0&&lean==1) {
                if(!lean::hand0(state,data)) {++fallbacks;p.fn(state,data);}
                if((++calls&0xFFFFFu)==0u) std::fprintf(stderr,"[tc3:vu0-lean] calls=%llu fallbacks=%llu\n",(unsigned long long)calls,(unsigned long long)fallbacks);
                _mm_setcsr(csr);return true;
            }
            const VU1State before=state;
            bool bad;
            if(hand&&i==0) bad=!lean::hand0(state,data);
            else {lean::g_bad=_mm_setzero_si128();const unsigned c0=_mm_getcsr();_mm_setcsr(c0|lean::kLeanCsr);lean::kHotPrograms[i].fn(state,data);_mm_setcsr(c0);bad=!_mm_testz_si128(lean::g_bad,lean::g_bad);}
            if(bad) ++fallbacks;
            if(bad||lean==2) {
                const VU1State leanState=state;
                state=before;p.fn(state,data);
                if(lean==2&&!bad&&std::memcmp(&leanState,&state,sizeof(state))!=0&&++differ<=8)
                    std::fprintf(stderr,"[tc3:vu0-lean] DIFFERENT at entry 0x%03x: mac %04x/%04x status %03x/%03x\n",p.pc,leanState.mac,state.mac,leanState.status,state.status);
            }
            if((++calls&0xFFFFFu)==0u) std::fprintf(stderr,"[tc3:vu0-lean] calls=%llu fallbacks=%llu different=%llu%s; cancelling multiply-adds %llu, %llu with an inexact product\n",(unsigned long long)calls,(unsigned long long)fallbacks,(unsigned long long)differ,lean==2?" (verify)":"",(unsigned long long)lean::g_cancelSeen,(unsigned long long)lean::g_cancelInexact);
            _mm_setcsr(csr);return true;
        }
        p.fn(state,data);_mm_setcsr(csr);return true;
    }
    return false;
}
// [tc3-recomp] TC3_VU0_DIRECT=1 (with TC3_VU0_LEAN=1): entry 0 straight on the EE's VU0 registers. Around every
// native call the runtime clears a VU1State, copies all 32 vector and 16 integer registers into it and copies them
// all back; with 3,500 calls a frame that and runHot's own bookkeeping cost about as much as the skinning itself.
// Here only what the program reads goes into a local state (vf1-vf4, vi1-vi3, ACC, status) and only what it
// writes comes back, plus the fields the copy back sets for every program (R normalised, the second clip flag
// copy, VPU_STAT, PC). false: nothing was touched and the usual path runs (the program is not the loaded one, or the
// guard tripped). PS2Runtime::executeVU0Microprogram calls this first; TC3_VU0_DIRECT=2 there compares the
// whole context with the usual path's on every call.
bool runDirect0(R5900Context* ctx,uint8_t* data,const uint8_t* code,uint32_t bytes,uint64_t generation) {
    const bool on=g_vu0Direct0;
    if(!on) return false;
    static uint64_t oldGeneration=~0ull;static const uint8_t* oldCode=nullptr;static bool loaded=false;
    if(generation!=oldGeneration||code!=oldCode) {
        oldGeneration=generation;oldCode=code;
        const HotProgram& p=kHotPrograms[0];
        loaded=p.pc==0u&&p.fn==&vu0_0000_i0&&p.start+p.length<=bytes&&hash(code+p.start,p.length)==p.hash;
    }
    if(!loaded) return false;
    VU1State s; // only the fields the program reads are set
    s.vf[0][0]=s.vf[0][1]=s.vf[0][2]=0;s.vf[0][3]=1;
    for(int i=1;i<=4;++i) _mm_storeu_ps(s.vf[i],ctx->vu0_vf[i]);
    s.vi[1]=static_cast<int16_t>(ctx->vi[1]);s.vi[2]=static_cast<int16_t>(ctx->vi[2]);s.vi[3]=static_cast<int16_t>(ctx->vi[3]);
    _mm_storeu_ps(s.acc,ctx->vu0_acc);
    s.status=ctx->vu0_status;
    const unsigned csr=_mm_getcsr();_mm_setcsr(csr|0x6000u);
    const bool done=lean::hand0(s,data);
    _mm_setcsr(csr);
    if(!done) return false;
    static const int written[]={1,2,4,6,7,8,9,10,11,12,13,14,15,16,17,29,30,31};
    for(int i:written) ctx->vu0_vf[i]=_mm_loadu_ps(s.vf[i]);
    ctx->vu0_vf[0]=_mm_set_ps(1.0f,0.0f,0.0f,0.0f);ctx->vi[0]=0;
    ctx->vu0_acc=_mm_loadu_ps(s.acc);
    ctx->vu0_q=s.q;
    ctx->vu0_mac_flags=s.mac;
    ctx->vu0_status=static_cast<uint16_t>(s.status);
    // what the copy back does for any program
    alignas(16) uint32_t rWords[4];_mm_storeu_si128(reinterpret_cast<__m128i*>(rWords),_mm_castps_si128(ctx->vu0_r));
    ctx->vu0_r=_mm_castsi128_ps(_mm_set1_epi32(static_cast<int32_t>(0x3F800000u|(rWords[0]&0x007FFFFFu))));
    ctx->vu0_clip_flags2=ctx->vu0_clip_flags;
    ctx->vu0_pc=s.pc;ctx->vu0_tpc=s.pc;
    ctx->vu0_vpu_stat=ctx->vu0_vpu_stat&0xFF00u;
    ctx->vu0_vpu_stat2=0;
    return true;
}
// [tc3-recomp] TC3_VU0_DIRECT_ALL=1 (2026-11-20; with TC3_VU0_LEAN=1 and TC3_VU0_DIRECT=1): every other generated
// program (entries 0x080, 0x100, 0x180, 0x200 and entry 0's second image) also straight from the EE's registers. The
// usual path clears the interpreter's state, clears and fills a VU1State from the context, scans runHot's table,
// copies the state once more for the lean program's fallback and copies it all back. In busy scenes (heavy frames,
// HANDOVER) that bookkeeping cost more than the programs. Here the state is filled once, exactly as
// copyVu0ContextToState fills it (plus TOP 0 and ITOP, as executeVU0Microprogram sets them), the lean program runs,
// and if its guard trips the state is filled again from the untouched context and the exact program runs (as runHot
// does: the data memory is not restored in either). The copy back is copyVu0StateToContext's. Nothing else reads the
// interpreter's VU0 state between calls (it is rebuilt from the context on every call). false: nothing was touched.
namespace
{
    WOTM_VU0_FI void fillFromContext(const R5900Context* ctx,VU1State& state) {
        std::memset(&state,0,sizeof(state));
        for(uint32_t i=0;i<32u;++i) _mm_storeu_ps(state.vf[i],ctx->vu0_vf[i]);
        for(uint32_t i=0;i<16u;++i) state.vi[i]=static_cast<int16_t>(ctx->vi[i]);
        _mm_storeu_ps(state.acc,ctx->vu0_acc);
        state.q=ctx->vu0_q;state.p=ctx->vu0_p;state.i=ctx->vu0_i;
        alignas(16) uint32_t rWords[4]{};
        _mm_storeu_si128(reinterpret_cast<__m128i*>(rWords),_mm_castps_si128(ctx->vu0_r));
        state.r=0x3F800000u|(rWords[0]&0x007FFFFFu);
        state.pc=ctx->vu0_pc;state.mac=ctx->vu0_mac_flags;state.clip=ctx->vu0_clip_flags;state.status=ctx->vu0_status;
        state.itop=ctx->vu0_itop;
        state.dBitEnabled=(ctx->vu0_fbrst&(1u<<2))!=0u;state.tBitEnabled=(ctx->vu0_fbrst&(1u<<3))!=0u;
        state.vf[0][0]=state.vf[0][1]=state.vf[0][2]=0.0f;state.vf[0][3]=1.0f;state.vi[0]=0;
        state.top=0;state.itop=ctx->vu0_itop;
    }
    WOTM_VU0_FI void storeToContext(const VU1State& state,R5900Context* ctx) {
        for(uint32_t i=0;i<32u;++i) ctx->vu0_vf[i]=_mm_loadu_ps(state.vf[i]);
        for(uint32_t i=0;i<16u;++i) ctx->vi[i]=static_cast<uint16_t>(state.vi[i]);
        ctx->vu0_acc=_mm_loadu_ps(state.acc);
        ctx->vu0_q=state.q;ctx->vu0_p=state.p;ctx->vu0_i=state.i;
        ctx->vu0_r=_mm_castsi128_ps(_mm_set1_epi32(static_cast<int32_t>(state.r)));
        ctx->vu0_mac_flags=state.mac;ctx->vu0_clip_flags=state.clip;ctx->vu0_clip_flags2=state.clip;
        ctx->vu0_status=static_cast<uint16_t>(state.status);
        ctx->vu0_itop=state.itop;ctx->vu0_pc=state.pc;ctx->vu0_tpc=state.pc;
        ctx->vu0_vpu_stat=(ctx->vu0_vpu_stat&0xFF00u)|(state.stoppedByD?(1u<<1):0u)|(state.stoppedByT?(1u<<2):0u);
        ctx->vu0_vpu_stat2=0;
        ctx->vu0_vf[0]=_mm_set_ps(1.0f,0.0f,0.0f,0.0f);ctx->vi[0]=0;
    }
}
bool runDirectAny(R5900Context* ctx,uint8_t* data,const uint8_t* code,uint32_t bytes,uint64_t generation,uint32_t pc) {
    const bool on=g_vu0DirectAll;
    if(!on) return false;
    constexpr size_t kCount=sizeof(kHotPrograms)/sizeof(kHotPrograms[0]);
    static uint64_t oldGeneration=~0ull;static const uint8_t* oldCode=nullptr;static bool matched[kCount]{};
    if(generation!=oldGeneration||code!=oldCode) {
        oldGeneration=generation;oldCode=code;
        for(size_t i=0;i<kCount;++i) {const HotProgram& p=kHotPrograms[i];matched[i]=p.start+p.length<=bytes&&hash(code+p.start,p.length)==p.hash;}
    }
    const bool hand=g_vu0Hand;
    for(size_t i=0;i<kCount;++i) {
        const HotProgram& p=kHotPrograms[i];
        if(p.pc!=pc||!matched[i]) continue;   // several images can share an entry point: the loaded one runs
        if(hand&&i==0) return false;          // entry 0's first image: runDirect0, or runHot's hand-written path
        if(p.cycles>4096u) return false;      // the usual path's budget
        const unsigned csr=_mm_getcsr();_mm_setcsr((csr&~0x6000u)|0x6000u|lean::kLeanCsr);
        VU1State s;
        fillFromContext(ctx,s);
        lean::g_bad=_mm_setzero_si128();
        lean::kHotPrograms[i].fn(s,data);
        const bool bad=!_mm_testz_si128(lean::g_bad,lean::g_bad);
        if(bad) {fillFromContext(ctx,s);p.fn(s,data);}
        _mm_setcsr(csr);
        storeToContext(s,ctx);
        static uint64_t calls[kCount]{},fallbacks[kCount]{};
        if(bad) ++fallbacks[i];
        if((++calls[i]&0xFFFFFu)==0u)
            std::fprintf(stderr,"[tc3:vu0-direct-all] entry 0x%03x (image %zu): %llu calls, %llu exact fallbacks\n",p.pc,i,
                         static_cast<unsigned long long>(calls[i]),static_cast<unsigned long long>(fallbacks[i]));
        return true;
    }
    return false;
}
// [tc3-recomp] 2026-11-28: the game's hit-test loop FUN_00105750 with its VU0 program calls made in place
// (TC3_HIT_STRIP=0: off; 2: checked against the game's own function on every call, tc3_overrides.cpp). A shot tested
// against the scene walks strips of vertices there and starts two VU0 programs for each: 26,000 program calls on
// a shot frame against 3,300, each through executeVU0Microprogram, runDirect0's refusal, runDirectAny's table scan
// and three rounding-mode switches. The loop's text is the recompiler's (tools/generate_hit_strip.py changes only
// the statements that start a program, wait for one, or ask for a checkpoint); the calls below are runDirectAny's
// own steps (fill from the context, the lean program, the exact one if its guard trips, the copy back) with the
// programs found once a call and the rounding mode set once. false: nothing was touched and the game's function runs.
// The split build (2026-11-28): the loop is game code, so it is in the game-code DLL, which does not see PS2Memory.
// The executable's tc3HitStrip reads what the loop needs from it (the VU0 code and data, the code's generation, the
// scratchpad) and calls the DLL's hitStripRun through g_tc3Vu0HitStrip, as it reaches the programs themselves.
#if __has_include("../../generated/ee_native/tc3_hit_strip.inc")
} // namespace
#include "ps2_runtime_macros.h"
namespace {
struct HitStripCalls {
    R5900Context* ctx;uint8_t* data;PS2Runtime* runtime;int index[5];unsigned csr;uint8_t* rdram;const uint8_t* scratch;
    // as PS2Runtime::vu0StartMicroProgram: a program runs at its VCALLMS (TC3_VU0_DEFER=0, this game's launchers), or at
    // the next point the EE would wait for VU0
    static inline const bool deferred=[]{const char* v=std::getenv("TC3_VU0_DEFER");return !(v&&v[0]=='0');}();
    // a small whole number from a switch's text (the DLL has no atoi)
    static int number(const char* v) {int n=0;if(v) for(;*v>='0'&&*v<='9';++v) n=n*10+(*v-'0');return n;}
    HitStripCalls(uint8_t* ram,R5900Context* c,uint8_t* d,PS2Runtime* r,const int* found,const uint8_t* pad):ctx(c),data(d),runtime(r),csr(_mm_getcsr()),rdram(ram),scratch(pad) {
        for(int i=0;i<5;++i) index[i]=found[i];
        fillFromContext(ctx,s);
        _mm_setcsr(csr|0x6000u|lean::kLeanCsr);
    }
    // The game-code DLL has no C++ exception support (no frame handler to link), so nothing there may need unwinding:
    // hitStripRun calls finish() itself after the loop.
    void finish() {flush();pay();_mm_setcsr(csr);}
#if !defined(PS2_GUEST_CODE)
    ~HitStripCalls() {finish();}
#endif
    // The state the programs run on, and the loop's own VU0 registers (the generated text reads and writes them
    // here). Filled from the context when the loop is entered; copied back when it leaves (flush). Between two
    // programs runDirectAny copied the state to the context and filled a new one from it; what that round trip
    // changes is done by settle() instead, before the next program: the integer registers through 16 bits, R's
    // top bits, the status's 16 bits, vf0 and vi0, and the fields a fresh state has clear.
    VU1State s;bool ran=false;
    WOTM_VU0_FI void settle() {
        for(uint32_t i=1;i<16u;++i) s.vi[i]=static_cast<int16_t>(static_cast<uint16_t>(s.vi[i]));
        s.r=0x3F800000u|(s.r&0x007FFFFFu);
        s.status=static_cast<uint16_t>(s.status);
        s.vf[0][0]=s.vf[0][1]=s.vf[0][2]=0.0f;s.vf[0][3]=1.0f;s.vi[0]=0;
        s.cycles=0;s.ebit=s.haltAfterDelaySlot=s.stoppedByD=s.stoppedByT=s.branchPending=false;
        s.branchTarget=s.branchDelay=0;s.top=0;
    }
    WOTM_VU0_FI void run(uint32_t pc) {
        const int i=index[pc>>7];
        if(ran) settle();
        ran=true;
        if(lean::g_opFallback) {   // a risky instruction is redone on its own: nothing to go back to
            lean::kHotPrograms[i].fn(s,data);
            return;
        }
        // the state as it is, for the exact program should the lean one's guard trip; copied in line (as a
        // structure copy it was a call into the C runtime, 23,000 times a shot)
        alignas(32) uint8_t before[(sizeof(VU1State)+31u)&~size_t(31)];
        const uint8_t* const from=reinterpret_cast<const uint8_t*>(&s);
        size_t at=0;
        for(;at+32u<=sizeof(VU1State);at+=32u) _mm256_store_si256(reinterpret_cast<__m256i*>(before+at),_mm256_loadu_si256(reinterpret_cast<const __m256i*>(from+at)));
        for(;at<sizeof(VU1State);++at) before[at]=from[at];
        lean::g_bad=_mm_setzero_si128();
        lean::kHotPrograms[i].fn(s,data);
        if(!_mm_testz_si128(lean::g_bad,lean::g_bad)) {std::memcpy(&s,before,sizeof(VU1State));kHotPrograms[i].fn(s,data);}
    }
    // READ128 of the generated text. A strip in the scratchpad (0x70000000-0x70003FFF) is read in place, as
    // PS2Memory::read128 ends up reading it; any other address goes the way READ128 goes.
    WOTM_VU0_FI __m128i load(uint32_t address) {
        if((address&0xFFFFC00Fu)==0x70000000u) return _mm_loadu_si128(reinterpret_cast<const __m128i*>(scratch+(address&0x3FF0u)));
        uint8_t* const rdram=this->rdram;R5900Context* const ctx=this->ctx;PS2Runtime* const runtime=this->runtime;
        return READ128(address);
    }
    // Back to the context: after a program, everything as the copy back does it (the loop's later loads included);
    // with no program run, only the registers the loop itself loads, which is all the game's function would have
    // changed (tools/generate_hit_strip.py checks the list).
    void flush() {
        if(ran) storeToContext(s,ctx);
        else for(int i:{6,7,8,10,22,23,24}) ctx->vu0_vf[i]=_mm_loadu_ps(s.vf[i]);
    }
    WOTM_VU0_FI void sync() {if(const uint32_t pending=ctx->vu0_pending_start) {ctx->vu0_pending_start=0u;run(pending-1u);}}
    WOTM_VU0_FI void start(uint32_t pc) {sync();if(deferred) ctx->vu0_pending_start=pc+1u;else run(pc);}
    // true: the loop returns to the dispatcher and comes back later (a new HitStripCalls, filled from the context again)
    // The loop's back edges, where the game's function asks the scheduler whether to hand over (32 cycles charged
    // each). Asked once in eight here, with the eight's cycles charged together: the same emulated time, the
    // timers and the IOP moved in steps of 256 cycles (0.9 us of console time) instead of 32, and a hand-over up to
    // seven vertices later. What is still owed when the loop leaves is charged then (pay). TC3_HIT_STRIP_CHECK=1:
    // every back edge, as the game's function does.
    static inline const uint32_t every=[]{const char* v=std::getenv("TC3_HIT_STRIP_CHECK");return number(v)>0?static_cast<uint32_t>(number(v)):8u;}();
    uint32_t owed=0;
    WOTM_VU0_FI bool checkpoint() {
        if(++owed<every) return false;
        return pay();
    }
    bool pay() {
        if(!owed) return false;
        _mm_setcsr(csr);const bool due=runtime->eeCheckpointDue(32u*owed);_mm_setcsr(csr|0x6000u|lean::kLeanCsr);
        owed=0;
        return due;
    }
};
#include "../../generated/ee_native/tc3_hit_strip.inc"
const int g_hitStrip=[]{
    const char* v=std::getenv("TC3_HIT_STRIP");const int wanted=v?HitStripCalls::number(v):1;
    const char* direct=std::getenv("TC3_VU0_DIRECT");
    // the calls above are the direct path's: only where that is what the runtime would run
    return (direct&&HitStripCalls::number(direct)==1&&!std::getenv("TC3_VU0_PROFILE"))?wanted:0;}();
int hitStripMode() {return g_vu0DirectAll?g_hitStrip:0;}
bool hitStripRun(uint8_t* rdram,R5900Context* ctx,PS2Runtime* runtime,const uint8_t* code,uint8_t* data,uint64_t generation,const uint8_t* scratch) {
    if(!g_hitStrip||!g_vu0DirectAll||ctx->vu0_pending_start) return false;
    if(ctx->pc!=0x105750u&&ctx->pc!=0x1057d0u&&ctx->pc!=0x1057d4u) return false;
    if(!code||!data||!scratch) return false;
    static uint64_t oldGeneration=~0ull;static const uint8_t* oldCode=nullptr;static int found[5];static bool usable=false;
    if(generation!=oldGeneration||code!=oldCode) {
        oldGeneration=generation;oldCode=code;usable=true;
        constexpr size_t kCount=sizeof(kHotPrograms)/sizeof(kHotPrograms[0]);
        for(int k=0;k<5;++k) {
            found[k]=-1;
            // as runDirectAny picks: the first program at that entry whose code is the loaded one
            for(size_t i=0;i<kCount&&found[k]<0;++i) {
                const HotProgram& p=kHotPrograms[i];
                if(p.pc==static_cast<uint32_t>(k)*0x80u&&p.start+p.length<=PS2_VU0_CODE_SIZE&&hash(code+p.start,p.length)==p.hash) found[k]=static_cast<int>(i);
            }
            // entry 0's first image belongs to runDirect0 / the hand-written path; a program over the budget to the usual path
            if(found[k]<0||found[k]==0||kHotPrograms[found[k]].cycles>4096u) usable=false;
        }
    }
    if(!usable) return false;
    HitStripCalls vu(rdram,ctx,data,runtime,found,scratch);
    hitStripBody(rdram,ctx,runtime,vu);
#if defined(PS2_GUEST_CODE)
    vu.finish();
#endif
    return true;
}
}
#if defined(PS2_GUEST_CODE)
// the game-code DLL: the executable's tc3HitStrip calls these (registered below)
#define TC3_HIT_STRIP_REGISTER 1
#else
int tc3HitStripMode() {return hitStripMode();}
bool tc3HitStrip(uint8_t* rdram,R5900Context* ctx,PS2Runtime* runtime) {
    PS2Memory& memory=runtime->memory();
    return hitStripRun(rdram,ctx,runtime,memory.getVU0Code(),memory.getVU0Data(),memory.getVU0CodeGeneration(),memory.getScratchpad());
}
#endif
namespace {
#else
}
#if !defined(PS2_GUEST_CODE)
int tc3HitStripMode() {return 0;}
bool tc3HitStrip(uint8_t*,R5900Context*,PS2Runtime*) {return false;}
#endif
namespace {
#endif
#else
bool runDirect0(R5900Context*,uint8_t*,const uint8_t*,uint32_t,uint64_t) {return false;}
bool runHot(VU1State&,uint8_t*,const uint8_t*,uint32_t,uint64_t,uint32_t,uint32_t) {return false;}
bool runDirectAny(R5900Context*,uint8_t*,const uint8_t*,uint32_t,uint64_t,uint32_t) {return false;}
}
#if defined(PS2X_SPLIT_GAME)
// the executable of the split build: the loop is in the game-code DLL, if that has one (see hitStripRun)
extern PS2_HOST_DATA int (*g_tc3Vu0HitStripMode)();
extern PS2_HOST_DATA bool (*g_tc3Vu0HitStrip)(uint8_t*,R5900Context*,PS2Runtime*,const uint8_t*,uint8_t*,uint64_t,const uint8_t*);
int tc3HitStripMode() {return g_tc3Vu0HitStripMode&&g_tc3Vu0HitStrip?g_tc3Vu0HitStripMode():0;}
bool tc3HitStrip(uint8_t* rdram,R5900Context* ctx,PS2Runtime* runtime) {
    if(!g_tc3Vu0HitStrip) return false;
    PS2Memory& memory=runtime->memory();
    return g_tc3Vu0HitStrip(rdram,ctx,runtime,memory.getVU0Code(),memory.getVU0Data(),memory.getVU0CodeGeneration(),memory.getScratchpad());
}
#else
int tc3HitStripMode() {return 0;}
bool tc3HitStrip(uint8_t*,R5900Context*,PS2Runtime*) {return false;}
#endif
namespace {
#endif
}
#if defined(TC3_HIT_STRIP_REGISTER)
extern PS2_HOST_DATA int (*g_tc3Vu0HitStripMode)();
extern PS2_HOST_DATA bool (*g_tc3Vu0HitStrip)(uint8_t*,R5900Context*,PS2Runtime*,const uint8_t*,uint8_t*,uint64_t,const uint8_t*);
namespace {struct RegisterHitStrip {RegisterHitStrip(){g_tc3Vu0HitStripMode=&hitStripMode;g_tc3Vu0HitStrip=&hitStripRun;}} registeredHitStrip;}
#endif
extern PS2_HOST_DATA bool (*g_tc3Vu0Native)(VU1State&,uint8_t*,const uint8_t*,uint32_t,uint64_t,uint32_t,uint32_t);
extern PS2_HOST_DATA bool (*g_tc3Vu0Direct)(R5900Context*,uint8_t*,const uint8_t*,uint32_t,uint64_t);
extern PS2_HOST_DATA bool (*g_tc3Vu0DirectAny)(R5900Context*,uint8_t*,const uint8_t*,uint32_t,uint64_t,uint32_t);
namespace {struct Register {Register(){g_tc3Vu0Native=&runHot;g_tc3Vu0Direct=&runDirect0;g_tc3Vu0DirectAny=&runDirectAny;}} registered;}
