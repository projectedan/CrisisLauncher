// [tc3-recomp] IPU (MPEG decoder chip) emulation for games that drive it directly, not through libmpeg.
// The decoder is PCSX2's (src/lib/ipu/pcsx2/IPU, GPL-3.0+); src/lib/ipu/pcsx2/ipu_bridge.cpp connects it to the
// runtime: IPU registers 0x10002000-0x100020FF, FIFOs 0x10007000 (out) / 0x10007010 (in), DMA channels 3
// (IPU_FROM, 0x1000B000) and 4 (IPU_TO, 0x1000B400). Runs synchronously on the EE thread: every access that can
// let the IPU make progress pumps DMA and decoder until neither can move.
#pragma once

#include <cstdint>

namespace ps2ipu
{
    // What the IPU needs from the runtime's memory (implemented by PS2Memory).
    class Host
    {
    public:
        virtual ~Host() = default;
        virtual uint32_t readReg(uint32_t address) = 0;            // DMA channel registers (m_ioRegisters)
        virtual void writeReg(uint32_t address, uint32_t value) = 0;
        // Guest memory by DMA address: bit 31 set = scratchpad, else RAM. False if out of range.
        virtual bool readQword(uint32_t address, uint8_t out[16]) = 0;
        virtual bool writeQword(uint32_t address, const uint8_t in[16]) = 0;
        virtual void completeChannel(uint32_t channelBase, uint32_t cause) = 0; // CHCR.STR=0, D_STAT CIS bit
    };

    void attach(Host *host);
    void reset();

    bool handlesRegister(uint32_t address); // 0x10002000-0x100020FF
    uint32_t read32(uint32_t address);
    uint64_t read64(uint32_t address);
    void write32(uint32_t address, uint32_t value);
    void write64(uint32_t address, uint64_t value);

    void writeInputFifo(const uint8_t qword[16]); // sq to 0x10007010
    void readOutputFifo(uint8_t qword[16]);       // lq from 0x10007000

    void channelStarted(uint32_t channelBase);    // CHCR write with STR set on 0x1000B000 / 0x1000B400

    struct Stats
    {
        uint64_t commands[16] = {};
        uint64_t qwordsIn = 0;
        uint64_t qwordsOut = 0;
        uint64_t channelCompletes[2] = {}; // [0] ch3 IPU_FROM, [1] ch4 IPU_TO
        uint64_t interrupts = 0;
        uint64_t pumpLimitHits = 0;
    };
    const Stats &stats();

    // Host time spent decoding (cumulative ns), and an optional callback told the ns of each pump: decoding runs
    // on the EE thread inside register accesses, where no guest cycles are charged for it.
    uint64_t hostNanoseconds();
    extern void (*g_tc3IpuCharge)(uint64_t nanoseconds);
}
