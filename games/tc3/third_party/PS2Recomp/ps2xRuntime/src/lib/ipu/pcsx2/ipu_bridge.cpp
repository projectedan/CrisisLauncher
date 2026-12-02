// [tc3-recomp] Connects PCSX2's IPU (IPU/*.cpp) to PS2Recomp. Replaces PCSX2's IPUdma.cpp and the emulator
// globals the IPU uses. PCSX2 runs the IPU and its DMA as timed CPU events; the runtime has no event scheduler,
// so here every access that can let the IPU progress "pumps": feed the input FIFO from DMA channel 4, run the
// decoder, drain the output FIFO to DMA channel 3, repeat until nothing moves. The IPU's command state machine is
// resumable (ipu_cmd.pos[]), so it simply continues where it stopped for data. GPL-3.0+ (PCSX2's licence).

#include "Common.h"
#include "IPU/IPU.h"
#include "IPU/IPU_MultiISA.h"
#include "IPU/IPUdma.h"

#include "runtime/ps2_ipu.h"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace ps2ipu
{
    void (*g_tc3IpuCharge)(uint64_t nanoseconds) = nullptr; // [tc3-recomp] set by the game code, see ps2_ipu.h
}

alignas(16) u8 eeHw[0x10000];
Tc3IpuCpuRegs cpuRegs;
Tc3IpuDmaChannel ipu0ch;
Tc3IpuDmaChannel ipu1ch;
IPUDMAStatus IPU1Status;

// The IPU's own file declares these (IPU_Fifo.cpp); the FIFO port functions have no header.
void ReadFIFO_IPUout(mem128_t *out);
void WriteFIFO_IPUin(const mem128_t *value);

namespace
{
    constexpr u32 kIpuFrom = 0x1000B000u; // DMA channel 3: IPU output FIFO -> memory
    constexpr u32 kIpuTo = 0x1000B400u;   // DMA channel 4: memory -> IPU input FIFO
    constexpr u32 kChcr = 0x00u, kMadr = 0x10u, kQwc = 0x20u, kTadr = 0x30u, kAsr0 = 0x40u, kAsr1 = 0x50u;

    ps2ipu::Host *g_host = nullptr;
    ps2ipu::Stats g_stats;
    bool g_eventRequested = false;
    bool g_inPump = false;
    bool g_toChainDone = true; // channel 4 chain mode: the last tag (END / REFE / IRQ with TIE) has been read

    u32 reg(u32 a) { return g_host ? g_host->readReg(a) : 0u; }
    void setReg(u32 a, u32 v)
    {
        if (g_host)
            g_host->writeReg(a, v);
    }

    void mirror(Tc3IpuDmaChannel &ch, u32 base)
    {
        const u32 chcr = reg(base + kChcr);
        ch.chcr._u32 = chcr;
        ch.chcr.STR = (chcr >> 8) & 1u;
        ch.chcr.MOD = (chcr >> 2) & 3u;
        ch.chcr.TIE = (chcr >> 7) & 1u;
        ch.chcr.TTE = (chcr >> 6) & 1u;
        ch.chcr.TAG = chcr >> 16;
        ch.madr = reg(base + kMadr);
        ch.qwc = reg(base + kQwc) & 0xFFFFu;
        ch.tadr = reg(base + kTadr);
    }

    void mirrorChannels()
    {
        mirror(ipu0ch, kIpuFrom);
        mirror(ipu1ch, kIpuTo);
    }

    void finishChannel(u32 base, u32 cause)
    {
        if (g_host)
            g_host->completeChannel(base, cause);
        ++g_stats.channelCompletes[base == kIpuFrom ? 0 : 1];
    }

