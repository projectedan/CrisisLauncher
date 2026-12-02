// Based on Blackline Interactive implementation
#include "runtime/ps2_memory.h"
#include <cstring>
#include <functional>
#include "runtime/ps2_vif_unpack_fast.h"
#include "runtime/ps2_vu1.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#include <array>
#include <cstdlib>
#include <cstdio>
#include <stdexcept>
#include <memory>

enum VIFCmd : uint8_t
{
    VIF_NOP = 0x00,
    VIF_STCYCL = 0x01,
    VIF_OFFSET = 0x02,
    VIF_BASE = 0x03,
    VIF_ITOP = 0x04,
    VIF_STMOD = 0x05,
    VIF_MSKPATH3 = 0x06,
    VIF_MARK = 0x07,
    VIF_FLUSHE = 0x10,
    VIF_FLUSH = 0x11,
    VIF_FLUSHA = 0x13,
    VIF_MSCAL = 0x14,
    VIF_MSCALF = 0x15,
    VIF_MSCNT = 0x17,
    VIF_STMASK = 0x20,
    VIF_STROW = 0x30,
    VIF_STCOL = 0x31,
    VIF_MPG = 0x4A,
    VIF_DIRECT = 0x50,
    VIF_DIRECTHL = 0x51,
};

namespace
{
    constexpr uint8_t kGifFmtImage = 2u;

    uint32_t pendingGifImageQwc(const uint8_t *data, uint32_t sizeBytes)
    {
        if (!data || sizeBytes < 16u)
            return 0u;

        uint32_t offset = 0u;
        while (offset + 16u <= sizeBytes)
        {
            uint64_t tagLo = 0u;
            std::memcpy(&tagLo, data + offset, sizeof(tagLo));
            offset += 16u;

            const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
            const uint8_t flg = static_cast<uint8_t>((tagLo >> 58) & 0x3u);
            uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
            if (nreg == 0u)
                nreg = 16u;

            uint64_t payloadBytes = 0u;
            if (flg == 0u) // PACKED
            {
                payloadBytes = static_cast<uint64_t>(nloop) * nreg * 16ull;
            }
            else if (flg == 1u) // REGLIST, padded to a quadword
            {
                payloadBytes = static_cast<uint64_t>(nloop) * nreg * 8ull;
                payloadBytes = (payloadBytes + 15ull) & ~15ull;
            }
            else if (flg == kGifFmtImage || flg == 3u) // FLG=3 ("disabled" in the GS manual) behaves exactly like IMAGE: NLOOP qwords of image data.
            {
                payloadBytes = static_cast<uint64_t>(nloop) * 16ull;
                const uint64_t availableBytes = sizeBytes - offset;
                if (payloadBytes > availableBytes)
                {
                    return static_cast<uint32_t>((payloadBytes - availableBytes) / 16ull);
                }
            }
            else
            {
                return 0u;
            }

            if (payloadBytes > static_cast<uint64_t>(sizeBytes - offset))
                return 0u;
            offset += static_cast<uint32_t>(payloadBytes);
        }

        return 0u;
    }
}

void PS2Memory::processVIF0Data(uint32_t srcPhys, uint32_t sizeBytes)
{
    if (sizeBytes == 0u || srcPhys >= PS2_RAM_SIZE)
        return;

    const uint64_t requestedEnd = static_cast<uint64_t>(srcPhys) + static_cast<uint64_t>(sizeBytes);
    if (requestedEnd > static_cast<uint64_t>(PS2_RAM_SIZE))
        sizeBytes = PS2_RAM_SIZE - srcPhys;

    processVIF0Data(m_rdram + srcPhys, sizeBytes);
}

void PS2Memory::processVIF0Data(const uint8_t *data, uint32_t sizeBytes)
{
    if (sizeBytes == 0u)
        return;

    uint32_t pos = 0;
    while (pos + 4 <= sizeBytes)
    {
        uint32_t cmd = 0u;
        std::memcpy(&cmd, data + pos, sizeof(cmd));
        pos += 4u;

        const uint8_t opcode = static_cast<uint8_t>((cmd >> 24) & 0x7Fu);
        const uint16_t imm = static_cast<uint16_t>(cmd & 0xFFFFu);
        const uint8_t num = static_cast<uint8_t>((cmd >> 16) & 0xFFu);
        const bool irq = (cmd & 0x80000000u) != 0u;

        vif0_regs.code = cmd;
        vif0_regs.num = num;
        if (irq)
            vif0_regs.stat |= (1u << 11);

        if (opcode == VIF_NOP)
        {
            continue;
        }
        else if (opcode == VIF_STCYCL)
        {
            vif0_regs.cycle = imm;
            continue;
        }
        else if (opcode == VIF_ITOP)
        {
            vif0_regs.itops = imm & 0x3FFu;
            continue;
        }
        else if (opcode == VIF_STMOD)
        {
            vif0_regs.mode = imm & 3u;
            continue;
        }
        else if (opcode == VIF_MARK)
        {
            vif0_regs.mark = imm;
            vif0_regs.stat |= (1u << 6);
            continue;
        }
        else if (opcode == VIF_FLUSHE || opcode == VIF_FLUSH || opcode == VIF_FLUSHA)
        {
            continue;
        }
        else if (opcode == VIF_STMASK)
        {
            if (pos + 4u > sizeBytes)
                break;
            std::memcpy(&vif0_regs.mask, data + pos, sizeof(vif0_regs.mask));
            pos += 4u;
            continue;
        }
        else if (opcode == VIF_STROW)
        {
            if (pos + 16u > sizeBytes)
                break;
            std::memcpy(vif0_regs.row, data + pos, 16u);
            pos += 16u;
            continue;
        }
        else if (opcode == VIF_STCOL)
        {
            if (pos + 16u > sizeBytes)
                break;
            std::memcpy(vif0_regs.col, data + pos, 16u);
            pos += 16u;
            continue;
        }
        else if (opcode == VIF_MPG)
        {
            const uint32_t destAddr = static_cast<uint32_t>(imm & 0x1FFu) * 8u;
            const uint32_t instructionCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            const uint32_t mpgBytes = instructionCount * 8u;
            uint32_t copyBytes = 0u;
            if (m_vu0Code && destAddr < PS2_VU0_CODE_SIZE && mpgBytes > 0u)
            {
                copyBytes = mpgBytes;
                if (destAddr + copyBytes > PS2_VU0_CODE_SIZE)
                    copyBytes = PS2_VU0_CODE_SIZE - destAddr;
                if (pos + copyBytes <= sizeBytes)
                {
                    std::memcpy(m_vu0Code + destAddr, data + pos, copyBytes);
                    markVU0CodeModified();
                }
            }

            pos += mpgBytes;
            if (pos > sizeBytes)
                break;
            continue;
        }
        else if ((opcode & 0x60u) == 0x60u)
        {
            const uint8_t vn = static_cast<uint8_t>((opcode >> 2) & 0x3u);
            const uint8_t vl = static_cast<uint8_t>(opcode & 0x3u);
            const int components = static_cast<int>(vn) + 1;
            int bitsPerComponent = 32;
            switch (vl)
            {
            case 0:
                bitsPerComponent = 32;
                break;
            case 1:
                bitsPerComponent = 16;
                break;
            case 2:
                bitsPerComponent = 8;
                break;
            case 3:
                bitsPerComponent = (vn == 3u) ? 4 : 16;
                break;
            default:
                break;
            }
            const int bitsPerVector = (vl == 3u && vn == 3u) ? 16 : (components * bitsPerComponent);
            uint32_t bytesPerVector = static_cast<uint32_t>((bitsPerVector + 7) / 8);
            const uint32_t writeVectorCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            uint32_t cl = vif0_regs.cycle & 0xFFu;
            uint32_t wl = (vif0_regs.cycle >> 8) & 0xFFu;
            if (cl == 0u)
                cl = 1u;
            if (wl == 0u)
                wl = 1u;
            uint32_t sourceVectorCount = writeVectorCount;
            if (cl < wl)
            {
                const uint32_t fullBlocks = writeVectorCount / wl;
                uint32_t remainder = writeVectorCount % wl;
                if (remainder > cl)
                    remainder = cl;
                sourceVectorCount = fullBlocks * cl + remainder;
            }
            uint32_t totalBytes = sourceVectorCount * bytesPerVector;
            totalBytes = (totalBytes + 3u) & ~3u;

            if (m_vu0Data && pos + totalBytes <= sizeBytes && vl == 0u)
            {
                uint32_t vuAddr = static_cast<uint32_t>(imm & 0x3FFu);
                if ((imm & 0x8000u) != 0u)
                    vuAddr = (vuAddr + (vif0_regs.tops & 0x3FFu)) & 0x3FFu;
                const uint8_t *srcBase = data + pos;
                uint32_t srcIndex = 0u;
                for (uint32_t writeIndex = 0; writeIndex < writeVectorCount; ++writeIndex)
                {
                    const uint32_t cyclePos = writeIndex % wl;
                    const bool sourceAvailable = (cl >= wl) || (cyclePos < cl);
                    uint32_t destVec = (cl >= wl) ? ((vuAddr + (writeIndex / wl) * cl + cyclePos) & 0x3FFu)
                                                  : ((vuAddr + writeIndex) & 0x3FFu);
                    const uint32_t destOff = destVec * 16u;
                    if (destOff + 16u > PS2_VU0_DATA_SIZE)
                    {
                        if (sourceAvailable && srcIndex < sourceVectorCount)
                            ++srcIndex;
                        continue;
                    }
                    if (!sourceAvailable || srcIndex >= sourceVectorCount)
                        continue;
                    const uint8_t *srcVec = srcBase + srcIndex * bytesPerVector;
                    ++srcIndex;
                    uint32_t lanes[4] = {0u, 0u, 0u, 0u};
                    std::memcpy(lanes, m_vu0Data + destOff, sizeof(lanes));
                    const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                    for (uint32_t c = 0; c < limit; ++c)
                    {
                        uint32_t scalar = 0u;
                        std::memcpy(&scalar, srcVec + c * 4u, sizeof(scalar));
                        lanes[c] = scalar;
                    }
                    _mm_storeu_si128(reinterpret_cast<__m128i *>(m_vu0Data + destOff), _mm_loadu_si128(reinterpret_cast<const __m128i *>(lanes)));
                }
            }
            pos += totalBytes;
            if (pos > sizeBytes)
                break;
            continue;
        }
        else
        {
            break;
        }
    }
}

// [tc2-recomp] For VU1Interpreter::Tc2Track: the lanes (x = 8 ... w = 1) of each qword an UNPACK gives a value, as
// the loop in processVIF1Data writes them. A lane the mask protects, or one the format has no component for, keeps
// what was there and is not marked.
static void tc2MarkUnpack(uint8_t *written, uint32_t writes, uint32_t vuAddr, uint32_t cl, uint32_t wl, uint32_t vn,
                          uint32_t vl, bool maskEnable, uint32_t mask)
{
    uint8_t dataLanes[4], fillLanes[4];
    const uint32_t components = vn + 1u;
    const bool handled = vl != 3u || vn == 3u;
    for (uint32_t cyc = 0; cyc < 4u; ++cyc)
    {
        uint8_t fromData = 0, fromFill = 0;
        for (uint32_t field = 0; field < 4u; ++field)
        {
            const uint32_t spec = maskEnable ? (mask >> ((cyc * 4u + field) * 2u)) & 3u : 0u;
            const uint8_t bit = static_cast<uint8_t>(8u >> field);
            if (spec == 1u || spec == 2u)
            {
                fromData |= bit;
                fromFill |= bit;
            }
            else if (spec == 0u)
            {
                fromFill |= bit;
                if (handled && ((vl == 3u && vn == 3u) || components == 1u || field < components))
                    fromData |= bit;
            }
        }
        dataLanes[cyc] = fromData;
        fillLanes[cyc] = fromFill;
    }
    for (uint32_t writeIndex = 0; writeIndex < writes; ++writeIndex)
    {
        const uint32_t cyclePos = wl == 1u ? 0u : writeIndex % wl;
        const bool available = (cl >= wl) || (cyclePos < cl);
        const uint32_t destVec = (cl >= wl) ? ((vuAddr + (writeIndex / wl) * cl + cyclePos) & 0x3FFu) : ((vuAddr + writeIndex) & 0x3FFu);
        written[destVec] |= (available ? dataLanes : fillLanes)[cyclePos > 3u ? 3u : cyclePos];
    }
}

void PS2Memory::processVIF1Data(uint32_t srcPhys, uint32_t sizeBytes)
{
    if (sizeBytes == 0u || srcPhys >= PS2_RAM_SIZE)
        return;

    const uint64_t requestedEnd = static_cast<uint64_t>(srcPhys) + static_cast<uint64_t>(sizeBytes);
    if (requestedEnd > static_cast<uint64_t>(PS2_RAM_SIZE))
        sizeBytes = PS2_RAM_SIZE - srcPhys;

    processVIF1Data(m_rdram + srcPhys, sizeBytes);
}

