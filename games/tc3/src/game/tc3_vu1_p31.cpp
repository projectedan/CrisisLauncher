// Hand-written native version of TC3's main VU1 geometry program ("program 31" of tools/generate_vu1.py; the
// generator only wires this in when the program's bytes have the hash this file was written against).
// Switch: TC3_VU1_P31_NATIVE=1, on top of the lean variant (TC3_VU1_THROUGHPUT=2, TC3_VU1_XGKICK_IMMEDIATE=1).
//
// What the program does, per batch (entered at 0x168 or 0x1b8, which branch back to 0x58):
//   data[top]            header qword: copied to the output; its low 16 bits AND vi7 (0x7fff) = vertex count
//   data[top+1+3k ..]    vertex k: position, texture coordinates (s, t, 1), colour
//   vf1-vf4, vf13-vf16   two 4x4 matrices loaded by the program's setup entry (0x000): A gives the screen
//                        position, B the clip-space position
//   for every vertex:    T = A * position;  q = 1 / T.w;  xyz = FTOI4(T * q);  st = texture * q;
//                        CLIP(B * position) shifts six flags into the clip register (set to all ones by FCSET at
//                        the start); if any of the last three vertices' flags is set, the vertex is written with
//                        the "no kick" bit (word 3 = 0x8000), which also suppresses a strip's first two vertices
//   output               data[top+256]: header, then per vertex: st, colour, xyz; XGKICK sends it
// The original is software-pipelined: each loop pass (13 instruction pairs) finishes vertex k while starting
// k+1 and k+2, so it also half-computes two vertices past the end of the batch, and those leftovers are what its
// registers hold when it ends. This file computes the whole batch directly, with the same arithmetic helpers in
// the same order as the generated code, sets the registers to those leftovers, and issues the last divide, the
// last CLIP and the XGKICK through the runtime at the cycles the original issues them. TC3_VU1_VERIFY compares
// registers, VU memory and packets with the original for every call.
// Anything unusual (a count outside 2..80, a zero w, something still in a pipeline, too little cycle budget) is
// left to the generated code untouched: the function returns false having changed nothing.
// (First version, kept in logs/before-p31-finish: all but the last pass here, the rest in the generated code.)
#pragma STDC FP_CONTRACT OFF // the VU rounds product and sum separately
#include "runtime/ps2_vu1_compiled.h"
#include "runtime/ps2_memory.h" // t_tc2Vif1Context

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace
{
    constexpr int32_t kMaxCount = 80; // inputs (two vertices past the end included) stay below top+256, the output

    // How often the native path ran and why it did not (one VU1 runs at a time, so plain counters).
    enum Reason { kNative, kState, kCount, kBudget, kZeroW, kReasons };
    uint64_t g_calls[kReasons]{}, g_vertices = 0;
    VU1_FORCEINLINE bool note(Reason reason)
    {
        ++g_calls[reason];
        uint64_t total = 0;
        for (uint64_t n : g_calls)
            total += n;
        if ((total & 0xFFFFFu) == 0u)
            std::fprintf(stderr, "[tc3:p31] native %llu batches (%llu vertices); left to the original: state %llu, count %llu, budget %llu, zero w %llu\n",
                         static_cast<unsigned long long>(g_calls[kNative]), static_cast<unsigned long long>(g_vertices),
                         static_cast<unsigned long long>(g_calls[kState]), static_cast<unsigned long long>(g_calls[kCount]),
                         static_cast<unsigned long long>(g_calls[kBudget]), static_cast<unsigned long long>(g_calls[kZeroW]));
        return reason == kNative;
    }

    VU1_FORCEINLINE vu1v::V transform(vu1v::V r0, vu1v::V r1, vu1v::V r2, vu1v::V r3, vu1v::V x, vu1v::V y, vu1v::V z,
                                      vu1v::V one, vu1v::V *partial)
    {
        // MULAx, MADDAy, MADDAz, MADDw as the generated code writes them
        vu1v::V acc = vu1v::operand(vu1v::mul(r0, x));
        acc = vu1v::fused<0xfu, false>(vu1v::operand(acc), r1, y);
        acc = vu1v::fused<0xfu, false>(vu1v::operand(acc), r2, z);
        if (partial)
            *partial = acc;
        return vu1v::fused<0xfu, false>(vu1v::operand(acc), r3, one);
    }
    // Two vertices at a time (TC3_VU1_P31_PAIRS=1): the same operations as transform() on 256-bit registers, one
    // vertex in each half. Lane by lane the arithmetic is the 128-bit code's (separate multiply and add, the same
    // operand rule); when any lane needs the exact multiply-add rule, each half goes through vu1v::fused itself.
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

    VU1_FORCEINLINE __m256 transform8(__m256 r0, __m256 r1, __m256 r2, __m256 r3, __m256 x, __m256 y, __m256 z, __m256 one, __m256 *partial)
    {
        __m256 acc = operand8(_mm256_mul_ps(r0, x));
        acc = fused8(operand8(acc), r1, y);
        acc = fused8(operand8(acc), r2, z);
        if (partial)
            *partial = acc;
        return fused8(operand8(acc), r3, one);
    }
}

