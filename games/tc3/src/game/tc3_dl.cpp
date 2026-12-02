// The rebuilt draw path, as an A/B switch against the VIF1 + VU1 path: TC3_DL=1 (needs the -Fast switches and
// TC3_VU1_P31_NATIVE=1; off, or anything it does not recognise, is the existing path untouched).
//
// The game draws most of a frame in batches of a few vertices, each sent as seven VIF codes (cycle CL 3, WL 1, so
// each stream lands on every third qword of the VU1 input buffer):
//     UNPACK V4-32  num 1  to TOPS+0   the batch's GIF tag (NLOOP = vertex count, three registers a vertex)
//     STMASK 0x40404040, UNPACK V3-32 masked  num n  to TOPS+1   positions x y z (w from the row register)
//     STMASK 0x50505050, UNPACK V2-32 masked  num n  to TOPS+2   texture s t (z and w from the row register)
//     UNPACK V4-8 unsigned  num n  to TOPS+3                       colours
//     MSCNT                                                         runs the main geometry program over the buffer
// and that program ("program 31", src/game/tc3_vu1_p31.cpp) writes the packet beside it and XGKICKs it. About
// 12,700 of the 15,000 program starts in a demo frame are this (tools/vif1_chain_scan.py on a dumped chain).
// Here the whole sequence is one function call: the packet is computed from the chain's own bytes and handed to the
// GIF, with no unpack, no VU memory, no program start and no register bookkeeping.
//
// What it keeps of the emulated machine: the VU1 input buffer (written as the four unpacks would, with plain
// copies), the packet in the output buffer, the VIF registers, and the clip flags the program leaves behind. The
// flags matter: another program tests them before its own FCSET, and the program's last CLIP is for the vertex
// AFTER the batch, read from whatever an earlier, longer batch left in the buffer (without this, 2 vertices a
// frame differed in 74 of 1,399 frames). What it does not keep: the other registers the program leaves (vf17-vf26,
// ACC, Q, vi1-vi10). Nothing the game draws with reads them: the GS stream is byte-identical to the existing
// path's over 1,399 frames of the first demo and 1,252 of the second (tools/gs_dump_compare.py, 2026-11-13).
// The matrices (vf1-vf4, vf13-vf16) and vi7 are read from the unit, where the program's set-up entry still puts
// them the old way.
#pragma STDC FP_CONTRACT OFF // the VU rounds product and sum separately
#include "ps2_runtime.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu1_compiled.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <immintrin.h>

int tc3P31Emit(const uint8_t *tag, const uint8_t *positions, const uint8_t *texture, const uint32_t textureZw[2],
               const uint8_t *colours, int32_t count, uint32_t noKick, const float (*rows)[4], float vf0w, uint8_t *out,
               const uint8_t *nextPosition, uint32_t *clipLeft);

bool tc3GsPcsx2SubmitVertices(const uint8_t *data, uint32_t sizeBytes); // tc3_gs_pcsx2.cpp
extern thread_local std::vector<uint8_t> *g_tc2GifCapture;              // ps2_vif1_interpreter.cpp: the bench and the threaded layer collect packets
namespace
{
    // A batch's packet to the GS. [2026-11-28] Straight into the renderer's queue when nothing collects packets on
    // this thread and nothing earlier waits in front of the GS (tc3GsPcsx2SubmitVertices says why that is the whole
    // of what the usual way does for such a packet); TC3_DL_SUBMIT=0: the usual way always.
    const bool g_directSubmit = [] { const char *v = std::getenv("TC3_DL_SUBMIT"); return !(v && v[0] == '0'); }();
    inline void dlSubmit(PS2Memory &memory, const uint8_t *packet, uint32_t bytes)
    {
        if (g_directSubmit && g_tc2GifCapture == nullptr && memory.gifNothingQueued() && tc3GsPcsx2SubmitVertices(packet, bytes))
            return;
        memory.submitGifPacket(GifPathId::Path1, packet, bytes);
    }
    constexpr int32_t kMaxCount = 80; // as tc3P31Batch: what fits the console's buffer
    PS2Runtime *g_runtime = nullptr;
    const bool g_on = [] { const char *v = std::getenv("TC3_DL"); return v && v[0] == '1'; }();
    // Why a batch was left to the old path (one worker thread: plain counters), printed now and then.
    enum Reason { kDone, kShape, kMask, kUnit, kEntry, kProgram, kPipeline, kTag, kZeroW, kReasons };
    const char *const kReasonNames[kReasons] = {"done", "shape", "mask", "unit", "entry", "other program", "pipeline", "tag", "zero w"};
    uint64_t g_counts[kReasons]{}, g_vertices = 0;
    uint64_t g_facing_done = 0, g_facing_state = 0, g_facing_tag = 0, g_facing_zero = 0; // the reflective program (below)

    bool note(Reason reason)
    {
        ++g_counts[reason];
        static uint64_t calls = 0;
        if ((++calls & 0x7FFFFu) == 0u)
        {
            char text[400];
            int at = std::snprintf(text, sizeof(text), "[tc3:dl] batches");
            for (int r = 0; r < kReasons; ++r)
                at += std::snprintf(text + at, sizeof(text) - at, " %s=%llu", kReasonNames[r], static_cast<unsigned long long>(g_counts[r]));
            std::fprintf(stderr, "%s vertices=%llu\n", text, static_cast<unsigned long long>(g_vertices));
        }
        return reason == kDone;
    }

    // ---- The lit program ("program 23", 71 instruction pairs, MPG data SHA-1 cf0cb3...): TC3_DL_LIT=1 --------------
    // Its batches arrive as one block under cycle CL 4 / WL 4:
    //     UNPACK V4-32  num 1+4n  to TOPS+0    the GIF tag, then per vertex: position (the low 16 bits of its w word
    //                                          are a flag), normal, texture coordinates, colour
    //     MSCNT
    // and the program (entered at 0x98 after its set-up, or 0x1e0 / 0x228 after a batch) does, per vertex:
    //     light  = max(L * normal, vf0.x)      L = vf5-vf8, the normal's own w on the fourth row
    //     colour = FTOI0(min((C * light) * vertex colour, 255))    C = vf9-vf12, light.w on the fourth row
    //     screen = A * position (vf1-vf4);  q = vf0.w / screen.w;  xyz = FTOI4(screen * q);  st = texture * q
    //     CLIP(B * position) (vf13-vf16) into the clip register (FCSET all ones first); vi1 = any of the last three
    //     vertices' flags set; the vertex gets the "no kick" bit (xyz word 3 = vi6) when its flag word != vi1
    // and writes the tag and st / colour / xyz per vertex at TOPS+256, then XGKICKs. It ends at 0x1d0 (resume
    // 0x1e0) when the last vertex got the bit, else at 0x218 (resume 0x228). Unlike program 31 its last CLIP is the
    // last vertex's own. Read from the generated code (tools/vu1_listing.py vu1c_p23_c0_lean), same helpers in
    // the same order.
    constexpr uint64_t kLitHash = 0x5f4c9e160b3f5469ull; // FNV-1a of VU1 code bytes 0..567
    // The lit program without vertex colours ("program 81", 68 pairs, MPG data SHA-1 3dde80...; 2026-11-15, the
    // user's third slow spot in area 2: 5,200 batches of 3 to 7 vertices a frame). The lit program pair for pair
    // except: no colour is loaded (its LQI at 0x140 is a NOP here) and the MUL by it (vf22 *= vf21, 0x160 there)
    // is gone, so colour = FTOI0(min(C * light, 255)); a vertex is three qwords, not four; and with three pairs
    // fewer it is entered at 0x90 after its set-up or 0x1d0 / 0x210 after a batch, and ends there. Its batches
    // come as four streams under cycle CL 3 / WL 1: the tag to TOPS+0, positions and normals (V3-32, w filled by
    // the mask) to TOPS+1 and +2, texture coordinates (V2-32, z and w filled) to TOPS+3, MSCNT.
    constexpr uint64_t kPlainLitHash = 0x007d562a3bd54034ull; // FNV-1a of VU1 code bytes 0..543
    // TC3_DL_PLAIN=0 leaves that program's batches to the general path (for comparisons).
    const bool g_plainLit = [] { const char *v = std::getenv("TC3_DL_PLAIN"); return !(v && v[0] == '0'); }();
    constexpr uint32_t kLitBytes = 71u * 8u;
    constexpr int32_t kLitMaxCount = 60;                 // 1+4n input qwords stay below the output at TOPS+256
    const bool g_lit = [] { const char *v = std::getenv("TC3_DL_LIT"); return g_on && v && (v[0] == '1' || v[0] == '2'); }();
    // TC3_DL_LIT=2: check instead of replace. Each batch's packet is computed here and the batch is then left to the
    // original program; at the next V4-32 unpack the program's own packet (still in VU memory), the address it
    // stopped at and the clip register are compared with what this file would have set. Demo runs drift apart when
    // the PC is busy, so two GS dumps cannot always be compared; this check does not depend on that.
    const bool g_litVerify = [] { const char *v = std::getenv("TC3_DL_LIT"); return g_on && v && v[0] == '2'; }();
    struct LitExpected
    {
        bool valid = false;
        uint32_t skip = 0; // V4-32 unpacks still to come inside the batch itself (the five-stream colours)
        uint32_t outTop = 0, bytes = 0, pc = 0, clip = 0;
        uint8_t packet[(1 + 3 * 60) * 16];
        bool hasHistory = false; // the reflective program: vf23-vf25 as they should be left
        float history[3][4];
    } g_litExpected;
    uint64_t g_litChecked = 0, g_litPacketDiffers = 0, g_litPcDiffers = 0, g_litClipDiffers = 0, g_litHistoryChecked = 0, g_litHistoryDiffers = 0;