void PS2Memory::processVIF1Data(const uint8_t *data, uint32_t sizeBytes)
{
    if (sizeBytes == 0u)
        return;

    // [tc2-recomp] On a helper thread (tc2Vif1RunParallel) these names mean that thread's own VIF1 and VU1.
    Tc2Vif1Context *const context = t_tc2Vif1Context;
    VIFRegisters &vif1_regs = context ? context->regs : this->vif1_regs;
    uint8_t *const m_vu1Data = context ? context->data : this->m_vu1Data;
    uint8_t *const m_vu1Code = context ? context->code : this->m_vu1Code;
    uint32_t &m_vif1PendingPath2ImageQwc = context ? context->imageQwc : this->m_vif1PendingPath2ImageQwc;
    bool &m_vif1PendingPath2DirectHl = context ? context->imageHl : this->m_vif1PendingPath2DirectHl;
    bool &m_vif1PendingImageRaw = context ? context->imageRaw : this->m_vif1PendingImageRaw;

    uint32_t pos = 0;

    while (pos + 4 <= sizeBytes)
    {
        // [tc2-recomp] Only when the announcing DIRECT was cut short. Time Crisis II sends a complete DIRECTHL of
        // six qwords ending in an IMAGE tag, then NOP, then DIRECTHL 4096 with the pixels: taken raw from here, the
        // picture started with those two VIF codes and its last eight bytes were read as VIF codes, which lost the
        // two uploads behind it (the main menu's video strips at 0x2D78 and 0x2C78 never reached the GS).
        if (m_vif1PendingPath2ImageQwc != 0u && m_vif1PendingImageRaw)
        {
            const uint32_t availableQw = (sizeBytes - pos) / 16u;
            if (availableQw == 0u)
            {
                break;
            }

            const uint32_t chunkQw = std::min<uint32_t>(m_vif1PendingPath2ImageQwc, availableQw);
            std::vector<uint8_t> imagePacket(16u + static_cast<size_t>(chunkQw) * 16u, 0u);
            const uint64_t imageTag =
                static_cast<uint64_t>(chunkQw & 0x7FFFu) |
                ((m_vif1PendingPath2ImageQwc == chunkQw) ? (1ull << 15) : 0ull) |
                (static_cast<uint64_t>(kGifFmtImage) << 58);
            std::memcpy(imagePacket.data(), &imageTag, sizeof(imageTag));
            std::memcpy(imagePacket.data() + 16u, data + pos, static_cast<size_t>(chunkQw) * 16u);
            // [tc3-recomp] The IMAGE tag in front of this data is made up here (the game sent the real tag at the
            // end of the previous DIRECT). Consumers of the raw GS stream (GS dump, PCSX2 GS) must not see it twice.
            extern thread_local uint32_t g_tc3GifSyntheticPrefixBytes;
            g_tc3GifSyntheticPrefixBytes = 16u;
            submitGifPacket(GifPathId::Path2, imagePacket.data(), static_cast<uint32_t>(imagePacket.size()), true, m_vif1PendingPath2DirectHl);
            g_tc3GifSyntheticPrefixBytes = 0u;

            pos += chunkQw * 16u;
            m_vif1PendingPath2ImageQwc -= chunkQw;
            if (m_vif1PendingPath2ImageQwc == 0u)
            {
                m_vif1PendingPath2DirectHl = false;
            }
            continue;
        }

        uint32_t cmd;
        memcpy(&cmd, data + pos, 4);
        pos += 4;

        uint8_t opcode = (cmd >> 24) & 0x7F;
        uint16_t imm = cmd & 0xFFFF;
        uint8_t num = (cmd >> 16) & 0xFF;
        const bool irq = (cmd & 0x80000000u) != 0u;
        {
            // [tc3-recomp] probe: VIF1 command histogram, printed by the [run:vif] log.
            extern std::atomic<uint32_t> g_tc3VifOpCounts[128];
            // [tc2-recomp] not from several threads at once (the shared counters would slow them all), and as a
            // plain add: one thread counts, the log only reads. The locked add was run 117,000 times a chain.
            if (!context)
                g_tc3VifOpCounts[opcode].store(g_tc3VifOpCounts[opcode].load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
        }

        // Track most-recent command for VIFn_CODE emulation.
        vif1_regs.code = cmd;
        vif1_regs.num = num;
        if (irq)
            vif1_regs.stat |= (1u << 11); // INT

        if (opcode == VIF_NOP)
        {
            continue;
        }
        // [tc2-recomp] Half of a chain's codes are UNPACKs (60,000 of 117,000): they go straight to their branch,
        // not through the twelve tests ahead of it.
        if ((opcode & 0x60) == 0x60)
            goto tc2Unpack;
        if (opcode == VIF_STCYCL)
        {
            vif1_regs.cycle = imm;
            continue;
        }
        else if (opcode == VIF_OFFSET)
        {
            // VIF double-buffer setup. OFFSET clears DBF and resets TOPS to BASE.
            // Do not rewrite BASE from the previous TOPS value.
            vif1_regs.ofst = imm & 0x3FFu;
            vif1_regs.tops = vif1_regs.base & 0x3FFu;
            vif1_regs.stat &= ~(1u << 7); // clear DBF
            continue;
        }
        else if (opcode == VIF_BASE)
        {
            // BASE only updates the base register. TOPS changes on OFFSET/MSCAL.
            vif1_regs.base = imm & 0x3FFu;
            continue;
        }
        else if (opcode == VIF_ITOP)
        {
            // ITOP VIFcode writes pending ITOPS; VU XITOP observes it after MSCAL/MSCNT.
            vif1_regs.itops = imm & 0x3FFu;
            continue;
        }
        else if (opcode == VIF_STMOD)
        {
            vif1_regs.mode = imm & 3u;
            continue;
        }
        else if (opcode == VIF_MSKPATH3)
        {
            // VIF command docs: MSKPATH3 uses IMMEDIATE bit 15.
            const bool wasMasked = m_path3Masked;
            m_path3Masked = (imm & 0x8000u) != 0u;
            if (wasMasked && !m_path3Masked)
                flushMaskedPath3Packets();
            continue;
        }
        else if (opcode == VIF_MARK)
        {
            vif1_regs.mark = imm;
            vif1_regs.stat |= (1u << 6); // MRK
            continue;
        }
        else if (opcode == VIF_FLUSHE || opcode == VIF_FLUSH || opcode == VIF_FLUSHA)
        {
            continue;
        }
        else if (opcode == VIF_MSCAL || opcode == VIF_MSCALF)
        {
            uint32_t startPC = (uint32_t)imm * 8u;

            const uint32_t runTop = vif1_regs.tops & 0x3FFu;
            const uint32_t runItop = vif1_regs.itops & 0x3FFu;
            vif1_regs.top = runTop;
            vif1_regs.itop = runItop;

            const bool dbf = (vif1_regs.stat & (1u << 7)) != 0u;
            if (dbf)
                vif1_regs.tops = vif1_regs.base & 0x3FFu;
            else
                vif1_regs.tops = (vif1_regs.base + vif1_regs.ofst) & 0x3FFu;
            vif1_regs.stat ^= (1u << 7); // toggle DBF

            if (m_vu1MscalCallback)
                m_vu1MscalCallback(startPC, runTop, runItop);
            continue;
        }
        else if (opcode == VIF_MSCNT)
        {
            const uint32_t runTop = vif1_regs.tops & 0x3FFu;
            const uint32_t runItop = vif1_regs.itops & 0x3FFu;
            vif1_regs.top = runTop;
            vif1_regs.itop = runItop;

            const bool dbf = (vif1_regs.stat & (1u << 7)) != 0u;
            if (dbf)
                vif1_regs.tops = vif1_regs.base & 0x3FFu;
            else
                vif1_regs.tops = (vif1_regs.base + vif1_regs.ofst) & 0x3FFu;
            vif1_regs.stat ^= (1u << 7); // toggle DBF

            if (m_vu1MscntCallback)
                m_vu1MscntCallback(runTop, runItop);
            continue;
        }
        else if (opcode == VIF_STMASK)
        {
            if (pos + 4 > sizeBytes)
                break;
            uint32_t maskValue = 0;
            std::memcpy(&maskValue, data + pos, sizeof(maskValue));
            vif1_regs.mask = maskValue;
            pos += 4;
            continue;
        }
        else if (opcode == VIF_STROW)
        {
            if (pos + 16 > sizeBytes)
                break;
            std::memcpy(vif1_regs.row, data + pos, 16);
            pos += 16;
            continue;
        }
        else if (opcode == VIF_STCOL)
        {
            if (pos + 16 > sizeBytes)
                break;
            std::memcpy(vif1_regs.col, data + pos, 16);
            pos += 16;
            continue;
        }
        else if (opcode == VIF_MPG)
        {
            uint32_t destAddr = (uint32_t)imm * 8u;
            const uint32_t instructionCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            const uint32_t mpgBytes = instructionCount * 8u;
            if (m_vu1Code && destAddr < PS2_VU1_CODE_SIZE && mpgBytes > 0)
            {
                uint32_t copyBytes = mpgBytes;
                if (destAddr + copyBytes > PS2_VU1_CODE_SIZE)
                    copyBytes = PS2_VU1_CODE_SIZE - destAddr;
                if (pos + copyBytes <= sizeBytes)
                {
                    std::memcpy(m_vu1Code + destAddr, data + pos, copyBytes);
                    markVU1ProgramLoaded(destAddr, copyBytes);
                }
            }
            pos += mpgBytes;
            if (pos > sizeBytes)
                break;
            continue;
        }
        else if (opcode == VIF_DIRECT || opcode == VIF_DIRECTHL)
        {
            uint32_t qwCount = imm;
            if (qwCount == 0)
                qwCount = 65536;
            const uint32_t availableQw = (sizeBytes - pos) / 16u;
            const bool truncated = qwCount > availableQw;
            if (qwCount > availableQw)
                qwCount = availableQw;

            if (qwCount > 0)
            {
                const bool directHl = (opcode == VIF_DIRECTHL);
                uint32_t skipQw = 0u;
                if (m_vif1PendingPath2ImageQwc != 0u && !m_vif1PendingImageRaw)
                {
                    // [tc2-recomp] the pixels an earlier, complete DIRECT announced: the start of this payload
                    skipQw = std::min<uint32_t>(m_vif1PendingPath2ImageQwc, qwCount);
                    std::vector<uint8_t> imagePacket(16u + static_cast<size_t>(skipQw) * 16u, 0u);
                    const uint64_t imageTag =
                        static_cast<uint64_t>(skipQw & 0x7FFFu) |
                        ((m_vif1PendingPath2ImageQwc == skipQw) ? (1ull << 15) : 0ull) |
                        (static_cast<uint64_t>(kGifFmtImage) << 58);
                    std::memcpy(imagePacket.data(), &imageTag, sizeof(imageTag));
                    std::memcpy(imagePacket.data() + 16u, data + pos, static_cast<size_t>(skipQw) * 16u);
                    extern thread_local uint32_t g_tc3GifSyntheticPrefixBytes;
                    g_tc3GifSyntheticPrefixBytes = 16u;
                    submitGifPacket(GifPathId::Path2, imagePacket.data(), static_cast<uint32_t>(imagePacket.size()), true, directHl);
                    g_tc3GifSyntheticPrefixBytes = 0u;
                    m_vif1PendingPath2ImageQwc -= skipQw;
                    if (m_vif1PendingPath2ImageQwc == 0u)
                        m_vif1PendingPath2DirectHl = false;
                }
                if (qwCount > skipQw)
                {
                    const uint8_t *rest = data + pos + static_cast<size_t>(skipQw) * 16u;
                    const uint32_t restBytes = (qwCount - skipQw) * 16u;
                    submitGifPacket(GifPathId::Path2, rest, restBytes, true, directHl);

                    const uint32_t pendingImageQw = pendingGifImageQwc(rest, restBytes);
                    if (pendingImageQw != 0u)
                    {
                        m_vif1PendingPath2ImageQwc = pendingImageQw;
                        m_vif1PendingPath2DirectHl = directHl;
                        // TC2_VIF1_IMAGE_RAW=1 (test, 2026-11-18): the image always read raw from the list, as before
                        // the fix above (to compare a game's packets with and without it)
                        static const bool rawAlways = [] { const char *v = std::getenv("TC2_VIF1_IMAGE_RAW"); return v && v[0] == '1'; }();
                        m_vif1PendingImageRaw = truncated || rawAlways;
                    }
                }
            }

            pos += qwCount * 16;
            if (truncated)
            {
                pos = sizeBytes;
                break;
            }
            continue;
        }
        else if ((opcode & 0x60) == 0x60)
        {
        tc2Unpack:
            // [tc3-recomp] TC3_DL=1, the rebuilt draw path (src/game/tc3_dl.cpp): a V4-32 unpack that is one whole
            // batch of the main geometry program, with the program start that follows it, becomes a GS packet
            // straight from these bytes. true: done, pos is past the program start.
            // [tc2-recomp] asked only with TC3_DL=1 (it is Time Crisis 3's; off here): a call a V4-32 unpack saved
            static const bool rebuiltDraw = [] { const char *v = std::getenv("TC3_DL"); return v && v[0] == '1'; }();
            if (rebuiltDraw && opcode == 0x6Cu)
            {
                extern bool tc3DlBatch(PS2Memory &memory, const uint8_t *data, uint32_t &pos, uint32_t sizeBytes, uint32_t cmd);
                if (tc3DlBatch(*this, data, pos, sizeBytes, cmd))
                    continue;
            }
            // [tc2-recomp] The short way for what this game sends nearly always: 32-bit components, one vector
            // written a cycle (wl = 1, any skip), no offset mode, no wrap round VU memory. Same values as
            // tc3vif::unpack below (which the generic loop is checked against with TC3_VIF_UNPACK_VERIFY): raw
            // lanes from the data (a lane the format has no component for keeps what was there, an S-32 fills
            // all four), masked lanes from the row / column registers or kept. 60,000 commands a chain came
            // through the general set-up for a handful of vectors each.
            {
                // TC2_MT_SHORT_UNPACK=0 (test): units running ahead take the general loop, as before 2026-11-18
                static const bool tc2ShortUnpackPlain = [] { const char *v = std::getenv("TC2_MT_SHORT_UNPACK"); return v && v[0] == '0'; }();
                static const bool shortWay = [] {
                    const char *fast = std::getenv("TC3_VIF_UNPACK_FAST"), *off = std::getenv("TC2_VIF_UNPACK_SHORT");
                    return fast && fast[0] == '1' && std::getenv("TC3_VIF_UNPACK_VERIFY") == nullptr && !(off && off[0] == '0'); }();
                const uint32_t cycle = vif1_regs.cycle;
                if (shortWay && (opcode & 0x3u) == 0u && (cycle >> 8) == 1u && (cycle & 0xFFu) != 0u && (vif1_regs.mode & 1u) == (vif1_regs.mode >> 1 & 1u) &&
                    m_vu1Data && !(context && context->vu->m_tc2.written && tc2ShortUnpackPlain))
                {
                    const uint32_t count = (num == 0u) ? 256u : static_cast<uint32_t>(num);
                    const uint32_t comps = ((opcode >> 2) & 0x3u) + 1u;
                    const uint32_t bytes = count * comps * 4u;
                    const uint32_t step = cycle & 0xFFu;
                    uint32_t first = static_cast<uint32_t>(imm) & 0x3FFu;
                    if ((imm & 0x8000u) != 0u)
                        first = (first + (vif1_regs.tops & 0x3FFu)) & 0x3FFu;
                    const uint8_t *src = data + pos;
                    if (pos + bytes <= sizeBytes && first + (count - 1u) * step < 1024u &&
                        (src + bytes <= m_vu1Data || src >= m_vu1Data + PS2_VU1_DATA_SIZE))
                    {
                        uint8_t *to = m_vu1Data + first * 16u;
                        const uint32_t mask = (opcode & 0x10u) ? vif1_regs.mask : 0u;
                        // [tc2-recomp] 2026-11-18: a unit running ahead (several threads) notes the lanes written, as
                        // tc2MarkUnpack does for the general loop: with wl = 1 every vector takes the mask's first cycle
                        if (context && context->vu->m_tc2.written)
                        {
                            uint8_t lanes = 0;
                            for (uint32_t field = 0; field < 4u; ++field)
                            {
                                const uint32_t selection = (mask >> (field * 2u)) & 3u;
                                if (selection == 1u || selection == 2u || (selection == 0u && (comps == 1u || field < comps)))
                                    lanes |= static_cast<uint8_t>(8u >> field);
                            }
                            uint8_t *const written = context->vu->m_tc2.written;
                            for (uint32_t i = 0, q = first; i < count; ++i, q += step)
                                written[q] |= lanes;
                        }
                        if ((mask & 0xFFu) == 0u) // every lane of the first cycle raw
                        {
                            if (comps == 4u)
                                for (uint32_t i = 0; i < count; ++i, src += 16, to += step * 16u)
                                    std::memcpy(to, src, 16);
                            else if (comps == 1u)
                                for (uint32_t i = 0; i < count; ++i, src += 4, to += step * 16u)
                                {
                                    std::memcpy(to, src, 4);
                                    std::memcpy(to + 4, src, 4);
                                    std::memcpy(to + 8, src, 4);
                                    std::memcpy(to + 12, src, 4);
                                }
                            else
                                for (uint32_t i = 0; i < count; ++i, src += comps * 4u, to += step * 16u)
                                    std::memcpy(to, src, comps * 4u);
                        }
                        else
                        {
                            for (uint32_t i = 0; i < count; ++i, src += comps * 4u, to += step * 16u)
                                for (uint32_t field = 0; field < 4u; ++field)
                                {
                                    const uint32_t selection = (mask >> (field * 2u)) & 3u;
                                    if (selection == 0u)
                                    {
                                        if (comps == 1u)
                                            std::memcpy(to + field * 4u, src, 4);
                                        else if (field < comps)
                                            std::memcpy(to + field * 4u, src + field * 4u, 4);
                                    }
                                    else if (selection == 1u)
                                        std::memcpy(to + field * 4u, &vif1_regs.row[field], 4);
                                    else if (selection == 2u)
                                        std::memcpy(to + field * 4u, &vif1_regs.col[0], 4);
                                }
                        }
                        pos += bytes;
                        continue;
                    }
                }
            }
            uint8_t vn = (opcode >> 2) & 0x3;
            uint8_t vl = opcode & 0x3;
            const bool maskEnable = (opcode & 0x10u) != 0u;
            int components = vn + 1;
            int bitsPerComponent = 32;
            switch (vl)
            {
            case 0:
                bitsPerComponent = 32;
                break;
            case 1:
                bitsPerComponent = 16;
                break;
            case 2:
                bitsPerComponent = 8;
                break;
            case 3:
                bitsPerComponent = (vn == 3) ? 4 : 16;
                break;
            default:
                break;
            }
            int bitsPerVector = (vl == 3 && vn == 3) ? 16 : (components * bitsPerComponent);
            uint32_t bytesPerVector = (bitsPerVector + 7) / 8;
            // UNPACK semantics: NUM is 8-bit and NUM==0 means 256 vectors (writes).
            const uint32_t writeVectorCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);

            // STCYCL controls write cycles for UNPACK.
            uint32_t cl = vif1_regs.cycle & 0xFFu;
            uint32_t wl = (vif1_regs.cycle >> 8) & 0xFFu;
            if (cl == 0u)
                cl = 1u;
            if (wl == 0u)
                wl = 1u;

            uint32_t sourceVectorCount = writeVectorCount;
            if (cl < wl)
            {
                const uint32_t fullBlocks = writeVectorCount / wl;
                uint32_t remainder = writeVectorCount % wl;
                if (remainder > cl)
                    remainder = cl;
                sourceVectorCount = fullBlocks * cl + remainder;
            }

            uint32_t totalBytes = sourceVectorCount * bytesPerVector;
            totalBytes = (totalBytes + 3) & ~3u;

            uint32_t vuAddr = (uint32_t)imm & 0x3FFu;
            if ((imm & 0x8000u) != 0u)
                vuAddr = (vuAddr + (vif1_regs.tops & 0x3FFu)) & 0x3FFu;

            const bool zeroExtend = (imm & 0x4000u) != 0u;

            if (m_vu1Data && totalBytes > 0 && pos + totalBytes <= sizeBytes)
            {
                const uint8_t *srcBase = data + pos;
                if (context && context->vu->m_tc2.written) // [tc2-recomp] which lanes this unpack gives a value
                    tc2MarkUnpack(context->vu->m_tc2.written, writeVectorCount, vuAddr, cl, wl, vn, vl, maskEnable, vif1_regs.mask);
                static const bool fastUnpack=[] {const char* p=std::getenv("TC3_VIF_UNPACK_FAST");return p&&p[0]=='1';}();
                static const bool verifyUnpack=std::getenv("TC3_VIF_UNPACK_VERIFY")!=nullptr;
                using UnpackBuffer=std::array<uint8_t,PS2_VU1_DATA_SIZE>;
                std::unique_ptr<UnpackBuffer> beforeFast,expectedFast;
                bool checkFast=false;
                // The bulk copy also requires disjoint source and destination storage.
                const auto sourceAddress=reinterpret_cast<uintptr_t>(srcBase);
                const auto vuAddress=reinterpret_cast<uintptr_t>(m_vu1Data);
                if(fastUnpack && (sourceAddress+totalBytes<=vuAddress || sourceAddress>=vuAddress+PS2_VU1_DATA_SIZE)) {
                    if(verifyUnpack){beforeFast=std::make_unique<UnpackBuffer>();std::memcpy(beforeFast->data(),m_vu1Data,PS2_VU1_DATA_SIZE);}
                    const bool used=tc3vif::tryUnpack(m_vu1Data,srcBase,writeVectorCount,vuAddr,cl,wl,vn,vl,
                        vif1_regs.mode,zeroExtend,maskEnable,vif1_regs.mask,vif1_regs.row,vif1_regs.col);
                    if(used) {
                        if(!verifyUnpack){pos+=totalBytes;continue;}
                        expectedFast=std::make_unique<UnpackBuffer>();std::memcpy(expectedFast->data(),m_vu1Data,PS2_VU1_DATA_SIZE);
                        std::memcpy(m_vu1Data,beforeFast->data(),PS2_VU1_DATA_SIZE);checkFast=true;
                    }
                }
                uint32_t srcIndex = 0u;
                for (uint32_t writeIndex = 0; writeIndex < writeVectorCount; ++writeIndex)
                {
                    const uint32_t cyclePos = writeIndex % wl;
                    const bool sourceAvailable = (cl >= wl) || (cyclePos < cl);

                    uint32_t destVec = 0;
                    if (cl >= wl)
                    {
                        destVec = (vuAddr + (writeIndex / wl) * cl + cyclePos) & 0x3FFu;
                    }
                    else
                    {
                        destVec = (vuAddr + writeIndex) & 0x3FFu;
                    }

                    uint32_t destOff = destVec * 16u;
                    if (destOff + 16u > PS2_VU1_DATA_SIZE)
                    {
                        if (sourceAvailable && srcIndex < sourceVectorCount)
                            ++srcIndex;
                        continue;
                    }

                    uint32_t lanes[4] = {0u, 0u, 0u, 0u};
                    std::memcpy(lanes, m_vu1Data + destOff, sizeof(lanes));
                    uint32_t decompressed[4] = {lanes[0], lanes[1], lanes[2], lanes[3]};
                    bool decoded = false;

                    const uint8_t *srcVec = nullptr;
                    if (sourceAvailable && srcIndex < sourceVectorCount)
                    {
                        srcVec = srcBase + srcIndex * bytesPerVector;
                        ++srcIndex;
                        decoded = true;
                    }

                    auto extend16 = [&](uint16_t raw) -> uint32_t
                    {
                        if (zeroExtend)
                            return static_cast<uint32_t>(raw);
                        return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(raw)));
                    };

                    auto extend8 = [&](uint8_t raw) -> uint32_t
                    {
                        if (zeroExtend)
                            return static_cast<uint32_t>(raw);
                        return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(raw)));
                    };

                    bool handledFormat = true;
                    if (!decoded)
                    {
                        handledFormat = false;
                    }
                    else if (vl == 0u)
                    {
                        if (components == 1)
                        {
                            uint32_t scalar = 0;
                            std::memcpy(&scalar, srcVec, sizeof(scalar));
                            decompressed[0] = scalar;
                            decompressed[1] = scalar;
                            decompressed[2] = scalar;
                            decompressed[3] = scalar;
                        }
                        else
                        {
                            const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                uint32_t scalar = 0;
                                std::memcpy(&scalar, srcVec + c * 4u, sizeof(scalar));
                                decompressed[c] = scalar;
                            }
                        }
                    }
                    else if (vl == 1u)
                    {
                        if (components == 1)
                        {
                            uint16_t raw = 0;
                            std::memcpy(&raw, srcVec, sizeof(raw));
                            const uint32_t scalar = extend16(raw);
                            decompressed[0] = scalar;
                            decompressed[1] = scalar;
                            decompressed[2] = scalar;
                            decompressed[3] = scalar;
                        }
                        else
                        {
                            const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                uint16_t raw = 0;
                                std::memcpy(&raw, srcVec + c * 2u, sizeof(raw));
                                decompressed[c] = extend16(raw);
                            }
                        }
                    }
                    else if (vl == 2u)
                    {
                        if (components == 1)
                        {
                            const uint32_t scalar = extend8(srcVec[0]);
                            decompressed[0] = scalar;
                            decompressed[1] = scalar;
                            decompressed[2] = scalar;
                            decompressed[3] = scalar;
                        }
                        else
                        {
                            const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                decompressed[c] = extend8(srcVec[c]);
                            }
                        }
                    }
                    else if (vl == 3u && vn == 3u)
                    {
                        // V4-5: packed color-like format in a single 16-bit value.
                        uint16_t packed = 0;
                        std::memcpy(&packed, srcVec, sizeof(packed));
                        decompressed[0] = packed & 0x1Fu;
                        decompressed[1] = (packed >> 5) & 0x1Fu;
                        decompressed[2] = (packed >> 10) & 0x1Fu;
                        decompressed[3] = (packed >> 15) & 0x01u;
                    }
                    else
                    {
                        handledFormat = false;
                    }

                    // Unknown compressed format fallback: preserve legacy raw-copy behavior.
                    if (!handledFormat && decoded && !maskEnable && (vif1_regs.mode == 0u || vif1_regs.mode == 3u))
                    {
                        uint32_t copyBytes = (bytesPerVector < 16u) ? bytesPerVector : 16u;
                        std::memcpy(m_vu1Data + destOff, srcVec, copyBytes);
                        continue;
                    }

                    const bool canAdd = (vl != 3u || vn != 3u);
                    const uint32_t mode = vif1_regs.mode & 3u;
                    const uint32_t colIdx = (cyclePos > 3u) ? 3u : cyclePos;
                    const uint32_t maskCycle = (cyclePos > 3u) ? 3u : cyclePos;

                    for (uint32_t field = 0u; field < 4u; ++field)
                    {
                        uint32_t maskSpec = 0u;
                        if (maskEnable)
                        {
                            const uint32_t shift = ((maskCycle * 4u) + field) * 2u;
                            maskSpec = (vif1_regs.mask >> shift) & 0x3u;
                        }

                        // In fill-write cycles with suspended source reads, treat raw-data selections as row-fill.
                        if (!decoded && maskSpec == 0u)
                            maskSpec = 1u;

                        uint32_t writeVal = lanes[field];
                        if (maskSpec == 0u)
                        {
                            if (handledFormat)
                            {
                                writeVal = decompressed[field];
                                if (canAdd && (mode == 1u || mode == 2u))
                                {
                                    writeVal = writeVal + vif1_regs.row[field];
                                    if (mode == 2u)
                                        vif1_regs.row[field] = writeVal;
                                }
                            }
                        }
                        else if (maskSpec == 1u)
                        {
                            writeVal = vif1_regs.row[field];
                        }
                        else if (maskSpec == 2u)
                        {
                            writeVal = vif1_regs.col[colIdx];
                        }
                        else
                        {
                            continue; // write-protect
                        }

                        lanes[field] = writeVal;
                    }

                    std::memcpy(m_vu1Data + destOff, lanes, sizeof(lanes));
                }
                if(checkFast) {
                    if(std::memcmp(m_vu1Data,expectedFast->data(),PS2_VU1_DATA_SIZE)!=0) {
                        std::fprintf(stderr,"[vif-unpack-verify] mismatch opcode=%02x mode=%u cycle=%x\n",opcode,vif1_regs.mode,vif1_regs.cycle);
                        throw std::runtime_error("VIF specialised unpack mismatch");
                    }
                    static uint64_t checks=0;if((++checks&0xffffu)==0)std::fprintf(stderr,"[vif-unpack-verify] %llu commands matched\n",static_cast<unsigned long long>(checks));
                }
            }
            pos += totalBytes;

            if (pos > sizeBytes)
                break;
            continue;
        }
        else
        {
            continue;
        }
    }
}