// true: the batch was run to its end (the caller reports the program as ended); false: nothing was touched.
PS2_HOST_API bool tc3P31Batch(VU1Interpreter &vu, uint64_t budgetEnd, uint64_t &pairsRun)
{
    // [tc2] Not on a helper thread's own unit (Time Crisis II's threaded drawing, t_tc2Vif1Context): this batch keeps
    // plain counters and does not tell the helpers' checks what it reads and writes; the generated code runs there.
    if (t_tc2Vif1Context)
        return false;
    VU1State &s = Vu1Compiled::state(vu);
    if (s.pc != 0x168u && s.pc != 0x1b8u)
        return false; // the setup entry, or a batch resumed part-way
    uint8_t *const data = Vu1Compiled::vuData(vu);
    if (s.branchPending || s.ebit || s.haltAfterDelaySlot || Vu1Compiled::stopRequested(vu) || !Vu1Compiled::pipelinesIdle(vu) || !data)
        return note(kState);
    const auto at = [data](uint32_t qword) { return data + ((qword & 0x3FFu) << 4); };

    const uint32_t top = s.top & 0x3FFu;
    float header[4];
    std::memcpy(header, at(top), 16);
    uint32_t headerWord = 0;
    std::memcpy(&headerWord, header, 4);
    const int32_t vi7 = s.vi[7];
    const int32_t vi8 = static_cast<int32_t>(static_cast<int16_t>(headerWord & 0xFFFFu)); // ILW
    const int32_t count = vi8 & vi7;                                                     // IAND -> vi5
    if (count < 2 || count > kMaxCount)
        return note(kCount);
    uint64_t &cycle = Vu1Compiled::cycle(vu);
    const uint64_t entryCycle = cycle;
    if (entryCycle + 20u + 13u * static_cast<uint64_t>(count) + 32u >= budgetEnd)
        return note(kBudget);
    const int32_t last = count - 1;

    // Matrix rows and the constant 1 (vf0.w), as the program reads them: normalised operands.
    const vu1v::V a0 = vu1v::operand(vu1v::load(s.vf[1])), a1 = vu1v::operand(vu1v::load(s.vf[2])),
                  a2 = vu1v::operand(vu1v::load(s.vf[3])), a3 = vu1v::operand(vu1v::load(s.vf[4]));
    const vu1v::V b0 = vu1v::operand(vu1v::load(s.vf[13])), b1 = vu1v::operand(vu1v::load(s.vf[14])),
                  b2 = vu1v::operand(vu1v::load(s.vf[15])), b3 = vu1v::operand(vu1v::load(s.vf[16]));
    const vu1v::V one = vu1v::splat(vu1fast::operand(s.vf[0][3]));
    const float divNum = vu1fast::operand(s.vf[0][3]);

    // Pass 1, nothing written yet. The program gets as far as: screen transform for vertices 0 .. last+2, clip
    // transform for 0 .. last+1, q for 0 .. last here (the divide for last+1 goes through the runtime below).
    alignas(16) float screen[kMaxCount + 2][4], clipPos[kMaxCount + 1][4], partial[4];
    float q[kMaxCount];
    static const bool pairs = [] { const char *v = std::getenv("TC3_VU1_P31_PAIRS"); return v && v[0] == '1'; }();
    if (pairs)
    {
        const auto wide = [](vu1v::V v) { return _mm256_set_m128(v, v); };
        const __m256 a0w = wide(a0), a1w = wide(a1), a2w = wide(a2), a3w = wide(a3);
        const __m256 b0w = wide(b0), b1w = wide(b1), b2w = wide(b2), b3w = wide(b3), onew = wide(one);
        for (int32_t k = 0; k <= last + 2; k += 2)
        {
            const int32_t second = k + 1 <= last + 2 ? k + 1 : k; // an odd one out: both halves hold it
            // each lane as vu1fast::operand() of that component; w is not used
            const vu1v::V p0 = vu1v::operand(vu1v::loadBytes(at(top + 1u + 3u * static_cast<uint32_t>(k))));
            const vu1v::V p1 = vu1v::operand(vu1v::loadBytes(at(top + 1u + 3u * static_cast<uint32_t>(second))));
            const __m256 p = _mm256_set_m128(p1, p0);
            const __m256 x = _mm256_shuffle_ps(p, p, 0x00), y = _mm256_shuffle_ps(p, p, 0x55), z = _mm256_shuffle_ps(p, p, 0xAA);
            __m256 acc;
            const __m256 t = transform8(a0w, a1w, a2w, a3w, x, y, z, onew, &acc);
            const __m256 c = transform8(b0w, b1w, b2w, b3w, x, y, z, onew, nullptr);
            for (int half = 0; half < 2; ++half)
            {
                const int32_t index = half == 0 ? k : second;
                if (half == 1 && second == k)
                    break;
                _mm_store_ps(screen[index], half == 0 ? _mm256_castps256_ps128(t) : _mm256_extractf128_ps(t, 1));
                if (index == last + 2)
                    _mm_store_ps(partial, half == 0 ? _mm256_castps256_ps128(acc) : _mm256_extractf128_ps(acc, 1));
                else
                    _mm_store_ps(clipPos[index], half == 0 ? _mm256_castps256_ps128(c) : _mm256_extractf128_ps(c, 1));
                if (index <= last)
                {
                    const float den = vu1fast::operand(screen[index][3]); // DIV Q, vf0w, vf19w
                    if (den == 0.0f)
                        return note(kZeroW);
                    q[index] = vu1fast::result(divNum / den);
                }
            }
        }
    }
    else
    for (int32_t k = 0; k <= last + 2; ++k)
    {
        float position[4];
        std::memcpy(position, at(top + 1u + 3u * static_cast<uint32_t>(k)), 16);
        const vu1v::V x = vu1v::splat(vu1fast::operand(position[0])), y = vu1v::splat(vu1fast::operand(position[1])),
                      z = vu1v::splat(vu1fast::operand(position[2]));
        vu1v::V acc;
        _mm_store_ps(screen[k], transform(a0, a1, a2, a3, x, y, z, one, &acc));
        if (k == last + 2)
            _mm_store_ps(partial, acc);
        else
            _mm_store_ps(clipPos[k], transform(b0, b1, b2, b3, x, y, z, one, nullptr));
        if (k <= last)
        {
            const float den = vu1fast::operand(screen[k][3]); // DIV Q, vf0w, vf19w
            if (den == 0.0f)
                return note(kZeroW); // the divide flags and the +-max result: the generated code handles that batch
            q[k] = vu1fast::result(divNum / den);
        }
    }

    // Pass 2: the header, then every vertex.
    const uint32_t out = top + 256u;
    std::memcpy(at(out), header, 16);
    const int32_t vi2Start = static_cast<int16_t>(static_cast<int32_t>(top) + 1); // after LQI
    const int32_t vi4 = static_cast<int16_t>(vi2Start + 255);
    const int32_t vi6 = static_cast<int16_t>(vi7 + 1);
    const uint32_t noKick = static_cast<uint32_t>(static_cast<uint16_t>(vi6 & 0xFFFF));
    uint32_t clip = 0xFFFFFFu; // FCSET
    bool flagged = false;
    vu1v::V xyz = _mm_setzero_ps(), st = _mm_setzero_ps();
    for (int32_t k = 0; k <= last; ++k)
    {
        clip = ((clip << 6) | (vu1fast::clipFlags(clipPos[k], clipPos[k]) & 0x3Fu)) & 0xFFFFFFu; // CLIP
        flagged = (clip & 0x3FFFFu) != 0u;                                                       // FCAND
        const vu1v::V qv = vu1v::splat(vu1fast::operand(q[k]));
        // MAX vf20 = vf19 (both operands the same), MULq vf21 = vf20 * Q, FTOI4
        const vu1v::V position = vu1v::operand(vu1v::mul(vu1v::operand(vu1v::operand(_mm_load_ps(screen[k]))), qv));
        xyz = vu1v::floatToInt(vu1v::operand(position), 16.0f);
        // MULq vf23 = vf22 * Q
        st = vu1v::operand(vu1v::mul(vu1v::operand(vu1v::loadBytes(at(top + 2u + 3u * static_cast<uint32_t>(k)))), qv));
        const uint32_t o = out + 1u + 3u * static_cast<uint32_t>(k);
        _mm_storeu_ps(reinterpret_cast<float *>(at(o)), st);
        std::memcpy(at(o + 1u), at(top + 3u + 3u * static_cast<uint32_t>(k)), 16);
        _mm_storeu_ps(reinterpret_cast<float *>(at(o + 2u)), xyz);
        if (flagged)
            std::memcpy(at(o + 2u) + 12, &noKick, 4); // ISW: the register keeps the FTOI4 value
    }

    // The registers as the program leaves them.
    std::memcpy(s.vf[17], at(top + 1u + 3u * static_cast<uint32_t>(last + 2)), 16);
    std::memcpy(s.vf[18], s.vf[17], 16);
    std::memcpy(s.vf[19], screen[last + 2], 16);
    _mm_storeu_ps(s.vf[20], vu1v::operand(_mm_load_ps(screen[last + 1])));
    _mm_storeu_ps(s.vf[21], xyz);
    std::memcpy(s.vf[22], at(top + 2u + 3u * static_cast<uint32_t>(last + 1)), 16);
    _mm_storeu_ps(s.vf[23], st);
    std::memcpy(s.vf[24], at(top + 3u + 3u * static_cast<uint32_t>(last)), 16);
    std::memcpy(s.vf[25], clipPos[last + 1], 16);
    std::memcpy(s.vf[26], header, 16);
    Vu1Compiled::clampDirty(vu) = ~0ull; // [tc2-recomp] the clamped copies are not kept here
    std::memcpy(s.acc, partial, 16);
    s.q = q[last];
    s.clip = clip;
    Vu1Compiled::workingClip(vu) = clip;
    s.vi[1] = flagged ? 1 : 0;
    s.vi[2] = static_cast<int16_t>(vi2Start + 3 * count);
    s.vi[3] = static_cast<int16_t>(vi4 + 1 + 3 * count);
    s.vi[4] = vi4;
    s.vi[5] = count;
    s.vi[6] = vi6;
    s.vi[8] = vi8;
    s.vi[10] = static_cast<int16_t>(static_cast<int16_t>(static_cast<int16_t>(count + count) + count) + vi2Start);
    Vu1Compiled::branchBackupValid(vu) = false;

    // The end of the last pass through the runtime, at the original's cycles. Pairs run before that pass: B and its
    // delay slot (2), 0x58 .. 0xe0 (18), 13 a pass. In the pass: the divide is pair 2, CLIP pair 12, then XGKICK,
    // the E-bit pair and its delay slot.
    const uint64_t pass = entryCycle + 20u + 13u * static_cast<uint64_t>(last);
    cycle = pass + 2u;
    Vu1Compiled::div(vu, s.vf[0][3], screen[last + 1][3]);
    cycle = pass + 12u;
    Vu1Compiled::commit(vu); // Q
    Vu1Compiled::queueClip(vu, vu1fast::clipFlags(clipPos[last + 1], clipPos[last + 1]));
    cycle = pass + 13u;
    Vu1Compiled::startXgkick(vu, static_cast<uint32_t>(static_cast<uint16_t>(vi4)));
    cycle = pass + 16u;
    Vu1Compiled::commit(vu); // the clip flags
    s.ebit = true;
    s.pc = flagged ? 0x168u : 0x1b8u;
    pairsRun += 20u + 13u * static_cast<uint64_t>(last) + 16u;
    g_vertices += static_cast<uint64_t>(count);
    return note(kNative);
}

