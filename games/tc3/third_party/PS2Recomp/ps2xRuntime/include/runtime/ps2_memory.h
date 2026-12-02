#ifndef PS2_MEMORY_H
#define PS2_MEMORY_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <array>
#include <functional>
#include <vector>
#include <unordered_map>
#include <atomic>
#include <iostream>
#include <mutex>

#include "gs/ps2_gif_arbiter.h"
#if defined(_MSC_VER)
#include <intrin.h>
#elif defined(USE_SSE2NEON)
#include "sse2neon.h"
#else
#include <immintrin.h> // For SSE/AVX instructions
#include <smmintrin.h> // For SSE4.1 instructions
#endif

class GS;

#include "ps2_guest_shared.h" // [cz-recomp] the memory map (PS2_RAM_SIZE ... PS2_GS_VRAM_SIZE), shared with the game code

inline constexpr uint32_t PS2_FIO_O_RDONLY = 0x0001;
inline constexpr uint32_t PS2_FIO_O_WRONLY = 0x0002;
inline constexpr uint32_t PS2_FIO_O_RDWR = 0x0003;
inline constexpr uint32_t PS2_FIO_O_NBLOCK = 0x0010;
inline constexpr uint32_t PS2_FIO_O_APPEND = 0x0100;
inline constexpr uint32_t PS2_FIO_O_CREAT = 0x0200;
inline constexpr uint32_t PS2_FIO_O_TRUNC = 0x0400;
inline constexpr uint32_t PS2_FIO_O_EXCL = 0x0800;
inline constexpr uint32_t PS2_FIO_O_NOWAIT = 0x8000;

inline constexpr uint32_t PS2_FIO_SEEK_SET = 0;
inline constexpr uint32_t PS2_FIO_SEEK_CUR = 1;
inline constexpr uint32_t PS2_FIO_SEEK_END = 2;

inline constexpr uint32_t PS2_FIO_S_IFDIR = 0x1000;
inline constexpr uint32_t PS2_FIO_S_IFREG = 0x2000;

static_assert((PS2_RAM_SIZE & (PS2_RAM_SIZE - 1u)) == 0u, "PS2_RAM_SIZE must be a power of two");
static_assert(PS2_RAM_MASK == (PS2_RAM_SIZE - 1u), "PS2_RAM_MASK must match PS2_RAM_SIZE");

inline std::atomic<uint8_t *> &ps2ScratchpadHostPtrStorage()
{
    static std::atomic<uint8_t *> ptr{nullptr};
    return ptr;
}

inline void ps2SetScratchpadHostPtr(uint8_t *ptr)
{
    ps2ScratchpadHostPtrStorage().store(ptr, std::memory_order_relaxed);
}

inline uint8_t *ps2GetScratchpadHostPtr()
{
    return ps2ScratchpadHostPtrStorage().load(std::memory_order_relaxed);
}

inline bool ps2IsScratchpadAddress(uint32_t addr)
{
    if (addr >= PS2_SCRATCHPAD_BASE && addr < (PS2_SCRATCHPAD_BASE + PS2_SCRATCHPAD_SIZE))
    {
        return true;
    }

    if ((addr & 0x80000000u) != 0u)
    {
        const uint32_t lower = addr & 0x7FFFFFFFu;
        return lower >= PS2_SCRATCHPAD_BASE &&
               lower < (PS2_SCRATCHPAD_BASE + PS2_SCRATCHPAD_SIZE);
    }

    return false;
}

inline uint32_t ps2ScratchpadOffset(uint32_t addr)
{
    if (addr >= PS2_SCRATCHPAD_BASE && addr < (PS2_SCRATCHPAD_BASE + PS2_SCRATCHPAD_SIZE))
    {
        return addr - PS2_SCRATCHPAD_BASE;
    }

    const uint32_t lower = addr & 0x7FFFFFFFu;
    return lower - PS2_SCRATCHPAD_BASE;
}

