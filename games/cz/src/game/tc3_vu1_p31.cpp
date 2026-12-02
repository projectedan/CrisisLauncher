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
int tc3P31Emit(const uint8_t *tag, const uint8_t *positions, const uint8_t *texture, const uint32_t textureZw[2],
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
    for (int32_t k = 0; k < count; ++k)
    {
        uint8_t *const o = out + 16 + 48 * k;
        float position[3];
        std::memcpy(position, positions + 12 * k, 12);
        const vu1v::V x = vu1v::splat(vu1fast::operand(position[0])), y = vu1v::splat(vu1fast::operand(position[1])),
                      z = vu1v::splat(vu1fast::operand(position[2]));
        alignas(16) float screen[4], clipPos[4];
        _mm_store_ps(screen, transform(a0, a1, a2, a3, x, y, z, one, nullptr));
        _mm_store_ps(clipPos, transform(b0, b1, b2, b3, x, y, z, one, nullptr));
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