// The rebuilt draw path (TC3_DL=1, src/game/tc3_dl.cpp): one batch straight from the VIF1 chain's bytes to its GS
// packet in `out` (the tag, then st / colour / xyz per vertex), with the arithmetic of tc3P31Batch's two passes and
// nothing else: no VU memory, no leftover registers, no vertices past the end.
//   tag        the batch's GIF tag qword (copied)
//   positions  x, y, z floats per vertex (12 bytes each); texture: s, t floats (8 bytes each), lanes z and w of the
//              unpacked qword are the constants textureZw; colours: four bytes per vertex, zero-extended to words
//   rows       vf1-vf4 and vf13-vf16 as the registers hold them
//   nextPosition  the input buffer's qword where a further vertex's position would be; clipLeft: see the end
// Returns 1 if the last vertex was written with the "no kick" bit (the program then ends at 0x160, else at 0x1b0),
// 0 if not, -1 for a zero w (nothing usable in `out`; the caller leaves the batch to the original program).
static int p31EmitScalar(const uint8_t *tag, const uint8_t *positions, const uint8_t *texture, const uint32_t textureZw[2],
               const uint8_t *colours, int32_t count, uint32_t noKick, const float (*rows)[4], float vf0w, uint8_t *out,
               const uint8_t *nextPosition, uint32_t *clipLeft)
{
    const vu1v::V a0 = vu1v::operand(vu1v::load(rows[0])), a1 = vu1v::operand(vu1v::load(rows[1])),
                  a2 = vu1v::operand(vu1v::load(rows[2])), a3 = vu1v::operand(vu1v::load(rows[3]));
    const vu1v::V b0 = vu1v::operand(vu1v::load(rows[4])), b1 = vu1v::operand(vu1v::load(rows[5])),
                  b2 = vu1v::operand(vu1v::load(rows[6])), b3 = vu1v::operand(vu1v::load(rows[7]));
    const float divNum = vu1fast::operand(vf0w);
    const vu1v::V one = vu1v::splat(divNum);
    std::memcpy(out, tag, 16);
    uint32_t clip = 0xFFFFFFu; // FCSET
    bool flagged = false;
    // [2026-11-28] Both matrices at once: a vertex's screen position (rows A) in the low half of a 256-bit register
    // and its clip-space position (rows B) in the high half, through transform8 (the same operations lane by
    // lane; a lane that needs the exact multiply-add rule sends each half through vu1v::fused, as in the pairs
    // path above). A heavy frame transforms every vertex of 23,000 batches twice here; this was two 128-bit
    // transforms a vertex. TC3_VU1_P31_EMIT8=0: the two transforms as before.
    static const bool both = [] { const char *v = std::getenv("TC3_VU1_P31_EMIT8"); return !(v && v[0] == '0'); }();
    const __m256 ab0 = _mm256_set_m128(b0, a0), ab1 = _mm256_set_m128(b1, a1), ab2 = _mm256_set_m128(b2, a2),
                 ab3 = _mm256_set_m128(b3, a3), oneBoth = _mm256_set_m128(one, one);
    for (int32_t k = 0; k < count; ++k)
    {
        uint8_t *const o = out + 16 + 48 * k;
        float position[3];
        std::memcpy(position, positions + 12 * k, 12);
        const vu1v::V x = vu1v::splat(vu1fast::operand(position[0])), y = vu1v::splat(vu1fast::operand(position[1])),
                      z = vu1v::splat(vu1fast::operand(position[2]));
        alignas(16) float screen[4], clipPos[4];
        if (both)
        {
            const __m256 t = transform8(ab0, ab1, ab2, ab3, _mm256_set_m128(x, x), _mm256_set_m128(y, y), _mm256_set_m128(z, z), oneBoth, nullptr);
            _mm_store_ps(screen, _mm256_castps256_ps128(t));
            _mm_store_ps(clipPos, _mm256_extractf128_ps(t, 1));
        }
        else
        {
            _mm_store_ps(screen, transform(a0, a1, a2, a3, x, y, z, one, nullptr));
            _mm_store_ps(clipPos, transform(b0, b1, b2, b3, x, y, z, one, nullptr));
        }
        const float den = vu1fast::operand(screen[3]); // DIV Q, vf0w, vf19w
        if (den == 0.0f)
            return -1;
        const vu1v::V qv = vu1v::splat(vu1fast::operand(vu1fast::result(divNum / den)));
        clip = ((clip << 6) | (vu1fast::clipFlags(clipPos, clipPos) & 0x3Fu)) & 0xFFFFFFu; // CLIP
        flagged = (clip & 0x3FFFFu) != 0u;                                               // FCAND
        const vu1v::V scaled = vu1v::operand(vu1v::mul(vu1v::operand(vu1v::operand(_mm_load_ps(screen))), qv));
        const vu1v::V xyz = vu1v::floatToInt(vu1v::operand(scaled), 16.0f);
        alignas(16) uint32_t stWords[4];
        std::memcpy(stWords, texture + 8 * k, 8);
        stWords[2] = textureZw[0];
        stWords[3] = textureZw[1];
        const vu1v::V st = vu1v::operand(vu1v::mul(vu1v::operand(_mm_load_ps(reinterpret_cast<const float *>(stWords))), qv));
        _mm_storeu_ps(reinterpret_cast<float *>(o), st);
        uint32_t packed;
        std::memcpy(&packed, colours + 4 * k, 4);
        _mm_storeu_si128(reinterpret_cast<__m128i *>(o + 16), _mm_cvtepu8_epi32(_mm_cvtsi32_si128(static_cast<int>(packed))));
        _mm_storeu_ps(reinterpret_cast<float *>(o + 32), xyz);
        if (flagged)
            std::memcpy(o + 44, &noKick, 4);
    }
    // The clip register as the program leaves it: its last CLIP is for the vertex after the batch, whatever the
    // input buffer holds there (nextPosition). A later program that tests the flags before its own FCSET sees it.
    {
        float position[3];
        std::memcpy(position, nextPosition, 12);
        const vu1v::V x = vu1v::splat(vu1fast::operand(position[0])), y = vu1v::splat(vu1fast::operand(position[1])),
                      z = vu1v::splat(vu1fast::operand(position[2]));
        alignas(16) float clipPos[4];
        _mm_store_ps(clipPos, transform(b0, b1, b2, b3, x, y, z, one, nullptr));
        *clipLeft = ((clip << 6) | (vu1fast::clipFlags(clipPos, clipPos) & 0x3Fu)) & 0xFFFFFFu;
    }
    return flagged ? 1 : 0;
}