inline bool ps2ResolveGuestPointer(uint32_t addr, uint32_t &offset, bool &scratch)
{
    if (ps2IsScratchpadAddress(addr))
    {
        scratch = true;
        offset = ps2ScratchpadOffset(addr);
        return true;
    }

    uint32_t phys = 0;
    if (addr < 0x20000000u)
    {
        phys = addr;
    }
    else if ((addr >= 0x20000000u && addr < 0x40000000u) ||
             (addr >= 0x80000000u && addr < 0xC0000000u))
    {
        phys = addr & 0x1FFFFFFFu;
    }

    if (phys >= PS2_RAM_SIZE)
    {
        phys &= PS2_RAM_MASK;
    }

    scratch = false;
    offset = phys;
    return true;
}
inline uint8_t *getMemPtr(uint8_t *rdram, uint32_t addr)
{
    if (rdram == nullptr)
    {
        return nullptr;
    }

    uint32_t offset = 0;
    bool scratch = false;
    if (!ps2ResolveGuestPointer(addr, offset, scratch))
    {
        return nullptr;
    }

    if (scratch)
    {
        uint8_t *scratchpad = ps2GetScratchpadHostPtr();
        return scratchpad ? (scratchpad + offset) : nullptr;
    }
    return rdram + offset;
}

inline const uint8_t *getConstMemPtr(const uint8_t *rdram, uint32_t addr)
{
    if (rdram == nullptr)
    {
        return nullptr;
    }

    uint32_t offset = 0;
    bool scratch = false;
    if (!ps2ResolveGuestPointer(addr, offset, scratch))
    {
        return nullptr;
    }

    if (scratch)
    {
        const uint8_t *scratchpad = ps2GetScratchpadHostPtr();
        return scratchpad ? (scratchpad + offset) : nullptr;
    }
    return rdram + offset;
}

// PS2 GS (Graphics Synthesizer) registers
struct GSRegisters
{
    uint64_t pmode;    // Pixel mode
    uint64_t smode1;   // Sync mode 1
    uint64_t smode2;   // Sync mode 2
    uint64_t srfsh;    // Refresh control
    uint64_t synch1;   // Synchronization control 1
    uint64_t synch2;   // Synchronization control 2
    uint64_t syncv;    // Synchronization control V
    uint64_t dispfb1;  // Display buffer 1
    uint64_t display1; // Display area 1
    uint64_t dispfb2;  // Display buffer 2
    uint64_t display2; // Display area 2
    uint64_t extbuf;   // External buffer
    uint64_t extdata;  // External data
    uint64_t extwrite; // External write
    uint64_t bgcolor;  // Background color
    std::atomic<uint64_t> csr;
    std::atomic<uint64_t> vsyncTick;
    uint64_t imr;      // Interrupt mask
    uint64_t busdir;   // Bus direction
    uint64_t siglblid; // Signal label ID
};
static_assert(sizeof(GSRegisters) == (20u * sizeof(uint64_t)), "GSRegisters layout changed unexpectedly");
static_assert(alignof(GSRegisters) == alignof(uint64_t), "GSRegisters alignment must remain 64-bit");
static_assert(std::atomic<uint64_t>::is_always_lock_free, "GS CSR atomic must be lock-free on all supported targets");

// PS2 VIF (VPU Interface) registers
struct VIFRegisters
{
    uint32_t stat;   // Status
    uint32_t fbrst;  // VIF Force Break
    uint32_t err;    // Error status
    uint32_t mark;   // Interrupt control
    uint32_t cycle;  // Transfer mode
    uint32_t mode;   // Mode control
    uint32_t num;    // Data amount counter
    uint32_t mask;   // Data mask
    uint32_t code;   // VIFcode
    uint32_t itops;  // ITOP save
    uint32_t base;   // Base address
    uint32_t ofst;   // Offset
    uint32_t tops;   // TOPS
    uint32_t itop;   // ITOP
    uint32_t top;    // TOP
    uint32_t row[4]; // Transfer row data
    uint32_t col[4]; // Transfer column data
};
static_assert(sizeof(VIFRegisters) == (23u * sizeof(uint32_t)), "VIFRegisters layout changed unexpectedly");

