// [tc2] Hand-written native version of Time Crisis II's main lit-vertex VU1 program ("program 30" of
// tools/generate_vu1.py, 71 instruction pairs at VU address 0; the generator wires this in only when the program's
// bytes have the SHA-1 this file was written against, P30_NATIVE_SHA1 in third_party/vu1_codegen/vu1_recomp.py).
// Switch: TC3_VU1_P30_NATIVE=1, on top of the lean variant (TC3_VU1_THROUGHPUT=2).
// Measured before (replayed outdoor chains, 2026-11-17): 6,300 batches a frame, 4.8 ms of a 16-18 ms frame.
//
// What the program does, per batch (entered at 0x228 or 0x1e0, which branch to 0xa0):
//   data[top]               header qword: copied to data[top+256]; its low 16 bits AND vi7 = vertex count
//   data[top+1+4k .. +4]    vertex k: position (w's low 16 bits: a flag), normal, texture (s, t, 1), colour
//   vf1-vf4    A: position -> screen        vf5-vf8   N: normal -> light terms (w from the normal)
//   vf9-vf12   L: light terms -> colour     vf13-vf16 B: position -> clip space
//   per vertex:  screen = A * position; q = 1 / screen.w; xyz = FTOI4(screen * q); st = texture * q
//                light = max(N * normal, 0); colour = FTOI0(min(L * light * vertex colour, 255))
//                CLIP(B * position) shifts six flags into the clip register (FCSET all ones first); "flagged" = any
//                of the last three vertices' flags; if flagged differs from the position's w flag the vertex is
//                written with the "no kick" bit (xyz word 3 = vi6)
//   output       data[top+256]: header, then per vertex: st, colour, xyz; XGKICK sends it
// The original is software-pipelined: each pass (24 pairs, 0x108 .. 0x1c0) finishes vertex k and starts k+1.
// This file does everything up to the head of the LAST pass natively, with the generated code's arithmetic helpers
// in the same order, leaves every register as the original would have it there, and the generated code runs the
// last pass (its divide, CLIP, XGKICK and program end go through the runtime as usual). TC3_VU1_VERIFY compares
// registers, VU memory, cycles and packets with the exact interpreter for every call.
// Anything unusual (a count outside 2..kMaxCount, buffers that would wrap, a zero w, something in a pipeline, too
// little cycle budget) is left to the generated code untouched: the function changes nothing.
#pragma STDC FP_CONTRACT OFF // the VU rounds product and sum separately
#include "runtime/ps2_vu1_compiled.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace
{
    // the input (4 qwords a vertex, one vertex read past the end) stays below the output at top+256
    constexpr int32_t kMaxCount = 60;

    enum Reason { kNative, kState, kCount, kBudget, kZeroW, kReasons };
    thread_local uint64_t g_calls[kReasons]{}, g_vertices = 0; // a thread's own: several VU1 units may run (tc2Vif1RunParallel)
    bool note(Reason reason)
    {
        ++g_calls[reason];
        uint64_t total = 0;
        for (uint64_t n : g_calls)
            total += n;
        if ((total & 0xFFFFFu) == 0u)
            std::fprintf(stderr, "[tc2:p30] native %llu batches (%llu vertices); left to the original: state %llu, count %llu, budget %llu, zero w %llu\n",
                         static_cast<unsigned long long>(g_calls[kNative]), static_cast<unsigned long long>(g_vertices),
                         static_cast<unsigned long long>(g_calls[kState]), static_cast<unsigned long long>(g_calls[kCount]),
                         static_cast<unsigned long long>(g_calls[kBudget]), static_cast<unsigned long long>(g_calls[kZeroW]));
        return reason == kNative;
    }

    // MULAx, MADDAy, MADDAz, MADDw as the generated code writes them; *partial = ACC after MADDAz
    VU1_FORCEINLINE vu1v::V transform(vu1v::V r0, vu1v::V r1, vu1v::V r2, vu1v::V r3, vu1v::V x, vu1v::V y, vu1v::V z,
                                      vu1v::V w, vu1v::V *partial)
    {
        vu1v::V acc = vu1v::operand(vu1v::mul(r0, x));
        acc = vu1v::fused<0xfu, false>(vu1v::operand(acc), r1, y);
        acc = vu1v::fused<0xfu, false>(vu1v::operand(acc), r2, z);
        if (partial)
            *partial = acc;
        return vu1v::fused<0xfu, false>(vu1v::operand(acc), r3, w);
    }
    VU1_FORCEINLINE vu1v::V lane(const float *v, int i) { return vu1v::splat(vu1fast::operand(v[i])); }

    // [tc2] Two vertices at a time (2026-11-18; TC2_P30_PAIRS=0 = one at a time): the same operations as transform()
    // on 256-bit registers, one vertex in each half. Lane by lane the arithmetic is the 128-bit code's (separate
    // multiply and add, the same operand rule); when any lane needs the exact multiply-add rule, each half goes
    // through vu1v::fused itself. (As Time Crisis 3's program 31, TC3_VU1_P31_PAIRS.)
    VU1_FORCEINLINE __m256 operand8(__m256 value)
    {
        const __m256i bits = _mm256_castps_si256(value);
        const __m256i exponentMask = _mm256_set1_epi32(0x7F800000);
        const __m256i exponent = _mm256_and_si256(bits, exponentMask);
        const __m256i sign = _mm256_and_si256(bits, _mm256_set1_epi32(static_cast<int>(0x80000000u)));
        __m256i out = _mm256_blendv_epi8(bits, sign, _mm256_cmpeq_epi32(exponent, _mm256_setzero_si256()));
        out = _mm256_blendv_epi8(out, _mm256_or_si256(sign, _mm256_set1_epi32(0x7F7FFFFF)), _mm256_cmpeq_epi32(exponent, exponentMask));
        return _mm256_castsi256_ps(out);
    }

    VU1_FORCEINLINE __m256 fused8(__m256 c, __m256 a, __m256 b)
    {
        const __m256 product = _mm256_mul_ps(a, b);
        const __m256 value = _mm256_add_ps(c, product);
        const __m256 sign = _mm256_set1_ps(-0.0f);
        const __m256 magnitude = _mm256_andnot_ps(sign, value);
        const __m256 inRange = _mm256_and_ps(_mm256_and_ps(_mm256_cmp_ps(magnitude, _mm256_set1_ps(0x1p-100f), _CMP_GE_OQ),
                                                           _mm256_cmp_ps(magnitude, _mm256_set1_ps(0x1p126f), _CMP_LE_OQ)),
                                             _mm256_cmp_ps(_mm256_andnot_ps(sign, product),
                                                           _mm256_mul_ps(magnitude, _mm256_set1_ps(0x1p20f)), _CMP_LE_OQ));
        const __m256 zeroOperand = _mm256_or_ps(_mm256_cmp_ps(a, _mm256_setzero_ps(), _CMP_EQ_OQ),
                                                _mm256_cmp_ps(b, _mm256_setzero_ps(), _CMP_EQ_OQ));
        if (_mm256_movemask_ps(_mm256_or_ps(inRange, zeroOperand)) == 0xFF)
            return value;
        const vu1v::V low = vu1v::fused<0xfu, false>(_mm256_castps256_ps128(c), _mm256_castps256_ps128(a), _mm256_castps256_ps128(b));
        const vu1v::V high = vu1v::fused<0xfu, false>(_mm256_extractf128_ps(c, 1), _mm256_extractf128_ps(a, 1), _mm256_extractf128_ps(b, 1));
        return _mm256_set_m128(high, low);
    }

    VU1_FORCEINLINE __m256 transform8(__m256 r0, __m256 r1, __m256 r2, __m256 r3, __m256 x, __m256 y, __m256 z, __m256 w,
                                      __m256 *partial)
    {
        __m256 acc = operand8(_mm256_mul_ps(r0, x));
        acc = fused8(operand8(acc), r1, y);
        acc = fused8(operand8(acc), r2, z);
        if (partial)
            *partial = acc;
        return fused8(operand8(acc), r3, w);
    }
    VU1_FORCEINLINE __m256 wide(vu1v::V v) { return _mm256_set_m128(v, v); }
    // the low half (vertex k) or the high half (vertex k + 1) stored as one row
    VU1_FORCEINLINE void storeHalf(float *row, __m256 v, int half)
    {
        _mm_store_ps(row, half == 0 ? _mm256_castps256_ps128(v) : _mm256_extractf128_ps(v, 1));
    }
}