    void litCheck(PS2Memory &memory)
    {
        if (!g_litExpected.valid)
            return;
        if (g_litExpected.skip != 0u)
        {
            --g_litExpected.skip;
            return;
        }
        g_litExpected.valid = false;
        const uint8_t *const vuData = memory.getVU1Data();
        VU1Interpreter &vu = g_runtime->vu1();
        const VU1State &s = Vu1Compiled::state(vu);
        ++g_litChecked;
        const uint8_t *const actual = vuData + g_litExpected.outTop * 16u;
        if (std::memcmp(actual, g_litExpected.packet, g_litExpected.bytes) != 0 && ++g_litPacketDiffers <= 6)
        {
            uint32_t word = 0;
            while (std::memcmp(actual + word * 4u, g_litExpected.packet + word * 4u, 4) == 0)
                ++word;
            uint32_t a, b;
            std::memcpy(&a, actual + word * 4u, 4);
            std::memcpy(&b, g_litExpected.packet + word * 4u, 4);
            std::fprintf(stderr, "[tc3:dl] lit verify: packet differs at word %u of %u (vertex %d, qword %u, lane %u): program %08x, here %08x\n",
                         word, g_litExpected.bytes / 4u, (static_cast<int>(word / 4u) - 1) / 3, (word / 4u + 2u) % 3u, word & 3u, a, b);
        }
        if (s.pc != g_litExpected.pc && ++g_litPcDiffers <= 3)
            std::fprintf(stderr, "[tc3:dl] lit verify: program stopped at %#x, here %#x\n", s.pc, g_litExpected.pc);
        if (g_litExpected.hasHistory)
        {
            g_litExpected.hasHistory = false;
            ++g_litHistoryChecked;
            if (std::memcmp(s.vf[23], g_litExpected.history, sizeof(g_litExpected.history)) != 0 && ++g_litHistoryDiffers <= 3)
                std::fprintf(stderr, "[tc3:dl] lit verify: the reflective program left other values in vf23-vf25 than here\n");
            if ((g_litHistoryChecked & 0x1FFFu) == 0u)
                std::fprintf(stderr, "[tc3:dl] lit verify: reflective batches checked=%llu vf23-vf25 differ=%llu\n",
                             static_cast<unsigned long long>(g_litHistoryChecked), static_cast<unsigned long long>(g_litHistoryDiffers));
        }
        if (Vu1Compiled::workingClip(vu) != g_litExpected.clip && ++g_litClipDiffers <= 3)
            std::fprintf(stderr, "[tc3:dl] lit verify: clip register %06x, here %06x\n", Vu1Compiled::workingClip(vu), g_litExpected.clip);
        if ((g_litChecked & 0x3FFFu) == 0u)
            std::fprintf(stderr, "[tc3:dl] lit verify: checked=%llu packet differs=%llu stop address differs=%llu clip differs=%llu\n",
                         static_cast<unsigned long long>(g_litChecked), static_cast<unsigned long long>(g_litPacketDiffers),
                         static_cast<unsigned long long>(g_litPcDiffers), static_cast<unsigned long long>(g_litClipDiffers));
    }

    VU1_FORCEINLINE vu1v::V rows4(vu1v::V r0, vu1v::V r1, vu1v::V r2, vu1v::V r3, vu1v::V x, vu1v::V y, vu1v::V z, vu1v::V w)
    {
        // MULAx, MADDAy, MADDAz, MADDw as the generated code writes them
        vu1v::V acc = vu1v::operand(vu1v::mul(r0, x));
        acc = vu1v::fused<0xfu, false>(vu1v::operand(acc), r1, y);
        acc = vu1v::fused<0xfu, false>(vu1v::operand(acc), r2, z);
        return vu1v::fused<0xfu, false>(vu1v::operand(acc), r3, w);
    }

    // block: the unpack's qwords (tag first). vf: the unit's vf registers. Returns 1 if the last vertex got the
    // "no kick" bit, 0 if not, -1 for a zero w (out unusable; the batch is left to the original program).
    // vertexColour: the lit program (four qwords a vertex, the fourth its colour); false: the program without
    // vertex colours (three qwords a vertex).
    int litEmit(const uint8_t *block, int32_t count, const float (*vf)[4], uint32_t noKick, uint8_t *out, uint32_t *clipLeft, bool vertexColour = true)
    {
        const int32_t stride = vertexColour ? 64 : 48;
        vu1v::V m[17];
        for (int i = 1; i <= 16; ++i)
            m[i] = vu1v::operand(vu1v::load(vf[i]));
        const float divNum = vu1fast::operand(vf[0][3]);
        const vu1v::V one = vu1v::splat(divNum), floor = vu1v::splat(vu1fast::operand(vf[0][0]));
        const vu1v::V top = vu1v::splat(vu1fast::operand(255.0f)); // LOI 0x437f0000
        std::memcpy(out, block, 16);
        uint32_t clip = 0xFFFFFFu; // FCSET
        bool marked = false;
        for (int32_t k = 0; k < count; ++k)
        {
            const uint8_t *const in = block + 16 + stride * k;
            uint8_t *const o = out + 16 + 48 * k;
            alignas(16) float position[4], normal[4], light[4], screen[4], clipPos[4];
            std::memcpy(position, in, 16);
            std::memcpy(normal, in + 16, 16);
            const auto lane = [](float value) { return vu1v::splat(vu1fast::operand(value)); };
            _mm_store_ps(light, vu1v::max(vu1v::operand(rows4(m[5], m[6], m[7], m[8], lane(normal[0]), lane(normal[1]), lane(normal[2]), lane(normal[3]))), floor));
            const vu1v::V x = lane(position[0]), y = lane(position[1]), z = lane(position[2]);
            _mm_store_ps(screen, rows4(m[1], m[2], m[3], m[4], x, y, z, one));
            _mm_store_ps(clipPos, rows4(m[13], m[14], m[15], m[16], x, y, z, one));
            const float den = vu1fast::operand(screen[3]); // DIV Q, vf0w, vf18w
            if (den == 0.0f)
                return -1;
            const vu1v::V qv = vu1v::splat(vu1fast::operand(vu1fast::result(divNum / den)));
            vu1v::V colour = rows4(m[9], m[10], m[11], m[12], lane(light[0]), lane(light[1]), lane(light[2]), lane(light[3]));
            clip = ((clip << 6) | (vu1fast::clipFlags(clipPos, clipPos) & 0x3Fu)) & 0xFFFFFFu; // CLIP
            const vu1v::V scaled = vu1v::operand(vu1v::mul(vu1v::operand(_mm_load_ps(screen)), qv));                    // MULq
            const vu1v::V st = vu1v::operand(vu1v::mul(vu1v::operand(vu1v::loadBytes(in + 32)), qv));                  // MULq
            if (vertexColour)
                colour = vu1v::operand(vu1v::mul(vu1v::operand(colour), vu1v::operand(vu1v::loadBytes(in + 48))));     // MUL
            const vu1v::V xyz = vu1v::floatToInt(vu1v::operand(scaled), 16.0f);                                        // FTOI4
            const int32_t vi1 = (clip & 0x3FFFFu) != 0u ? 1 : 0;                                                       // FCAND
            colour = vu1v::floatToInt(vu1v::operand(vu1v::min(vu1v::operand(colour), top)), 1.0f);                     // MINIi, FTOI0
            uint32_t flagWord;
            std::memcpy(&flagWord, in + 12, 4);
            marked = static_cast<int16_t>(flagWord & 0xFFFFu) != static_cast<int16_t>(vi1); // IBEQ vi9, vi1 skips the ISW
            _mm_storeu_ps(reinterpret_cast<float *>(o), st);
            _mm_storeu_ps(reinterpret_cast<float *>(o + 16), colour);
            _mm_storeu_ps(reinterpret_cast<float *>(o + 32), xyz);
            if (marked)
                std::memcpy(o + 44, &noKick, 4);
        }
        *clipLeft = clip;
        return marked ? 1 : 0;
    }