    // Channel 4: move qwords from memory into the input FIFO while it has room (8 qwords).
    bool feedInput()
    {
        u32 chcr = reg(kIpuTo + kChcr);
        if (((chcr >> 8) & 1u) == 0u)
            return false;
        const u32 mode = (chcr >> 2) & 3u;
        u32 madr = reg(kIpuTo + kMadr);
        u32 qwc = reg(kIpuTo + kQwc) & 0xFFFFu;
        u32 tadr = reg(kIpuTo + kTadr);
        bool moved = false;
        bool finished = false;

        for (int guard = 0; guard < 4096; ++guard)
        {
            if (qwc != 0u)
            {
                if (g_BP.IFC >= 8)
                    break;
                alignas(16) u8 qw[16];
                if (!g_host->readQword(madr, qw))
                {
                    std::fprintf(stderr, "[IPU] IPU_TO read outside memory madr=0x%08x\n", madr);
                    qwc = 0;
                    finished = true;
                    break;
                }
                ipu_fifo.in.write(reinterpret_cast<const u32 *>(qw), 1);
                ++g_stats.qwordsIn;
                madr += 16u;
                --qwc;
                moved = true;
                continue;
            }

            if (mode != 1u || g_toChainDone)
            {
                finished = true;
                break;
            }

            // Chain mode: read the next source tag.
            alignas(16) u8 tagBytes[16];
            if (!g_host->readQword(tadr, tagBytes))
            {
                std::fprintf(stderr, "[IPU] IPU_TO tag outside memory tadr=0x%08x\n", tadr);
                finished = true;
                break;
            }
            u64 tag;
            std::memcpy(&tag, tagBytes, 8);
            const u32 id = static_cast<u32>(tag >> 28) & 7u;
            const bool irq = ((tag >> 31) & 1u) != 0u;
            const u32 addr = static_cast<u32>(tag >> 32) & 0x7FFFFFF0u;
            const u32 sprBit = static_cast<u32>(tag >> 32) & 0x80000000u;
            u32 asp = (chcr >> 4) & 3u;
            qwc = static_cast<u32>(tag) & 0xFFFFu;
            chcr = (chcr & 0x0000FFFFu) | (static_cast<u32>(tag) & 0xFFFF0000u);
            switch (id)
            {
            case 0: // REFE
                madr = addr | sprBit;
                tadr += 16u;
                g_toChainDone = true;
                break;
            case 1: // CNT
                madr = tadr + 16u;
                tadr = madr + qwc * 16u;
                break;
            case 2: // NEXT
                madr = tadr + 16u;
                tadr = addr | sprBit;
                break;
            case 3: // REF
            case 4: // REFS
                madr = addr | sprBit;
                tadr += 16u;
                break;
            case 5: // CALL
                madr = tadr + 16u;
                if (asp < 2u)
                {
                    setReg(kIpuTo + (asp == 0u ? kAsr0 : kAsr1), madr + qwc * 16u);
                    ++asp;
                }
                tadr = addr | sprBit;
                break;
            case 6: // RET
                madr = tadr + 16u;
                if (asp > 0u)
                {
                    --asp;
                    tadr = reg(kIpuTo + (asp == 0u ? kAsr0 : kAsr1));
                }
                else
                {
                    g_toChainDone = true;
                }
                break;
            default: // 7 END
                madr = tadr + 16u;
                g_toChainDone = true;
                break;
            }
            chcr = (chcr & ~(3u << 4)) | (asp << 4);
            if (irq && ((chcr >> 7) & 1u))
                g_toChainDone = true;
            moved = true;
        }

        setReg(kIpuTo + kMadr, madr);
        setReg(kIpuTo + kQwc, qwc);
        setReg(kIpuTo + kTadr, tadr);
        setReg(kIpuTo + kChcr, chcr);
        if (finished)
        {
            finishChannel(kIpuTo, 4u);
            moved = true;
        }
        return moved;
    }

    // Channel 3: move qwords from the output FIFO to memory.
    bool drainOutput()
    {
        const u32 chcr = reg(kIpuFrom + kChcr);
        if (((chcr >> 8) & 1u) == 0u)
            return false;
        u32 madr = reg(kIpuFrom + kMadr);
        u32 qwc = reg(kIpuFrom + kQwc) & 0xFFFFu;
        bool moved = false;
        while (qwc != 0u && ipuRegs.ctrl.OFC != 0u)
        {
            alignas(16) u8 qw[16];
            ipu_fifo.out.read(qw, 1);
            if (!g_host->writeQword(madr, qw))
                std::fprintf(stderr, "[IPU] IPU_FROM write outside memory madr=0x%08x\n", madr);
            ++g_stats.qwordsOut;
            madr += 16u;
            --qwc;
            moved = true;
        }
        setReg(kIpuFrom + kMadr, madr);
        setReg(kIpuFrom + kQwc, qwc);
        if (qwc == 0u)
        {
            finishChannel(kIpuFrom, 3u);
            moved = true;
        }
        return moved;
    }