// [tc2-recomp] Test for running a chain's objects on several threads (TC3_VIF1_SPLIT_TEST, from the VIF1 worker).
// Time Crisis II starts each object with MSCAL/MSCALF 0 and continues its batches with MSCNT, so the commands
// leading up to an MSCAL are where a chain could be cut. A piece can run on its own only if nothing in it depends
// on what the pieces before it left in VU1 data memory or in the VU1's registers. The test runs the chain twice in
// pieces, the packets for the GS collected and not sent: once as it is, once with that state overwritten with junk
// at the start of every piece; it reports the pieces whose packets differ. Then the chain runs normally.
// mode: 1 = junk in memory and registers, 2 = memory only, 3 = registers only, 4 = none (the test's own check).
thread_local std::vector<uint8_t> *g_tc2GifCapture = nullptr; // PS2Memory::submitGifPacket appends here when set
extern thread_local uint32_t g_tc3GifSyntheticPrefixBytes;    // gs_frontend.cpp

// The offsets in a chain where an object's commands begin: just after a program start, when the next program
// start is an MSCAL/MSCALF. Sizes as in processVIF1Data. `cycle` is VIF1_CYCLE on entry.
void tc2Vif1ObjectStarts(const uint8_t *data, uint32_t sizeBytes, uint32_t cycle, std::vector<uint32_t> &starts)
{
    uint32_t pos = 0, afterRun = 0;
    while (pos + 4 <= sizeBytes)
    {
        uint32_t cmd;
        std::memcpy(&cmd, data + pos, 4);
        pos += 4;
        const uint8_t opcode = (cmd >> 24) & 0x7F;
        const uint16_t imm = cmd & 0xFFFF;
        const uint8_t num = (cmd >> 16) & 0xFF;
        if (opcode == VIF_STCYCL)
            cycle = imm;
        else if (opcode == VIF_MSCAL || opcode == VIF_MSCALF || opcode == VIF_MSCNT)
        {
            if (opcode != VIF_MSCNT && afterRun != 0u && (starts.empty() || starts.back() != afterRun))
                starts.push_back(afterRun);
            afterRun = pos;
        }
        else if (opcode == VIF_STMASK)
            pos += 4;
        else if (opcode == VIF_STROW || opcode == VIF_STCOL)
            pos += 16;
        else if (opcode == VIF_MPG)
            pos += ((num == 0u) ? 256u : static_cast<uint32_t>(num)) * 8u;
        else if (opcode == VIF_DIRECT || opcode == VIF_DIRECTHL)
        {
            const uint32_t qwCount = imm ? imm : 65536u;
            if (qwCount > (sizeBytes - pos) / 16u)
                break;
            pos += qwCount * 16u;
        }
        else if ((opcode & 0x60) == 0x60)
        {
            const uint32_t vn = (opcode >> 2) & 0x3, vl = opcode & 0x3;
            const uint32_t bitsPerVector = (vl == 3 && vn == 3) ? 16 : (vn + 1) * (vl == 0 ? 32 : vl == 1 ? 16 : vl == 2 ? 8 : 16);
            const uint32_t writes = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            uint32_t cl = cycle & 0xFFu, wl = (cycle >> 8) & 0xFFu;
            if (cl == 0u) cl = 1u;
            if (wl == 0u) wl = 1u;
            uint32_t sources = writes;
            if (cl < wl)
                sources = (writes / wl) * cl + std::min(writes % wl, cl);
            pos += (sources * ((bitsPerVector + 7) / 8) + 3) & ~3u;
        }
    }
}

void PS2Memory::tc2Vif1SplitTest(const uint8_t *data, uint32_t sizeBytes, VU1Interpreter &vu, int mode)
{
    std::vector<uint32_t> bounds{0u};
    tc2Vif1ObjectStarts(data, sizeBytes, vif1_regs.cycle, bounds);
    if (bounds.size() > 1 && bounds[1] == 0u)
        bounds.erase(bounds.begin());
    bounds.push_back(sizeBytes);
    const size_t pieces = bounds.size() - 1;

    struct Snapshot
    {
        VIFRegisters regs;
        uint8_t vuData[PS2_VU1_DATA_SIZE], vuCode[PS2_VU1_CODE_SIZE], live[sizeof(m_vu1CodeLive)];
        uint32_t imageQwc;
        bool imageHl, imageRaw, path3Masked;
    };
    auto snapshot = std::make_unique<Snapshot>();
    snapshot->regs = vif1_regs;
    std::memcpy(snapshot->vuData, m_vu1Data, PS2_VU1_DATA_SIZE);
    std::memcpy(snapshot->vuCode, m_vu1Code, PS2_VU1_CODE_SIZE);
    std::memcpy(snapshot->live, m_vu1CodeLive, sizeof(m_vu1CodeLive));
    snapshot->imageQwc = m_vif1PendingPath2ImageQwc;
    snapshot->imageHl = m_vif1PendingPath2DirectHl;
    snapshot->imageRaw = m_vif1PendingImageRaw;
    snapshot->path3Masked = m_path3Masked;
    auto vuSnapshot = std::make_unique<VU1Interpreter>(vu);
    const auto restore = [&]
    {
        vif1_regs = snapshot->regs;
        std::memcpy(m_vu1Data, snapshot->vuData, PS2_VU1_DATA_SIZE);
        std::memcpy(m_vu1Code, snapshot->vuCode, PS2_VU1_CODE_SIZE);
        std::memcpy(m_vu1CodeLive, snapshot->live, sizeof(m_vu1CodeLive));
        tc2Vu1CodeReplaced();
        m_vif1PendingPath2ImageQwc = snapshot->imageQwc;
        m_vif1PendingPath2DirectHl = snapshot->imageHl;
        m_vif1PendingImageRaw = snapshot->imageRaw;
        m_path3Masked = snapshot->path3Masked;
        vu = *vuSnapshot;
    };
    const auto run = [&](bool junk, std::vector<std::vector<uint8_t>> &out)
    {
        out.assign(pieces, {});
        for (size_t i = 0; i < pieces; ++i)
        {
            if (junk && i != 0)
            {
                if (mode == 1 || mode == 2)
                    for (uint32_t at = 0; at < PS2_VU1_DATA_SIZE; at += 4)
                    {
                        const uint32_t word = 0xDEAD0000u + at;
                        std::memcpy(m_vu1Data + at, &word, 4);
                    }
                if (mode == 1 || mode == 3)
                {
                    vu.reset();
                    VU1State &s = vu.state();
                    for (int r = 1; r < 32; ++r)
                        for (int lane = 0; lane < 4; ++lane)
                            s.vf[r][lane] = 777.0f + static_cast<float>(r * 4 + lane);
                    for (int r = 1; r < 16; ++r)
                        s.vi[r] = 0x1230 + r;
                    for (int lane = 0; lane < 4; ++lane)
                        s.acc[lane] = 555.0f + static_cast<float>(lane);
                    s.q = 3.0f; s.p = 5.0f; s.i = 7.0f;
                    s.r = 0x3F923456u; s.mac = 0xFFFFu; s.clip = 0xABCDEFu; s.status = 0xFFFu;
                }
            }
            g_tc2GifCapture = &out[i];
            processVIF1Data(data + bounds[i], bounds[i + 1] - bounds[i]);
            g_tc2GifCapture = nullptr;
        }
    };
    std::vector<std::vector<uint8_t>> plain, junked;
    run(false, plain);
    restore();
    run(mode != 4, junked);
    restore();

    static uint64_t chains = 0, totalPieces = 0, totalDiffer = 0, shown = 0;
    size_t differ = 0, bytes = 0;
    for (size_t i = 0; i < pieces; ++i)
    {
        bytes += plain[i].size();
        if (plain[i] == junked[i])
            continue;
        ++differ;
        if (shown < 40)
        {
            ++shown;
            size_t at = 0;
            const size_t common = std::min(plain[i].size(), junked[i].size());
            while (at < common && plain[i][at] == junked[i][at])
                ++at;
            std::fprintf(stderr, "[tc2:split-test] chain %llu piece %zu of %zu at 0x%x (%u bytes): packets %zu / %zu bytes, first difference at %zu\n",
                         static_cast<unsigned long long>(chains), i, pieces, bounds[i], bounds[i + 1] - bounds[i],
                         plain[i].size(), junked[i].size(), at);
            if (plain[i].size() == junked[i].size())
            {
                size_t count = 0;
                for (size_t b = 0; b < common; ++b)
                    count += plain[i][b] != junked[i][b];
                char a[80], j[80];
                const size_t from = at & ~size_t(3);
                for (size_t b = 0; b < 16 && from + b < common; ++b)
                {
                    std::snprintf(a + b * 3, 4, "%02x ", plain[i][from + b]);
                    std::snprintf(j + b * 3, 4, "%02x ", junked[i][from + b]);
                }
                std::fprintf(stderr, "[tc2:split-test]   %zu bytes differ; from %zu: %s| junk: %s\n", count, from, a, j);
            }
        }
    }
    ++chains;
    totalPieces += pieces;
    totalDiffer += differ;
    if (chains <= 12 || chains % 100 == 0)
        std::fprintf(stderr, "[tc2:split-test] mode %d chain %llu: %zu pieces, %zu differ, %zu packet bytes; so far %llu pieces, %llu differ\n",
                     mode, static_cast<unsigned long long>(chains), pieces, differ, bytes,
                     static_cast<unsigned long long>(totalPieces), static_cast<unsigned long long>(totalDiffer));
}