    // ---- The reflective program ("program 75", 98 pairs, MPG data SHA-1 79730c...), same switch -------------------
    // 2026-11-15: the one program of area 2 with a real flag test. While it is loaded the unit runs it on the exact
    // interpreter, pair by pair; a dozen batches of up to 51 vertices cost about 17% of the worker's frame.
    // Its batches are the lit program's five streams (a block of 1+4n qwords: position, normal, texture, colour).
    // Entered at 0x98 after its set-up or at 0x300 after a batch (a branch back to 0x98); read from
    // tools/vu1_listing.py vu1c_p75_c0_lean:
    //     at the start: FCSET 0; the tag goes to TOPS+256; facing = vf0.w * vf27.x (vf29.w, +1 or -1)
    //     per vertex (the loop is at 0x110..0x2d8; position, normal and texture are loaded a vertex ahead):
    //       n       = normal.xyz * vf26.xyz;  shine = max(n.x + n.y + n.z, vf0.x), then squared twice
    //       screen  = A * position (vf1-vf4, the position's own w on the fourth row);  q = vf0.w / screen.w
    //       st.xy   = (T * position).xy (vf5-vf8): generated texture coordinates; st.zw are the stream's
    //       st.xyz *= q;  xyz = FTOI4(screen * q)
    //       colour  = colour * vf28 * 128;  colour.w *= shine;  colour = FTOI0(min(colour, vf21.x))
    //       CLIP(B * position) (vf16-vf19); "no kick" (xyz word 3 = 0x8000) if any flag of the last three is set
    //       vf23, vf24, vf25 = the last three screen * q (kept from batch to batch);  cross = (vf23 - vf24) x
    //       (vf24 - vf25);  "no kick" also if cross.z * facing is negative: that is the FMAND at 0x2a8 (MAC & 0x20,
    //       the sign of the z lane of the MULw at 0x288, four pairs earlier; no other flag-setting instruction
    //       lies between);  facing = -facing
    //     XGKICK TOPS+256; ends at 0x2f0 (resume 0x300).
    constexpr uint64_t kFacingHash = 0x71d6958ec3fa667full; // FNV-1a of VU1 code bytes 0..783
    constexpr uint32_t kFacingBytes = 98u * 8u;
    // TC3_DL_FACING=0 leaves that program to the interpreter (for comparisons).
    const bool g_facing = [] { const char *v = std::getenv("TC3_DL_FACING"); return !(v && v[0] == '0'); }();

    // history: vf23, vf24, vf25 as the unit has them; updated. Returns 0, or -1 for a zero w (out unusable).
    int facingEmit(const uint8_t *block, int32_t count, const float (*vf)[4], uint32_t noKick, uint8_t *out, uint32_t *clipLeft, float (*history)[4])
    {
        using vu1v::V;
        const auto op = [](float value) { return vu1fast::operand(value); };
        const auto lane = [](float value) { return vu1v::splat(vu1fast::operand(value)); };
        const auto plus = [](float c, float a, float b) {      // MADD on one lane, as vu1v::fused
            return vu1fast::exactResult(c + a * b, static_cast<double>(c) + static_cast<double>(a) * static_cast<double>(b));
        };
        V m[29];
        for (int i : {1, 2, 3, 4, 5, 6, 7, 8, 16, 17, 18, 19, 26, 28})
            m[i] = vu1v::operand(vu1v::load(vf[i]));
        const float one = op(vf[0][3]), floorValue = op(vf[0][0]);
        const V top = vu1v::splat(op(vf[21][0]));              // MINIx vf21
        const V gain = vu1v::splat(op(128.0f));                // LOI 0x43000000
        float facing = op(one * op(vf[27][0]));                // MULx vf29.w = vf0.w * vf27.x
        V h23 = vu1v::load(history[0]), h24 = vu1v::load(history[1]), h25 = vu1v::load(history[2]);
        std::memcpy(out, block, 16);
        uint32_t clip = 0u; // FCSET 0
        for (int32_t k = 0; k < count; ++k)
        {
            const uint8_t *const in = block + 16 + 64 * k;
            uint8_t *const o = out + 16 + 48 * k;
            alignas(16) float position[4], normal[4], n[4], screen[4], generated[4], st[4], clipPos[4], colourLanes[4], d31[4], d30[4];
            std::memcpy(position, in, 16);
            std::memcpy(normal, in + 16, 16);
            std::memcpy(st, in + 32, 16);
            _mm_store_ps(n, vu1v::operand(vu1v::mul(vu1v::operand(_mm_load_ps(normal)), m[26])));              // MUL vf10.xyz
            const V x = lane(position[0]), y = lane(position[1]), z = lane(position[2]), w = lane(position[3]);
            _mm_store_ps(screen, rows4(m[1], m[2], m[3], m[4], x, y, z, w));
            _mm_store_ps(generated, rows4(m[5], m[6], m[7], m[8], x, y, z, w));
            st[0] = generated[0]; st[1] = generated[1];                                                         // MADDw vf11.xy
            const float den = op(screen[3]);                                                                    // DIV Q, vf0w, vf20w
            if (den == 0.0f)
                return -1;
            const V qv = vu1v::splat(op(vu1fast::result(one / den)));
            float shine = op(one * op(n[0]));                                                                   // MULAx, MADDAy, MADDz on w
            shine = plus(op(shine), one, op(n[1]));
            shine = plus(op(shine), one, op(n[2]));
            V colour = vu1v::operand(vu1v::mul(vu1v::operand(vu1v::loadBytes(in + 48)), m[28]));                // MUL vf22 * vf28
            _mm_store_ps(clipPos, rows4(m[16], m[17], m[18], m[19], x, y, z, w));
            shine = op(shine) > floorValue ? op(shine) : floorValue;                                            // MAXx
            colour = vu1v::operand(vu1v::mul(vu1v::operand(colour), gain));                                     // MULi
            const V scaled = vu1v::operand(vu1v::mul(vu1v::operand(_mm_load_ps(screen)), qv));                  // MULq vf20
            alignas(16) float stq[4];
            _mm_store_ps(stq, vu1v::operand(vu1v::mul(vu1v::operand(_mm_load_ps(st)), qv)));                    // MULq vf11.xyz
            stq[3] = st[3];
            h23 = h24;                                                                                          // MOVE
            shine = op(op(shine) * op(shine));                                                                  // MULw, twice
            shine = op(op(shine) * op(shine));
            _mm_store_ps(colourLanes, colour);
            colourLanes[3] = op(op(colourLanes[3]) * op(shine));                                                // MULw vf22.w
            colour = _mm_load_ps(colourLanes);
            clip = ((clip << 6) | (vu1fast::clipFlags(clipPos, clipPos) & 0x3Fu)) & 0xFFFFFFu;                  // CLIP
            h24 = h25;                                                                                          // MOVE
            const V xyz = vu1v::floatToInt(vu1v::operand(scaled), 16.0f);                                       // FTOI4
            h25 = scaled;                                                                                       // MOVE (the value before FTOI4)
            colour = vu1v::min(vu1v::operand(colour), top);                                                     // MINIx
            _mm_store_ps(d31, vu1v::operand(vu1v::sub(vu1v::operand(h23), vu1v::operand(h24))));                // SUB vf31
            const bool clipped = (clip & 0x3FFFFu) != 0u;                                                       // FCAND
            _mm_store_ps(d30, vu1v::operand(vu1v::sub(vu1v::operand(h24), vu1v::operand(h25))));                // SUB vf30
            colour = vu1v::floatToInt(vu1v::operand(colour), 1.0f);                                             // FTOI0
            const float accZ = op(op(d31[0]) * op(d30[1]));                                                     // OPMULA: ACC.z = vf31.x * vf30.y
            const float a = op(d30[0]), b = op(d31[1]);                                                         // OPMSUB: z = ACC.z - vf30.x * vf31.y
            const float crossZ = vu1fast::exactResult(op(accZ) - a * b, static_cast<double>(op(accZ)) - static_cast<double>(a) * static_cast<double>(b));
            const float turned = op(crossZ) * op(facing);                                                       // MULw vf31.z: its sign is the flag
            facing = op(op(facing) * op(-1.0f));                                                                // MULi (LOI -1)
            _mm_storeu_ps(reinterpret_cast<float *>(o), _mm_load_ps(stq));
            _mm_storeu_ps(reinterpret_cast<float *>(o + 16), colour);
            _mm_storeu_ps(reinterpret_cast<float *>(o + 32), xyz);
            if (clipped || std::signbit(turned))
                std::memcpy(o + 44, &noKick, 4);
        }
        vu1v::store<0xFu>(history[0], h23); vu1v::store<0xFu>(history[1], h24); vu1v::store<0xFu>(history[2], h25);
        *clipLeft = clip;
        return 0;
    }