    struct CoreSnapshot
    {
        u32 bp, ifc, fp, ctrl, top, topbusy, ipu0Data, ipu0Idx;
        u64 cmd;
        int index, pos[6];
    };

    CoreSnapshot snapshot()
    {
        CoreSnapshot s{};
        s.bp = g_BP.BP;
        s.ifc = g_BP.IFC;
        s.fp = g_BP.FP;
        s.ctrl = ipuRegs.ctrl._u32;
        s.top = ipuRegs.top;
        s.topbusy = ipuRegs.topbusy;
        s.ipu0Data = decoder.ipu0_data;
        s.ipu0Idx = decoder.ipu0_idx;
        s.cmd = ipuRegs.cmd._u64;
        s.index = ipu_cmd.index;
        std::memcpy(s.pos, ipu_cmd.pos, sizeof(s.pos));
        return s;
    }

    // [tc3-recomp] Host time spent pumping (decoding runs here, on the EE thread, inside register accesses).
    // g_tc3IpuCharge, when set, is told the nanoseconds of each pump so the EE's clock can be charged for them.
    std::atomic<uint64_t> g_pumpNs{0};
    struct PumpTimer
    {
        std::chrono::steady_clock::time_point begin = std::chrono::steady_clock::now();
        ~PumpTimer()
        {
            const uint64_t ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                          std::chrono::steady_clock::now() - begin).count());
            g_pumpNs.fetch_add(ns, std::memory_order_relaxed);
            if (ps2ipu::g_tc3IpuCharge)
                ps2ipu::g_tc3IpuCharge(ns);
        }
    };

    void pump()
    {
        if (!g_host || g_inPump)
            return;
        const PumpTimer pumpTimer;
        g_inPump = true;
        int iter = 0;
        for (; iter < (1 << 22); ++iter)
        {
            bool progress = feedInput();
            if (ipuRegs.ctrl.BUSY)
            {
                mirrorChannels();
                const CoreSnapshot before = snapshot();
                g_eventRequested = false;
                IPUProcessInterrupt();
                const CoreSnapshot after = snapshot();
                progress |= g_eventRequested || std::memcmp(&before, &after, sizeof(before)) != 0;
            }
            progress |= drainOutput();
            if (!progress)
                break;
        }
        if (iter >= (1 << 22))
            ++g_stats.pumpLimitHits;
        g_inPump = false;
    }

    // ---- [tc3-recomp] TC3_IPU_MEMO=1: remembered pictures (2 = check only) ---------------------------------------
    // Time Crisis 3 decodes about 21 pictures of 64x64 on every frame of its menus and demos, and they repeat: 2,022
    // different ones in 98,000 decodes. It was 5% of the EE thread. Each picture is the same sequence:
    //     CMD = BCLR; start channel 4 (memory -> IPU, normal mode, open-ended count); CTRL = settings;
    //     start channel 3 (IPU -> memory) for 512 qwords; CMD = IDEC   -> the first half of the picture
    //     start channel 3 for 512 more                                 -> the second half
    //     stop channel 4; CTRL = reset
    // The result depends only on the settings, the command and the stream bytes. The first time a picture is seen
    // it is decoded as always and kept: those inputs (the 8 qwords waiting in the input FIFO, then what the two
    // halves took from memory), how many qwords each half took, and the 1,024 qwords it gave. When the same inputs
    // come again the IDEC is not given to the IPU at all: the two halves are written to where channel 3 points,
    // both channels' registers move as they did, channel 3 completes; the reset that follows finds the IPU as
    // it was before the IDEC. Anything else arriving between (a register read, another write, another channel
    // start) first runs the withheld IDEC for real from the saved registers, so the IPU is never left in a
    // state it was not in. TC3_IPU_MEMO=2 decodes everything and compares each repeat with what was kept.
    constexpr u32 kMemoHalf = 512u, kMemoMaxRecords = 4096u, kMemoMaxTaken = 256u;
    const int g_memoMode = [] { const char *v = std::getenv("TC3_IPU_MEMO"); return v ? std::atoi(v) : 0; }();
    struct MemoRecord
    {
        u32 ctrl = 0, cmd = 0, taken[2] = {0, 0};
        std::vector<u8> input; // 8 FIFO qwords, then taken[0] + taken[1] qwords from memory
        std::vector<u8> out;   // 2 x 512 qwords
    };
    std::unordered_multimap<u64, MemoRecord> g_memo;
    struct MemoState
    {
        int phase = 0;     // replaying: 1 = first half given, 2 = both
        int recording = 0; // 1 = the IDEC is being written, 2 = waiting for the second start of channel 3, 3 = that start is running
        const MemoRecord *record = nullptr; // replayed, or (check mode) compared with
        MemoRecord pending;
        u32 toMadr = 0, toQwc = 0, fromMadr = 0, fromChcr = 0, cmd = 0; // as they were when the IDEC was written
    } g_ms;
    u64 g_memoPictures = 0, g_memoReplayed = 0, g_memoFallbacks = 0, g_memoAborted = 0, g_memoChecked = 0, g_memoDiffer = 0,
        g_memoCleared = 0;

    void memoFifo(u8 out[128])
    {
        for (int i = 0; i < 8; ++i)
            std::memcpy(out + 16 * i, &ipu_fifo.in.data[(ipu_fifo.in.readpos + 4 * i) & 31], 16);
    }
    u64 memoHash(const u8 *fifo, u32 ctrl, u32 cmd)
    {
        u64 h = 0xcbf29ce484222325ull ^ ctrl ^ (static_cast<u64>(cmd) << 32);
        for (int i = 0; i < 128; ++i)
            h = (h ^ fifo[i]) * 0x100000001b3ull;
        return h;
    }
    // The state the game leaves before each of these IDECs.
    bool memoShape(u32 value)
    {
        const u32 to = reg(kIpuTo + kChcr), from = reg(kIpuFrom + kChcr);
        return ((value >> 28) & 0xFu) == 1u && !ipuRegs.ctrl.BUSY && g_BP.IFC == 8 && g_BP.BP == 0 && ipuRegs.ctrl.OFC == 0 &&
               ((to >> 8) & 1u) != 0u && ((to >> 2) & 3u) == 0u && (reg(kIpuTo + kQwc) & 0xFFFFu) >= 2u * kMemoMaxTaken &&
               ((from >> 8) & 1u) != 0u && (reg(kIpuFrom + kQwc) & 0xFFFFu) == kMemoHalf;
    }
    const MemoRecord *memoFind(const u8 *fifo, u32 ctrl, u32 cmd, u32 madr)
    {
        const auto range = g_memo.equal_range(memoHash(fifo, ctrl, cmd));
        for (auto it = range.first; it != range.second; ++it)
        {
            const MemoRecord &r = it->second;
            if (r.ctrl != ctrl || r.cmd != cmd || std::memcmp(r.input.data(), fifo, 128) != 0)
                continue;
            const u32 count = r.taken[0] + r.taken[1];
            bool same = true;
            alignas(16) u8 qw[16];
            for (u32 i = 0; i < count && same; ++i)
                same = g_host->readQword(madr + 16u * i, qw) && std::memcmp(qw, r.input.data() + 128u + 16u * i, 16) == 0;
            if (same)
                return &r;
        }
        return nullptr;
    }
    void memoGive(const MemoRecord &r, int half)
    {
        u32 madr = reg(kIpuFrom + kMadr);
        const u8 *source = r.out.data() + static_cast<size_t>(half) * kMemoHalf * 16u;
        for (u32 i = 0; i < kMemoHalf; ++i, madr += 16u)
            g_host->writeQword(madr, source + 16u * i);
        setReg(kIpuFrom + kMadr, madr);
        setReg(kIpuFrom + kQwc, 0u);
        setReg(kIpuTo + kMadr, reg(kIpuTo + kMadr) + r.taken[half] * 16u);
        setReg(kIpuTo + kQwc, (reg(kIpuTo + kQwc) & 0xFFFFu) - r.taken[half]);
        finishChannel(kIpuFrom, 3u);
    }
    void pump();
    // Something other than the expected next step arrived while an IDEC is withheld: run it for real first.
    void memoCatchUp()
    {
        const int phase = g_ms.phase;
        if (phase == 0)
            return;
        g_ms.phase = 0;
        g_ms.record = nullptr;
        ++g_memoFallbacks;
        setReg(kIpuTo + kMadr, g_ms.toMadr);
        setReg(kIpuTo + kQwc, g_ms.toQwc);
        setReg(kIpuFrom + kMadr, g_ms.fromMadr);
        setReg(kIpuFrom + kQwc, kMemoHalf);
        setReg(kIpuFrom + kChcr, g_ms.fromChcr);
        mirrorChannels();
        if (ipuWrite32(0x10002000u, g_ms.cmd))
            psHu32(0x10002000u) = g_ms.cmd;
        pump();
        if (phase == 2)
        {
            setReg(kIpuFrom + kQwc, kMemoHalf);
            setReg(kIpuFrom + kChcr, g_ms.fromChcr);
            pump();
        }
    }
    void memoAbortRecording()
    {
        if (g_ms.recording != 0)
        {
            g_ms.recording = 0;
            g_ms.record = nullptr;
            ++g_memoAborted;
        }
    }
    // Any access that is not one of the picture's own steps.
    void memoOther()
    {
        if (g_memoMode == 0)
            return;
        memoCatchUp();
        memoAbortRecording();
    }
    bool memoReadBack(u32 madr, u8 *out)
    {
        for (u32 i = 0; i < kMemoHalf; ++i)
            if (!g_host->readQword(madr + 16u * i, out + 16u * i))
                return false;
        return true;
    }
    // Before a write to an IPU register. true: the write has been dealt with here (an IDEC replayed).
    bool memoWrite(u32 address, u32 value)
    {
        const u32 r = address & 0xFFu;
        if (g_ms.phase != 0)
        {
            if (r == 0x10u && (value & 0x40000000u) != 0u)
            {
                g_ms.phase = 0; // the reset: the IPU never saw the IDEC, so there is nothing to undo
                g_ms.record = nullptr;
                return false;
            }
            memoCatchUp();
            return false;
        }
        memoAbortRecording();
        if (r != 0x00u || !g_host || !memoShape(value))
            return false;
        if ((++g_memoPictures & 0x3FFFu) == 0u)
            std::fprintf(stderr, "[tc3:ipu-memo] pictures=%llu replayed=%llu kept=%zu fallbacks=%llu aborted=%llu checked=%llu differ=%llu cleared=%llu\n",
                         static_cast<unsigned long long>(g_memoPictures), static_cast<unsigned long long>(g_memoReplayed), g_memo.size(),
                         static_cast<unsigned long long>(g_memoFallbacks), static_cast<unsigned long long>(g_memoAborted),
                         static_cast<unsigned long long>(g_memoChecked), static_cast<unsigned long long>(g_memoDiffer),
                         static_cast<unsigned long long>(g_memoCleared));
        alignas(16) u8 fifo[128];
        memoFifo(fifo);
        g_ms.toMadr = reg(kIpuTo + kMadr);
        g_ms.toQwc = reg(kIpuTo + kQwc) & 0xFFFFu;
        g_ms.fromMadr = reg(kIpuFrom + kMadr);
        g_ms.fromChcr = reg(kIpuFrom + kChcr);
        g_ms.cmd = value;
        const MemoRecord *found = memoFind(fifo, ipuRegs.ctrl._u32, value, g_ms.toMadr);
        if (found && g_memoMode == 1)
        {
            g_ms.record = found;
            memoGive(*found, 0);
            g_ms.phase = 1;
            ++g_memoReplayed;
            return true;
        }
        // decode for real: to keep (new) or to compare (check mode)
        g_ms.record = found;
        g_ms.pending = MemoRecord{};
        g_ms.pending.ctrl = ipuRegs.ctrl._u32;
        g_ms.pending.cmd = value;
        g_ms.pending.input.assign(fifo, fifo + 128);
        g_ms.pending.out.resize(2u * kMemoHalf * 16u);
        g_ms.recording = 1;
        return false;
    }
    // After the pump that followed the IDEC write (recording == 1) or the second start of channel 3 (== 3).
    void memoAfterPump()
    {
        const int half = g_ms.recording == 1 ? 0 : 1;
        const u32 expectMadr = g_ms.fromMadr + (static_cast<u32>(half) + 1u) * kMemoHalf * 16u;
        const u32 takenSoFar = (reg(kIpuTo + kMadr) - g_ms.toMadr) / 16u;
        if ((reg(kIpuFrom + kQwc) & 0xFFFFu) != 0u || reg(kIpuFrom + kMadr) != expectMadr || !ipuRegs.ctrl.BUSY || takenSoFar > kMemoMaxTaken ||
            !memoReadBack(expectMadr - kMemoHalf * 16u, g_ms.pending.out.data() + static_cast<size_t>(half) * kMemoHalf * 16u))
        {
            memoAbortRecording();
            return;
        }
        g_ms.pending.taken[half] = takenSoFar - (half == 0 ? 0u : g_ms.pending.taken[0]);
        if (half == 0)
        {
            g_ms.recording = 2;
            return;
        }
        g_ms.recording = 0;
        const u32 count = g_ms.pending.taken[0] + g_ms.pending.taken[1];
        g_ms.pending.input.resize(128u + static_cast<size_t>(count) * 16u);
        for (u32 i = 0; i < count; ++i)
            if (!g_host->readQword(g_ms.toMadr + 16u * i, g_ms.pending.input.data() + 128u + 16u * i))
            {
                ++g_memoAborted;
                g_ms.record = nullptr;
                return;
            }
        if (const MemoRecord *known = g_ms.record)
        {
            ++g_memoChecked;
            if (known->taken[0] != g_ms.pending.taken[0] || known->taken[1] != g_ms.pending.taken[1] || known->out != g_ms.pending.out)
                ++g_memoDiffer;
            g_ms.record = nullptr;
            return;
        }
        // [tc2-recomp] Full: start over rather than stop keeping. Time Crisis II's main menu alone has about 3,000
        // pictures and each stage its own (the boat stage about 1,100), so a cache that kept the first 4,096 for good
        // would serve the menu and little after it. At most about 80 MB. (No replay is in progress here: a record is
        // only made when none was found.)
        if (g_memo.size() >= kMemoMaxRecords)
        {
            g_memo.clear();
            ++g_memoCleared;
        }
        g_memo.emplace(memoHash(g_ms.pending.input.data(), g_ms.pending.ctrl, g_ms.pending.cmd), std::move(g_ms.pending));
    }
    // Before a DMA channel start reaches the pump. true: dealt with here (the second half replayed).
    bool memoChannel(u32 channelBase)
    {
        if (channelBase == kIpuFrom && g_ms.phase == 1 && (reg(kIpuFrom + kQwc) & 0xFFFFu) == kMemoHalf && ((reg(kIpuFrom + kChcr) >> 8) & 1u) != 0u)
        {
            memoGive(*g_ms.record, 1);
            g_ms.phase = 2;
            return true;
        }
        if (channelBase == kIpuFrom && g_ms.phase == 0 && g_ms.recording == 2)
        {
            g_ms.recording = 3;
            return false;
        }
        memoOther();
        return false;
    }
}