// [tc2-recomp] TC3_VIF1_THREADS=<n> (trial): one chain's objects on n threads. HANDOVER "Drawing on several threads".
//
// A chain is read once without doing its work (tc2Prescan): it is cut where an object's commands begin (as the
// split test above), and for every piece the scan knows the VIF1 registers and the VU1 program in memory at its
// start. What it cannot know is what earlier pieces leave in VU1 data memory and in the VU1's registers.
// So a piece runs ahead of its turn ("speculatively", on a helper thread's own VIF1 + VU1) only under conditions
// that make its result the same whatever those hold, and each is checked:
//   - registers: its program, from its MSCAL entry, reads no register before writing it on any path
//     (VU1Interpreter::tc2LiveIn, static). Not met = the piece runs in its turn on the console's own unit.
//   - VU memory: the unit notes every lane the piece writes (UNPACK, stores) and every read of a lane it has not
//     written, XGKICK's packet included (VU1Interpreter::Tc2Track). Such a read = the result is thrown away and the
//     piece runs again in its turn on the console's own unit.
//   - the clip register (the last four CLIP results): the piece starts it at 0, and a flag test that came out 0
//     with earlier results still in reach notes the bits it took to be 0; in its turn they are compared with the
//     true register.
// The worker thread goes through the units in the chain's order: it runs the ones that must run in their turn,
// and for an accepted one it sends its packets and brings the console's unit to the piece's end: the lanes it
// wrote, the registers it wrote (it started them at marker values, so an unwritten one is seen), the clip
// register, and the VIF1 registers and program the scan knows. The console's unit is therefore always the true
// one, and it is what the next chain starts from.
// A register lane is taken as unwritten when it still holds its marker (a NaN pattern no arithmetic result has;
// raw data loaded from memory could, one chance in 2^32 a lane).
// TC3_VIF1_MT_VERIFY=1 (test): every chain also runs the usual way, on a state of its own that only ever ran that
// way, and the packet streams and the two states at the chain's end are compared.
namespace
{
    struct Tc2Image
    {
        uint8_t code[PS2_VU1_CODE_SIZE];
        uint8_t live[2048];
        uint32_t pairs = 2048; // only code[0 .. pairs * 8) and live[0 .. pairs) are kept: the rest is not the
                               // loaded program (a unit running ahead that reaches it is thrown away)
    };
    // An MPG load of the chain, for bringing the console's code to an accepted unit's end.
    struct Tc2Mpg
    {
        uint32_t pos, dest, bytes; // the code bytes in the chain, the VU address, the length
    };
    struct Tc2VifExtra
    {
        uint32_t imageQwc = 0;
        bool imageHl = false, imageRaw = false;
    };
    struct Tc2Piece
    {
        uint32_t begin = 0, end = 0;
        VIFRegisters regs{};  // at its start
        Tc2VifExtra extra;    // at its start
        int image = 0;        // the VU1 code at its start (Tc2Pool::images)
        uint64_t key = 0;     // its kind: the program at its MSCAL and where it starts
        uint32_t firstUnpack = 0; // its first entry in Tc2Pool::unpacks
        uint32_t firstMpg = 0;    // ... and in Tc2Pool::mpgs
        bool cut = false;     // the VIF has nothing in flight at its start
        bool ahead = false;   // may run ahead of its turn
        bool guess = false;   // ... from a guess of the registers its program reads before writing (liveIn)
        VU1Interpreter::Tc2LiveIn liveIn;
        bool mpg0 = false;    // it loads a program at address 0 before its first program start: what was in VU code
                              // memory before it is then not its program (VU1Interpreter: a unit running ahead that
                              // reaches code outside the loaded program is thrown away)
        uint8_t why = 0;      // not ahead: 1 the program is not followed, 2 it reads flags, 3 it reads registers first
        // [2026-11-18] it enters its program part-way (MSCAL at a non-zero address) and reads registers before
        // writing them: an object that goes on from what a set-up object left (kinds e79d..., d076...: rows of 30
        // and more). It stays in the unit of the piece before it; cut off, the first of a row got a stale guess
        // and the wrong value was carried down the whole row.
        bool joins = false;
    };
    // Every UNPACK of the chain, for tc2Resolve: enough to do it again on its own.
    struct Tc2Unpack
    {
        uint32_t pos, bytes;  // the VIF code in the chain, and its length with the data
        uint32_t mask;
        uint16_t cycle, tops, first, span; // first, span: the qwords it can reach (first + span may pass 0x400: it wraps)
        uint16_t rowCol;      // Tc2Pool::rowCols
        uint8_t mode;
    };
    struct Tc2Unit
    {
        uint32_t first, last; // pieces [first, last)
        bool ahead;
        bool mpg0;            // its first piece's
    };
    struct Tc2Result
    {
        bool taint = false;
        uint8_t clipN = 0;
        uint32_t clipAssume = 0;
        uint32_t taintAt = 0;         // VU1Interpreter::Tc2Track::taintAt, 0xFFFFFFFF = none (not idle / failed)
        VU1State end{};
        VU1State start{};             // a unit run from a guess: the registers it started with (the guessed lanes count)
        std::vector<uint16_t> qwords; // written: qword, lanes
        std::vector<uint8_t> lanes;
        std::vector<uint8_t> bytes;   // 16 a qword
        // lanes it read that an earlier UNPACK had left (tc2Resolve): the qword, and the piece that UNPACK is in
        // (-1 = from before the chain). Good only if no VU program stored there since.
        std::vector<std::pair<uint16_t, int32_t>> fetched;
        // [2026-11-18] ... and every lane it read without having written it, with the value it was given (from the
        // thread's own memory after the unit before, or an earlier UNPACK): qword | lanes << 12, then 16 bytes in
        // fetchedBytes. The unit is good only if the console's memory holds these values when its turn comes.
        std::vector<uint16_t> fetchedLanes;
        std::vector<uint8_t> fetchedBytes;
        uint64_t runNs = 0; // the run's time on its thread (report)
    };
    struct Tc2Kind
    {
        uint32_t accepted = 0, rejected = 0;
        // since the last report: units in their turn by rule (and why), and their chain bytes
        uint32_t inTurn = 0, why = 0, rejectedNow = 0, acceptedNow = 0;
        uint64_t inTurnBytes = 0, aheadBytes = 0;
        // since the last report: rejections by reason (0 read earlier memory, 1 clip, 2 store check, 3 register
        // guess, 4 flags) and the worker's time on this kind's units in their turn (ns)
        uint32_t reasons[5] = {0, 0, 0, 0, 0};
        uint64_t turnNs = 0;
        // [2026-11-18] the give-up rule, judged a chain at a time: in the last chain this kind was tried in, how many
        // of its units were taken and how many thrown away (any reason, a wrong register guess too); more thrown
        // away than taken = it sits out ackoff chains (16, doubling to 256 while it keeps failing), then is tried again
        uint32_t chainAccepted = 0, chainRejected = 0, backoff = 0;
        bool carry = false; // a unit of it was thrown away for what the unit before left (registers, memory): tc2Warm
        uint64_t banUntil = 0, lastSerial = 0;
    };
    struct Tc2ThreadState
    {
        std::unique_ptr<Tc2Vif1Context> ctx;
        std::unique_ptr<VU1Interpreter> vu;
        int image = -1;       // which code image the unit holds (of chain)
        uint64_t chain = 0;
        uint32_t lastUnit = ~0u; // the unit this thread ran ahead last (of chain)
        uint8_t written[1024];
        // lanes of ctx->data that hold what the chain has after lastUnit (as far as this thread's consecutive
        // units wrote or were given them): what the next unit may take if it follows straight on
        uint8_t known[1024] = {};
        bool lastGood = false; // lastUnit ended without reading anything it could not be given
        // [2026-11-18] where the unit being run puts its result and packets: the pool's (Tc2Pool::results), or these
        // for a warm-up run (tc2Warm), whose output nobody uses
        Tc2Result *result = nullptr;
        // the registers this thread's consecutive units have left so far (a lane any of them wrote, or was given):
        // carried holds the values, the masks say which (vf: bit reg of [lane]); for the next unit's guess
        VU1State carried{};
        uint32_t carriedVf[4] = {0, 0, 0, 0}, carriedVi = 0;
        bool carriedAcc[4] = {false, false, false, false}, carriedQ = false, carriedP = false, carriedI = false, carriedR = false;
        Tc2Result warmResult;
        std::vector<uint8_t> warmCapture;
        // tc2Resolve: the unit being run, and a second VIF1 to do one earlier UNPACK on
        struct Tc2Job *job = nullptr;
        uint32_t unit = 0, fetches = 0;
        std::unique_ptr<Tc2Vif1Context> scratch;
        uint8_t scratchWritten[1024];
    };
    struct Tc2Job
    {
        PS2Memory *memory = nullptr;
        const uint8_t *data = nullptr;
        VU1Interpreter *canonicalVu = nullptr;
        uint64_t serial = 0;
        std::vector<Tc2Piece> pieces;
        std::vector<Tc2Unit> units;
        std::vector<uint32_t> aheadUnits; // the units that run ahead, in order
        // ... handed out in groups: [first, first + count) of aheadUnits, consecutive units from one that loads its
        // program on (a thread that takes the group loads that program once, where taking the units one at a time
        // had every thread decode another program for every unit)
        std::vector<std::pair<uint32_t, uint32_t>> groups;
        std::vector<uint8_t> groupWarm; // tc2Warm before the group's first unit
        VIFRegisters finalRegs{};
        Tc2VifExtra finalExtra;
        int finalImage = 0;
        std::atomic<uint32_t> next{0};    // into groups
        // [2026-11-18] while the scan is still reading the chain: the groups the helpers may take, the pieces that
        // are there, and whether that is all of them
        std::atomic<uint32_t> groupsReady{0}, pieceCount{0};
        std::atomic<bool> scanDone{false};
        std::atomic<int> active{0};
        std::unique_ptr<std::atomic<uint8_t>[]> done;
        std::atomic<uint32_t> failures{0};
        std::vector<int32_t> pieceUnit;          // which unit a piece is in
        uint8_t startData[PS2_VU1_DATA_SIZE];    // VU memory as the chain found it
    };
    struct Tc2Pool
    {
        std::mutex mutex;
        std::condition_variable cv;
        Tc2Job *job = nullptr;
        uint64_t wake = 0;
        std::vector<std::unique_ptr<Tc2ThreadState>> states; // [0] the VIF1 worker's, then one a helper
        std::vector<std::unique_ptr<Tc2Image>> images;
        size_t imageCount = 0;
        std::vector<std::vector<uint8_t>> captures; // one a unit
        std::vector<Tc2Result> results;             // one a unit
        std::unordered_map<uint64_t, Tc2Kind> kinds;
        std::unordered_map<uint64_t, VU1Interpreter::Tc2LiveIn> liveIn;
        std::vector<Tc2Unpack> unpacks;                 // the chain's, in order
        std::vector<std::array<uint64_t, 16>> cover;    // per 128 of them: the qwords any of them can reach
        std::vector<Tc2Mpg> mpgs;                       // the chain's MPG loads, in order
        // The console's VU registers as the worker last knew them true (after the unit it had just finished), for
        // units that run ahead from a guess. Written by the worker only; a reader takes it again if `sequence`
        // was odd or moved while it copied.
        VU1State published{};
        std::atomic<uint64_t> sequence{0};
        std::vector<std::array<uint32_t, 8>> rowCols;   // the row and column registers they ran with
    };
    Tc2Pool &tc2Pool()
    {
        static Tc2Pool pool;
        return pool;
    }

    uint64_t tc2Hash(const uint8_t *bytes, size_t count, uint64_t h = 14695981039346656037ull)
    {
        size_t at = 0;
        for (; at + 8 <= count; at += 8)
        {
            uint64_t word;
            std::memcpy(&word, bytes + at, 8);
            h = (h ^ word) * 1099511628211ull;
            h ^= h >> 29;
        }
        for (; at < count; ++at)
            h = (h ^ bytes[at]) * 1099511628211ull;
        return h;
    }
    uint64_t tc2Mix(uint64_t h, uint64_t value)
    {
        h = (h ^ value) * 1099511628211ull;
        return h ^ (h >> 29);
    }

    void tc2Cover(uint64_t *bits, uint32_t first, uint32_t span)
    {
        for (uint32_t done = 0; done < span;)
        {
            const uint32_t q = (first + done) & 1023u;
            const uint32_t n = std::min(64u - (q & 63u), span - done);
            bits[q >> 6] |= (n == 64u ? ~0ull : ((1ull << n) - 1ull)) << (q & 63u);
            done += n;
        }
    }

    // The marker values a unit's registers start at when a piece runs ahead of its turn.
    uint32_t tc2VfMarker(int reg, int lane) { return 0x7FB00000u | (static_cast<uint32_t>(reg) << 4) | static_cast<uint32_t>(lane); }
    constexpr int32_t kTc2ViMarker = 0x5A5A0000;
    constexpr uint32_t kTc2AccMarker = 0x7FB10000u, kTc2QMarker = 0x7FB20001u, kTc2PMarker = 0x7FB20002u,
                       kTc2IMarker = 0x7FB20003u, kTc2RMarker = 0x7FB20004u;
    uint32_t tc2Bits(float value)
    {
        uint32_t bits;
        std::memcpy(&bits, &value, 4);
        return bits;
    }
    float tc2Float(uint32_t bits)
    {
        float value;
        std::memcpy(&value, &bits, 4);
        return value;
    }