    // ---- The position-only program ("program 68", 68 pairs, MPG data SHA-1 92983f...), same switch ----------------
    // Same block shape; only each vertex's first qword (the position) is used, the others are skipped by the stride
    // its set-up entry leaves in vi8. Per vertex: screen = A * position (vf1-vf4), q = vf0.w / screen.w,
    // xyz = FTOI4(screen * q); CLIP(B * position) (vf5-vf8); "no kick" (word 3 = vi6) when the low 16 bits of the
    // position's w (after the operand rule: MAX vf13 = vf12, MTIR) differ from vi1. Output at TOPS+255: word 0 of
    // the tag qword is the block header's low 16 bits, the other three words are what the set-up entry stored
    // there; then one xyz qword per vertex. As in program 31 its last CLIP is for the position after the batch,
    // whatever the input buffer holds there. Ends at 0x1b0 (resume 0x1c0) when the last vertex got the bit, else at
    // 0x200 (resume 0x210); entered at 0x90 after the set-up.
    constexpr uint64_t kFlatHash = 0x6f8942bc82dbefafull; // FNV-1a of VU1 code bytes 0..543
    constexpr uint64_t kClipHash = 0xc882596734227000ull; // the clipping program (below): bytes 0..2047
    constexpr uint32_t kClipBytes = 256u * 8u;
    constexpr uint32_t kFlatBytes = 68u * 8u;

    int flatEmit(const uint8_t *block, int32_t count, uint32_t stride, const float (*vf)[4], uint32_t noKick,
                 const uint8_t *tagTemplate, uint8_t *out, const uint8_t *nextPosition, uint32_t *clipLeft)
    {
        vu1v::V m[9];
        for (int i = 1; i <= 8; ++i)
            m[i] = vu1v::operand(vu1v::load(vf[i]));
        const float divNum = vu1fast::operand(vf[0][3]);
        const vu1v::V one = vu1v::splat(divNum);
        const auto lane = [](float value) { return vu1v::splat(vu1fast::operand(value)); };
        uint32_t header;
        std::memcpy(&header, block, 4);
        header &= 0xFFFFu; // ISWR: vi9 as a word
        std::memcpy(out, &header, 4);
        std::memcpy(out + 4, tagTemplate + 4, 12);
        uint32_t clip = 0xFFFFFFu; // FCSET
        bool marked = false;
        for (int32_t k = 0; k < count; ++k)
        {
            const uint8_t *const in = block + 16 + 16 * stride * static_cast<uint32_t>(k);
            alignas(16) float position[4], screen[4], clipPos[4];
            std::memcpy(position, in, 16);
            const vu1v::V x = lane(position[0]), y = lane(position[1]), z = lane(position[2]);
            _mm_store_ps(screen, rows4(m[1], m[2], m[3], m[4], x, y, z, one));
            _mm_store_ps(clipPos, rows4(m[5], m[6], m[7], m[8], x, y, z, one));
            const float den = vu1fast::operand(screen[3]); // DIV Q, vf0w, vf21w
            if (den == 0.0f)
                return -1;
            const vu1v::V qv = vu1v::splat(vu1fast::operand(vu1fast::result(divNum / den)));
            clip = ((clip << 6) | (vu1fast::clipFlags(clipPos, clipPos) & 0x3Fu)) & 0xFFFFFFu; // CLIP
            const int32_t vi1 = (clip & 0x3FFFFu) != 0u ? 1 : 0;                              // FCAND
            const vu1v::V xyz = vu1v::floatToInt(vu1v::operand(vu1v::operand(vu1v::mul(vu1v::operand(_mm_load_ps(screen)), qv))), 16.0f);
            alignas(16) uint32_t flagWords[4];
            _mm_store_ps(reinterpret_cast<float *>(flagWords), vu1v::operand(_mm_load_ps(position))); // MAX vf13 = vf12
            marked = static_cast<int16_t>(flagWords[3] & 0xFFFFu) != static_cast<int16_t>(vi1);   // MTIR, IBEQ
            uint8_t *const o = out + 16 + 16 * k;
            _mm_storeu_ps(reinterpret_cast<float *>(o), xyz);
            if (marked)
                std::memcpy(o + 12, &noKick, 4);
        }
        {
            float position[4];
            std::memcpy(position, nextPosition, 16);
            alignas(16) float clipPos[4];
            _mm_store_ps(clipPos, rows4(m[5], m[6], m[7], m[8], lane(position[0]), lane(position[1]), lane(position[2]), one));
            *clipLeft = ((clip << 6) | (vu1fast::clipFlags(clipPos, clipPos) & 0x3Fu)) & 0xFFFFFFu;
        }
        return marked ? 1 : 0;
    }

    // Which of the block programs is loaded (0 none, 1 lit, 2 position-only, 3 clipping, 4 lit without vertex colours, 5 reflective)? Hashed again only when VU1 code has
    // been written.
    int blockProgram(PS2Memory &memory)
    {
        static uint64_t generation = ~0ull;
        static int loaded = 0;
        const uint64_t now = memory.getVU1CodeGeneration();
        if (now != generation)
        {
            generation = now;
            const uint8_t *code = memory.getVU1Code();
            const auto hash = [code](uint32_t bytes) {
                uint64_t h = 0xcbf29ce484222325ull;
                for (uint32_t i = 0; i < bytes; ++i)
                    h = (h ^ code[i]) * 0x100000001b3ull;
                return h;
            };
            const uint64_t short68 = code ? hash(kFlatBytes) : 0;   // two programs of 68 pairs
            loaded = !code ? 0 : hash(kLitBytes) == kLitHash ? 1 : short68 == kFlatHash ? 2 : short68 == kPlainLitHash ? 4 :
                     hash(kFacingBytes) == kFacingHash ? 5 : hash(kClipBytes) == kClipHash ? 3 : 0;
        }
        return loaded;
    }

    // ---- The clipping program (380 pairs: 256 at 0, MPG data SHA-1 305f29..., and the clipper's 124 at 0x800), same
    // switch. It takes program 31's four-stream batches (about 1,850 a frame in the second demo) and, unlike
    // program 31, clips triangles that cross the view volume instead of only withholding them. Batch entry 0x120
    // (or 0x328 after a batch), read from tools/vu1_listing.py vu1c_p109_c0_lean:
    //     clip register = 0 (FCSET); count = header & 0x7fff; the header goes to TOPS+224, vertices follow
    //     per vertex: screen = A * position (vf1-vf4, the position's own w on the fourth row); clipPos = B *
    //         position (vf16-vf19); q = vf0.w / screen.w; CLIP(clipPos); st.xyz *= q (w kept); xyz = FTOI4(screen * q);
    //         vi1 = any flag of the last three vertices; out: st, colour (copied), xyz
    //     vi1 != 0: xyz word 3 = 0x8000 (no kick); and from the third vertex on, unless all three vertices are
    //         outside the same one of five planes (FCOR), the clipper subroutine at 0x338 is called
    //     XGKICK TOPS+224; ends at 0x318 (resume 0x328)
    // Here: everything but the clipper. A batch with a triangle that would reach it is left to the original program
    // whole (nothing has been written by then).
    constexpr int32_t kClipMaxCount = 70; // 1+3n input qwords (and the two read past them) stay below TOPS+224