void tc3IpuCpuInt(u32, u32)
{
    g_eventRequested = true;
}

void hwIntcIrq(int)
{
    ++g_stats.interrupts;
}

void ipuDmaReset()
{
    IPU1Status.InProgress = false;
    IPU1Status.DMAFinished = true;
    g_toChainDone = true;
}

bool SaveStateBase::ipuDmaFreeze()
{
    return true;
}

namespace ps2ipu
{
    uint64_t hostNanoseconds() { return g_pumpNs.load(std::memory_order_relaxed); }

    void attach(Host *host)
    {
        g_host = host;
    }

    void reset()
    {
        std::memset(eeHw, 0, sizeof(eeHw));
        cpuRegs = Tc3IpuCpuRegs{};
        ipu0ch = Tc3IpuDmaChannel{};
        ipu1ch = Tc3IpuDmaChannel{};
        ipuReset();
        g_stats = Stats{};
    }

    bool handlesRegister(uint32_t address)
    {
        return (address & 0xFFFFFF00u) == 0x10002000u;
    }

    uint32_t read32(uint32_t address)
    {
        memoOther();
        pump();
        mirrorChannels();
        const u32 v = ipuRead32(address);
        pump();
        return v;
    }

    uint64_t read64(uint32_t address)
    {
        memoOther();
        pump();
        mirrorChannels();
        const u64 v = ipuRead64(address);
        pump();
        return v;
    }