    uint64_t g_tc2ScanNs[4] = {0, 0, 0, 0}; // report: the scan's start, its code snapshots, its MPG loads, all of it
    uint64_t g_tc2ScanCounts[3] = {0, 0, 0}; // snapshots, MPGs, UNPACKs
    uint64_t tc2Since(std::chrono::steady_clock::time_point from) { return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - from).count()); }

    // The chain's pieces, without doing its work. false: something in it that the scan does not follow.
    bool tc2Prescan(PS2Memory &memory, const uint8_t *data, uint32_t sizeBytes, Tc2Job &job, const std::function<void()> &pieceAdded)
    {
        const auto scanFrom = std::chrono::steady_clock::now();
        struct ScanAll { std::chrono::steady_clock::time_point from; ~ScanAll() { g_tc2ScanNs[3] += tc2Since(from); } } scanAll{scanFrom};
        Tc2Pool &pool = tc2Pool();
        VIFRegisters r = memory.vif1_regs;
        Tc2VifExtra extra{memory.m_vif1PendingPath2ImageQwc, memory.m_vif1PendingPath2DirectHl, memory.m_vif1PendingImageRaw};
        if (extra.imageQwc != 0u && extra.imageRaw)
            return false;
        if ((r.mode & 3u) == 2u)
            return false;
        static Tc2Image work; // the VIF1 worker thread only
        std::memcpy(work.code, memory.m_vu1Code, sizeof(work.code));
        std::memcpy(work.live, memory.m_vu1CodeLive, sizeof(work.live));
        work.pairs = std::min<uint32_t>(memory.m_vu1LiveHi, 2048u);
        pool.imageCount = 0;
        int currentImage = -1;
        const auto snapshot = [&]() -> int
        {
            if (currentImage < 0)
            {
                const auto from = std::chrono::steady_clock::now();
                struct Timed { std::chrono::steady_clock::time_point from; ~Timed() { g_tc2ScanNs[1] += tc2Since(from); ++g_tc2ScanCounts[0]; } } timed{from};
                if (pool.images.size() <= pool.imageCount)
                {
                    if (pool.images.size() == pool.images.capacity())
                        return -1; // (helpers may be reading the list: it must not move)
                    pool.images.push_back(std::make_unique<Tc2Image>());
                }
                Tc2Image &image = *pool.images[pool.imageCount];
                image.pairs = work.pairs;
                std::memcpy(image.code, work.code, static_cast<size_t>(work.pairs) * 8u);
                std::memcpy(image.live, work.live, work.pairs);
                currentImage = static_cast<int>(pool.imageCount++);
            }
            return currentImage;
        };
        uint64_t program = tc2Hash(work.live, sizeof(work.live), tc2Hash(work.code, sizeof(work.code)));
        bool mpgSinceRun = false, mpg0SinceRun = false;
        pool.unpacks.clear();
        if (pool.unpacks.capacity() < 262144u)
            pool.unpacks.reserve(262144u);
        if (pool.cover.capacity() < 2100u)
            pool.cover.reserve(2100u);
        pool.rowCols.clear();
        if (pool.rowCols.capacity() < 65537u)
            pool.rowCols.reserve(65537u);
        pool.mpgs.clear();
        bool rowColChanged = true;
        uint32_t snapUnpack = 0, snapMpg = 0; // the UNPACK and MPG counts at afterRun

        job.pieces.clear();
        Tc2Piece piece;
        piece.regs = r;
        piece.extra = extra;
        piece.image = snapshot();
        uint32_t pos = 0, afterRun = 0, runsInPiece = 0;
        g_tc2ScanNs[0] += tc2Since(scanFrom);
        VIFRegisters snapRegs = r;
        Tc2VifExtra snapExtra = extra;
        int snapImage = piece.image;
        bool plain = true; // of the piece being read: nothing that keeps it from running ahead
        while (pos + 4 <= sizeBytes)
        {
            uint32_t cmd;
            std::memcpy(&cmd, data + pos, 4);
            pos += 4;
            const uint8_t opcode = (cmd >> 24) & 0x7F;
            const uint16_t imm = cmd & 0xFFFF;
            const uint8_t num = (cmd >> 16) & 0xFF;
            r.code = cmd;
            r.num = num;
            if ((cmd & 0x80000000u) != 0u)
                r.stat |= (1u << 11);
            if (opcode == VIF_NOP)
                continue;
            if (opcode == VIF_STCYCL)
                r.cycle = imm;
            else if (opcode == VIF_OFFSET)
            {
                r.ofst = imm & 0x3FFu;
                r.tops = r.base & 0x3FFu;
                r.stat &= ~(1u << 7);
            }
            else if (opcode == VIF_BASE)
                r.base = imm & 0x3FFu;
            else if (opcode == VIF_ITOP)
                r.itops = imm & 0x3FFu;
            else if (opcode == VIF_STMOD)
            {
                r.mode = imm & 3u;
                if (r.mode == 2u) // the row register then changes with the data
                    return false;
            }
            else if (opcode == VIF_MSKPATH3)
                return false;
            else if (opcode == VIF_MARK)
            {
                r.mark = imm;
                r.stat |= (1u << 6);
            }
            else if (opcode == VIF_MSCAL || opcode == VIF_MSCALF || opcode == VIF_MSCNT)
            {
                r.top = r.tops & 0x3FFu;
                r.itop = r.itops & 0x3FFu;
                const bool dbf = (r.stat & (1u << 7)) != 0u;
                r.tops = dbf ? (r.base & 0x3FFu) : ((r.base + r.ofst) & 0x3FFu);
                r.stat ^= (1u << 7);
                if (opcode == VIF_MSCNT && mpgSinceRun)
                    plain = false; // a program loaded part-way through an object
                mpgSinceRun = false;
                const bool hadMpg0 = mpg0SinceRun;
                mpg0SinceRun = false;
                if (opcode != VIF_MSCNT)
                {
                    if (afterRun != 0u && afterRun != piece.begin)
                    {
                        piece.end = afterRun;
                        piece.ahead = piece.ahead && plain;
                        if (job.pieces.size() + 1u >= job.pieces.capacity())
                            return false;
                        job.pieces.push_back(piece);
                        pieceAdded();
                        piece = Tc2Piece{};
                        piece.begin = afterRun;
                        piece.regs = snapRegs;
                        piece.extra = snapExtra;
                        piece.image = snapImage;
                        piece.firstUnpack = snapUnpack;
                        piece.firstMpg = snapMpg;
                        piece.cut = snapExtra.imageQwc == 0u;
                        plain = true;
                        runsInPiece = 0;
                    }
                    else if (runsInPiece != 0u)
                        plain = false; // a second MSCAL in the chain's first piece
                    // the piece's program and entry: may it run without the registers before it?
                    const uint32_t entry = (static_cast<uint32_t>(imm) * 8u) & 0x3FFFu;
                    piece.key = tc2Mix(program, entry);
                    auto found = pool.liveIn.find(piece.key);
                    if (found == pool.liveIn.end())
                    {
                        found = pool.liveIn.emplace(piece.key, job.canonicalVu->tc2LiveIn(work.code, work.live, entry)).first;
                        const VU1Interpreter::Tc2LiveIn &in = found->second;
                        std::fprintf(stderr, "[tc2:vif1-mt] kind %016llx (program %016llx entry 0x%x): reads before writing: vf %08x %08x %08x %08x vi %04x%s%s%s%s%s%s%s",
                                     static_cast<unsigned long long>(piece.key), static_cast<unsigned long long>(program), entry, in.vf[0], in.vf[1], in.vf[2], in.vf[3], in.vi,
                                     in.acc ? " acc" : "", in.q ? " q" : "", in.p ? " p" : "", in.i ? " i" : "", in.r ? " r" : "",
                                     in.clip ? " clip" : "", in.flags ? " FLAGS" : "");
                        if (in.unknown)
                            std::fprintf(stderr, " NOT FOLLOWED (reason %u at pc 0x%x)", in.why, in.whyPc);
                        std::fprintf(stderr, "\n");
                    }
                    // (a program that reads the MAC / status flags runs in its turn: none() is false for it. The
                    // programs that run ahead must leave those flags alone, which is checked when they are accepted.)
                    // A program that reads registers before writing them can still run ahead, from a guess of
                    // those registers that is checked when its turn comes (not with flags, not if it is not followed).
                    piece.liveIn = found->second;
                    piece.guess = !found->second.none();
                    piece.ahead = !found->second.unknown && !found->second.flags;
                    piece.mpg0 = hadMpg0;
                    piece.joins = entry != 0u && piece.guess;
                    piece.why = found->second.unknown ? 1 : found->second.flags ? 2 : piece.ahead ? 0 : 3;
                }
                ++runsInPiece;
                afterRun = pos;
                snapRegs = r;
                snapImage = snapshot();
                if (snapImage < 0)
                    return false;
                snapExtra = extra;
                snapUnpack = static_cast<uint32_t>(pool.unpacks.size());
                snapMpg = static_cast<uint32_t>(pool.mpgs.size());
            }
            else if (opcode == VIF_STMASK)
            {
                if (pos + 4 > sizeBytes)
                    break;
                std::memcpy(&r.mask, data + pos, 4);
                pos += 4;
            }
            else if (opcode == VIF_STROW || opcode == VIF_STCOL)
            {
                if (pos + 16 > sizeBytes)
                    break;
                std::memcpy(opcode == VIF_STROW ? r.row : r.col, data + pos, 16);
                pos += 16;
                rowColChanged = true;
            }
            else if (opcode == VIF_MPG)
            {
                const uint32_t destAddr = static_cast<uint32_t>(imm) * 8u;
                const uint32_t mpgBytes = ((num == 0u) ? 256u : static_cast<uint32_t>(num)) * 8u;
                if (destAddr < PS2_VU1_CODE_SIZE)
                {
                    const uint32_t copyBytes = std::min(mpgBytes, PS2_VU1_CODE_SIZE - destAddr);
                    if (pos + copyBytes <= sizeBytes)
                    {
                        const auto from = std::chrono::steady_clock::now();
                        struct Timed { std::chrono::steady_clock::time_point from; ~Timed() { g_tc2ScanNs[2] += tc2Since(from); ++g_tc2ScanCounts[1]; } } timed{from};
                        std::memcpy(work.code + destAddr, data + pos, copyBytes);
                        pool.mpgs.push_back(Tc2Mpg{pos, destAddr, copyBytes});
                        const uint32_t loadedEnd = std::min<uint32_t>((destAddr + copyBytes + 7u) / 8u, 2048u);
                        work.pairs = destAddr == 0u ? loadedEnd : std::max(work.pairs, loadedEnd);
                        if (destAddr == 0u)
                            std::memset(work.live, 0, sizeof(work.live));
                        for (uint32_t pair = destAddr / 8u; pair < (destAddr + copyBytes + 7u) / 8u && pair < sizeof(work.live); ++pair)
                            work.live[pair] = 1;
                        currentImage = -1;
                        const uint64_t loaded = tc2Hash(data + pos, copyBytes);
                        program = destAddr == 0u ? loaded : tc2Mix(tc2Mix(program, loaded), destAddr);
                        mpgSinceRun = true;
                        if (destAddr == 0u)
                            mpg0SinceRun = true;
                    }
                }
                pos += mpgBytes;
                if (pos > sizeBytes)
                    break;
            }
            else if (opcode == VIF_DIRECT || opcode == VIF_DIRECTHL)
            {
                uint32_t qwCount = imm ? imm : 65536u;
                const uint32_t availableQw = (sizeBytes - pos) / 16u;
                const bool truncated = qwCount > availableQw;
                if (truncated)
                    qwCount = availableQw;
                if (qwCount > 0)
                {
                    const uint32_t skipQw = std::min(extra.imageQwc, qwCount);
                    if (skipQw != 0u)
                    {
                        extra.imageQwc -= skipQw;
                        if (extra.imageQwc == 0u)
                            extra.imageHl = false;
                    }
                    if (qwCount > skipQw)
                    {
                        const uint32_t more = pendingGifImageQwc(data + pos + static_cast<size_t>(skipQw) * 16u, (qwCount - skipQw) * 16u);
                        if (more != 0u)
                        {
                            extra.imageQwc = more;
                            extra.imageHl = opcode == VIF_DIRECTHL;
                            extra.imageRaw = truncated;
                        }
                    }
                }
                pos += qwCount * 16u;
                if (truncated)
                    break;
            }
            else if ((opcode & 0x60) == 0x60)
            {
                const uint32_t vn = (opcode >> 2) & 0x3, vl = opcode & 0x3;
                const uint32_t bitsPerVector = (vl == 3 && vn == 3) ? 16 : (vn + 1) * (vl == 0 ? 32 : vl == 1 ? 16 : vl == 2 ? 8 : 16);
                const uint32_t writes = (num == 0u) ? 256u : static_cast<uint32_t>(num);
                uint32_t cl = r.cycle & 0xFFu, wl = (r.cycle >> 8) & 0xFFu;
                if (cl == 0u) cl = 1u;
                if (wl == 0u) wl = 1u;
                uint32_t sources = writes;
                if (cl < wl)
                    sources = (writes / wl) * cl + std::min(writes % wl, cl);
                const uint32_t payload = (sources * ((bitsPerVector + 7) / 8) + 3) & ~3u;
                if (pos + payload > sizeBytes)
                    break;
                static const bool noRecords = [] { const char *v = std::getenv("TC2_MT_SCAN_NOREC"); return v && v[0] == '1'; }(); // timing test only
                if (noRecords)
                {
                    pos += payload;
                    continue;
                }
                if (pool.unpacks.size() == pool.unpacks.capacity() || pool.rowCols.size() == pool.rowCols.capacity())
                    return false; // (helpers may be reading these lists: they must not move)
                if (rowColChanged)
                {
                    std::array<uint32_t, 8> rowCol;
                    std::memcpy(rowCol.data(), r.row, 16);
                    std::memcpy(rowCol.data() + 4, r.col, 16);
                    pool.rowCols.push_back(rowCol);
                    rowColChanged = false;
                }
                Tc2Unpack unpack;
                unpack.pos = pos - 4u;
                unpack.bytes = 4u + payload;
                unpack.mask = r.mask;
                unpack.cycle = static_cast<uint16_t>(r.cycle);
                unpack.tops = static_cast<uint16_t>(r.tops & 0x3FFu);
                unpack.first = static_cast<uint16_t>(((imm & 0x8000u) ? (imm & 0x3FFu) + (r.tops & 0x3FFu) : (imm & 0x3FFu)) & 0x3FFu);
                unpack.span = static_cast<uint16_t>(std::min<uint32_t>(cl >= wl ? ((writes - 1u) / wl) * cl + wl : writes, 0x400u));
                unpack.rowCol = static_cast<uint16_t>(std::min<size_t>(pool.rowCols.size() - 1u, 0xFFFFu));
                unpack.mode = static_cast<uint8_t>(r.mode);
                if ((pool.unpacks.size() & 127u) == 0u)
                {
                    const size_t block = pool.unpacks.size() >> 7;
                    if (pool.cover.size() <= block)
                        pool.cover.emplace_back();
                    pool.cover[block].fill(0u);
                }
                tc2Cover(pool.cover[pool.unpacks.size() >> 7].data(), unpack.first, unpack.span);
                pool.unpacks.push_back(unpack);
                pos += payload;
            }
        }
        if (pool.rowCols.size() > 0xFFFFu)
            return false;
        piece.end = sizeBytes;
        piece.ahead = piece.ahead && plain;
        job.pieces.push_back(piece);
        g_tc2ScanCounts[2] += pool.unpacks.size();
        job.finalRegs = r;
        job.finalExtra = extra;
        job.finalImage = snapshot();
        if (job.finalImage < 0)
            return false;
        return true;
    }

    void tc2LoadImage(Tc2Vif1Context &ctx, const Tc2Image &image)
    {
        std::memcpy(ctx.code, image.code, static_cast<size_t>(image.pairs) * 8u);
        std::memcpy(ctx.live, image.live, image.pairs);
        std::memset(ctx.live + image.pairs, 0, sizeof(ctx.live) - image.pairs);
        // the pairs replaced; past them the code stands and none of it is live now
        ctx.liveLo = 0;
        ctx.liveHi = image.pairs;
        ctx.dirtyLo = 0;
        ctx.dirtyHi = std::max(ctx.dirtyHi, image.pairs);
        ++ctx.generation;
    }

    // VU1Interpreter::Tc2Track::resolve. The unit running ahead on this thread reads `lanes` of `qword`, which it
    // has not written. What the console would find there is what the chain left: the last UNPACK before the unit
    // that gave those lanes a value (done again here, on a VIF1 of its own, to get it), or the memory the chain
    // started with - unless a VU program stored there in between, which only the units' own runs can tell: the
    // fetch is noted and checked when the unit's turn comes (tc2Vif1RunParallel). false: not found within the limits.
    bool tc2Resolve(VU1Interpreter &vu, uint32_t qword, uint32_t lanes)
    {
        Tc2ThreadState &ts = *static_cast<Tc2ThreadState *>(vu.m_tc2.owner);
        Tc2Job &job = *ts.job;
        Tc2Pool &pool = tc2Pool();
        Tc2Vif1Context &ctx = *ts.ctx;
        Tc2Result &result = *ts.result;
        const uint32_t asked = lanes;
        // noted when the function leaves with the lanes in place: what the unit is about to read
        const auto note = [&]
        {
            result.fetchedLanes.push_back(static_cast<uint16_t>(qword | (asked << 12)));
            result.fetchedBytes.insert(result.fetchedBytes.end(), ctx.data + qword * 16u, ctx.data + qword * 16u + 16u);
        };
        {
            // what this thread's own memory holds from the unit just before (tc2RunAhead: known)
            const uint32_t have = lanes & ts.known[qword];
            if (have != 0u)
            {
                vu.m_tc2.written[qword] |= static_cast<uint8_t>(have);
                lanes &= ~have;
                if (lanes == 0u)
                {
                    note();
                    return true;
                }
            }
        }
        {
            // [2026-11-18] what the units before this one left there, nearest first, as far back as they have run
            // ahead and are done (the first that has not, or ran in its turn, ends the look: what it did is not
            // known here). A set-up object's VU stores were read seven or more units later, from another thread's
            // run, and the value was taken from an earlier UNPACK instead (most of the "store" rejections).
            // TC2_MT_FROM_UNITS=0: not looked at (test).
            static const bool fromUnits = [] { const char *v = std::getenv("TC2_MT_FROM_UNITS"); return !(v && v[0] == '0'); }();
            for (uint32_t back = 1; fromUnits && lanes != 0u && back <= 64u && back <= ts.unit; ++back)
            {
                const uint32_t w = ts.unit - back;
                if (!job.units[w].ahead || job.done[w].load(std::memory_order_acquire) == 0)
                    break;
                const Tc2Result &was = pool.results[w];
                if (was.taint)
                    break;
                const auto it = std::lower_bound(was.qwords.begin(), was.qwords.end(), static_cast<uint16_t>(qword));
                if (it == was.qwords.end() || *it != qword)
                    continue;
                const size_t k = static_cast<size_t>(it - was.qwords.begin());
                const uint32_t got = lanes & was.lanes[k];
                if (got == 0u)
                    continue;
                for (uint32_t lane = 0; lane < 4u; ++lane)
                    if (got & (8u >> lane))
                        std::memcpy(ctx.data + qword * 16u + lane * 4u, was.bytes.data() + k * 16u + lane * 4u, 4);
                vu.m_tc2.written[qword] |= static_cast<uint8_t>(got);
                lanes &= ~got;
            }
            if (lanes == 0u)
            {
                note();
                return true;
            }
        }
        if (++ts.fetches > 256u)
            return false;
        if (!ts.scratch)
            ts.scratch = std::make_unique<Tc2Vif1Context>();
        Tc2Vif1Context &scratch = *ts.scratch;
        scratch.vu = &vu;
        uint8_t *const data = ctx.data + qword * 16u;
        const uint32_t firstPiece = job.units[ts.unit].first;
        uint32_t index = job.pieces[firstPiece].firstUnpack, tried = 0;
        int32_t piece = static_cast<int32_t>(firstPiece) - 1;
        while (lanes != 0u && index > 0u && tried < 2048u)
        {
            // a block of 128 UNPACKs none of which can reach this qword is passed over whole (Tc2Pool::cover)
            if ((index & 127u) == 0u && !((pool.cover[(index - 1u) >> 7][qword >> 6] >> (qword & 63u)) & 1u))
            {
                index -= 128u;
                continue;
            }
            const Tc2Unpack &unpack = pool.unpacks[--index];
            while (piece > 0 && job.pieces[piece].firstUnpack > index)
                --piece;
            if (((qword - unpack.first) & 0x3FFu) >= unpack.span)
                continue;
            ++tried;
            // that UNPACK again, alone
            scratch.regs = VIFRegisters{};
            scratch.regs.cycle = unpack.cycle;
            scratch.regs.mask = unpack.mask;
            scratch.regs.mode = unpack.mode;
            scratch.regs.tops = unpack.tops;
            std::memcpy(scratch.regs.row, pool.rowCols[unpack.rowCol].data(), 16);
            std::memcpy(scratch.regs.col, pool.rowCols[unpack.rowCol].data() + 4, 16);
            scratch.imageQwc = 0;
            for (uint32_t k = 0; k < unpack.span; ++k)
                ts.scratchWritten[(unpack.first + k) & 0x3FFu] = 0;
            Tc2Vif1Context *const mine = t_tc2Vif1Context;
            uint8_t *const written = vu.m_tc2.written;
            vu.m_tc2.written = ts.scratchWritten;
            t_tc2Vif1Context = &scratch;
            job.memory->processVIF1Data(job.data + unpack.pos, unpack.bytes);
            t_tc2Vif1Context = mine;
            vu.m_tc2.written = written;
            const uint32_t got = lanes & ts.scratchWritten[qword];
            if (got == 0u)
                continue;
            for (uint32_t lane = 0; lane < 4u; ++lane)
                if (got & (8u >> lane))
                    std::memcpy(data + lane * 4u, scratch.data + qword * 16u + lane * 4u, 4);
            written[qword] |= static_cast<uint8_t>(got);
            result.fetched.emplace_back(static_cast<uint16_t>(qword), piece);
            lanes &= ~got;
        }
        if (lanes == 0u)
        {
            note();
            return true;
        }
        if (index != 0u)
            return false; // too far back
        for (uint32_t lane = 0; lane < 4u; ++lane)
            if (lanes & (8u >> lane))
                std::memcpy(data + lane * 4u, job.startData + qword * 16u + lane * 4u, 4);
        vu.m_tc2.written[qword] |= static_cast<uint8_t>(lanes);
        result.fetched.emplace_back(static_cast<uint16_t>(qword), -1);
        note();
        return true;
    }

    // all threads' time in tc2RunAhead since the last report (ns): before the run, the run, after it; and the bytes run
    std::atomic<uint64_t> g_tc2AheadNs[3], g_tc2AheadUnits{0}, g_tc2AheadBytes{0};

    // A unit ahead of its turn, on the thread's own VIF1 + VU1: its packets and what it leaves, for tc2Accept.
    void tc2RunAhead(Tc2Job &job, Tc2ThreadState &ts, uint32_t u, bool warm = false)
    {
        const auto t0 = std::chrono::steady_clock::now();
        Tc2Pool &pool = tc2Pool();
        const Tc2Unit unit = job.units[u];
        if (!ts.ctx)
        {
            ts.ctx = std::make_unique<Tc2Vif1Context>();
            ts.vu = std::make_unique<VU1Interpreter>(*job.canonicalVu);
            ts.vu->tc2UseTrackedCode(); // the compiled code with its memory notes (the console's unit runs it without)
            ts.ctx->vu = ts.vu.get();
        }
        Tc2Vif1Context &ctx = *ts.ctx;
        VU1Interpreter &vu = *ts.vu;
        const Tc2Piece &first = job.pieces[unit.first];
        ctx.regs = first.regs;
        ctx.imageQwc = first.extra.imageQwc;
        ctx.imageHl = first.extra.imageHl;
        ctx.imageRaw = first.extra.imageRaw;
        if (!unit.mpg0 && (ts.chain != job.serial || ts.image != first.image))
            tc2LoadImage(ctx, *pool.images[first.image]);

        // What the thread's unit holds now: if it has just run the unit before this one, these are the registers
        // that unit left, which is what the console will have when this unit's turn comes (as far as that unit
        // wrote them or was itself started with them).
        const bool follows = ts.chain == job.serial && ts.lastUnit + 1u == u;
        const VU1State left = vu.state();
        vu.reset();
        VU1State &s = vu.state();
        for (int reg = 1; reg < 32; ++reg)
            for (int lane = 0; lane < 4; ++lane)
                s.vf[reg][lane] = tc2Float(tc2VfMarker(reg, lane));
        for (int reg = 1; reg < 16; ++reg)
            s.vi[reg] = kTc2ViMarker | reg;
        for (int lane = 0; lane < 4; ++lane)
            s.acc[lane] = tc2Float(kTc2AccMarker | static_cast<uint32_t>(lane));
        s.q = tc2Float(kTc2QMarker);
        s.p = tc2Float(kTc2PMarker);
        s.i = tc2Float(kTc2IMarker);
        s.r = kTc2RMarker;
        Tc2Result &started = warm ? ts.warmResult : pool.results[u];
        ts.result = &started;
        // what the run so far has left in the registers: the unit just before's real values (not the marker a lane
        // still holds when that unit neither wrote it nor was given it) on top of the earlier ones; nothing if this
        // unit does not follow straight on
        if (!(follows && ts.lastGood))
        {
            ts.carriedVf[0] = ts.carriedVf[1] = ts.carriedVf[2] = ts.carriedVf[3] = ts.carriedVi = 0;
            ts.carriedAcc[0] = ts.carriedAcc[1] = ts.carriedAcc[2] = ts.carriedAcc[3] = ts.carriedQ = ts.carriedP = ts.carriedI = ts.carriedR = false;
        }
        else
        {
            for (int reg = 1; reg < 32; ++reg)
                for (int lane = 0; lane < 4; ++lane)
                    if (tc2Bits(left.vf[reg][lane]) != tc2VfMarker(reg, lane))
                    {
                        ts.carried.vf[reg][lane] = left.vf[reg][lane];
                        ts.carriedVf[lane] |= 1u << reg;
                    }
            for (int reg = 1; reg < 16; ++reg)
                if (left.vi[reg] != (kTc2ViMarker | reg))
                {
                    ts.carried.vi[reg] = left.vi[reg];
                    ts.carriedVi |= 1u << reg;
                }
            for (int lane = 0; lane < 4; ++lane)
                if (tc2Bits(left.acc[lane]) != (kTc2AccMarker | static_cast<uint32_t>(lane)))
                {
                    ts.carried.acc[lane] = left.acc[lane];
                    ts.carriedAcc[lane] = true;
                }
            if (tc2Bits(left.q) != kTc2QMarker) { ts.carried.q = left.q; ts.carriedQ = true; }
            if (tc2Bits(left.p) != kTc2PMarker) { ts.carried.p = left.p; ts.carriedP = true; }
            if (tc2Bits(left.i) != kTc2IMarker) { ts.carried.i = left.i; ts.carriedI = true; }
            if (left.r != kTc2RMarker) { ts.carried.r = left.r; ts.carriedR = true; }
        }
        if (first.guess)
        {
            // the registers its program reads first: as the worker last published them
            VU1State known;
            for (;;)
            {
                const uint64_t before = pool.sequence.load(std::memory_order_acquire);
                std::memcpy(&known, &pool.published, sizeof(known));
                if ((before & 1u) == 0u && pool.sequence.load(std::memory_order_acquire) == before)
                    break;
            }
            // [2026-11-18] on top of that, every lane the units before it in this thread's run left with a real value
            // (ts.carried, kept up below): not only the unit just before, which forgot what a set-up object two or
            // more units back had left
            for (int lane = 0; lane < 4; ++lane)
                for (uint32_t regs = ts.carriedVf[lane]; regs != 0u; regs &= regs - 1u)
                {
                    unsigned long reg = 0;
                    _BitScanForward(&reg, regs);
                    known.vf[reg][lane] = ts.carried.vf[reg][lane];
                }
            for (uint32_t regs = ts.carriedVi; regs != 0u; regs &= regs - 1u)
            {
                unsigned long reg = 0;
                _BitScanForward(&reg, regs);
                known.vi[reg] = ts.carried.vi[reg];
            }
            for (int lane = 0; lane < 4; ++lane)
                if (ts.carriedAcc[lane])
                    known.acc[lane] = ts.carried.acc[lane];
            if (ts.carriedQ)
                known.q = ts.carried.q;
            if (ts.carriedP)
                known.p = ts.carried.p;
            if (ts.carriedI)
                known.i = ts.carried.i;
            if (ts.carriedR)
                known.r = ts.carried.r;
            const VU1Interpreter::Tc2LiveIn &in = first.liveIn;
            for (int lane = 0; lane < 4; ++lane)
                for (uint32_t regs = in.vf[lane] & ~1u; regs != 0u; regs &= regs - 1u)
                {
                    unsigned long reg = 0;
                    _BitScanForward(&reg, regs);
                    s.vf[reg][lane] = known.vf[reg][lane];
                }
            for (uint32_t regs = in.vi & 0xFFFEu; regs != 0u; regs &= regs - 1u)
            {
                unsigned long reg = 0;
                _BitScanForward(&reg, regs);
                s.vi[reg] = known.vi[reg];
            }
            if (in.acc)
                std::memcpy(s.acc, known.acc, sizeof(s.acc));
            if (in.q)
                s.q = known.q;
            if (in.p)
                s.p = known.p;
            if (in.i)
                s.i = known.i;
            if (in.r)
                s.r = known.r;
            started.start = s;
        }
        // the lanes this thread's memory holds true for this unit: those the unit just before wrote or was given,
        // on top of what was known for that one (nothing if this unit does not follow it)
        if (follows && ts.lastGood)
            for (uint32_t q = 0; q < 1024u; ++q)
                ts.known[q] |= ts.written[q];
        else
            std::memset(ts.known, 0, sizeof(ts.known));
        vu.tc2SetClip(0u);
        std::memset(ts.written, 0, sizeof(ts.written));
        vu.m_tc2.written = ts.written;
        vu.m_tc2.resolve = tc2Resolve;
        vu.m_tc2.owner = &ts;
        vu.m_tc2.taint = false;
        vu.m_tc2.clipN = 0;
        vu.m_tc2.clipAssume = 0;
        ts.job = &job;
        ts.unit = u;
        ts.fetches = 0;
        started.fetched.clear();
        started.fetchedLanes.clear();
        started.fetchedBytes.clear();

        std::vector<uint8_t> &capture = warm ? ts.warmCapture : pool.captures[u];
        capture.clear();
        t_tc2Vif1Context = &ctx;
        g_tc2GifCapture = &capture;
        bool failed = false;
        const auto t1 = std::chrono::steady_clock::now();
        try
        {
            // a piece at a time: a later piece that reads registers before writing them (Tc2Piece::joins) may only
            // find values there that this unit was given or wrote, never the marker of a lane left untouched
            for (uint32_t p = unit.first; p < unit.last; ++p)
            {
                const Tc2Piece &piece = job.pieces[p];
                if (p != unit.first && piece.guess)
                {
                    const VU1State &now = std::as_const(vu).state();
                    const VU1Interpreter::Tc2LiveIn &in = piece.liveIn;
                    bool marker = (in.q && tc2Bits(now.q) == kTc2QMarker) || (in.p && tc2Bits(now.p) == kTc2PMarker) ||
                                  (in.i && tc2Bits(now.i) == kTc2IMarker) || (in.r && now.r == kTc2RMarker);
                    for (int lane = 0; lane < 4 && !marker; ++lane)
                    {
                        marker = in.acc && tc2Bits(now.acc[lane]) == (kTc2AccMarker | static_cast<uint32_t>(lane));
                        for (uint32_t regs = in.vf[lane] & ~1u; regs != 0u && !marker; regs &= regs - 1u)
                        {
                            unsigned long reg = 0;
                            _BitScanForward(&reg, regs);
                            marker = tc2Bits(now.vf[reg][lane]) == tc2VfMarker(static_cast<int>(reg), lane);
                        }
                    }
                    for (uint32_t regs = in.vi & 0xFFFEu; regs != 0u && !marker; regs &= regs - 1u)
                    {
                        unsigned long reg = 0;
                        _BitScanForward(&reg, regs);
                        marker = now.vi[reg] == (kTc2ViMarker | static_cast<int32_t>(reg));
                    }
                    if (marker)
                    {
                        failed = true;
                        break;
                    }
                }
                job.memory->processVIF1Data(job.data + piece.begin, piece.end - piece.begin);
            }
        }
        catch (...)
        {
            failed = true;
        }
        const auto t2 = std::chrono::steady_clock::now();
        struct Tc2AheadTimes
        {
            std::chrono::steady_clock::time_point t0, t1, t2;
            uint32_t bytes;
            uint64_t *runNs;
            ~Tc2AheadTimes()
            {
                const auto ns = [](auto a, auto b) { return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count()); };
                g_tc2AheadNs[0].fetch_add(ns(t0, t1), std::memory_order_relaxed);
                g_tc2AheadNs[1].fetch_add(ns(t1, t2), std::memory_order_relaxed);
                *runNs = ns(t1, t2);
                g_tc2AheadNs[2].fetch_add(ns(t2, std::chrono::steady_clock::now()), std::memory_order_relaxed);
                g_tc2AheadUnits.fetch_add(1, std::memory_order_relaxed);
                g_tc2AheadBytes.fetch_add(bytes, std::memory_order_relaxed);
            }
        } aheadTimes{t0, t1, t2, job.pieces[unit.last - 1u].end - first.begin, &started.runNs};
        t_tc2Vif1Context = nullptr;
        g_tc2GifCapture = nullptr;
        ts.chain = job.serial;
        ts.lastUnit = u;
        ts.image = unit.last < job.pieceCount.load(std::memory_order_acquire) ? job.pieces[unit.last].image : job.finalImage;

        Tc2Result &result = started;
        result.taint = failed || vu.m_tc2.taint || !vu.tc2Idle();
        ts.lastGood = !result.taint;
        result.clipN = vu.m_tc2.clipN;
        result.clipAssume = vu.m_tc2.clipAssume;
        result.taintAt = vu.m_tc2.taint ? vu.m_tc2.taintAt : 0xFFFFFFFFu;
        result.end = vu.state();
        result.qwords.clear();
        result.lanes.clear();
        result.bytes.clear();
        vu.m_tc2.written = nullptr;
        vu.m_tc2.resolve = nullptr;
        if (result.taint)
            return;
        for (uint32_t block = 0; block < 1024u; block += 8u)
        {
            uint64_t any;
            std::memcpy(&any, ts.written + block, 8);
            if (any == 0u)
                continue;
            for (uint32_t q = block; q < block + 8u; ++q)
            {
                if (!ts.written[q])
                    continue;
                result.qwords.push_back(static_cast<uint16_t>(q));
                result.lanes.push_back(ts.written[q]);
                result.bytes.insert(result.bytes.end(), ctx.data + q * 16u, ctx.data + q * 16u + 16u);
            }
        }
    }

    // [2026-11-18] Before the first unit of a group: bring this thread to the end of the unit before it, so that
    // the first unit starts from what that one left (registers and memory) and not from a stale guess. From that
    // unit's finished result if some thread has it, else by running it here with its output thrown away. Nothing is
    // taken on trust: the first unit's start values are compared with the console's when its turn comes, as ever.
    void tc2Warm(Tc2Job &job, Tc2ThreadState &ts, uint32_t u)
    {
        if (u == 0u || (ts.chain == job.serial && ts.lastUnit + 1u == u))
            return;
        const uint32_t before = u - 1u;
        const Tc2Unit &unit = job.units[before];
        for (uint32_t p = unit.first; p < unit.last; ++p)
            if (job.pieces[p].why != 0u && job.pieces[p].why != 3u)
                return; // a program that is not followed or reads the flags
        Tc2Pool &pool = tc2Pool();
        if (unit.ahead && job.done[before].load(std::memory_order_acquire) != 0 && ts.ctx)
        {
            const Tc2Result &result = pool.results[before];
            if (result.taint)
                return;
            std::memset(ts.known, 0, sizeof(ts.known));
            std::memset(ts.written, 0, sizeof(ts.written));
            for (size_t k = 0; k < result.qwords.size(); ++k)
            {
                const uint32_t q = result.qwords[k];
                std::memcpy(ts.ctx->data + q * 16u, result.bytes.data() + k * 16u, 16); // (lanes it did not write: not marked)
                ts.written[q] = result.lanes[k];
            }
            ts.vu->state() = result.end;
            ts.chain = job.serial;
            ts.lastUnit = before;
            ts.lastGood = true;
            ts.image = -1; // the code it holds is not that unit's
            return;
        }
        tc2RunAhead(job, ts, before, true);
    }

    void tc2HelperMain(Tc2ThreadState *state)
    {
        Tc2Pool &pool = tc2Pool();
        uint64_t seen = 0;
        for (;;)
        {
            Tc2Job *job = nullptr;
            {
                std::unique_lock<std::mutex> lock(pool.mutex);
                pool.cv.wait(lock, [&] { return pool.wake != seen; });
                seen = pool.wake;
                job = pool.job;
                if (job)
                    job->active.fetch_add(1, std::memory_order_acq_rel);
            }
            if (!job)
                continue;
            static const bool solo = [] { const char *v = std::getenv("TC2_MT_SOLO"); return v && v[0] == '1'; }(); // test: the worker runs every unit
            for (;;)
            {
                uint32_t index = job->next.load(std::memory_order_acquire);
                if (solo || index >= job->groupsReady.load(std::memory_order_acquire))
                {
                    // none to take: the end, once the scan is through and has handed out its last group
                    if (job->scanDone.load(std::memory_order_acquire) && (solo || index >= job->groupsReady.load(std::memory_order_acquire)))
                        break;
                    _mm_pause();
                    continue;
                }
                if (!job->next.compare_exchange_weak(index, index + 1u, std::memory_order_acq_rel))
                    continue;
                if (job->groupWarm[index])
                    tc2Warm(*job, *state, job->aheadUnits[job->groups[index].first]);
                for (uint32_t k = 0; k < job->groups[index].second; ++k)
                {
                    const uint32_t u = job->aheadUnits[job->groups[index].first + k];
                    tc2RunAhead(*job, *state, u);
                    job->done[u].store(1, std::memory_order_release);
                }
            }
            job->active.fetch_sub(1, std::memory_order_acq_rel);
        }
    }

    // The packets a unit collected, to the GS (or, while g_tc2GifCapture is set, into that stream) in their order.
    void tc2Replay(PS2Memory &memory, const std::vector<uint8_t> &capture)
    {
        size_t at = 0;
        while (at + 8 <= capture.size())
        {
            uint32_t head[2];
            std::memcpy(head, capture.data() + at, 8);
            at += 8;
            if (at + head[1] > capture.size())
                break;
            g_tc3GifSyntheticPrefixBytes = (head[0] & 0x200u) ? 16u : 0u;
            memory.submitGifPacket(static_cast<GifPathId>(head[0] & 0xFFu), capture.data() + at, head[1], true, (head[0] & 0x100u) != 0u);
            g_tc3GifSyntheticPrefixBytes = 0u;
            at += head[1];
        }
    }

    // TC3_VIF1_MT_VERIFY: the console's VIF1 + VU1 as a value
    struct Tc2Lineage
    {
        VIFRegisters regs;
        uint8_t data[PS2_VU1_DATA_SIZE], code[PS2_VU1_CODE_SIZE], live[2048];
        uint32_t imageQwc = 0;
        bool imageHl = false, imageRaw = false, valid = false;
        std::unique_ptr<VU1Interpreter> vu;
    };
    void tc2Take(PS2Memory &memory, VU1Interpreter &vu, Tc2Lineage &out)
    {
        out.regs = memory.vif1_regs;
        std::memcpy(out.data, memory.m_vu1Data, sizeof(out.data));
        std::memcpy(out.code, memory.m_vu1Code, sizeof(out.code));
        std::memcpy(out.live, memory.m_vu1CodeLive, sizeof(out.live));
        out.imageQwc = memory.m_vif1PendingPath2ImageQwc;
        out.imageHl = memory.m_vif1PendingPath2DirectHl;
        out.imageRaw = memory.m_vif1PendingImageRaw;
        if (out.vu)
            *out.vu = vu;
        else
            out.vu = std::make_unique<VU1Interpreter>(vu);
        out.valid = true;
    }
    void tc2Apply(PS2Memory &memory, VU1Interpreter &vu, const Tc2Lineage &in)
    {
        memory.vif1_regs = in.regs;
        std::memcpy(memory.m_vu1Data, in.data, sizeof(in.data));
        std::memcpy(memory.m_vu1Code, in.code, sizeof(in.code));
        std::memcpy(memory.m_vu1CodeLive, in.live, sizeof(in.live));
        memory.tc2Vu1CodeReplaced();
        memory.m_vif1PendingPath2ImageQwc = in.imageQwc;
        memory.m_vif1PendingPath2DirectHl = in.imageHl;
        memory.m_vif1PendingImageRaw = in.imageRaw;
        vu = *in.vu;
    }
}