// [tc2-recomp] A VIF1 + VU1 of its own, for running pieces of one VIF1 chain on several threads
// (PS2Memory::tc2Vif1RunParallel, ps2_vif1_interpreter.cpp). While a thread has one set (t_tc2Vif1Context),
// processVIF1Data and the VU1 accessors below work on it and not on the console's own unit.
class VU1Interpreter;
struct Tc2Vif1Context
{
    VIFRegisters regs{};
    uint32_t imageQwc = 0;
    bool imageHl = false, imageRaw = false;
    uint64_t generation = 1;
    VU1Interpreter *vu = nullptr;
    alignas(64) uint8_t data[PS2_VU1_DATA_SIZE];
    alignas(64) uint8_t code[PS2_VU1_CODE_SIZE];
    uint8_t live[2048];
    // [2026-11-18] as PS2Memory::m_vu1LiveLo ... m_vu1DirtySince, for this unit's code (vu1CodeScanRange): its VU1
    // looked at all 2048 pairs on every program load
    uint32_t liveLo = 0, liveHi = 2048, dirtyLo = 0, dirtyHi = 2048;
    uint64_t dirtySince = ~0ull;
};
inline thread_local Tc2Vif1Context *t_tc2Vif1Context = nullptr;

// PS2 DMA registers
struct DMARegisters
{
    uint32_t chcr; // Channel control
    uint32_t madr; // Memory address
    uint32_t qwc;  // Quadword count
    uint32_t tadr; // Tag address
    uint32_t asr0; // Address stack 0
    uint32_t asr1; // Address stack 1
    uint32_t sadr; // Source address
};
static_assert(sizeof(DMARegisters) == (7u * sizeof(uint32_t)), "DMARegisters layout changed unexpectedly");

struct JumpTable
{
    uint32_t address = 0;          // Base address of the jump table
    uint32_t baseRegister = 0;     // Register used for index
    std::vector<uint32_t> targets; // Jump targets
};

class PS2Memory
{
public:
    PS2Memory();
    ~PS2Memory();

    PS2Memory(const PS2Memory &) = delete;
    PS2Memory &operator=(const PS2Memory &) = delete;
    PS2Memory(PS2Memory &&) = delete;
    PS2Memory &operator=(PS2Memory &&) = delete;

    // Initialize memory
    bool initialize(size_t ramSize = PS2_RAM_SIZE);

    // Memory access methods
    uint8_t *getRDRAM() { return m_rdram; }
    uint8_t *getScratchpad() { return m_scratchpad; }
    // [tc3-recomp] the game code's macros read and write the scratchpad in place (ps2_runtime_macros.h); TC3_SCRATCH_DIRECT=0: off
    bool scratchDirect() const { return m_scratchDirect; }
    uint8_t *getIOPRAM() { return iop_ram; }
    uint64_t dmaStartCount() const { return m_dmaStartCount.load(std::memory_order_relaxed); }
    uint64_t gifCopyCount() const { return m_gifCopyCount.load(std::memory_order_relaxed); }
    uint64_t gsWriteCount() const { return m_gsWriteCount.load(std::memory_order_relaxed); }
    uint64_t vifWriteCount() const { return m_vifWriteCount.load(std::memory_order_relaxed); }
    uint64_t getVU0CodeGeneration() const { return m_vu0CodeGeneration.load(std::memory_order_relaxed); }
    uint64_t getVU1CodeGeneration() const { return t_tc2Vif1Context ? t_tc2Vif1Context->generation : m_vu1CodeGeneration.load(std::memory_order_relaxed); }
    // [tc3-recomp] Which instruction pairs of VU1 code memory belong to the program now loaded (see
    // markVU1ProgramLoaded). Everything is "live" until a program has been loaded with MPG.
    bool isVU1CodeLive(uint32_t pair) const { return pair >= sizeof(m_vu1CodeLive) || (t_tc2Vif1Context ? t_tc2Vif1Context->live[pair] : m_vu1CodeLive[pair]) != 0; }
    void markAllVU1CodeLive()
    {
        if (Tc2Vif1Context *context = t_tc2Vif1Context) { std::memset(context->live, 1, sizeof(context->live)); context->liveLo = context->dirtyLo = 0; context->liveHi = context->dirtyHi = 2048; ++context->generation; return; }
        std::memset(m_vu1CodeLive, 1, sizeof(m_vu1CodeLive)); m_vu1LiveLo = m_vu1DirtyLo = 0; m_vu1LiveHi = m_vu1DirtyHi = 2048;
        m_vu1CodeGeneration.fetch_add(1, std::memory_order_relaxed);
    }