    void write32(uint32_t address, uint32_t value)
    {
        if (g_memoMode != 0 && memoWrite(address, value))
        {
            ++g_stats.commands[(value >> 28) & 0xFu];
            return;
        }
        mirrorChannels();
        if ((address & 0xFFu) == 0x00u)
            ++g_stats.commands[(value >> 28) & 0xFu];
        // [tc2-recomp] TC3_IPU_REGS=1: each distinct value the game writes to IPU_CMD / IPU_CTRL, once, with the
        // channel registers at that moment (how a picture decode is set up differs per game).
        {
            static const bool regs = std::getenv("TC3_IPU_REGS") != nullptr;
            if (regs)
            {
                static uint64_t seen[64];
                static int count = 0;
                const uint64_t key = (static_cast<uint64_t>(address & 0xFFu) << 32) | value;
                bool known = false;
                for (int i = 0; i < count; ++i)
                    known |= seen[i] == key;
                if (!known && count < 64)
                {
                    seen[count++] = key;
                    std::fprintf(stderr, "[IPU:regs] write 0x%02x = 0x%08x | to: chcr=0x%08x madr=0x%08x qwc=0x%x tadr=0x%08x | from: chcr=0x%08x madr=0x%08x qwc=0x%x | ctrl=0x%08x bp=%u ifc=%u\n",
                                 address & 0xFFu, value, reg(kIpuTo + kChcr), reg(kIpuTo + kMadr), reg(kIpuTo + kQwc), reg(kIpuTo + kTadr),
                                 reg(kIpuFrom + kChcr), reg(kIpuFrom + kMadr), reg(kIpuFrom + kQwc), ipuRegs.ctrl._u32,
                                 static_cast<unsigned>(g_BP.BP), static_cast<unsigned>(g_BP.IFC));
                }
            }
        }
        if (ipuWrite32(address, value))
            psHu32(address) = value;
        pump();
        if (g_ms.recording == 1)
            memoAfterPump();
    }