// [2026-11-28] The same batch with up to eight vertices at a time, one vertex in each lane of a 256-bit register
// and one register for each component (TC3_VU1_P31_WIDE=0: the loop above only).
// The loop above follows the VU's rules operation by operation: every operand cleaned (a denormal becomes zero, an
// infinity the largest number), and after every multiply-add a test whether the float result can be taken as it
// is or needs the exact rule. In almost every vertex nothing is ever cleaned and no result needs the rule, and
// then all of it is plain multiplies and adds (rounding toward zero, which the caller has set). So here those plain
// operations run on eight vertices at once, and whether the loop would have done anything else is decided up front:
//   the transforms: every matrix entry, the w constant and every position component must be zero or between 2^-40
//     and 2^40 in size (inWindow8). Then a product is zero or at least 2^-80, and every exact multiply-add result
//     c + a*b is a whole multiple of 2^-126 or more (a product of two 24-bit numbers of at least 2^-40 has its
//     lowest bit at 2^-126 or above, and so has every earlier sum) and under 2^83: never a non-zero number below
//     the smallest normal, never an overflow. The exact rule changes a result only in those two cases or when the
//     exact result is zero, and then the float result is the same signed zero (c == -(a*b) exactly means the product
//     was exact). So the float results are the loop's, with nothing to clean in between.
//   the divide, the two multiplies by Q and the inputs taken raw (texture coordinates): tested lane by lane for
//     anything the loop would clean (dirty8).
// If a batch fails either, nothing of it is used and the loop above does the whole batch (24 of 16.7 million batches
// in a Stage 1 run). What is written is therefore the loop's own output, bit for bit (tools\bench.ps1 compares
// every packet with the reference).
namespace
{
    constexpr int kWideGaveUp = -2;
    uint64_t g_wideBatches = 0, g_wideGaveUp = 0;