    // 0 done, -1 zero w, -2 a triangle needs the clipper.
    int clipEmit(const uint8_t *tag, const uint8_t *positions, uint32_t positionW, const uint8_t *texture, const uint32_t textureZw[2],
                 const uint8_t *colours, int32_t count, const float (*vf)[4], uint8_t *out, uint32_t *clipLeft)
    {
        const vu1v::V a0 = vu1v::operand(vu1v::load(vf[1])), a1 = vu1v::operand(vu1v::load(vf[2])), a2 = vu1v::operand(vu1v::load(vf[3])),
                      a3 = vu1v::operand(vu1v::load(vf[4]));
        const vu1v::V b0 = vu1v::operand(vu1v::load(vf[16])), b1 = vu1v::operand(vu1v::load(vf[17])), b2 = vu1v::operand(vu1v::load(vf[18])),
                      b3 = vu1v::operand(vu1v::load(vf[19]));
        const float divNum = vu1fast::operand(vf[0][3]);
        float wFloat;
        std::memcpy(&wFloat, &positionW, 4);
        const vu1v::V w = vu1v::splat(vu1fast::operand(wFloat));
        std::memcpy(out, tag, 16);
        uint32_t clip = 0u; // FCSET 0
        static const uint32_t kPlanes[5] = {0xfefbefu, 0xffefbeu, 0xffdf7du, 0xffbefbu, 0xff7df7u};
        for (int32_t k = 0; k < count; ++k)
        {
            uint8_t *const o = out + 16 + 48 * k;
            float position[3];
            std::memcpy(position, positions + 12 * k, 12);
            const vu1v::V x = vu1v::splat(vu1fast::operand(position[0])), y = vu1v::splat(vu1fast::operand(position[1])),
                          z = vu1v::splat(vu1fast::operand(position[2]));
            alignas(16) float screen[4], clipPos[4];
            _mm_store_ps(screen, rows4(a0, a1, a2, a3, x, y, z, w));
            _mm_store_ps(clipPos, rows4(b0, b1, b2, b3, x, y, z, w));
            const float den = vu1fast::operand(screen[3]); // DIV Q, vf0w, vf20w
            if (den == 0.0f)
                return -1;
            const vu1v::V qv = vu1v::splat(vu1fast::operand(vu1fast::result(divNum / den)));
            clip = ((clip << 6) | (vu1fast::clipFlags(clipPos, clipPos) & 0x3Fu)) & 0xFFFFFFu; // CLIP
            const vu1v::V scaled = vu1v::operand(vu1v::mul(vu1v::operand(_mm_load_ps(screen)), qv));
            alignas(16) uint32_t stWords[4];
            std::memcpy(stWords, texture + 8 * k, 8);
            stWords[2] = textureZw[0];
            stWords[3] = textureZw[1];
            const vu1v::V stIn = _mm_load_ps(reinterpret_cast<const float *>(stWords));
            const vu1v::V st = _mm_blend_ps(stIn, vu1v::operand(vu1v::mul(vu1v::operand(stIn), qv)), 7); // MULq .xyz
            const bool flagged = (clip & 0x3FFFFu) != 0u;                                                  // FCAND
            const vu1v::V xyz = vu1v::floatToInt(vu1v::operand(scaled), 16.0f);
            _mm_storeu_ps(reinterpret_cast<float *>(o), st);
            uint32_t packed;
            std::memcpy(&packed, colours + 4 * k, 4);
            _mm_storeu_si128(reinterpret_cast<__m128i *>(o + 16), _mm_cvtepu8_epi32(_mm_cvtsi32_si128(static_cast<int>(packed))));
            _mm_storeu_ps(reinterpret_cast<float *>(o + 32), xyz);
            if (flagged)
            {
                const uint32_t noKick = 0x8000u; // vi6 = 0x7fff + 1, set at the batch's start
                std::memcpy(o + 44, &noKick, 4);
                if (k >= 2)
                {
                    bool outside = false; // all three vertices beyond the same plane
                    for (uint32_t plane : kPlanes)
                        outside = outside || (clip | plane) == 0xFFFFFFu;
                    if (!outside)
                        return -2;
                }
            }
        }
        *clipLeft = clip;
        return 0;
    }
    uint64_t g_clip_done = 0, g_clip_clipper = 0, g_clip_zero = 0, g_clip_state = 0;
    uint64_t g_flat_done = 0, g_flat_left = 0, g_flat_zero = 0;
    uint64_t g_lit_done = 0, g_lit_other = 0, g_lit_state = 0, g_lit_tag = 0, g_lit_zero = 0, g_lit_vertices = 0;

    // The next VIF code that is not a NOP, at or after `at` (left just past it). false: the chain ends first, or a
    // code has its interrupt bit set (left to the old path).
    inline bool nextCode(const uint8_t *data, uint32_t sizeBytes, uint32_t &at, uint32_t &code)
    {
        for (;;)
        {
            if (at + 4u > sizeBytes)
                return false;
            std::memcpy(&code, data + at, 4);
            at += 4u;
            if ((code >> 31) != 0u)
                return false;
            if ((code >> 24) != 0u)
                return true;
        }
    }
}

void tc3InstallDl(PS2Runtime &runtime)
{
    g_runtime = &runtime;
    if (g_on)
        std::fprintf(stderr, "[tc3:dl] rebuilt draw path on (TC3_DL=1)\n");
}