    // Read/write memory
    uint8_t read8(uint32_t address);
    uint16_t read16(uint32_t address);
    uint32_t read32(uint32_t address);
    uint64_t read64(uint32_t address);
    __m128i read128(uint32_t address);

    void write8(uint32_t address, uint8_t value);
    void write16(uint32_t address, uint16_t value);
    void write32(uint32_t address, uint32_t value);
    void write64(uint32_t address, uint64_t value);
    void write128(uint32_t address, __m128i value);

    // TLB handling
    uint32_t translateAddress(uint32_t virtualAddress);
    bool tlbRead(uint32_t index, uint32_t &vpn, uint32_t &pfn, uint32_t &mask, bool &valid) const;
    bool tlbWrite(uint32_t index, uint32_t vpn, uint32_t pfn, uint32_t mask, bool valid);
    int32_t tlbProbe(uint32_t vpn) const;
    size_t tlbEntryCount() const { return m_tlbEntries.size(); }

    // Hardware register interface
    bool writeIORegister(uint32_t address, uint32_t value);
    uint32_t readIORegister(uint32_t address);

    // EE timers advance from the scheduler's emulated EE-cycle clock. The
    // returned mask uses bits 0..3 for newly raised TIM0..TIM3 interrupts.
    uint32_t advanceEeTimers(uint64_t eeCycles) noexcept;
    [[nodiscard]] uint64_t cyclesUntilNextEeTimerInterrupt() const noexcept;
    void resetEeTimers() noexcept;

    using GifPacketCallback = std::function<void(const uint8_t *, uint32_t)>;
    void setGifPacketCallback(GifPacketCallback cb) { m_gifPacketCallback = std::move(cb); }
    void setGifArbiter(GifArbiter *arbiter) { m_gifArbiter = arbiter; }
    // [tc3-recomp] 2026-11-28: for a caller that hands a packet to the renderer itself (tc3_dl.cpp): nothing of an
    // earlier submit is still waiting to go (ps2_memory.cpp)
    bool gifNothingQueued() const;

    using Vu1MscalCallback = std::function<void(uint32_t startPC, uint32_t top, uint32_t itop)>;
    void setVu1MscalCallback(Vu1MscalCallback cb) { m_vu1MscalCallback = std::move(cb); }
    using Vu1MscntCallback = std::function<void(uint32_t top, uint32_t itop)>;
    void setVu1MscntCallback(Vu1MscntCallback cb) { m_vu1MscntCallback = std::move(cb); }

    uint8_t *getVU1Code() { return t_tc2Vif1Context ? t_tc2Vif1Context->code : m_vu1Code; }
    const uint8_t *getVU1Code() const { return t_tc2Vif1Context ? t_tc2Vif1Context->code : m_vu1Code; }
    uint8_t *getVU1Data() { return t_tc2Vif1Context ? t_tc2Vif1Context->data : m_vu1Data; }
    const uint8_t *getVU1Data() const { return t_tc2Vif1Context ? t_tc2Vif1Context->data : m_vu1Data; }
    uint8_t *getVU0Code() { return m_vu0Code; }
    const uint8_t *getVU0Code() const { return m_vu0Code; }
    uint8_t *getVU0Data() { return m_vu0Data; }
    const uint8_t *getVU0Data() const { return m_vu0Data; }