    void write64(uint32_t address, uint64_t value)
    {
        memoOther();
        mirrorChannels();
        if ((address & 0xFFu) == 0x00u)
            ++g_stats.commands[(static_cast<u32>(value) >> 28) & 0xFu];
        if (ipuWrite64(address, value))
            psHu64(address) = value;
        pump();
    }

    void writeInputFifo(const uint8_t qword[16])
    {
        memoOther();
        mirrorChannels();
        alignas(16) mem128_t v;
        std::memcpy(&v, qword, 16);
        {   // [tc2-recomp] TC3_IPU_REGS=1: the first qwords written straight to the input FIFO (the IQ/VQ tables)
            static const bool regs = std::getenv("TC3_IPU_REGS") != nullptr;
            static int shown = 0;
            if (regs && shown < 16)
            {
                ++shown;
                std::fprintf(stderr, "[IPU:regs] fifo qword:");
                for (int i = 0; i < 16; ++i)
                    std::fprintf(stderr, " %02x", qword[i]);
                std::fprintf(stderr, "\n");
            }
        }
        WriteFIFO_IPUin(&v);
        ++g_stats.qwordsIn;
        pump();
    }

    void readOutputFifo(uint8_t qword[16])
    {
        memoOther();
        pump();
        alignas(16) mem128_t v{};
        if (ipuRegs.ctrl.OFC != 0u)
        {
            ReadFIFO_IPUout(&v);
            ++g_stats.qwordsOut;
        }
        std::memcpy(qword, &v, 16);
        pump();
    }