// [tc2-recomp] 2026-11-18: on by default. Four of the machine's hardware threads are left to the game, the renderer
// and the sound, the drawing uses the rest up to six (6 here and on a 6-core / 12-thread BC250, 4 on 4 cores /
// 8 threads, none below 6 hardware threads). Measured on the bench (8 cores / 16 threads): 4 threads cut the play
// set's drawing by half, 6 a little more; with 12 or 14 of the 16 hardware threads kept busy by memory-walking
// threads (TC3_VIF1_BENCH_NEIGHBOURS) threads still beat one by 1.3-2.3 times. TC3_VIF1_THREADS=<n> sets it
// (1 = one thread).
int PS2Memory::tc2Vif1Threads()
{
    static const int threads = []
    {
        if (const char *v = std::getenv("TC3_VIF1_THREADS"))
            return std::max(1, std::atoi(v));
        const int hardware = static_cast<int>(std::thread::hardware_concurrency());
        const int chosen = std::min(6, hardware - 4);
        std::fprintf(stderr, "[tc2:vif1-mt] %d hardware threads: drawing on %d%s\n", hardware, chosen >= 2 ? chosen : 1,
                     chosen >= 2 ? " threads" : " thread");
        return chosen >= 2 ? chosen : 1;
    }();
    return threads;
}