    bool isPath3Masked() const { return m_path3Masked; }
    void flushMaskedPath3Packets(bool drainImmediately = true);

    void submitGifPacket(GifPathId pathId, const uint8_t *data, uint32_t sizeBytes, bool drainImmediately = true, bool path2DirectHl = false);
    void processGIFPacket(uint32_t srcPhysAddr, uint32_t qwCount);
    void processGIFPacket(const uint8_t *data, uint32_t sizeBytes);
    bool tryProcessNativeGifImageUploadChain(GS &gs, uint32_t tadr, uint32_t chcr);
    bool tryProcessNativeGifPackedChain(GS &gs, uint32_t tadr, uint32_t chcr);
    void processVIF0Data(uint32_t srcPhysAddr, uint32_t sizeBytes);
    void processVIF0Data(const uint8_t *data, uint32_t sizeBytes);
    void processVIF1Data(uint32_t srcPhysAddr, uint32_t sizeBytes);
    void processVIF1Data(const uint8_t *data, uint32_t sizeBytes);
    // [tc2-recomp] test (TC3_VIF1_SPLIT_TEST): can a chain be cut at its objects' starts? See ps2_vif1_interpreter.cpp.
    void tc2Vif1SplitTest(const uint8_t *data, uint32_t sizeBytes, class VU1Interpreter &vu, int mode);
    // [tc2-recomp] TC3_VIF1_THREADS=<n>: the chain's objects on n threads; false = not done, run it the usual way.
    bool tc2Vif1RunParallel(const uint8_t *data, uint32_t sizeBytes, class VU1Interpreter &vu, int threads, bool verify);
    // [tc2-recomp] how many threads the drawing uses (1 = one, as before): TC3_VIF1_THREADS if set, else from the
    // machine's hardware threads (ps2_vif1_interpreter.cpp)
    static int tc2Vif1Threads();
    void processPendingTransfers();
    std::vector<uint32_t> consumeCompletedDmacCauses();
    // [cz-recomp] 2026-11-20: the DMAC channel interrupt masks (D_STAT CIM, channels 0-9). On the console the
    // kernel's EnableDmac/DisableDmac and a game's own D_STAT writes set the same bits; here both land in D_STAT, and
    // a channel either has touched is dispatched by its bit (EeScheduler::dispatchIrq). False while nothing has
    // touched the channel (the scheduler's own mask decides, as before).
    void setDmacChannelMask(uint32_t channel, bool enabled);
    bool dmacChannelMask(uint32_t channel, bool &enabled) const;

    int pollDmaRegisters();

    // Track code modifications for self-modifying code
    void registerCodeRegion(uint32_t start, uint32_t end);
    bool isCodeAddress(uint32_t address) const;
    bool isCodeModified(uint32_t address, uint32_t size);
    void clearModifiedFlag(uint32_t address, uint32_t size);

    // GS register accessors
    GSRegisters &gs() { return gs_regs; }
    const GSRegisters &gs() const { return gs_regs; }
    uint8_t *getGSVRAM() { return m_gsVRAM; }
    const uint8_t *getGSVRAM() const { return m_gsVRAM; }
    bool hasSeenGifCopy() const { return m_seenGifCopy; }
    // Main RAM (32MB)
    uint8_t *m_rdram;

    // Scratchpad memory (16KB)
    uint8_t *m_scratchpad;
    bool m_scratchDirect = false;

    // IOP RAM (2MB)
    uint8_t *iop_ram;