    void channelStarted(uint32_t channelBase)
    {
        if (g_memoMode != 0 && memoChannel(channelBase))
            return;
        if (channelBase == kIpuTo)
        {
            const u32 chcr = reg(kIpuTo + kChcr);
            const u32 mode = (chcr >> 2) & 3u;
            const u32 qwc = reg(kIpuTo + kQwc) & 0xFFFFu;
            static const bool tc3IpuTrace = std::getenv("TC3_IPU_TRACE") != nullptr; // [tc3-recomp] was read on every start
            if (tc3IpuTrace)
                std::fprintf(stderr, "[IPU] IPU_TO start chcr=0x%08x madr=0x%08x qwc=0x%x tadr=0x%08x\n", chcr,
                             reg(kIpuTo + kMadr), qwc, reg(kIpuTo + kTadr));
            if (mode != 1u)
            {
                g_toChainDone = true; // normal mode: one block of QWC qwords
            }
            else if (qwc == 0u)
            {
                g_toChainDone = false; // fresh chain: read a tag first
            }
            else
            {
                // Resuming a chain: CHCR.TAG holds the last tag's upper half.
                const u32 id = (chcr >> 28) & 7u;
                const bool irq = ((chcr >> 31) & 1u) != 0u;
                g_toChainDone = id == 0u || id == 7u || (irq && ((chcr >> 7) & 1u));
            }
        }
        pump();
        if (g_ms.recording == 3)
            memoAfterPump();
    }

    const Stats &stats()
    {
        return g_stats;
    }
}