// Called by PS2Memory::processVIF1Data at a V4-32 unpack (cmd), with pos just past the code. true: the batch has been
// drawn and pos is past its MSCNT; false: nothing was touched.
bool tc3DlBatch(PS2Memory &memory, const uint8_t *data, uint32_t &pos, uint32_t sizeBytes, uint32_t cmd)
{
    if (!g_on || !g_runtime)
        return false;
    // [tc2] Not on a helper thread's own unit (Time Crisis II's threaded drawing, t_tc2Vif1Context): this path reads
    // the console's unit and VIF registers and keeps plain counters, and the helpers' checks do not see what it reads.
    if (t_tc2Vif1Context)
        return false;
    VIFRegisters &r = memory.vif1_regs;
    if (g_litVerify)
        litCheck(memory);
    // The lit program on one block of 1+4n qwords: the chain's own bytes, or the five streams put together.
    // plain: the program without vertex colours (1+3n qwords, its own entry and exit addresses).
    const auto litRun = [&](const uint8_t *block, uint32_t num, int32_t count, uint32_t at, uint32_t code, bool plain = false) -> bool {
        const uint32_t pcSetUp = plain ? 0x90u : 0x98u, pcMarked = plain ? 0x1d0u : 0x1e0u, pcPlain = plain ? 0x210u : 0x228u;
        const auto report = [](uint64_t &counter) {
            ++counter;
            static uint64_t calls = 0;
            if ((++calls & 0x3FFFFu) == 0u)
                std::fprintf(stderr, "[tc3:dl] lit batches done=%llu other program=%llu state=%llu tag=%llu zero w=%llu vertices=%llu\n",
                             static_cast<unsigned long long>(g_lit_done), static_cast<unsigned long long>(g_lit_other),
                             static_cast<unsigned long long>(g_lit_state), static_cast<unsigned long long>(g_lit_tag),
                             static_cast<unsigned long long>(g_lit_zero), static_cast<unsigned long long>(g_lit_vertices));
            return false;
        };
        VU1Interpreter &vu = g_runtime->vu1();
        VU1State &s = Vu1Compiled::state(vu);
        if (Vu1Compiled::dlReadyUnit(vu) != 0 || (s.pc != pcSetUp && s.pc != pcMarked && s.pc != pcPlain) || s.vi[7] != 0x7FFF)
            return report(g_lit_state);
        uint64_t tag = 0;
        std::memcpy(&tag, block, 8);
        // The program's count is the tag's low 16 bits AND vi7 (0x7fff); XGKICK sends what the tag describes.
        if ((tag & 0x7FFFu) != static_cast<uint64_t>(count) ||
            ((tag >> 15) & 1u) == 0u || ((tag >> 58) & 3u) != 0u || ((tag >> 60) & 0xFu) != 3u)
            return report(g_lit_tag);
        uint8_t *const vuData = memory.getVU1Data();
        const uint32_t top = r.tops & 0x3FFu;
        const uint32_t outTop = top + 256u;
        if (!vuData || outTop + 1u + 3u * static_cast<uint32_t>(count) > 1024u)
            return report(g_lit_state);
        alignas(16) uint8_t packet[(1 + 3 * kLitMaxCount) * 16];
        uint32_t clipLeft = 0;
        const unsigned int csr = _mm_getcsr();
        _mm_setcsr(csr | 0x6000u); // round toward zero, as the unit runs
        const int marked = litEmit(block, count, s.vf, static_cast<uint32_t>(static_cast<uint16_t>(s.vi[6] & 0xFFFF)), packet, &clipLeft, !plain);
        _mm_setcsr(csr);
        if (marked < 0)
            return report(g_lit_zero);
        // The input buffer as the unpack leaves it, the packet where the program builds it.
        const uint32_t packetBytes = (1u + 3u * static_cast<uint32_t>(count)) * 16u;
        if (g_litVerify)
        {
            g_litExpected.valid = true;
            g_litExpected.outTop = outTop;
            g_litExpected.bytes = packetBytes;
            g_litExpected.pc = marked ? pcMarked : pcPlain;
            g_litExpected.clip = clipLeft;
            std::memcpy(g_litExpected.packet, packet, packetBytes);
            return false; // the original program runs the batch
        }
        std::memcpy(vuData + top * 16u, block, num * 16u);
        std::memcpy(vuData + outTop * 16u, packet, packetBytes);
        dlSubmit(memory, vuData + outTop * 16u, packetBytes);
        s.clip = clipLeft;
        Vu1Compiled::workingClip(vu) = clipLeft;
        s.i = 255.0f;
        r.code = code;
        r.num = (code >> 16) & 0xFFu;
        const uint32_t runTop = r.tops & 0x3FFu;
        r.top = runTop;
        r.itop = r.itops & 0x3FFu;
        r.tops = ((r.stat & (1u << 7)) != 0u) ? (r.base & 0x3FFu) : ((r.base + r.ofst) & 0x3FFu);
        r.stat ^= (1u << 7); // DBF
        s.top = runTop;
        s.itop = r.itop;
        s.stoppedByD = false;
        s.stoppedByT = false;
        s.pc = marked ? pcMarked : pcPlain;
        g_lit_vertices += static_cast<uint64_t>(count);
        pos = at;
        report(g_lit_done);
        return true;
    };
    // The reflective program on the same block of 1+4n qwords.
    const auto facingRun = [&](const uint8_t *block, uint32_t num, int32_t count, uint32_t at, uint32_t code) -> bool {
        const auto report = [](uint64_t &counter) {
            ++counter;
            static uint64_t calls = 0;
            if ((++calls & 0x3FFFu) == 0u)
                std::fprintf(stderr, "[tc3:dl] reflective batches done=%llu state=%llu tag=%llu zero w=%llu\n", static_cast<unsigned long long>(g_facing_done),
                             static_cast<unsigned long long>(g_facing_state), static_cast<unsigned long long>(g_facing_tag), static_cast<unsigned long long>(g_facing_zero));
            return false;
        };
        VU1Interpreter &vu = g_runtime->vu1();
        VU1State &s = Vu1Compiled::state(vu);
        if (Vu1Compiled::dlReadyUnit(vu) != 0 || (s.pc != 0x98u && s.pc != 0x300u))
            return report(g_facing_state);
        uint64_t tag = 0;
        std::memcpy(&tag, block, 8);
        if ((tag & 0x7FFFu) != static_cast<uint64_t>(count) || ((tag >> 15) & 1u) == 0u || ((tag >> 58) & 3u) != 0u || ((tag >> 60) & 0xFu) != 3u)
            return report(g_facing_tag);
        uint8_t *const vuData = memory.getVU1Data();
        const uint32_t top = r.tops & 0x3FFu, outTop = top + 256u;
        if (!vuData || outTop + 1u + 3u * static_cast<uint32_t>(count) > 1024u)
            return report(g_facing_state);
        alignas(16) uint8_t packet[(1 + 3 * kLitMaxCount) * 16];
        alignas(16) float history[3][4];
        std::memcpy(history, s.vf[23], sizeof(history));
        uint32_t clipLeft = 0;
        const unsigned int csr = _mm_getcsr();
        _mm_setcsr(csr | 0x6000u); // round toward zero, as the unit runs
        const int result = facingEmit(block, count, s.vf, 0x8000u, packet, &clipLeft, history);
        _mm_setcsr(csr);
        if (result < 0)
            return report(g_facing_zero);
        const uint32_t packetBytes = (1u + 3u * static_cast<uint32_t>(count)) * 16u;
        if (g_litVerify)
        {
            g_litExpected.valid = true;
            g_litExpected.outTop = outTop;
            g_litExpected.bytes = packetBytes;
            g_litExpected.pc = 0x300u;
            g_litExpected.clip = clipLeft;
            std::memcpy(g_litExpected.packet, packet, packetBytes);
            g_litExpected.hasHistory = true;
            std::memcpy(g_litExpected.history, history, sizeof(history));
            return false; // the original program runs the batch
        }
        std::memcpy(vuData + top * 16u, block, num * 16u);
        std::memcpy(vuData + outTop * 16u, packet, packetBytes);
        dlSubmit(memory, vuData + outTop * 16u, packetBytes);
        std::memcpy(s.vf[23], history, sizeof(history));
        Vu1Compiled::clampDirty(vu) |= 1ull << 23; // [tc2-recomp] its clamped copy
        s.clip = clipLeft;
        Vu1Compiled::workingClip(vu) = clipLeft;
        s.i = -1.0f;
        r.code = code;
        r.num = (code >> 16) & 0xFFu;
        const uint32_t runTop = r.tops & 0x3FFu;
        r.top = runTop;
        r.itop = r.itops & 0x3FFu;
        r.tops = ((r.stat & (1u << 7)) != 0u) ? (r.base & 0x3FFu) : ((r.base + r.ofst) & 0x3FFu);
        r.stat ^= (1u << 7); // DBF
        s.top = runTop;
        s.itop = r.itop;
        s.stoppedByD = false;
        s.stoppedByT = false;
        s.pc = 0x300u;
        pos = at;
        report(g_facing_done);
        return true;
    };
    // The lit program's block: 1+4n qwords to TOPS+0 under cycle CL 4 / WL 4, then MSCNT.
    if (g_lit && (cmd & 0xFF00FFFFu) == 0x6C008000u && (r.mode & 3u) == 0u && (r.cycle & 0xFFFFu) == 0x0404u)
    {
        const uint32_t num = (cmd >> 16) & 0xFFu;
        const int32_t count = static_cast<int32_t>((num - 1u) / 4u);
        if (num < 5u || ((num - 1u) & 3u) != 0u || count > kLitMaxCount)
            return false;
        uint32_t at = pos + num * 16u, code = 0;
        if (at > sizeBytes || !nextCode(data, sizeBytes, at, code) || (code >> 24) != 0x17u)
            return false;
        const int program = blockProgram(memory);
        if (program == 2)
        {
            VU1Interpreter &vu = g_runtime->vu1();
            VU1State &s = Vu1Compiled::state(vu);
            uint8_t *const vuData = memory.getVU1Data();
            const uint32_t top = r.tops & 0x3FFu, outTop = top + 255u;
            uint32_t header = 0, templateWord = 0;
            std::memcpy(&header, data + pos, 4);
            if (vuData)
                std::memcpy(&templateWord, vuData + (outTop & 0x3FFu) * 16u + 4, 4);
            // vi8 is the stride between positions; the tag the program sends is the header's low 16 bits (count and
            // EOP) over the stored template, which must describe one register a vertex, PACKED.
            if (!vuData || Vu1Compiled::dlReadyUnit(vu) != 0 || (s.pc != 0x90u && s.pc != 0x1c0u && s.pc != 0x210u) || s.vi[7] != 0x7FFF ||
                s.vi[8] != 4 || (header & 0x7FFFu) != static_cast<uint32_t>(count) || (header & 0x8000u) == 0u ||
                ((templateWord >> 26) & 3u) != 0u || (templateWord >> 28) != 1u || outTop + 1u + static_cast<uint32_t>(count) > 1024u)
            {
                if ((++g_flat_left & 0xFFFFu) == 0u)
                    std::fprintf(stderr, "[tc3:dl] position-only batches done=%llu left=%llu zero w=%llu\n", static_cast<unsigned long long>(g_flat_done),
                                 static_cast<unsigned long long>(g_flat_left), static_cast<unsigned long long>(g_flat_zero));
                return false;
            }
            alignas(16) uint8_t packet[(1 + kLitMaxCount) * 16];
            uint32_t clipLeft = 0;
            const unsigned int csr = _mm_getcsr();
            _mm_setcsr(csr | 0x6000u);
            const int marked = flatEmit(data + pos, count, 4u, s.vf, static_cast<uint32_t>(static_cast<uint16_t>(s.vi[6] & 0xFFFF)),
                                        vuData + outTop * 16u, packet, vuData + ((top + num) & 0x3FFu) * 16u, &clipLeft);
            _mm_setcsr(csr);
            if (marked < 0)
            {
                ++g_flat_zero;
                return false;
            }
            const uint32_t packetBytes = (1u + static_cast<uint32_t>(count)) * 16u;
            if (g_litVerify)
            {
                g_litExpected.valid = true;
                g_litExpected.outTop = outTop;
                g_litExpected.bytes = packetBytes;
                g_litExpected.pc = marked ? 0x1c0u : 0x210u;
                g_litExpected.clip = clipLeft;
                std::memcpy(g_litExpected.packet, packet, packetBytes);
                return false;
            }
            std::memcpy(vuData + top * 16u, data + pos, num * 16u);
            std::memcpy(vuData + outTop * 16u, packet, packetBytes);
            dlSubmit(memory, vuData + outTop * 16u, packetBytes);
            s.clip = clipLeft;
            Vu1Compiled::workingClip(vu) = clipLeft;
            r.code = code;
            r.num = (code >> 16) & 0xFFu;
            r.top = top;
            r.itop = r.itops & 0x3FFu;
            r.tops = ((r.stat & (1u << 7)) != 0u) ? (r.base & 0x3FFu) : ((r.base + r.ofst) & 0x3FFu);
            r.stat ^= (1u << 7); // DBF
            s.top = top;
            s.itop = r.itop;
            s.stoppedByD = false;
            s.stoppedByT = false;
            s.pc = marked ? 0x1c0u : 0x210u;
            pos = at;
            ++g_flat_done;
            return true;
        }
        if (program != 1)
        {
            ++g_lit_other;
            return false;
        }
        return litRun(data + pos, num, count, at, code);
    }
    // The lit program's five-stream batches (cycle CL 4 / WL 1): the tag to TOPS+0, then positions (V3-32, w filled by
    // the mask), normals (the same), texture coordinates (V2-32, z and w filled) and colours (V4-32) to TOPS+1..4,
    // MSCNT. Put together they are the block above.
    const int fiveStreamProgram = (g_lit && (cmd & 0x80FFBFFFu) == 0x00018000u && (r.mode & 3u) == 0u && (r.cycle & 0xFFFFu) == 0x0104u) ? blockProgram(memory) : 0;
    if (fiveStreamProgram == 1 || (fiveStreamProgram == 5 && g_facing))
    {
        uint32_t at = pos + 16u, code = 0, masks[3] = {}, num = 0;
        const uint8_t *streams[4] = {};
        static const uint32_t kOps[4] = {0x78u, 0x78u, 0x74u, 0x6Cu}, kBytes[4] = {12u, 12u, 8u, 16u};
        for (uint32_t i = 0; i < 4u; ++i)
        {
            if (i < 3u)
            {
                if (at > sizeBytes || !nextCode(data, sizeBytes, at, code) || (code >> 24) != 0x20u || at + 4u > sizeBytes)
                    return false;
                std::memcpy(&masks[i], data + at, 4);
                at += 4u;
            }
            if (at > sizeBytes || !nextCode(data, sizeBytes, at, code) || (code >> 24) != kOps[i] || (code & 0xBFFFu) != 0x8001u + i)
                return false;
            const uint32_t n = (code >> 16) & 0xFFu;
            if (i == 0u)
                num = n;
            if (n != num || num == 0u || num > static_cast<uint32_t>(kLitMaxCount))
                return false;
            streams[i] = data + at;
            at += num * kBytes[i];
        }
        if (at > sizeBytes || !nextCode(data, sizeBytes, at, code) || (code >> 24) != 0x17u)
            return false;
        // Mask fills (two bits a lane: 0 data, 1 row, 2 column, 3 keep; the column register of the first write).
        const auto fill = [&r](uint32_t mask, uint32_t lane, uint32_t &value) {
            const uint32_t mode = (mask >> (2u * lane)) & 3u;
            value = mode == 1u ? r.row[lane] : r.col[0];
            return mode == 1u || mode == 2u;
        };
        uint32_t positionW = 0, normalW = 0, textureZ = 0, textureW = 0;
        if ((masks[0] & 0x3Fu) != 0u || (masks[1] & 0x3Fu) != 0u || (masks[2] & 0xFu) != 0u || !fill(masks[0], 3u, positionW) ||
            !fill(masks[1], 3u, normalW) || !fill(masks[2], 2u, textureZ) || !fill(masks[2], 3u, textureW))
            return false;
        alignas(16) uint8_t block[(1 + 4 * kLitMaxCount) * 16];
        std::memcpy(block, data + pos, 16);
        for (uint32_t k = 0; k < num; ++k)
        {
            uint8_t *const v = block + 16u + 64u * k;
            std::memcpy(v, streams[0] + 12u * k, 12);
            std::memcpy(v + 12, &positionW, 4);
            std::memcpy(v + 16, streams[1] + 12u * k, 12);
            std::memcpy(v + 28, &normalW, 4);
            std::memcpy(v + 32, streams[2] + 8u * k, 8);
            std::memcpy(v + 40, &textureZ, 4);
            std::memcpy(v + 44, &textureW, 4);
            std::memcpy(v + 48, streams[3] + 16u * k, 16);
        }
        if (!(fiveStreamProgram == 5 ? facingRun(block, 1u + 4u * num, static_cast<int32_t>(num), at, code)
                                     : litRun(block, 1u + 4u * num, static_cast<int32_t>(num), at, code)))
        {
            if (g_litVerify && g_litExpected.valid)
                g_litExpected.skip = 1u; // the colours' own V4-32 unpack comes before the program runs
            return false;
        }
        r.mask = masks[2];
        return true;
    }
    // The program without vertex colours: four streams under cycle CL 3 / WL 1 (see kPlainLitHash). Put together
    // they are a block of 1+3n qwords.
    if (g_lit && (cmd & 0x80FFBFFFu) == 0x00018000u && (r.mode & 3u) == 0u && (r.cycle & 0xFFFFu) == 0x0103u && g_plainLit && blockProgram(memory) == 4)
    {
        uint32_t at = pos + 16u, code = 0, masks[3] = {}, num = 0;
        const uint8_t *streams[3] = {};
        static const uint32_t kOps[3] = {0x78u, 0x78u, 0x74u}, kBytes[3] = {12u, 12u, 8u};
        bool shaped = true;
        for (uint32_t i = 0; i < 3u && shaped; ++i)
        {
            if (at > sizeBytes || !nextCode(data, sizeBytes, at, code) || (code >> 24) != 0x20u || at + 4u > sizeBytes) { shaped = false; break; }
            std::memcpy(&masks[i], data + at, 4);
            at += 4u;
            if (at > sizeBytes || !nextCode(data, sizeBytes, at, code) || (code >> 24) != kOps[i] || (code & 0xBFFFu) != 0x8001u + i) { shaped = false; break; }
            const uint32_t n = (code >> 16) & 0xFFu;
            if (i == 0u)
                num = n;
            if (n != num || num == 0u || num > static_cast<uint32_t>(kLitMaxCount)) { shaped = false; break; }
            streams[i] = data + at;
            at += num * kBytes[i];
        }
        if (shaped && at <= sizeBytes && nextCode(data, sizeBytes, at, code) && (code >> 24) == 0x17u)
        {
            const auto fill = [&r](uint32_t mask, uint32_t lane, uint32_t &value) {
                const uint32_t mode = (mask >> (2u * lane)) & 3u;
                value = mode == 1u ? r.row[lane] : r.col[0];
                return mode == 1u || mode == 2u;
            };
            uint32_t positionW = 0, normalW = 0, textureZ = 0, textureW = 0;
            if ((masks[0] & 0x3Fu) == 0u && (masks[1] & 0x3Fu) == 0u && (masks[2] & 0xFu) == 0u && fill(masks[0], 3u, positionW) &&
                fill(masks[1], 3u, normalW) && fill(masks[2], 2u, textureZ) && fill(masks[2], 3u, textureW))
            {
                alignas(16) uint8_t block[(1 + 3 * kLitMaxCount) * 16];
                std::memcpy(block, data + pos, 16);
                for (uint32_t k = 0; k < num; ++k)
                {
                    uint8_t *const v = block + 16u + 48u * k;
                    std::memcpy(v, streams[0] + 12u * k, 12);
                    std::memcpy(v + 12, &positionW, 4);
                    std::memcpy(v + 16, streams[1] + 12u * k, 12);
                    std::memcpy(v + 28, &normalW, 4);
                    std::memcpy(v + 32, streams[2] + 8u * k, 8);
                    std::memcpy(v + 40, &textureZ, 4);
                    std::memcpy(v + 44, &textureW, 4);
                }
                if (litRun(block, 1u + 3u * num, static_cast<int32_t>(num), at, code, true))
                {
                    r.mask = masks[2];
                    return true;
                }
                return false; // counted by litRun; in the check mode the original program runs the batch
            }
        }
        // any other shape under this program goes on to the tests below, as before
    }
    // The tag: one qword to TOPS+0, no interrupt, no offset mode, cycle CL 3 / WL 1.
    if ((cmd & 0x80FFBFFFu) != 0x00018000u || (r.mode & 3u) != 0u || (r.cycle & 0xFFFFu) != 0x0103u)
        return false;
    uint32_t at = pos + 16u, code = 0;
    if (at > sizeBytes)
        return false;
    // STMASK, positions
    uint32_t positionMask = 0, textureMask = 0;
    if (!nextCode(data, sizeBytes, at, code) || (code >> 24) != 0x20u || at + 4u > sizeBytes)
        return note(kShape);
    std::memcpy(&positionMask, data + at, 4);
    at += 4u;
    if (!nextCode(data, sizeBytes, at, code) || (code >> 24) != 0x78u || (code & 0xBFFFu) != 0x8001u)
        return note(kShape);
    const uint32_t num = (code >> 16) & 0xFFu;
    const int32_t count = static_cast<int32_t>(num);
    if (count < 2 || count > kMaxCount)
        return note(kShape);
    const uint8_t *const positions = data + at;
    at += num * 12u;
    // STMASK, texture coordinates
    if (!nextCode(data, sizeBytes, at, code) || (code >> 24) != 0x20u || at + 4u > sizeBytes)
        return note(kShape);
    std::memcpy(&textureMask, data + at, 4);
    at += 4u;
    if (!nextCode(data, sizeBytes, at, code) || (code >> 24) != 0x74u || (code & 0xBFFFu) != 0x8002u || ((code >> 16) & 0xFFu) != num)
        return note(kShape);
    const uint8_t *const texture = data + at;
    at += num * 8u;
    // colours: unsigned bytes
    if (!nextCode(data, sizeBytes, at, code) || (code >> 24) != 0x6Eu || (code & 0xFFFFu) != 0xC003u || ((code >> 16) & 0xFFu) != num)
        return note(kShape);
    const uint8_t *const colours = data + at;
    at += num * 4u;
    if (at > sizeBytes || !nextCode(data, sizeBytes, at, code) || (code >> 24) != 0x17u) // MSCNT
        return note(kShape);

    // Masks (first write cycle, two bits a lane: 0 data, 1 row, 2 column, 3 keep). Positions: x y z from the data
    // (w is never read). Texture: s t from the data, z and w each from the row or the column register.
    const uint32_t tz = (textureMask >> 4) & 3u, tw = (textureMask >> 6) & 3u;
    if ((positionMask & 0x3Fu) != 0u || (textureMask & 0xFu) != 0u || tz == 0u || tz == 3u || tw == 0u || tw == 3u)
        return note(kMask);
    const uint32_t textureZw[2] = {tz == 1u ? r.row[2] : r.col[0], tw == 1u ? r.row[3] : r.col[0]};

    VU1Interpreter &vu = g_runtime->vu1();
    // The same batch for the clipping program.
    if (g_lit && blockProgram(memory) == 3)
    {
        VU1State &cs = Vu1Compiled::state(vu);
        uint8_t *const vuData = memory.getVU1Data();
        const uint32_t top = r.tops & 0x3FFu, outTop = top + 224u;
        const uint32_t wMode = (positionMask >> 6) & 3u;
        uint64_t tag = 0;
        std::memcpy(&tag, data + pos, 8);
        const auto report = [](uint64_t &counter) {
            ++counter;
            static uint64_t calls = 0;
            if ((++calls & 0x3FFFFu) == 0u)
                std::fprintf(stderr, "[tc3:dl] clipping program batches done=%llu needs clipper=%llu zero w=%llu state=%llu\n",
                             static_cast<unsigned long long>(g_clip_done), static_cast<unsigned long long>(g_clip_clipper),
                             static_cast<unsigned long long>(g_clip_zero), static_cast<unsigned long long>(g_clip_state));
            return false;
        };
        if (!vuData || count > kClipMaxCount || (wMode != 1u && wMode != 2u) || Vu1Compiled::dlReadyUnit(vu) != 0 ||
            (cs.pc != 0x120u && cs.pc != 0x328u) || outTop + 1u + 3u * num > 1024u || (tag & 0x7FFFu) != static_cast<uint64_t>(count) ||
            ((tag >> 15) & 1u) == 0u || ((tag >> 58) & 3u) != 0u || ((tag >> 60) & 0xFu) != 3u)
            return report(g_clip_state);
        const uint32_t positionW = wMode == 1u ? r.row[3] : r.col[0];
        alignas(16) uint8_t packet[(1 + 3 * kClipMaxCount) * 16];
        uint32_t clipLeft = 0;
        const unsigned int csr = _mm_getcsr();
        _mm_setcsr(csr | 0x6000u);
        const int result = clipEmit(data + pos, positions, positionW, texture, textureZw, colours, count, cs.vf, packet, &clipLeft);
        _mm_setcsr(csr);
        if (result != 0)
            return report(result == -1 ? g_clip_zero : g_clip_clipper);
        const uint32_t packetBytes = (1u + 3u * num) * 16u;
        if (g_litVerify)
        {
            g_litExpected.valid = true;
            g_litExpected.skip = 0u;
            g_litExpected.outTop = outTop;
            g_litExpected.bytes = packetBytes;
            g_litExpected.pc = 0x328u;
            g_litExpected.clip = clipLeft;
            std::memcpy(g_litExpected.packet, packet, packetBytes);
            return false;
        }
        // the input buffer as the four unpacks leave it, the packet where the program builds it
        std::memcpy(vuData + top * 16u, data + pos, 16);
        uint8_t *v = vuData + (top + 1u) * 16u;
        for (uint32_t k = 0; k < num; ++k, v += 48)
        {
            std::memcpy(v, positions + 12u * k, 12);
            std::memcpy(v + 12, &positionW, 4);
            std::memcpy(v + 16, texture + 8u * k, 8);
            std::memcpy(v + 24, textureZw, 8);
            uint32_t packed;
            std::memcpy(&packed, colours + 4u * k, 4);
            _mm_storeu_si128(reinterpret_cast<__m128i *>(v + 32), _mm_cvtepu8_epi32(_mm_cvtsi32_si128(static_cast<int>(packed))));
        }
        std::memcpy(vuData + outTop * 16u, packet, packetBytes);
        dlSubmit(memory, vuData + outTop * 16u, packetBytes);
        cs.clip = clipLeft;
        Vu1Compiled::workingClip(vu) = clipLeft;
        r.mask = textureMask;
        r.code = code;
        r.num = (code >> 16) & 0xFFu;
        r.top = top;
        r.itop = r.itops & 0x3FFu;
        r.tops = ((r.stat & (1u << 7)) != 0u) ? (r.base & 0x3FFu) : ((r.base + r.ofst) & 0x3FFu);
        r.stat ^= (1u << 7); // DBF
        cs.top = top;
        cs.itop = r.itop;
        cs.stoppedByD = false;
        cs.stoppedByT = false;
        cs.pc = 0x328u;
        pos = at;
        report(g_clip_done);
        return true;
    }
    if (const int why = Vu1Compiled::dlReady(vu, memory))
        return note(why == 2 ? kEntry : why == 3 ? kProgram : why == 4 ? kPipeline : kUnit);
    VU1State &s = Vu1Compiled::state(vu);
    if (s.vi[7] != 0x7FFF)
        return note(kUnit);
    uint64_t tag = 0;
    std::memcpy(&tag, data + pos, 8);
    // The program takes its vertex count from the tag's NLOOP, and XGKICK sends what the tag describes: one PACKED
    // tag with EOP and three registers a vertex is exactly this batch.
    if ((tag & 0x7FFFu) != static_cast<uint64_t>(count) || ((tag >> 15) & 1u) == 0u || ((tag >> 58) & 3u) != 0u || ((tag >> 60) & 0xFu) != 3u)
        return note(kTag);

    alignas(16) float rows[8][4];
    std::memcpy(rows[0], s.vf[1], 64);
    std::memcpy(rows[4], s.vf[13], 64);
    // The input buffer exactly as the four unpacks leave it. The program's last CLIP reads one vertex past the batch
    // (whatever an earlier, longer batch left there), and other programs may look at the buffer too.
    uint8_t *const vuData = memory.getVU1Data();
    const uint32_t top = r.tops & 0x3FFu;
    const uint32_t outTop = top + 256u;
    if (!vuData || outTop + 1u + 3u * num > 1024u)
        return note(kUnit); // a buffer that wraps: the old path
    std::memcpy(vuData + top * 16u, data + pos, 16);
    {
        uint8_t *v = vuData + (top + 1u) * 16u;
        const uint32_t positionW = ((positionMask >> 6) & 3u) == 1u ? r.row[3] : r.col[0];
        if (((positionMask >> 6) & 3u) == 0u || ((positionMask >> 6) & 3u) == 3u)
            return note(kMask);
        for (uint32_t k = 0; k < num; ++k, v += 48)
        {
            std::memcpy(v, positions + 12u * k, 12);
            std::memcpy(v + 12, &positionW, 4);
            std::memcpy(v + 16, texture + 8u * k, 8);
            std::memcpy(v + 24, textureZw, 8);
            uint32_t packed;
            std::memcpy(&packed, colours + 4u * k, 4);
            _mm_storeu_si128(reinterpret_cast<__m128i *>(v + 32), _mm_cvtepu8_epi32(_mm_cvtsi32_si128(static_cast<int>(packed))));
        }
    }
    // The packet is built where the program builds it, in the buffer's second half, and sent from there.
    uint8_t *const packet = vuData + outTop * 16u;
    uint32_t clipLeft = 0;
    const unsigned int csr = _mm_getcsr();
    _mm_setcsr(csr | 0x6000u); // round toward zero, as the unit runs
    const int flagged = tc3P31Emit(data + pos, positions, texture, textureZw, colours, count,
                                   static_cast<uint32_t>(static_cast<uint16_t>(s.vi[7] + 1)), rows, s.vf[0][3], packet,
                                   vuData + ((top + 1u + 3u * num) & 0x3FFu) * 16u, &clipLeft);
    _mm_setcsr(csr);
    if (flagged < 0)
        return note(kZeroW); // the old path redoes the unpacks and the packet
    dlSubmit(memory, packet, (1u + 3u * num) * 16u);
    s.clip = clipLeft;
    Vu1Compiled::workingClip(vu) = clipLeft;

    // The VIF registers as these codes leave them; the unit as the program's end leaves it.
    r.mask = textureMask;
    r.code = code;
    r.num = (code >> 16) & 0xFFu;
    const uint32_t runTop = r.tops & 0x3FFu;
    r.top = runTop;
    r.itop = r.itops & 0x3FFu;
    r.tops = ((r.stat & (1u << 7)) != 0u) ? (r.base & 0x3FFu) : ((r.base + r.ofst) & 0x3FFu);
    r.stat ^= (1u << 7); // DBF
    s.top = runTop;
    s.itop = r.itop;
    s.stoppedByD = false;
    s.stoppedByT = false;
    s.pc = flagged ? 0x168u : 0x1b8u;
    g_vertices += static_cast<uint64_t>(count);
    pos = at;
    return note(kDone);
}

// For the flight recorder (tc3_recorder.cpp), on the worker thread: batches on the fast path, of the wrong shape, and
// of a program with no fast path, so far.
void tc3DlCounts(uint64_t out[3]) { out[0] = g_counts[kDone]; out[1] = g_counts[kShape]; out[2] = g_counts[kProgram]; }