bool PS2Memory::tc2Vif1RunParallel(const uint8_t *data, uint32_t sizeBytes, VU1Interpreter &vu, int threads, bool verify)
{
    if (threads < 2 || sizeBytes < (256u << 10) || t_tc2Vif1Context || !vu.tc2FastMode())
        return false;
    static const bool immediateKick = [] { const char *v = std::getenv("TC3_VU1_XGKICK_IMMEDIATE"); return v && v[0] == '1'; }();
    static const bool liveCode = [] { const char *v = std::getenv("TC3_VU1_LIVE_CODE"); return !(v && v[0] == '0'); }();
    if (!immediateKick || !liveCode)
        return false;
    // the lean vertex code with its memory / clip notes must be there (tc3_vu1_compiled_tracked.cpp, generated by
    // tools/generate_vu1.py; the helper threads' units run it, the console's runs the code without the notes)
    extern bool vu1CompiledTracksMemory();
    if (!vu1CompiledTracksMemory())
    {
        static bool said = false;
        if (!said)
            std::fprintf(stderr, "[tc2:vif1-mt] off: no tracked vertex code (generated\\vu1\\tc3_vu1_compiled_tracked.cpp, lean variant)\n");
        said = true;
        return false;
    }
    Tc2Pool &pool = tc2Pool();
    static uint64_t serial = 0, declined = 0, chains = 0;
    static uint64_t sumUnits = 0, sumAhead = 0, sumAccepted = 0, sumTaint = 0, sumClip = 0, sumKindOff = 0, regMismatches = 0;
    static uint64_t sumStored = 0, sumFetched = 0, sumFlags = 0, sumGuess = 0;
    // where the worker's own time goes (ns): the scan and set-up, units it ran ahead itself, waiting for a helper,
    // units in their turn, taking a helper's result over, sending the packets; and how many ahead units it ran itself
    static uint64_t nsScan = 0, nsOwnAhead = 0, nsWait = 0, nsTurn = 0, nsAccept = 0, nsSend = 0, nsTotal = 0, ownAhead = 0, nsFirst = 0, turnBytes = 0;
    using Tc2Clock = std::chrono::steady_clock;
    const auto tc2Ns = [](Tc2Clock::time_point from) { return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Tc2Clock::now() - from).count()); };
    const Tc2Clock::time_point timeStart = Tc2Clock::now();
    static Tc2Job job; // the VIF1 worker thread only; its vectors keep their storage
    job.memory = this;
    job.data = data;
    job.canonicalVu = &vu;
    job.serial = ++serial;
    job.next.store(0);

    // TC3_VIF1_MT_VERIFY: the chain the usual way first, on the state that only ever ran that way
    static Tc2Lineage reference, mine;
    static std::vector<uint8_t> referenceStream, parallelStream;
    std::vector<uint8_t> *const outer = g_tc2GifCapture; // the caller may be collecting the packets itself (the bench)
    std::vector<uint8_t> *const target = verify ? &parallelStream : outer;
    if (verify)
    {
        tc2Take(*this, vu, mine);
        if (!reference.valid)
            tc2Take(*this, vu, reference);
        tc2Apply(*this, vu, reference);
        referenceStream.clear();
        parallelStream.clear();
        g_tc2GifCapture = &referenceStream;
        processVIF1Data(data, sizeBytes);
        g_tc2GifCapture = outer;
        tc2Take(*this, vu, reference);
        tc2Apply(*this, vu, mine);
    }

    // [2026-11-18] The helpers start on the chain's first groups while the scan is still reading the rest (the scan
    // was 0.7 ms of every chain with nobody else at work). So everything a helper reads is set up before the scan,
    // and none of the job's lists may move while they grow: they are given their room here, and a chain that would
    // need more is left to one thread.
    constexpr size_t kTc2MaxPieces = 4096;
    job.pieces.clear();
    job.pieces.reserve(kTc2MaxPieces + 1u);
    job.units.clear();
    job.units.reserve(kTc2MaxPieces + 1u);
    job.aheadUnits.clear();
    job.aheadUnits.reserve(kTc2MaxPieces + 1u);
    job.groups.clear();
    job.groups.reserve(kTc2MaxPieces + 1u);
    job.groupWarm.clear();
    job.groupWarm.reserve(kTc2MaxPieces + 1u);
    if (pool.captures.size() < kTc2MaxPieces + 1u)
        pool.captures.resize(kTc2MaxPieces + 1u);
    if (pool.results.size() < kTc2MaxPieces + 1u)
        pool.results.resize(kTc2MaxPieces + 1u);
    if (!job.done)
        job.done = std::make_unique<std::atomic<uint8_t>[]>(kTc2MaxPieces + 1u);
    pool.images.reserve(kTc2MaxPieces + 1u);
    job.pieceCount.store(0, std::memory_order_relaxed);
    job.groupsReady.store(0, std::memory_order_relaxed);
    job.scanDone.store(false, std::memory_order_relaxed);

    const size_t helpers = static_cast<size_t>(std::min(threads - 1, 7));
    if (pool.states.empty())
        pool.states.push_back(std::make_unique<Tc2ThreadState>());
    while (pool.states.size() < helpers + 1)
    {
        pool.states.push_back(std::make_unique<Tc2ThreadState>());
        std::thread(tc2HelperMain, pool.states.back().get()).detach();
        if (pool.states.size() == helpers + 1)
            std::fprintf(stderr, "[tc2:vif1-mt] VIF1/VU1 chains on %zu threads%s\n", helpers + 1, verify ? ", every chain checked against one thread" : "");
    }
    const auto publish = [&]
    {
        pool.sequence.fetch_add(1, std::memory_order_acq_rel);
        pool.published = vu.state();
        pool.sequence.fetch_add(1, std::memory_order_acq_rel);
    };
    publish();
    std::memcpy(job.startData, m_vu1Data, sizeof(job.startData));

    // The units and the groups, as the scan finds the pieces. A unit is closed when the piece that starts the next
    // one is there (its last piece is then known, and the piece after it, which tc2RunAhead looks at); a group is
    // handed to the helpers when the group after it has begun.
    static const bool streamOff = [] { const char *v = std::getenv("TC2_MT_STREAM"); return v && v[0] == '0'; }(); // test: helpers start after the scan, as before
    uint32_t builtPieces = 0, closedUnits = 0;
    bool woken = false;
    const auto wake = [&]
    {
        if (woken || job.groupsReady.load(std::memory_order_relaxed) == 0u)
            return;
        woken = true;
        {
            const std::lock_guard<std::mutex> lock(pool.mutex);
            pool.job = &job;
            ++pool.wake;
        }
        pool.cv.notify_all();
    };
    const auto closeUnit = [&](uint32_t u)
    {
        job.done[u].store(0, std::memory_order_relaxed);
        if (!job.units[u].ahead)
            return;
        static const bool warmOff = [] { const char *v = std::getenv("TC2_MT_WARM"); return v && v[0] == '0'; }(); // test: as before
        const uint32_t k = static_cast<uint32_t>(job.aheadUnits.size());
        job.aheadUnits.push_back(u);
        if (k == 0 || job.aheadUnits[k - 1] + 1u != u || job.groups.back().second >= 12u)
        {
            job.groups.emplace_back(k, 1u);
            // a group whose first unit is of a kind that has been thrown away for what the unit before left: tc2Warm
            job.groupWarm.push_back(!warmOff && u > 0u && pool.kinds[job.pieces[job.units[u].first].key].carry);
            if (!streamOff)
            {
                job.groupsReady.store(static_cast<uint32_t>(job.groups.size()) - 1u, std::memory_order_release);
                wake();
            }
        }
        else
            ++job.groups.back().second;
    };
    const auto build = [&](bool last)
    {
        for (; builtPieces < job.pieces.size(); ++builtPieces)
        {
            const uint32_t i = builtPieces;
            const Tc2Piece &piece = job.pieces[i];
            static const bool joinOff = [] { const char *v = std::getenv("TC2_MT_JOIN"); return v && v[0] == '0'; }(); // test: as before
            const bool joins = i != 0u && !joinOff && piece.joins && piece.ahead && job.units.back().ahead;
            if (i == 0 || (piece.cut && !joins))
            {
                bool ahead = i != 0 && piece.ahead;
                if (ahead)
                {
                    static const bool neverGiveUp = [] { const char *v = std::getenv("TC2_MT_NO_GIVEUP"); return v && v[0] == '1'; }(); // test
                    // [2026-11-18] was: 4 rejections ever and more than a quarter rejected, for good. That shut out the
                    // two kinds that cost most in their turn (d21e..., ec16...) in the first chains of a run, or not,
                    // by luck. Now a chain at a time (Tc2Kind::chainAccepted).
                    Tc2Kind &judged = pool.kinds[piece.key];
                    if (judged.lastSerial != job.serial)
                    {
                        if (judged.chainRejected >= 4u && judged.chainRejected > judged.chainAccepted)
                        {
                            judged.backoff = std::min<uint32_t>(std::max<uint32_t>(judged.backoff * 2u, 16u), 256u);
                            judged.banUntil = job.serial + judged.backoff;
                        }
                        else if (judged.chainAccepted + judged.chainRejected != 0u)
                            judged.backoff = 0;
                        judged.chainAccepted = judged.chainRejected = 0;
                        judged.lastSerial = job.serial;
                    }
                    if (!neverGiveUp && job.serial < judged.banUntil)
                    {
                        ahead = false; // this kind keeps reading what earlier objects left: not worth trying
                        ++sumKindOff;
                    }
                }
                job.units.push_back(Tc2Unit{i, i + 1u, ahead, piece.mpg0});
                job.pieceCount.store(i + 1u, std::memory_order_release);
                // the units before this one are whole now
                for (; closedUnits + 1u < job.units.size(); ++closedUnits)
                    closeUnit(closedUnits);
            }
            else
            {
                job.units.back().last = i + 1u;
                // (a later piece that reads registers first: only with those written inside the unit, which tc2RunAhead
                // looks at before it starts the piece)
                job.units.back().ahead = job.units.back().ahead && piece.ahead && (joins || (!piece.guess && !job.pieces[job.units.back().first].guess));
                job.pieceCount.store(i + 1u, std::memory_order_release);
            }
        }
        if (last)
        {
            for (; closedUnits < job.units.size(); ++closedUnits)
                closeUnit(closedUnits);
            job.groupsReady.store(static_cast<uint32_t>(job.groups.size()), std::memory_order_release);
            job.scanDone.store(true, std::memory_order_release);
            wake();
        }
    };

    bool scanned = tc2Prescan(*this, data, sizeBytes, job, [&] { build(false); });
    if (scanned && job.pieces.size() > kTc2MaxPieces)
        scanned = false;
    if (!scanned)
    {
        // (helpers that have begun on the first groups: let them finish what they hold, nothing of it is used)
        job.groupsReady.store(0, std::memory_order_release);
        job.scanDone.store(true, std::memory_order_release);
        if (woken)
        {
            {
                const std::lock_guard<std::mutex> lock(pool.mutex);
                pool.job = nullptr;
            }
            while (job.active.load(std::memory_order_acquire) != 0)
                std::this_thread::yield();
            woken = false;
        }
        if ((++declined & (declined - 1u)) == 0u)
            std::fprintf(stderr, "[tc2:vif1-mt] chain left to one thread (%llu so far)\n", static_cast<unsigned long long>(declined));
        if (!verify)
            return false;
        // the verify run still has to do the chain, and to compare it
        job.pieces.clear();
        job.units.clear();
        job.aheadUnits.clear();
        job.groups.clear();
        job.groupWarm.clear();
        builtPieces = closedUnits = 0;
        Tc2Piece whole;
        whole.end = sizeBytes;
        job.pieces.push_back(whole);
    }
    build(true);
    const uint32_t units = static_cast<uint32_t>(job.units.size());
    const uint32_t aheadCount = static_cast<uint32_t>(job.aheadUnits.size());
    const uint32_t groupCount = static_cast<uint32_t>(job.groups.size());

    nsScan += tc2Ns(timeStart);
    // The units in the chain's order, on the console's own unit (always the true one).
    Tc2ThreadState &own = *pool.states[0];
    // The console's VU1 code after a unit that ran ahead: that unit's MPG loads done on it, as the chain does them.
    const auto loadPrograms = [&](const Tc2Unit &done)
    {
        const uint32_t from = job.pieces[done.first].firstMpg;
        const uint32_t to = done.last < job.pieces.size() ? job.pieces[done.last].firstMpg : static_cast<uint32_t>(pool.mpgs.size());
        for (uint32_t k = from; k < to; ++k)
        {
            const Tc2Mpg &mpg = pool.mpgs[k];
            std::memcpy(m_vu1Code + mpg.dest, data + mpg.pos, mpg.bytes);
            markVU1ProgramLoaded(mpg.dest, mpg.bytes);
        }
    };
    uint64_t chainLongest = 0, chainWaitMost = 0, chainWaitRun = 0;
    uint32_t chainWaitUnit = 0;
    for (uint32_t u = 0; u < units; ++u)
    {
        const Tc2Unit unit = job.units[u];
        const Tc2Piece &first = job.pieces[unit.first];
        const bool lastUnit = unit.last >= job.pieces.size();
        bool accepted = false;
        Tc2Clock::time_point acceptFrom{};
        if (unit.ahead)
        {
            // until a helper has done it, do one of the waiting units here
            uint64_t waited = 0;
            for (uint32_t spins = 0; job.done[u].load(std::memory_order_acquire) == 0;)
            {
                // TC2_MT_WORKER_LEAVES=<n> (test): the worker takes a group itself only while more than n are untaken
                static const uint32_t leaves = [] { const char *v = std::getenv("TC2_MT_WORKER_LEAVES"); return v ? static_cast<uint32_t>(std::atoi(v)) : 0u; }();
                const uint32_t index = job.next.load(std::memory_order_acquire) + leaves < groupCount ? job.next.fetch_add(1, std::memory_order_acq_rel) : groupCount;
                const Tc2Clock::time_point from = Tc2Clock::now();
                if (index < groupCount)
                {
                    if (job.groupWarm[index])
                        tc2Warm(job, own, job.aheadUnits[job.groups[index].first]);
                    for (uint32_t k = 0; k < job.groups[index].second; ++k)
                    {
                        const uint32_t v = job.aheadUnits[job.groups[index].first + k];
                        tc2RunAhead(job, own, v);
                        job.done[v].store(1, std::memory_order_release);
                        ++ownAhead;
                    }
                    nsOwnAhead += tc2Ns(from);
                    continue;
                }
                else if (++spins < 4000u)
                    _mm_pause();
                else
                    std::this_thread::yield();
                nsWait += tc2Ns(from);
                waited += tc2Ns(from);
            }
            acceptFrom = Tc2Clock::now();
            const Tc2Result &result = pool.results[u];
            chainLongest = std::max(chainLongest, result.runNs);
            if (waited > chainWaitMost)
            {
                chainWaitMost = waited;
                chainWaitRun = result.runNs;
                chainWaitUnit = u;
            }
            const uint32_t trueClip = vu.state().clip & 0xFFFFFFu;
            Tc2Kind &kind = pool.kinds[first.key];
            if (result.taint)
            {
                ++sumTaint;
                ++kind.rejected;
                ++kind.reasons[0];
                ++kind.chainRejected;
                static uint32_t shown = 0;
                if (shown < 40u && kind.rejected <= 2u)
                {
                    ++shown;
                    const uint32_t at = result.taintAt;
                    std::fprintf(stderr, "[tc2:vif1-mt] kind %016llx (chain offset 0x%x) read earlier memory: qword 0x%x lanes %x%s at pc 0x%x; top 0x%x, tops 0x%x, base 0x%x\n",
                                 static_cast<unsigned long long>(first.key), first.begin, at & 0x3FFu, (at >> 12) & 0xFu,
                                 at == 0xFFFFFFFFu ? " (none: not idle)" : (at & 0x10000u) ? " in an XGKICK packet" : "", at >> 17,
                                 result.end.top, first.regs.tops, first.regs.base);
                }
            }
            else if ((trueClip & result.clipAssume) != 0u)
            {
                ++sumClip;
                ++kind.rejected;
                ++kind.reasons[1];
                ++kind.chainRejected;
            }
            else if ([&]
                     {
                         // every lane it was given: is that what the console's memory holds now?
                         for (size_t k = 0; k < result.fetchedLanes.size(); ++k)
                         {
                             const uint32_t q = result.fetchedLanes[k] & 0x3FFu, lanes = result.fetchedLanes[k] >> 12;
                             const uint8_t *const has = m_vu1Data + q * 16u, *const got = result.fetchedBytes.data() + k * 16u;
                             if (lanes == 0xFu ? std::memcmp(has, got, 16) != 0
                                               : (((lanes & 8u) && std::memcmp(has, got, 4) != 0) || ((lanes & 4u) && std::memcmp(has + 4, got + 4, 4) != 0) ||
                                                  ((lanes & 2u) && std::memcmp(has + 8, got + 8, 4) != 0) || ((lanes & 1u) && std::memcmp(has + 12, got + 12, 4) != 0)))
                             {
                                 static uint32_t shown = 0;
                                 if (shown < 30u)
                                 {
                                     ++shown;
                                     uint32_t h[4], g[4];
                                     std::memcpy(h, has, 16);
                                     std::memcpy(g, got, 16);
                                     std::fprintf(stderr, "[tc2:vif1-mt] memory wrong: unit %u kind %016llx qword 0x%x lanes %x (fetch %zu of %zu): given %08x %08x %08x %08x, console has %08x %08x %08x %08x; unit before: kind %016llx %s\n",
                                                  u, static_cast<unsigned long long>(first.key), q, lanes, k, result.fetchedLanes.size(), g[0], g[1], g[2], g[3], h[0], h[1], h[2], h[3],
                                                  static_cast<unsigned long long>(job.pieces[job.units[u - 1u].first].key), job.units[u - 1u].ahead ? "ahead" : "in turn");
                                 }
                                 return true;
                             }
                         }
                         return false;
                     }())
            {
                ++sumStored; // memory it was given a value of holds another by its turn
                ++kind.rejected;
                ++kind.reasons[2];
                ++kind.chainRejected;
                kind.carry = true;
            }
            else if (first.guess && [&]
                     {
                         // every lane it was started with a guess of: is that the console's value now?
                         const VU1State &now = vu.state(), &was = result.start;
                         const VU1Interpreter::Tc2LiveIn &in = first.liveIn;
                         for (int lane = 0; lane < 4; ++lane)
                             for (uint32_t regs = in.vf[lane] & ~1u; regs != 0u; regs &= regs - 1u)
                             {
                                 unsigned long reg = 0;
                                 _BitScanForward(&reg, regs);
                                 if (tc2Bits(now.vf[reg][lane]) != tc2Bits(was.vf[reg][lane]))
                                 {
                                     static uint32_t shown = 0;
                                     if (shown < 24u)
                                     {
                                         ++shown;
                                         std::fprintf(stderr, "[tc2:vif1-mt] guess wrong: unit %u kind %016llx vf%lu lane %d: guessed %08x (%g), console has %08x (%g); the unit left %08x there\n",
                                                      u, static_cast<unsigned long long>(first.key), reg, lane, tc2Bits(was.vf[reg][lane]), was.vf[reg][lane],
                                                      tc2Bits(now.vf[reg][lane]), now.vf[reg][lane], tc2Bits(result.end.vf[reg][lane]));
                                         for (uint32_t back = 1; back <= 3u && back <= u; ++back)
                                         {
                                             const Tc2Unit &was2 = job.units[u - back];
                                             const Tc2Piece &piece2 = job.pieces[was2.first];
                                             std::fprintf(stderr, "[tc2:vif1-mt]   unit %u: kind %016llx, %s, why %u, guess %d, %u pieces, wrote vf%lu there: %s\n", u - back,
                                                          static_cast<unsigned long long>(piece2.key), was2.ahead ? "ahead" : "in turn", piece2.why, int(piece2.guess), was2.last - was2.first, reg,
                                                          was2.ahead ? (tc2Bits(pool.results[u - back].end.vf[reg][lane]) != tc2VfMarker(static_cast<int>(reg), lane) ? "yes" : "no") : "?");
                                         }
                                     }
                                     return true;
                                 }
                             }
                         for (uint32_t regs = in.vi & 0xFFFEu; regs != 0u; regs &= regs - 1u)
                         {
                             unsigned long reg = 0;
                             _BitScanForward(&reg, regs);
                             if (now.vi[reg] != was.vi[reg])
                                 return true;
                         }
                         return (in.acc && std::memcmp(now.acc, was.acc, sizeof(now.acc)) != 0) || (in.q && tc2Bits(now.q) != tc2Bits(was.q)) ||
                                (in.p && tc2Bits(now.p) != tc2Bits(was.p)) || (in.i && tc2Bits(now.i) != tc2Bits(was.i)) || (in.r && now.r != was.r);
                     }())
            {
                ++sumGuess; // a register it was given a guess of had another value by its turn (the first unit of a
                            // group usually: it is not held against the kind)
                ++kind.reasons[3];
                ++kind.chainRejected;
                kind.carry = true;
            }
            else if (result.end.mac != 0u || result.end.status != 0u)
            {
                ++sumFlags; // it changed the MAC / status flags, which only the console's unit keeps
                ++kind.rejected;
                ++kind.reasons[4];
                ++kind.chainRejected;
            }
            else
            {
                accepted = true;
                ++kind.acceptedNow;
                kind.aheadBytes += job.pieces[unit.last - 1u].end - first.begin;
                sumFetched += result.fetched.size();
                ++kind.accepted;
                ++kind.chainAccepted;
                ++sumAccepted;
                // the console's unit to the unit's end: memory, registers, clip, VIF1, program
                for (size_t k = 0; k < result.qwords.size(); ++k)
                {
                    uint8_t *const to = m_vu1Data + static_cast<size_t>(result.qwords[k]) * 16u;
                    const uint8_t *const from = result.bytes.data() + k * 16u;
                    const uint8_t lanes = result.lanes[k];
                    if (lanes == 0xFu)
                        std::memcpy(to, from, 16);
                    else
                        for (uint32_t lane = 0; lane < 4u; ++lane)
                            if (lanes & (8u >> lane))
                                std::memcpy(to + lane * 4u, from + lane * 4u, 4);
                }
                VU1State &s = vu.state();
                const VU1State &e = result.end;
                VU1State merged = e;
                for (int reg = 1; reg < 32; ++reg)
                    for (int lane = 0; lane < 4; ++lane)
                        if (tc2Bits(e.vf[reg][lane]) == tc2VfMarker(reg, lane))
                            merged.vf[reg][lane] = s.vf[reg][lane];
                for (int reg = 1; reg < 16; ++reg)
                    if (e.vi[reg] == (kTc2ViMarker | reg))
                        merged.vi[reg] = s.vi[reg];
                for (int lane = 0; lane < 4; ++lane)
                    if (tc2Bits(e.acc[lane]) == (kTc2AccMarker | static_cast<uint32_t>(lane)))
                        merged.acc[lane] = s.acc[lane];
                if (tc2Bits(e.q) == kTc2QMarker)
                    merged.q = s.q;
                if (tc2Bits(e.p) == kTc2PMarker)
                    merged.p = s.p;
                if (tc2Bits(e.i) == kTc2IMarker)
                    merged.i = s.i;
                if (e.r == kTc2RMarker)
                    merged.r = s.r;
                merged.mac = s.mac;
                merged.status = s.status;
                merged.dBitEnabled = s.dBitEnabled;
                merged.tBitEnabled = s.tBitEnabled;
                const uint32_t clip = result.clipN >= 4u ? (e.clip & 0xFFFFFFu) : (((trueClip << (6u * result.clipN)) | e.clip) & 0xFFFFFFu);
                s = merged;
                vu.tc2SetClip(clip);
                vif1_regs = lastUnit ? job.finalRegs : job.pieces[unit.last].regs;
                const Tc2VifExtra &extra = lastUnit ? job.finalExtra : job.pieces[unit.last].extra;
                m_vif1PendingPath2ImageQwc = extra.imageQwc;
                m_vif1PendingPath2DirectHl = extra.imageHl;
                m_vif1PendingImageRaw = extra.imageRaw;
                loadPrograms(unit);
            }
        }
        if (unit.ahead)
            nsAccept += tc2Ns(acceptFrom);
        const Tc2Clock::time_point turnFrom = Tc2Clock::now();
        if (!accepted)
        {
            if (u != 0u && scanned)
            {
                Tc2Kind &kind = pool.kinds[first.key];
                kind.inTurnBytes += job.pieces[unit.last - 1u].end - first.begin;
                if (unit.ahead)
                    ++kind.rejectedNow;
                else
                {
                    ++kind.inTurn;
                    kind.why = !first.cut ? 5u : first.ahead ? 4u : first.why; // 4: the kind was given up on, 5: no cut here
                }
            }
            // in its turn, on the console's unit
            if (scanned && std::memcmp(&vif1_regs, &first.regs, sizeof(VIFRegisters)) != 0)
                ++regMismatches;
            std::vector<uint8_t> &capture = pool.captures[u];
            capture.clear();
            g_tc2GifCapture = &capture;
            try
            {
                processVIF1Data(data + first.begin, job.pieces[unit.last - 1u].end - first.begin);
            }
            catch (...)
            {
                job.failures.fetch_add(1, std::memory_order_relaxed);
            }
            vu.m_tc2.stored = nullptr;
            g_tc2GifCapture = outer;
        }
        if (!accepted)
        {
            const uint64_t ns = tc2Ns(turnFrom);
            nsTurn += ns;
            turnBytes += job.pieces[unit.last - 1u].end - first.begin;
            if (u == 0u)
                nsFirst += ns;
            else if (scanned)
                pool.kinds[first.key].turnNs += ns;
        }
        const Tc2Clock::time_point sendFrom = Tc2Clock::now();
        g_tc2GifCapture = target;
        tc2Replay(*this, pool.captures[u]);
        g_tc2GifCapture = outer;
        nsSend += tc2Ns(sendFrom);
        publish();
    }
    if (woken)
    {
        {
            const std::lock_guard<std::mutex> lock(pool.mutex);
            pool.job = nullptr;
        }
        while (job.active.load(std::memory_order_acquire) != 0)
            std::this_thread::yield();
    }

    nsTotal += tc2Ns(timeStart);
    ++chains;
    static uint64_t sumLongest = 0, sumWaitMost = 0, sumWaitRun = 0, sumWaitUnit = 0;
    sumLongest += chainLongest;
    sumWaitMost += chainWaitMost;
    sumWaitRun += chainWaitRun;
    sumWaitUnit += chainWaitUnit;
    sumUnits += units;
    sumAhead += aheadCount;
    if (verify)
    {
        static uint64_t checked = 0, differ = 0, stateDiffer = 0;
        ++checked;
        const bool same = referenceStream == parallelStream;
        // the two units at the chain's end: everything but the cycle counter
        VU1State a = vu.state(), b = reference.vu->state();
        a.cycles = b.cycles = 0;
        const bool sameRegs = std::memcmp(&vif1_regs, &reference.regs, sizeof(VIFRegisters)) == 0;
        const bool sameCode = std::memcmp(m_vu1Code, reference.code, sizeof(reference.code)) == 0 &&
                              std::memcmp(m_vu1CodeLive, reference.live, sizeof(reference.live)) == 0;
        const bool sameData = std::memcmp(m_vu1Data, reference.data, sizeof(reference.data)) == 0;
        const bool sameVu = std::memcmp(&a, &b, sizeof(VU1State)) == 0;
        const bool sameExtra = m_vif1PendingPath2ImageQwc == reference.imageQwc;
        if (!(sameRegs && sameCode && sameData && sameVu && sameExtra) && ++stateDiffer <= 8u)
        {
            size_t at = 0;
            while (at < PS2_VU1_DATA_SIZE && m_vu1Data[at] == reference.data[at])
                ++at;
            size_t reg = 0;
            const uint8_t *const pa = reinterpret_cast<const uint8_t *>(&a), *const pb = reinterpret_cast<const uint8_t *>(&b);
            while (reg < sizeof(VU1State) && pa[reg] == pb[reg])
                ++reg;
            std::fprintf(stderr, "[tc2:vif1-mt] verify: chain %llu ends in another state: VIF registers %s, program %s, VU memory %s (first at 0x%zx), VU registers %s (first at byte %zu), image %s\n",
                         static_cast<unsigned long long>(checked), sameRegs ? "same" : "DIFFER", sameCode ? "same" : "DIFFER",
                         sameData ? "same" : "DIFFER", at, sameVu ? "same" : "DIFFER", reg, sameExtra ? "same" : "DIFFER");
        }
        if (!same && ++differ <= 12u)
        {
            size_t at = 0;
            const size_t common = std::min(referenceStream.size(), parallelStream.size());
            while (at < common && referenceStream[at] == parallelStream[at])
                ++at;
            std::fprintf(stderr, "[tc2:vif1-mt] verify: chain %llu differs: %zu / %zu packet bytes, first difference at %zu (%u units, %zu pieces)\n",
                         static_cast<unsigned long long>(checked), referenceStream.size(), parallelStream.size(), at, units, job.pieces.size());
            if (differ <= 4u)
            {
                size_t unitStart = 0;
                uint32_t u = 0;
                while (u + 1 < units && unitStart + pool.captures[u].size() <= at)
                    unitStart += pool.captures[u++].size();
                const Tc2Piece &firstPiece = job.pieces[job.units[u].first];
                std::fprintf(stderr, "[tc2:vif1-mt]   unit %u = pieces %u..%u (%s), kind %016llx, chain offset 0x%x, byte %zu of its packets\n",
                             u, job.units[u].first, job.units[u].last - 1u, job.units[u].ahead ? "ahead" : "in turn",
                             static_cast<unsigned long long>(firstPiece.key), firstPiece.begin, at - unitStart);
                char path[96];
                std::snprintf(path, sizeof(path), "..\\..\\logs\\mt_diff_%llu.bin", static_cast<unsigned long long>(differ));
                if (std::FILE *f = std::fopen(path, "wb"))
                {
                    std::fwrite(data, 1, sizeBytes, f);
                    std::fclose(f);
                }
            }
        }
        if (checked <= 3u || checked % 300u == 0u)
            std::fprintf(stderr, "[tc2:vif1-mt] verify: %llu chains compared, %llu differed in packets, %llu ended in another state\n",
                         static_cast<unsigned long long>(checked), static_cast<unsigned long long>(differ), static_cast<unsigned long long>(stateDiffer));
        tc2Replay(*this, parallelStream);
    }
    if (chains % 600u == 0u)
    {
        std::fprintf(stderr, "[tc2:vif1-mt] %llu chains; a chain: %.1f units, %.1f run ahead, %.1f accepted (%.1f lanes fetched), %.1f read earlier memory, %.1f failed the clip check, %.1f failed the store check, %.1f had a wrong register guess, %.1f kinds not tried; VIF register mismatches %llu, failures %u\n",
                     static_cast<unsigned long long>(chains), sumUnits / 600.0, sumAhead / 600.0, sumAccepted / 600.0, sumFetched / 600.0,
                     sumTaint / 600.0, sumClip / 600.0, sumStored / 600.0, sumGuess / 600.0, sumKindOff / 600.0, static_cast<unsigned long long>(regMismatches), job.failures.load());
        std::fprintf(stderr, "[tc2:vif1-mt]   worker ms a chain: %.2f in all = scan %.2f, own ahead units %.2f (%.1f of them), waiting for helpers %.2f, units in turn %.2f, taking results over %.2f, sending %.2f\n",
                     nsTotal / 600e6, nsScan / 600e6, nsOwnAhead / 600e6, ownAhead / 600.0, nsWait / 600e6, nsTurn / 600e6, nsAccept / 600e6, nsSend / 600e6);
        std::fprintf(stderr, "[tc2:vif1-mt]   a chain's longest unit run ahead: %.2f ms; its longest single wait: %.2f ms, for unit %.0f whose run took %.2f ms\n",
                     sumLongest / 600e6, sumWaitMost / 600e6, sumWaitUnit / 600.0, sumWaitRun / 600e6);
        sumLongest = sumWaitMost = sumWaitRun = sumWaitUnit = 0;
        std::fprintf(stderr, "[tc2:vif1-mt]   the scan, a chain: %.2f ms in tc2Prescan = start %.3f, %.0f code snapshots %.3f, %.0f MPG loads %.3f, the rest (with %.0f UNPACK records) %.3f\n",
                     g_tc2ScanNs[3] / 600e6, g_tc2ScanNs[0] / 600e6, g_tc2ScanCounts[0] / 600.0, g_tc2ScanNs[1] / 600e6, g_tc2ScanCounts[1] / 600.0, g_tc2ScanNs[2] / 600e6,
                     g_tc2ScanCounts[2] / 600.0, (g_tc2ScanNs[3] - g_tc2ScanNs[0] - g_tc2ScanNs[1] - g_tc2ScanNs[2]) / 600e6);
        std::fill(std::begin(g_tc2ScanNs), std::end(g_tc2ScanNs), 0ull);
        std::fill(std::begin(g_tc2ScanCounts), std::end(g_tc2ScanCounts), 0ull);
        const double firstMs = nsFirst / 600e6;
        std::fprintf(stderr, "[tc2:vif1-mt]   run ahead, all threads, a chain: %.1f units, %.0f KB, set-up %.2f ms, the run %.2f ms, packing the result %.2f ms; in turn: %.0f KB in %.2f ms\n",
                     g_tc2AheadUnits.exchange(0) / 600.0, g_tc2AheadBytes.exchange(0) / 600.0 / 1024.0, g_tc2AheadNs[0].exchange(0) / 600e6,
                     g_tc2AheadNs[1].exchange(0) / 600e6, g_tc2AheadNs[2].exchange(0) / 600e6, turnBytes / 600.0 / 1024.0, nsTurn / 600e6);
        turnBytes = 0;
        nsScan = nsOwnAhead = nsWait = nsTurn = nsAccept = nsSend = nsTotal = ownAhead = nsFirst = 0;
        sumUnits = sumAhead = sumAccepted = sumTaint = sumClip = sumKindOff = sumStored = sumFetched = 0;
        // the kinds that ran in their turn most (by chain bytes), and how much ran ahead
        std::vector<std::pair<uint64_t, uint64_t>> worst;
        uint64_t aheadBytes = 0, inTurnBytes = 0;
        for (auto &entry : pool.kinds)
        {
            aheadBytes += entry.second.aheadBytes;
            inTurnBytes += entry.second.inTurnBytes;
            if (entry.second.inTurnBytes != 0u)
                worst.emplace_back(entry.second.turnNs, entry.first);
        }
        std::sort(worst.rbegin(), worst.rend());
        std::fprintf(stderr, "[tc2:vif1-mt]   ran ahead: %.0f%% of the chain bytes after each chain's first unit; flags changed %llu; in their turn most:",
                     100.0 * static_cast<double>(aheadBytes) / static_cast<double>(std::max<uint64_t>(aheadBytes + inTurnBytes, 1u)),
                     static_cast<unsigned long long>(sumFlags));
        std::fprintf(stderr, " (each chain's first unit: %.2f ms)", firstMs);
        for (size_t k = 0; k < worst.size() && k < 10u; ++k)
        {
            const Tc2Kind &kind = pool.kinds[worst[k].second];
            std::fprintf(stderr, "\n[tc2:vif1-mt]     %016llx %.3f ms a chain in turn, %.0f%% of the bytes (%u not tried by rule %u; %u ran ahead and were rejected: memory %u, clip %u, store %u, guess %u, flags %u; %u accepted)",
                         static_cast<unsigned long long>(worst[k].second), static_cast<double>(worst[k].first) / 600e6,
                         100.0 * static_cast<double>(kind.inTurnBytes) / static_cast<double>(std::max<uint64_t>(aheadBytes + inTurnBytes, 1u)),
                         kind.inTurn, kind.why, kind.rejectedNow, kind.reasons[0], kind.reasons[1], kind.reasons[2], kind.reasons[3], kind.reasons[4], kind.acceptedNow);
        }
        std::fprintf(stderr, "\n");
        for (auto &entry : pool.kinds)
            entry.second.inTurn = entry.second.rejectedNow = entry.second.acceptedNow = 0, entry.second.inTurnBytes = entry.second.aheadBytes = entry.second.turnNs = 0, std::fill(std::begin(entry.second.reasons), std::end(entry.second.reasons), 0u);
        sumFlags = sumGuess = 0;
    }
    return true;
}