    // lanes that vu1fast::operand / result would change: a non-zero denormal, an infinity or a NaN
    VU1_FORCEINLINE __m256i dirty8(__m256 value)
    {
        const __m256i bits = _mm256_castps_si256(value);
        const __m256i exponent = _mm256_and_si256(bits, _mm256_set1_epi32(0x7F800000));
        const __m256i magnitude = _mm256_and_si256(bits, _mm256_set1_epi32(0x7FFFFFFF));
        const __m256i denormal = _mm256_andnot_si256(_mm256_cmpeq_epi32(magnitude, _mm256_setzero_si256()),
                                                     _mm256_cmpeq_epi32(exponent, _mm256_setzero_si256()));
        return _mm256_or_si256(denormal, _mm256_cmpeq_epi32(exponent, _mm256_set1_epi32(0x7F800000)));
    }

    // lanes that are neither zero nor between 2^-40 and 2^40 in size
    VU1_FORCEINLINE __m256i outsideWindow8(__m256 value)
    {
        const __m256i magnitude = _mm256_and_si256(_mm256_castps_si256(value), _mm256_set1_epi32(0x7FFFFFFF));
        const __m256i isZero = _mm256_cmpeq_epi32(magnitude, _mm256_setzero_si256());
        const __m256i small = _mm256_cmpgt_epi32(_mm256_set1_epi32(0x2B800000), magnitude);         // under 2^-40
        const __m256i large = _mm256_cmpgt_epi32(magnitude, _mm256_set1_epi32(0x53800000));         // over 2^40
        return _mm256_andnot_si256(isZero, _mm256_or_si256(small, large));
    }