// 0: nothing was touched. 1: the unit was advanced to the head of the batch's last pass (pc 0x108); in both cases
// the caller then runs the generated code from s.pc. 2 (TC3_VU1_P30_NATIVE=2, 2026-11-17): the whole batch is
// done, the last pass, its XGKICK and the program's end included, and the caller reports the program as ended.
// The last pass in the original also starts a vertex that is not there (it reads the two rows after the batch's
// data and transforms them); the registers it leaves are the head-of-pass registers for that vertex, so the same
// code makes them. It needs TC3_VU1_XGKICK_IMMEDIATE=1 (the packet is sent at the XGKICK, nothing stays in flight).
PS2_HOST_API int tc2P30Batch(VU1Interpreter &vu, uint64_t budgetEnd, uint64_t &pairsRun)
{
    static const int mode = [] {
        const char *v = std::getenv("TC3_VU1_P30_NATIVE");
        const char *kick = std::getenv("TC3_VU1_XGKICK_IMMEDIATE");
        const int enabled = !v ? 0 : v[0] == '1' ? 1 : v[0] == '2' ? ((kick && kick[0] == '1') ? 2 : 1) : 0;
        if (enabled)
            std::fprintf(stderr, "[tc2:vu1] program 30 native batch loop enabled%s\n", enabled == 2 ? " (whole batch)" : "");
        return enabled;
    }();
    if (!mode)
        return false;
    const bool whole = mode == 2;
    VU1State &s = Vu1Compiled::state(vu);
    if (s.pc != 0x228u && s.pc != 0x1e0u)
        return false; // the setup entry, or a batch resumed part-way
    uint8_t *const data = Vu1Compiled::vuData(vu);
    if (s.branchPending || s.ebit || s.haltAfterDelaySlot || Vu1Compiled::stopRequested(vu) || !Vu1Compiled::pipelinesIdle(vu) || !data)
        return note(kState);
    const auto at = [data](uint32_t qword) { return data + ((qword & 0x3FFu) << 4); };

    const uint32_t top = s.top & 0x3FFu; // XTOP in the branch's delay slot
    uint32_t headerWord = 0;
    std::memcpy(&headerWord, at(top), 4);
    const int32_t vi8 = static_cast<int32_t>(static_cast<int16_t>(headerWord & 0xFFFFu)); // ILW
    const int32_t count = vi8 & s.vi[7];                                                 // IAND -> vi5
    if (count < 2 || count > kMaxCount)
        return note(kCount);
    if (top + 4u * static_cast<uint32_t>(count) + 7u > 0x400u || top + 257u + 3u * static_cast<uint32_t>(count) > 0x400u)
        return note(kCount); // a buffer that would wrap round VU memory: left to the original
    uint64_t &cycle = Vu1Compiled::cycle(vu);
    // `last`: the vertex whose pass the unit stands at the head of when this returns - the batch's last vertex, or
    // (whole batch) the one after it, which is not there. Vertices 0 .. last-1 are finished here.
    const int32_t last = whole ? count : count - 1;
    // B and its delay slot (2), 0xa0 .. 0x100 (13), 24 a pass; then (whole batch) XGKICK, the E pair and its delay slot
    const uint64_t nativePairs = 15u + 24u * static_cast<uint64_t>(last);
    if (cycle + 15u + 24u * static_cast<uint64_t>(count) + 3u + 16u >= budgetEnd)
        return note(kBudget);

    // [tc2] objects on several threads (VU1Interpreter::Tc2Track): what this reads and writes of VU memory, and the
    // clip register, which the batch sets whole (FCSET) before its first test
    vu.tc2ReadRange(top * 16u, (4u * static_cast<uint32_t>(last) + 3u) * 16u);
    vu.tc2WroteRange((top + 256u) * 16u, (1u + 3u * static_cast<uint32_t>(last)) * 16u);
    vu.m_tc2.clipN = 4;

    const auto row = [&s](int r) { return vu1v::operand(vu1v::load(s.vf[r])); };
    const vu1v::V a0 = row(1), a1 = row(2), a2 = row(3), a3 = row(4);
    const vu1v::V n0 = row(5), n1 = row(6), n2 = row(7), n3 = row(8);
    const vu1v::V l0 = row(9), l1 = row(10), l2 = row(11), l3 = row(12);
    const vu1v::V b0 = row(13), b1 = row(14), b2 = row(15), b3 = row(16);
    const vu1v::V one = vu1v::splat(vu1fast::operand(s.vf[0][3]));
    const vu1v::V zero = vu1v::splat(vu1fast::operand(s.vf[0][0]));
    const float divNum = vu1fast::operand(s.vf[0][3]);
    const float iValue = vu1fast::fromBits(0x437f0000u); // LOI 255
    const vu1v::V iv = vu1v::splat(vu1fast::operand(iValue));
    const auto position = [&](int32_t k) { return reinterpret_cast<const float *>(at(top + 1u + 4u * static_cast<uint32_t>(k))); };
    const auto normal = [&](int32_t k) { return reinterpret_cast<const float *>(at(top + 2u + 4u * static_cast<uint32_t>(k))); };

    // Pass 1, nothing written yet: screen (A * position, with ACC after MADDAz) and the clamped light terms for
    // vertices 0 .. last, q for 0 .. last-1 (the last divide is the generated code's).
    alignas(16) float screen[kMaxCount + 1][4], light[kMaxCount + 1][4], partial[4];
    float q[kMaxCount + 1];
    // pairs: pass 1 also makes the clip-space position (B * position) and the lit colour (L * light) of every vertex,
    // which pass 2 makes one at a time otherwise (the same values: nothing in between changes them)
    static const bool pairs = [] { const char *v = std::getenv("TC2_P30_PAIRS"); return !(v && v[0] == '0'); }();
    alignas(16) float clipPos[kMaxCount + 1][4], lit[kMaxCount + 1][4];
    if (pairs)
    {
        const __m256 a0w = wide(a0), a1w = wide(a1), a2w = wide(a2), a3w = wide(a3);
        const __m256 n0w = wide(n0), n1w = wide(n1), n2w = wide(n2), n3w = wide(n3);
        const __m256 l0w = wide(l0), l1w = wide(l1), l2w = wide(l2), l3w = wide(l3);
        const __m256 b0w = wide(b0), b1w = wide(b1), b2w = wide(b2), b3w = wide(b3);
        const __m256 onew = wide(one), zerow = wide(zero);
        for (int32_t k = 0; k <= last; k += 2)
        {
            const int32_t second = k + 1 <= last ? k + 1 : k; // an odd one out: both halves hold it
            // each lane as vu1fast::operand() of that component, as lane() makes them
            const __m256 p = _mm256_set_m128(vu1v::operand(vu1v::load(position(second))), vu1v::operand(vu1v::load(position(k))));
            const __m256 n = _mm256_set_m128(vu1v::operand(vu1v::load(normal(second))), vu1v::operand(vu1v::load(normal(k))));
            const __m256 x = _mm256_shuffle_ps(p, p, 0x00), y = _mm256_shuffle_ps(p, p, 0x55), z = _mm256_shuffle_ps(p, p, 0xAA);
            __m256 acc;
            const __m256 t = transform8(a0w, a1w, a2w, a3w, x, y, z, onew, &acc);
            const __m256 lt = _mm256_max_ps(operand8(transform8(n0w, n1w, n2w, n3w, _mm256_shuffle_ps(n, n, 0x00), _mm256_shuffle_ps(n, n, 0x55),
                                                                _mm256_shuffle_ps(n, n, 0xAA), _mm256_shuffle_ps(n, n, 0xFF), nullptr)),
                                            zerow);
            const __m256 c = transform8(b0w, b1w, b2w, b3w, x, y, z, onew, nullptr);
            const __m256 lo = operand8(lt);
            const __m256 colourPair = transform8(l0w, l1w, l2w, l3w, _mm256_shuffle_ps(lo, lo, 0x00), _mm256_shuffle_ps(lo, lo, 0x55),
                                                 _mm256_shuffle_ps(lo, lo, 0xAA), _mm256_shuffle_ps(lo, lo, 0xFF), nullptr);
            for (int half = 0; half < 2; ++half)
            {
                const int32_t index = half == 0 ? k : second;
                if (half == 1 && second == k)
                    break;
                storeHalf(screen[index], t, half);
                storeHalf(light[index], lt, half);
                storeHalf(clipPos[index], c, half);
                storeHalf(lit[index], colourPair, half);
                if (index == last)
                    storeHalf(partial, acc, half);
                else
                {
                    const float den = vu1fast::operand(screen[index][3]); // DIV Q, vf0w, vf18w
                    if (den == 0.0f)
                        return note(kZeroW);
                    q[index] = vu1fast::result(divNum / den);
                }
            }
        }
    }
    else
    for (int32_t k = 0; k <= last; ++k)
    {
        const float *p = position(k), *n = normal(k);
        vu1v::V acc;
        _mm_store_ps(screen[k], transform(a0, a1, a2, a3, lane(p, 0), lane(p, 1), lane(p, 2), one, &acc));
        if (k == last)
            _mm_store_ps(partial, acc);
        _mm_store_ps(light[k], vu1v::max(vu1v::operand(transform(n0, n1, n2, n3, lane(n, 0), lane(n, 1), lane(n, 2), lane(n, 3), nullptr)), zero));
        if (k < last)
        {
            const float den = vu1fast::operand(screen[k][3]); // DIV Q, vf0w, vf18w
            if (den == 0.0f)
                return note(kZeroW); // the divide flags and the +-max result: the generated code does that batch
            q[k] = vu1fast::result(divNum / den);
        }
    }

    // Pass 2: the header, then vertices 0 .. last-1.
    const uint32_t out = top + 256u;
    std::memcpy(at(out), at(top), 16); // SQ vf23
    const uint32_t noKick = static_cast<uint32_t>(static_cast<uint16_t>(s.vi[6] & 0xFFFF));
    uint32_t clip = 0xFFFFFFu; // FCSET
    int32_t flagged = s.vi[1], flag = s.vi[9];
    vu1v::V st = vu1v::load(s.vf[20]), colour = vu1v::load(s.vf[21]);
    for (int32_t k = 0; k < last; ++k)
    {
        const float *p = position(k);
        uint32_t wWord;
        std::memcpy(&wWord, reinterpret_cast<const uint8_t *>(p) + 12, 4);
        flag = static_cast<int32_t>(static_cast<int16_t>(wWord & 0xFFFFu));                                   // ILW vi9
        if (!pairs)
        {
            _mm_store_ps(clipPos[k], transform(b0, b1, b2, b3, lane(p, 0), lane(p, 1), lane(p, 2), one, nullptr)); // vf17
            _mm_store_ps(lit[k], transform(l0, l1, l2, l3, lane(light[k], 0), lane(light[k], 1), lane(light[k], 2), lane(light[k], 3), nullptr));
        }
        const vu1v::V qv = vu1v::splat(vu1fast::operand(q[k]));
        const uint8_t *const tex = at(top + 3u + 4u * static_cast<uint32_t>(k));
        const uint8_t *const vertexColour = at(top + 4u + 4u * static_cast<uint32_t>(k));
        clip = ((clip << 6) | (vu1fast::clipFlags(clipPos[k], clipPos[k]) & 0x3Fu)) & 0xFFFFFFu;              // CLIP
        const vu1v::V scaled = vu1v::operand(vu1v::mul(vu1v::operand(_mm_load_ps(screen[k])), qv));           // MULq vf18
        st = vu1v::operand(vu1v::mul(vu1v::operand(vu1v::loadBytes(tex)), qv));                               // MULq vf20
        const vu1v::V shaded = vu1v::operand(vu1v::mul(vu1v::operand(_mm_load_ps(lit[k])), vu1v::operand(vu1v::loadBytes(vertexColour)))); // MUL vf22
        const vu1v::V xyz = vu1v::floatToInt(vu1v::operand(scaled), 16.0f);                                   // FTOI4
        flagged = (clip & 0x3FFFFu) != 0u ? 1 : 0;                                                            // FCAND vi1
        colour = vu1v::floatToInt(vu1v::operand(vu1v::min(vu1v::operand(shaded), iv)), 1.0f);                // MINIi, FTOI0
        const uint32_t o = out + 1u + 3u * static_cast<uint32_t>(k);
        _mm_storeu_ps(reinterpret_cast<float *>(at(o)), st);
        _mm_storeu_ps(reinterpret_cast<float *>(at(o + 1u)), colour);
        _mm_storeu_ps(reinterpret_cast<float *>(at(o + 2u)), xyz);
        if (flag != flagged)
            std::memcpy(at(o + 2u) + 12, &noKick, 4); // ISW (IBEQ vi9, vi1 not taken)
    }

    // The registers at the head of the last pass (0x108), as the original leaves them.
    std::memcpy(s.vf[17], position(last), 16);
    _mm_storeu_ps(s.vf[18], _mm_load_ps(screen[last]));
    std::memcpy(s.vf[19], normal(last), 16);
    _mm_storeu_ps(s.vf[20], st);
    _mm_storeu_ps(s.vf[21], colour);
    _mm_storeu_ps(s.vf[22], _mm_load_ps(light[last]));
    std::memcpy(s.vf[23], at(top), 16);
    _mm_storeu_ps(s.acc, _mm_load_ps(partial));
    Vu1Compiled::clampDirty(vu) |= (0x7Full << 17) | (1ull << 32); // the clamped copies of what was just written
    s.q = q[last - 1];
    s.i = iValue;
    s.clip = clip;
    Vu1Compiled::workingClip(vu) = clip;
    s.vi[1] = flagged;
    s.vi[2] = static_cast<int16_t>(static_cast<int32_t>(top) + 2 + 4 * last);
    s.vi[3] = static_cast<int16_t>(static_cast<int32_t>(top) + 257 + 3 * last);
    s.vi[4] = static_cast<int16_t>(static_cast<int32_t>(top) + 256);
    s.vi[5] = count - last;
    s.vi[8] = vi8;
    s.vi[9] = flag;
    Vu1Compiled::branchBackupValid(vu) = false;
    s.pc = 0x108u;
    cycle += nativePairs;
    pairsRun += nativePairs;
    g_vertices += static_cast<uint64_t>(last);
    note(kNative);
    if (!whole)
        return 1;
    // The end of the last pass: the loop's branch is not taken (its delay slot has run: it is part of the pass),
    // XGKICK vi4 sends the packet at top+256, then the E pair and its delay slot. The pass left by 0x1c8 or, if the
    // last vertex's flag matched (the IBEQ at 0x198 taken), by 0x210: the batch after this one starts at the B
    // after it (0x1e0 or 0x228).
    s.pc = flag == flagged ? 0x210u : 0x1c8u;
    Vu1Compiled::startXgkick(vu, static_cast<uint32_t>(static_cast<uint16_t>(s.vi[4])));
    s.pc += 0x18u;
    s.ebit = true;
    cycle += 3u;
    pairsRun += 3u;
    return 2;
}

// For VU1Interpreter::tc3RunDirect (TC3_VU1_DIRECT=1): a batch entered without the VU1 loop around it. true = the
// program has ended. (false after a part-done batch is fine too: the loop then carries on from where the unit is.)
PS2_HOST_API bool tc2P30Direct(VU1Interpreter &vu, uint64_t budgetEnd, uint64_t &pairsRun)
{
    return tc2P30Batch(vu, budgetEnd, pairsRun) == 2;
}