    bool m_seenGifCopy;
    std::atomic<uint64_t> m_dmaStartCount{0};
    std::atomic<uint64_t> m_gifCopyCount{0};
    std::atomic<uint64_t> m_gsWriteCount{0};
    std::atomic<uint64_t> m_vifWriteCount{0};
    std::atomic<uint64_t> m_vu0CodeGeneration{0};
    std::atomic<uint64_t> m_vu1CodeGeneration{0};
    // I/O registers
    // [tc3-recomp] Was std::unordered_map<uint32_t, uint32_t>: its lookups were 3% of the EE thread (hash, bucket
    // walk, a node allocated on a first write). Same interface as far as this file uses it (find/end, count, [],
    // clear), over a flat table for 0x10000000-0x1000FFFF and a map for anything else. "Present" is kept so find and
    // count answer as the map did for a register never written.
    class IoRegisterTable
    {
    public:
        struct Entry { uint32_t second = 0; };
        IoRegisterTable() : m_slots(kSlots), m_present(kSlots, 0) {}
        uint32_t &operator[](uint32_t address)
        {
            const uint32_t slot = slotOf(address);
            if (slot >= kSlots)
                return m_other[address].second;
            m_present[slot] = 1;
            return m_slots[slot].second;
        }
        Entry *find(uint32_t address)
        {
            const uint32_t slot = slotOf(address);
            if (slot >= kSlots)
            {
                const auto it = m_other.find(address);
                return it != m_other.end() ? &it->second : nullptr;
            }
            return m_present[slot] ? &m_slots[slot] : nullptr;
        }
        Entry *end() const { return nullptr; }
        size_t count(uint32_t address) { return find(address) ? 1u : 0u; }
        void clear()
        {
            std::fill(m_slots.begin(), m_slots.end(), Entry{});
            std::fill(m_present.begin(), m_present.end(), uint8_t(0));
            m_other.clear();
        }

    private:
        static constexpr uint32_t kSlots = 0x10000u / 4u;
        static uint32_t slotOf(uint32_t address)
        {
            return ((address & 3u) == 0u && (address >> 16) == 0x1000u) ? (address & 0xFFFFu) >> 2 : kSlots;
        }
        std::vector<Entry> m_slots;
        std::vector<uint8_t> m_present;
        std::unordered_map<uint32_t, Entry> m_other;
    };
    IoRegisterTable m_ioRegisters;

    // Registers
    GSRegisters gs_regs;
    uint8_t *m_gsVRAM;
    VIFRegisters vif0_regs;
    VIFRegisters vif1_regs;
    DMARegisters dma_regs[10]; // 10 DMA channels

    // TLB entries
    struct TLBEntry
    {
        uint32_t vpn;
        uint32_t pfn;
        uint32_t mask;
        bool valid;
    };

    std::vector<TLBEntry> m_tlbEntries;

    GifPacketCallback m_gifPacketCallback;
    GifArbiter *m_gifArbiter = nullptr;
    Vu1MscalCallback m_vu1MscalCallback;
    Vu1MscntCallback m_vu1MscntCallback;

    uint8_t *m_vu0Code = nullptr;
    uint8_t *m_vu0Data = nullptr;
    uint8_t *m_vu1Code = nullptr;
    uint8_t *m_vu1Data = nullptr;
    bool m_path3Masked = false;
    uint32_t m_vif1PendingPath2ImageQwc = 0u;
    bool m_vif1PendingPath2DirectHl = false;
    // [tc2-recomp] true: the DIRECT that announced the image was cut short by the end of its data, so the image
    // follows as raw bytes; false: the DIRECT was complete and the image comes in the next DIRECT's payload.
    bool m_vif1PendingImageRaw = false;
    std::vector<std::vector<uint8_t>> m_path3MaskedFifo;

    struct PendingTransfer
    {
        bool fromScratchpad = false;
        uint32_t srcAddr = 0;
        uint32_t qwc = 0;
        std::vector<uint8_t> chainData;
    };
    std::vector<PendingTransfer> m_pendingGifTransfers;
    std::vector<PendingTransfer> m_pendingVif0Transfers;
    std::vector<PendingTransfer> m_pendingVif1Transfers;
    std::mutex m_completedDmacMutex;
    std::atomic<uint32_t> m_dmacCimTouched{0u}; // [cz-recomp] channels whose D_STAT CIM bit was set or cleared
    std::atomic<uint32_t> m_dmacCim{0u};        // [cz-recomp] D_STAT CIM, bits 0-9
    std::vector<uint32_t> m_completedDmacCauses;