    // = vu1v::floatToInt(value, 16) on eight lanes
    VU1_FORCEINLINE __m256i fixed8(__m256 value)
    {
        const __m256d scale = _mm256_set1_pd(16.0), least = _mm256_set1_pd(static_cast<double>(std::numeric_limits<int32_t>::min())),
                      most = _mm256_set1_pd(static_cast<double>(std::numeric_limits<int32_t>::max()));
        const __m256d low = _mm256_min_pd(_mm256_max_pd(_mm256_mul_pd(_mm256_cvtps_pd(_mm256_castps256_ps128(value)), scale), least), most);
        const __m256d high = _mm256_min_pd(_mm256_max_pd(_mm256_mul_pd(_mm256_cvtps_pd(_mm256_extractf128_ps(value, 1)), scale), least), most);
        return _mm256_set_m128i(_mm256_cvttpd_epi32(high), _mm256_cvttpd_epi32(low));
    }

    int p31EmitWide(const uint8_t *tag, const uint8_t *positions, const uint8_t *texture, const uint32_t textureZw[2],
                    const uint8_t *colours, int32_t count, uint32_t noKick, const float (*rows)[4], float vf0w, uint8_t *out,
                    const uint8_t *nextPosition, uint32_t *clipLeft)
    {
        alignas(32) float r[8][4]; // rows A (0-3) and B (4-7), cleaned as the loop cleans them
        for (int i = 0; i < 8; ++i)
            _mm_store_ps(r[i], vu1v::operand(vu1v::load(rows[i])));
        const float divNum = vu1fast::operand(vf0w);
        float textureZ, textureW;
        std::memcpy(&textureZ, &textureZw[0], 4);
        std::memcpy(&textureW, &textureZw[1], 4);
        const __m256 one = _mm256_set1_ps(divNum);
        // the matrices and the w constant inside the window (see the top): once a batch
        {
            const __m256i outside = _mm256_or_si256(
                _mm256_or_si256(outsideWindow8(_mm256_load_ps(r[0])), outsideWindow8(_mm256_load_ps(r[2]))),
                _mm256_or_si256(_mm256_or_si256(outsideWindow8(_mm256_load_ps(r[4])), outsideWindow8(_mm256_load_ps(r[6]))), outsideWindow8(one)));
            if (!_mm256_testz_si256(outside, outside))
                return kWideGaveUp;
        }
        std::memcpy(out, tag, 16);
        uint32_t clip = 0xFFFFFFu; // FCSET
        bool flagged = false;
        for (int32_t first = 0; first < count; first += 8)
        {
            const int32_t lanes = count - first < 8 ? count - first : 8;
            const unsigned valid = (1u << lanes) - 1u;
            alignas(32) float px[8] = {}, py[8] = {}, pz[8] = {}, ts[8] = {}, tt[8] = {};
            for (int32_t j = 0; j < lanes; ++j)
            {
                float position[3], st[2];
                std::memcpy(position, positions + 12 * (first + j), 12);
                std::memcpy(st, texture + 8 * (first + j), 8);
                px[j] = position[0]; py[j] = position[1]; pz[j] = position[2];
                ts[j] = st[0]; tt[j] = st[1];
            }
            const __m256 x = _mm256_load_ps(px), y = _mm256_load_ps(py), z = _mm256_load_ps(pz);
            const __m256 s = _mm256_load_ps(ts), t = _mm256_load_ps(tt);
            const __m256 zConstant = _mm256_set1_ps(textureZ), wConstant = _mm256_set1_ps(textureW);
            // the positions inside the window; the inputs the loop cleans before use
            __m256i bad = _mm256_or_si256(_mm256_or_si256(outsideWindow8(x), outsideWindow8(y)), _mm256_or_si256(outsideWindow8(z), _mm256_or_si256(dirty8(s), dirty8(t))));
            bad = _mm256_or_si256(bad, _mm256_or_si256(dirty8(zConstant), dirty8(wConstant)));
            __m256 screen[4], clipPos[4];
            for (int c = 0; c < 4; ++c)
            {
                // MULAx, MADDAy, MADDAz, MADDw: separate multiplies and adds, as the VU rounds them
                __m256 acc = _mm256_mul_ps(_mm256_set1_ps(r[0][c]), x);
                acc = _mm256_add_ps(acc, _mm256_mul_ps(_mm256_set1_ps(r[1][c]), y));
                acc = _mm256_add_ps(acc, _mm256_mul_ps(_mm256_set1_ps(r[2][c]), z));
                screen[c] = _mm256_add_ps(acc, _mm256_mul_ps(_mm256_set1_ps(r[3][c]), one));
                acc = _mm256_mul_ps(_mm256_set1_ps(r[4][c]), x);
                acc = _mm256_add_ps(acc, _mm256_mul_ps(_mm256_set1_ps(r[5][c]), y));
                acc = _mm256_add_ps(acc, _mm256_mul_ps(_mm256_set1_ps(r[6][c]), z));
                clipPos[c] = _mm256_add_ps(acc, _mm256_mul_ps(_mm256_set1_ps(r[7][c]), one));
            }
            // DIV Q, vf0w, vf19w
            const unsigned zeroW = static_cast<unsigned>(_mm256_movemask_ps(_mm256_cmp_ps(screen[3], _mm256_setzero_ps(), _CMP_EQ_OQ))) & valid;
            const __m256 q = _mm256_div_ps(one, screen[3]);
            bad = _mm256_or_si256(bad, dirty8(q));
            __m256 scaled[4];
            for (int c = 0; c < 4; ++c)
            {
                scaled[c] = _mm256_mul_ps(screen[c], q);
                bad = _mm256_or_si256(bad, dirty8(scaled[c]));
            }
            const __m256 stOut[4] = {_mm256_mul_ps(s, q), _mm256_mul_ps(t, q), _mm256_mul_ps(zConstant, q), _mm256_mul_ps(wConstant, q)};
            for (int c = 0; c < 4; ++c)
                bad = _mm256_or_si256(bad, dirty8(stOut[c]));
            // a zero w ends the batch in the loop above at that vertex; whatever else is unusual, the loop decides
            if ((static_cast<unsigned>(_mm256_movemask_ps(_mm256_castsi256_ps(bad))) & valid & ~zeroW) != 0u)
                return kWideGaveUp;
            if (zeroW != 0u)
            {
                // the loop returns -1 at the first such vertex unless an earlier vertex was unusual: none was (above)
                const unsigned before = (zeroW & (0u - zeroW)) - 1u;
                if ((static_cast<unsigned>(_mm256_movemask_ps(_mm256_castsi256_ps(bad))) & before) != 0u)
                    return kWideGaveUp;
                return -1;
            }
            // CLIP: x+ x- y+ y- z+ z- against |w| as vu1fast::clipFlags compares them (as integers)
            const __m256i wBits = _mm256_castps_si256(clipPos[3]);
            const __m256i hasExponent = _mm256_xor_si256(_mm256_cmpeq_epi32(_mm256_and_si256(wBits, _mm256_set1_epi32(0x7F800000)), _mm256_setzero_si256()), _mm256_set1_epi32(-1));
            const __m256i limit = _mm256_blendv_epi8(_mm256_set1_epi32(0x007FFFFF), _mm256_and_si256(wBits, _mm256_set1_epi32(0x7FFFFFFF)), hasExponent);
            unsigned flagBits[6];
            for (int c = 0; c < 3; ++c)
            {
                const __m256i bits = _mm256_castps_si256(clipPos[c]);
                flagBits[2 * c] = static_cast<unsigned>(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpgt_epi32(bits, limit))));
                flagBits[2 * c + 1] = static_cast<unsigned>(_mm256_movemask_ps(_mm256_castsi256_ps(
                    _mm256_cmpgt_epi32(_mm256_xor_si256(bits, _mm256_set1_epi32(static_cast<int>(0x80000000u))), limit))));
            }
            alignas(32) float stLanes[4][8];
            alignas(32) int32_t xyzLanes[4][8];
            for (int c = 0; c < 4; ++c)
            {
                _mm256_store_ps(stLanes[c], stOut[c]);
                _mm256_store_si256(reinterpret_cast<__m256i *>(xyzLanes[c]), fixed8(scaled[c]));
            }
            for (int32_t j = 0; j < lanes; ++j)
            {
                uint8_t *const o = out + 16 + 48 * (first + j);
                const float st[4] = {stLanes[0][j], stLanes[1][j], stLanes[2][j], stLanes[3][j]};
                const int32_t xyz[4] = {xyzLanes[0][j], xyzLanes[1][j], xyzLanes[2][j], xyzLanes[3][j]};
                std::memcpy(o, st, 16);
                uint32_t packed;
                std::memcpy(&packed, colours + 4 * (first + j), 4);
                _mm_storeu_si128(reinterpret_cast<__m128i *>(o + 16), _mm_cvtepu8_epi32(_mm_cvtsi32_si128(static_cast<int>(packed))));
                std::memcpy(o + 32, xyz, 16);
                uint32_t flags = 0u;
                for (int f = 0; f < 6; ++f)
                    flags |= ((flagBits[f] >> j) & 1u) << f;
                clip = ((clip << 6) | flags) & 0xFFFFFFu; // CLIP
                flagged = (clip & 0x3FFFFu) != 0u;        // FCAND
                if (flagged)
                    std::memcpy(o + 44, &noKick, 4);
            }
        }
        // the clip register as the program leaves it (see the loop above)
        {
            const vu1v::V b0 = _mm_load_ps(r[4]), b1 = _mm_load_ps(r[5]), b2 = _mm_load_ps(r[6]), b3 = _mm_load_ps(r[7]);
            float position[3];
            std::memcpy(position, nextPosition, 12);
            const vu1v::V x = vu1v::splat(vu1fast::operand(position[0])), y = vu1v::splat(vu1fast::operand(position[1])),
                          z = vu1v::splat(vu1fast::operand(position[2]));
            alignas(16) float clipPos[4];
            _mm_store_ps(clipPos, transform(b0, b1, b2, b3, x, y, z, vu1v::splat(divNum), nullptr));
            *clipLeft = ((clip << 6) | (vu1fast::clipFlags(clipPos, clipPos) & 0x3Fu)) & 0xFFFFFFu;
        }
        return flagged ? 1 : 0;
    }
}

int tc3P31Emit(const uint8_t *tag, const uint8_t *positions, const uint8_t *texture, const uint32_t textureZw[2],
               const uint8_t *colours, int32_t count, uint32_t noKick, const float (*rows)[4], float vf0w, uint8_t *out,
               const uint8_t *nextPosition, uint32_t *clipLeft)
{
    static const bool wide = [] { const char *v = std::getenv("TC3_VU1_P31_WIDE"); return !(v && v[0] == '0'); }();
    if (wide)
    {
        const int result = p31EmitWide(tag, positions, texture, textureZw, colours, count, noKick, rows, vf0w, out, nextPosition, clipLeft);
        if ((++g_wideBatches & 0xFFFFFFu) == 0u)
            std::fprintf(stderr, "[tc3:p31] wide: %llu batches, %llu left to the vertex loop\n", static_cast<unsigned long long>(g_wideBatches),
                         static_cast<unsigned long long>(g_wideGaveUp));
        if (result != kWideGaveUp)
            return result;
        ++g_wideGaveUp;
    }
    return p31EmitScalar(tag, positions, texture, textureZw, colours, count, noKick, rows, vf0w, out, nextPosition, clipLeft);
}