    struct CodeRegion
    {
        uint32_t start;
        uint32_t end;
        std::vector<bool> modified; // Bitmap of modified 4-byte blocks
    };
    std::vector<CodeRegion> m_codeRegions;

    bool isAddressInRegion(uint32_t address, const CodeRegion &region);
    void markModified(uint32_t address, uint32_t size);
    void markVU0CodeModified() { m_vu0CodeGeneration.fetch_add(1, std::memory_order_relaxed); }
    // a write that is not a program load (memory-mapped): nothing is known about what is in use, so all of it is
    void markVU1CodeModified() { std::memset(m_vu1CodeLive, 1, sizeof(m_vu1CodeLive)); m_vu1LiveLo = m_vu1DirtyLo = 0; m_vu1LiveHi = m_vu1DirtyHi = 2048; m_vu1CodeGeneration.fetch_add(1, std::memory_order_relaxed); }
    // [tc3-recomp] A program (or a piece of one) loaded with VIF MPG. Games load a short program over a longer
    // one and the longer one's tail stays in memory, unused. A load at address 0 starts a new program: only what
    // it and the loads after it write is live (a program's further pieces, e.g. at 0x800, follow its first).
    // TC3_VU1_LIVE_CODE=0: as before, everything in memory counts.
    void markVU1ProgramLoaded(uint32_t address, uint32_t bytes)
    {
        static const bool track = [] { const char *v = std::getenv("TC3_VU1_LIVE_CODE"); return !(v && v[0] == '0'); }();
        if (!track)
        {
            markVU1CodeModified();
            return;
        }
        Tc2Vif1Context *const context = t_tc2Vif1Context; // [tc2-recomp] a helper thread's own unit
        uint8_t *const live = context ? context->live : m_vu1CodeLive;
        if (address == 0u)
            std::memset(live, 0, sizeof(m_vu1CodeLive));
        const uint32_t first = address / 8u, last = (address + bytes + 7u) / 8u;
        if (!context)
        {
            // [tc2-recomp] where the loaded program lies and what has been written since the decode was last
            // brought up to date (vu1CodeScanRange)
            const uint32_t end = std::min<uint32_t>(last, sizeof(m_vu1CodeLive));
            if (address == 0u) { m_vu1LiveLo = first; m_vu1LiveHi = end; }
            else { m_vu1LiveLo = std::min(m_vu1LiveLo, first); m_vu1LiveHi = std::max(m_vu1LiveHi, end); }
            m_vu1DirtyLo = std::min(m_vu1DirtyLo, first);
            m_vu1DirtyHi = std::max(m_vu1DirtyHi, end);
        }
        for (uint32_t pair = first; pair < last && pair < sizeof(m_vu1CodeLive); ++pair)
            live[pair] = 1;
        if (context)
        {
            const uint32_t end = std::min<uint32_t>(last, sizeof(m_vu1CodeLive));
            if (address == 0u) { context->liveLo = first; context->liveHi = end; }
            else { context->liveLo = std::min(context->liveLo, first); context->liveHi = std::max(context->liveHi, end); }
            context->dirtyLo = std::min(context->dirtyLo, first);
            context->dirtyHi = std::max(context->dirtyHi, end);
            ++context->generation;
        }
        else
            m_vu1CodeGeneration.fetch_add(1, std::memory_order_relaxed);
    }
    uint8_t m_vu1CodeLive[2048] = {}; // one a pair of the 16 KB of VU1 code memory; set to 1 by the first markVU1CodeModified
    // [tc2-recomp] For the VU1's decode cache (VU1Interpreter::rebuildDecodedCodeCache), which looked at all 2048
    // pairs on each of a chain's 170 program loads: the pairs [lo, hi) that hold the loaded program, and the pairs
    // written since the code generation m_vu1DirtySince. A unit whose decode is as new as that generation need
    // only look at the two ranges; it then calls vu1CodeScanDone. (A helper thread's own unit: everything.)
    uint32_t m_vu1LiveLo = 0, m_vu1LiveHi = 2048;
    mutable uint32_t m_vu1DirtyLo = 0, m_vu1DirtyHi = 2048;
    mutable uint64_t m_vu1DirtySince = ~0ull;
    // VU1 code memory (and its live map) replaced wholesale, not by an MPG: everything may have changed
    void tc2Vu1CodeReplaced()
    {
        m_vu1LiveLo = m_vu1DirtyLo = 0;
        m_vu1LiveHi = m_vu1DirtyHi = 2048;
        m_vu1CodeGeneration.fetch_add(1, std::memory_order_relaxed);
    }
    bool vu1CodeScanRange(uint64_t decodedGeneration, uint32_t &lo, uint32_t &hi) const
    {
        if (const Tc2Vif1Context *const context = t_tc2Vif1Context)
        {
            static const bool whole = [] { const char *v = std::getenv("TC2_MT_SCAN_WHOLE"); return v && v[0] == '1'; }(); // test: as before
            if (whole || decodedGeneration < context->dirtySince)
                return false;
            lo = std::min(context->liveLo, context->dirtyLo);
            hi = std::max(context->liveHi, context->dirtyHi);
            return true;
        }
        if (decodedGeneration < m_vu1DirtySince)
            return false;
        lo = std::min(m_vu1LiveLo, m_vu1DirtyLo);
        hi = std::max(m_vu1LiveHi, m_vu1DirtyHi);
        return true;
    }
    void vu1CodeScanDone(uint64_t generation) const
    {
        if (Tc2Vif1Context *const context = t_tc2Vif1Context)
        {
            context->dirtySince = generation;
            context->dirtyLo = 2048;
            context->dirtyHi = 0;
            return;
        }
        m_vu1DirtySince = generation;
        m_vu1DirtyLo = 2048;
        m_vu1DirtyHi = 0;
    }
    bool isScratchpad(uint32_t address) const;
    uint8_t *mapVuMemory(uint32_t physAddr, uint32_t size, uint32_t &offset, uint32_t &limit);
    const uint8_t *mapVuMemory(uint32_t physAddr, uint32_t size, uint32_t &offset, uint32_t &limit) const;
    struct EeTimer
    {
        uint32_t count = 0;
        uint32_t mode = 0;
        uint32_t compare = 0;
        uint32_t hold = 0;
        uint64_t clockRemainder = 0;
    };

    std::array<EeTimer, 4> m_eeTimers{};
    // [cz-recomp] The timers are brought up to date only when something needs them (a timer register access, the
    // next timer interrupt, the scheduler asking how far that is); until then the cycles pile up here. Crisis Zone
    // accounted time about 14.7 million times a second, each advancing the timers by hand (1.2 ms a frame).
    uint64_t m_eeTimerPendingCycles = 0;
    uint64_t m_eeTimerFlushAt = 0;          // pending cycles at which an interrupt can fall due (0: next call)
    bool m_gifFqcClearPending = false;      // time has passed since GIF_STAT's FIFO count was last set
    uint32_t m_eeTimerLateMask = 0;         // interrupts found by an update outside the clock (raised at the next call)
    uint32_t flushEeTimers() noexcept;
    uint32_t advanceEeTimersNow(uint64_t eeCycles) noexcept;
    [[nodiscard]] uint64_t rawCyclesUntilNextEeTimerInterrupt() const noexcept;
    void applyGifFqcClear() noexcept;
    // [tc3-recomp] IPU emulation (runtime/ps2_ipu.h): the IPU reaches memory and DMA registers through this.
    class IpuHost;
    IpuHost *m_ipuHost = nullptr;
    bool tryProcessScratchpadDma(uint32_t channelBase, uint32_t chcr);
    bool processScratchpadInterleaveDma(uint32_t channelBase); // [tc3-recomp]
    bool processScratchpadChainDma(uint32_t channelBase, uint32_t chcr); // [tc3-recomp]
    void completeDmacChannel(uint32_t channelBase, uint32_t cause);
    void queueCompletedDmacCause(uint32_t cause);
};

#endif // PS2_MEMORY_H
