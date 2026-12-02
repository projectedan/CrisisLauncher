#include "iop_emulator.h"
#include "imports/iop_cdvd.h"
#include "core/iop_cpu.h"
#include "imports/iop_heaplib.h"
#include "imports/iop_imports.h"
#include "imports/iop_intrman.h"
#include "imports/iop_ioman.h"
#include "core/iop_kernel.h"
#include "imports/iop_loadcore.h"
#include "core/iop_memory.h"
#include "services/iop_module_loader.h"
#include "services/iop_rpc.h"
#include "imports/iop_stdio.h"
#include "imports/iop_sysclib.h"
#include "imports/iop_sysmem.h"
#include "imports/iop_timrman.h"
#include "imports/iop_vblank.h"
#include "iop_emulator_const.h"

#include <cstdlib>
#include <cstdio>
#include <algorithm>
#include <cctype>
#include <map>
#include <optional>
#include <span>
#include <sstream>
#include <utility>
#include <vector>
#include <atomic>

// [tc2-recomp] The GunCon 2's last report buttons (report bytes 0-1, active low), for the camera trace
// (src/game/tc3_vif1_worker.cpp) to line shots up with frame times. 0xFFFF until the gun is read.
std::atomic<uint16_t> g_tc2GunButtons{0xFFFFu};

namespace ps2x::iop::detail
{
    namespace
    {
        constexpr uint32_t kRamSize = IopMemory::RamSize;
        constexpr uint32_t kKernelHeapBase = IopMemory::HeapBase;
        constexpr uint32_t kKernelHeapLimit = IopMemory::HeapLimit;
        constexpr uint32_t kCallStackBase = kKernelHeapLimit;
        constexpr uint32_t kCallStackLimit = 0x001FFF00u;
        constexpr uint32_t kCallStackSize = 0x2000u;
        constexpr uint32_t kCallStackCapacity = (kCallStackLimit - kCallStackBase) / kCallStackSize;
        constexpr uint64_t kCdvdCompletionCycles = 128u;

        uint32_t physicalAddress(uint32_t address)
        {
            return IopMemory::physicalAddress(address);
        }

        int32_t sign16(uint32_t value)
        {
            return static_cast<int16_t>(value & 0xFFFFu);
        }

        bool iequals(std::string_view lhs, std::string_view rhs)
        {
            if (lhs.size() != rhs.size())
                return false;
            for (size_t i = 0; i < lhs.size(); ++i)
            {
                if (std::tolower(static_cast<unsigned char>(lhs[i])) !=
                    std::tolower(static_cast<unsigned char>(rhs[i])))
                    return false;
            }
            return true;
        }

    }

    class IopEmulator::Impl final : public IopGuestExecutor
    {
    public:
        using CpuState = IopCpuState;

        struct Module
        {
            int id = 0;
            std::string path;
            std::string name;
            uint32_t base = 0;
            uint32_t size = 0;
            uint32_t entry = 0;
            uint32_t gp = 0;
            bool resident = false;
        };

        struct GuestCallback
        {
            uint32_t function = 0;
            uint32_t gp = 0;
        };

        struct ScheduledGuestCallback
        {
            uint32_t function = 0u;
            uint32_t gp = 0u;
            uint32_t argument = 0u;
        };

        // [tc3-recomp] A pretend GunCon 2 on the USB layer (on by default; TC3_GUNCON=0 off). The game's own driver (USBGUN.IRX) runs
        // on this emulator and asks usbd for a device; without this, usbd's imports all return 0 and no gun is ever
        // found. Here usbd registers the driver, offers it one device with the GunCon 2's descriptors (Namco
        // 0x0B9A:0x016A, one interrupt-in endpoint of 8 bytes every 8 ms), and completes its transfers: control
        // requests at once, the interrupt read every 8 ms with the gun's 6-byte report (buttons active low, X, Y;
        // layout and descriptors as in PCSX2's usb-lightgun/guncon2.cpp).
        struct UsbCall
        {
            uint32_t function = 0u, a0 = 0u, a1 = 0u, a2 = 0u;
            int kind = 0; // 0 a transfer's completion callback, 1 the driver's probe, 2 its connect, 3 its disconnect
            uint32_t device = 0u; // kind 0: the gun whose transfer it is (2: dropped once that gun is unplugged)
        };
        struct UsbGun
        {
            bool on = false;
            uint32_t ops = 0u, gp = 0u, descriptors = 0u, descriptorsEnd = 0u, privateData = 0u;
            uint64_t interruptReads = 0u;
            int16_t parameterX = 0, parameterY = 0; // the offsets and mode the game last sent the gun
            uint16_t parameterMode = 0u;
            uint32_t logged = 0u;
            // Two players (2026-11-27): a second gun, device 2 on the other root-hub port (the other player's slot),
            // plugged in while the game side wants one (IopHost::gunconSecond) and unplugged when it no longer does.
            // Tests: TC3_GUNCON2=<gun 1 read> plugs it in then and scripts it (TC3_GUNCON2_AIM, TC3_GUNCON2_PRESS),
            // TC3_GUNCON2_UNPLUG=<gun 1 read> unplugs it.
            struct Second
            {
                bool attached = false;
                uint32_t privateData = 0u;
                uint64_t interruptReads = 0u;
                int16_t parameterX = 0, parameterY = 0;
                uint16_t parameterMode = 0u;
            } second;
        };
        static constexpr uint32_t kUsbGunDevice = 1u, kUsbGunControlPipe = 1u, kUsbGunInterruptPipe = 2u;
        static constexpr uint32_t kUsbGun2Device = 2u, kUsbGun2ControlPipe = 3u, kUsbGun2InterruptPipe = 4u;

        explicit Impl(IopHost &hostRef)
            : host(hostRef),
              sysmem(host, memory),
              kernel(memory),
              cdvd(host, memory, kernel),
              vblank(kernel),
              rpc(host, memory, kernel),
              sysclib(memory),
              stdio(host, memory),
              heaplib(memory),
              intrman(memory),
              timrman(),
              ioman(memory),
              cpuCore(memory),
              imports(memory),
              loadcore(memory, imports)
        {
            reset();
        }

        void reset()
        {
            memory.reset();
            kernel.reset();
            modules.clear();
            imports.reset();
            rpc.reset();
            cdvd.reset();
            intrman.reset();
            timrman.reset();
            ioman.reset();
            pendingDmaInterrupts.clear();
            pendingGuestCallbacks.clear();
            sdTransEnd[0] = sdTransEnd[1] = 0;
            sdTransHandler[0] = sdTransHandler[1] = {};
            nextModuleId = 1;
            moduleCursor = kModuleLoadBase;
            totalCycles = 0;
            totalInstructions = 0;
            eeCycleCarry = 0;
            activeCpu = nullptr;
            lastError.clear();
            servicingDmaInterrupts = false;
            servicingGuestCallbacks = false;
            callDepth = 0u;
            secrMcCommandHandler = {};
            secrMcDevIdHandler = {};
            checkKelfPathCallback = {};
        }

        uint8_t read8(uint32_t address) const
        {
            return memory.read8(address);
        }

        uint16_t read16(uint32_t address) const
        {
            return memory.read16(address);
        }

        uint32_t read32(uint32_t address) const
        {
            return memory.read32(address);
        }

        void write8(uint32_t address, uint8_t value)
        {
            memory.write8(address, value);
            schedulePendingDma();
        }

        void write16(uint32_t address, uint16_t value)
        {
            memory.write16(address, value);
            schedulePendingDma();
        }

        void write32(uint32_t address, uint32_t value)
        {
            memory.write32(address, value);
            schedulePendingDma();
        }

        void schedulePendingDma()
        {
            if (const auto dma = memory.takeDmaStart())
                pendingDmaInterrupts[dma->irq] = totalCycles + dma->delayCycles;
        }

        bool readRam(uint32_t address, void *destination, size_t size) const
        {
            return memory.readRam(address, destination, size);
        }

        bool writeRam(uint32_t address, const void *source, size_t size)
        {
            return memory.writeRam(address, source, size);
        }

        bool zeroRam(uint32_t address, size_t size)
        {
            return memory.zeroRam(address, size);
        }

        bool isHardwareAddress(uint32_t phys) const
        {
            return memory.isHardwareAddress(phys);
        }

        uint32_t allocate(uint32_t size, uint32_t alignment = 16u, std::optional<uint32_t> fixed = std::nullopt)
        {
            return memory.allocate(size, alignment, fixed);
        }

        bool freeAllocation(uint32_t address)
        {
            return memory.freeAllocation(address);
        }

        void log(LogLevel level, std::string_view text)
        {
            host.log(level, text);
        }

        bool checkInterrupt(CpuState &cpu)
        {
            const uint32_t status = cpu.cop0[12];
            if ((status & 1u) == 0u)
                return false;
            if ((status & 0x2u) != 0u)
                return false;
            const bool pending = memory.interruptControl() != 0u && (memory.interruptStatus() & memory.interruptMask()) != 0u;
            if (!pending)
                return false;
            cpu.cop0[13] |= 0x400u;
            cpuCore.raiseException(cpu, 0u, cpu.pc, false);
            return true;
        }

        enum class ImportDisposition
        {
            Handled,
            JumpToGuest,
            Missing,
        };

        ImportDisposition dispatchImport(const IopImportCall &call, CpuState &cpu)
        {
            // [cz-recomp] TC3_IOP_IMPORT_TRACE=<library>[|<library>...]: every call into those libraries with its
            // arguments, the caller and the IOP clock (at most 20,000 lines), to see how modules drive each other
            static const std::string traceLibs = []
            {
                const char *v = std::getenv("TC3_IOP_IMPORT_TRACE"); // '|' or ',' between names (the launcher turns '|' into ',')
                std::string s = v ? std::string("|") + v + "|" : std::string();
                for (char &c : s)
                    if (c == ',')
                        c = '|';
                return s;
            }();
            if (!traceLibs.empty() && traceLibs.find("|" + std::string(call.library) + "|") != std::string::npos)
            {
                static uint32_t traced = 0;
                if (traced++ < 20000u)
                    std::fprintf(stderr, "[iop-import] %12llu %s:%u a0-a3 %08x %08x %08x %08x ra %06x\n",
                                 static_cast<unsigned long long>(totalCycles), std::string(call.library).c_str(), call.ordinal,
                                 cpu.gpr[4], cpu.gpr[5], cpu.gpr[6], cpu.gpr[7], cpu.gpr[31]);
            }
            const uint32_t a0 = cpu.gpr[4];
            auto setV0 = [&](uint32_t value)
            {
                cpu.gpr[2] = value;
            };

            if (iequals(call.library, "sysmem") && sysmem.dispatchImport(call.ordinal, cpu))
                return ImportDisposition::Handled;

            if (iequals(call.library, "cdvdman") && cdvd.dispatchImport(call.ordinal, cpu, totalCycles))
            {
                if (const auto callback = cdvd.takeCompletionCallback())
                {
                    // [cz-recomp] a timed read (TC3_CD_TIMING=1) calls back when it ends
                    pendingGuestCallbacks.emplace(
                        std::max(totalCycles + kCdvdCompletionCycles, cdvd.busyUntilCycle()),
                        ScheduledGuestCallback{
                            callback->address,
                            callback->gp,
                            callback->reason,
                        });
                }
                return ImportDisposition::Handled;
            }

            if (iequals(call.library, "loadcore") && loadcore.dispatchImport(call.ordinal, cpu))
                return ImportDisposition::Handled;

            if (iequals(call.library, "thbase") || iequals(call.library, "threadman"))
            {
                return kernel.dispatchThreadImport(call.ordinal, cpu, totalCycles)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "thsemap"))
            {
                return kernel.dispatchSemaphoreImport(call.ordinal, cpu)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "thevent"))
            {
                return kernel.dispatchEventImport(call.ordinal, cpu)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "sifcmd"))
            {
                return rpc.dispatchSifCmdImport(call.ordinal, cpu)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "intrman") && intrman.dispatchImport(call.ordinal, cpu, *this))
                return ImportDisposition::Handled;
            if (iequals(call.library, "secrman"))
            {
                switch (call.ordinal)
                {
                case 4: // SecrSetMcCommandHandler
                    secrMcCommandHandler = {a0, cpu.gpr[28]};
                    setV0(0);
                    return ImportDisposition::Handled;
                case 5: // SecrSetMcDevIDHandler
                    secrMcDevIdHandler = {a0, cpu.gpr[28]};
                    setV0(0);
                    return ImportDisposition::Handled;
                default:
                    break;
                }
            }
            if (iequals(call.library, "modload") && call.ordinal == 13u)
            {
                checkKelfPathCallback = {a0, cpu.gpr[28]};
                setV0(0);
                return ImportDisposition::Handled;
            }
            if (iequals(call.library, "ioman") && ioman.dispatchImport(call.ordinal, cpu, *this))
                return ImportDisposition::Handled;
            if (iequals(call.library, "sifman"))
            {
                return rpc.dispatchSifManImport(call.ordinal, cpu)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "vblank") && vblank.dispatchImport(call.ordinal, cpu, totalCycles))
                return ImportDisposition::Handled;
            if (iequals(call.library, "timrman") && timrman.dispatchImport(call.ordinal, cpu, totalCycles))
                return ImportDisposition::Handled;
            if (iequals(call.library, "dmacman"))
            {
                setV0(0);
                return ImportDisposition::Handled;
            }
            if (iequals(call.library, "stdio") && stdio.dispatchImport(call.ordinal, cpu))
                return ImportDisposition::Handled;
            if (iequals(call.library, "sysclib"))
            {
                return sysclib.dispatchImport(call.ordinal, cpu)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "heaplib") && heaplib.dispatchImport(call.ordinal, cpu))
                return ImportDisposition::Handled;

            if (iequals(call.library, "libsd"))
            {
                // [tc3-recomp] the host's sound core takes the call, if it has one
                const uint32_t args[5] = {cpu.gpr[4], cpu.gpr[5], cpu.gpr[6], cpu.gpr[7], memory.read32(cpu.gpr[29] + 16u)};
                uint32_t result = 0u;
                if (host.libsdImport(call.ordinal, args, result))
                {
                    // [cz-recomp] 2026-11-21: sceSdVoiceTrans takes time on the console (the SPU2's DMA moves a halfword
                    // every 24 IOP cycles), and sceSdVoiceTransStatus(core, 1) waits until it is done while other IOP
                    // threads run. The host answered "busy" at once instead. Crisis Zone's sound driver (YGYSND) uploads
                    // a bank 32 KB at a time from one buffer, waiting this way, and the disc module refills the buffer
                    // during the wait: without the wait each chunk went up 3-4 times before the next data arrived, so
                    // most of every bank was copies (the wrong sounds). The host takes the data at the call; this only
                    // keeps the console's timing: the waiting thread is delayed until its upload would have ended.
                    // The checking form (flag 0, the Time Crisis games' music player) is answered as before.
                    const uint32_t sdCore = args[0] & 1u;
                    // [cz-recomp] the block stream's interrupt handler, called from runCycles (serviceSdTransInterrupts)
                    if (call.ordinal == 26u)
                        sdTransHandler[sdCore] = {args[1], args[2], cpu.gpr[28], host.libsdTransInterrupts(static_cast<int>(sdCore)),
                                                  sdTransHandler[sdCore].base, sdTransHandler[sdCore].size};
                    else if (call.ordinal == 18u)
                    {
                        sdTransHandler[sdCore].serviced = 0u; // a new stream: its count starts again
                        sdTransHandler[sdCore].base = args[2];
                        sdTransHandler[sdCore].size = args[3];
                    }
                    if (call.ordinal == 17u && (args[1] & 3u) == 0u && args[4] != 0u)
                        sdTransEnd[sdCore] = std::max(sdTransEnd[sdCore], totalCycles) + static_cast<uint64_t>(args[4] / 2u) * 24u;
                    else if (call.ordinal == 19u && args[1] == 1u)
                    {
                        if (sdTransEnd[sdCore] > totalCycles)
                            kernel.delayCurrentUntil(sdTransEnd[sdCore], cpu);
                        result = 1u;
                    }
                    setV0(result);
                    return ImportDisposition::Handled;
                }
            }

            if (iequals(call.library, "usbd") && dispatchUsbGun(call.ordinal, cpu))
                return ImportDisposition::Handled;

            const uint32_t target = imports.resolve(call.library, call.ordinal, call.version);
            if (target != 0u)
            {
                cpu.pc = target;
                cpu.branchPending = false;
                return ImportDisposition::JumpToGuest;
            }

            std::ostringstream out;
            out << "[IOP] unhandled import " << call.library << ':' << call.ordinal
                << " version=0x" << std::hex << call.version << " pc=0x" << cpu.pc;
            log(LogLevel::Warning, out.str());
            setV0(0);
            return ImportDisposition::Missing;
        }

        bool step(CpuState &cpu)
        {
            if (cpu.stopped)
                return false;
            if (cpu.pc == kThreadReturnSentinel || cpu.pc == kCallReturnSentinel)
            {
                cpu.stopped = true;
                return false;
            }
            // [cz-recomp] TC3_IOP_PC_PROFILE=1: instructions executed per 16 bytes of IOP code; the busiest 16 places
            // every 2^26 instructions (a diagnostic: never time a run with it on)
            static const bool pcProfile = std::getenv("TC3_IOP_PC_PROFILE") != nullptr;
            if (pcProfile) [[unlikely]]
            {
                static std::vector<uint32_t> counts(kRamSize / 16u);
                static uint64_t executed = 0;
                ++counts[(physicalAddress(cpu.pc) % kRamSize) / 16u];
                if ((++executed & 0x3FFFFFFu) == 0u)
                {
                    std::vector<std::pair<uint32_t, uint32_t>> top;
                    for (uint32_t i = 0; i < counts.size(); ++i)
                        if (counts[i] != 0u)
                            top.emplace_back(counts[i], i * 16u);
                    std::sort(top.begin(), top.end(), std::greater<>());
                    std::fprintf(stderr, "[iop-pc] %llu instructions; busiest:", static_cast<unsigned long long>(executed));
                    for (size_t i = 0; i < top.size() && i < 16u; ++i)
                        std::fprintf(stderr, " %06x:%u", top[i].second, top[i].first);
                    std::fprintf(stderr, "\n");
                    std::fill(counts.begin(), counts.end(), 0u);
                }
            }
            if (physicalAddress(cpu.pc) >= kRamSize)
            {
                std::ostringstream out;
                out << "[IOP] execution outside RAM pc=0x" << std::hex << cpu.pc;
                log(LogLevel::Error, out.str());
                cpu.stopped = true;
                return false;
            }
            if (checkInterrupt(cpu))
                return true;

            // [cz-recomp] 2026-11-23: the instruction is fetched once, the import stub test (it begins "jr ra") runs only
            // on a "jr ra", and the DMA start is looked for only when one is waiting; the IOP cost Crisis Zone's game
            // thread about 40 ns an instruction. TC3_IOP_FASTSTEP=0: the old path.
            static const bool fastStep = [] { const char *v = std::getenv("TC3_IOP_FASTSTEP"); return !(v && v[0] == '0'); }();
            if (fastStep)
            {
                const uint32_t instruction = memory.read32(cpu.pc);
                if (instruction == 0x03E00008u)
                {
                    if (const auto import = imports.decode(cpu.pc))
                    {
                        const ImportDisposition disposition = dispatchImport(*import, cpu);
                        ++totalInstructions;
                        ++totalCycles;
                        if (disposition == ImportDisposition::JumpToGuest)
                            return true;
                        cpu.pc = cpu.gpr[31];
                        cpu.branchPending = false;
                        return !cpu.stopped;
                    }
                }
                const bool running = cpuCore.executeFetched(cpu, instruction);
                if (memory.hasDmaStart())
                    schedulePendingDma();
                ++totalInstructions;
                ++totalCycles;
                return running;
            }

            if (const auto import = imports.decode(cpu.pc))
            {
                const ImportDisposition disposition = dispatchImport(*import, cpu);
                ++totalInstructions;
                ++totalCycles;
                if (disposition == ImportDisposition::JumpToGuest)
                    return true;
                cpu.pc = cpu.gpr[31];
                cpu.branchPending = false;
                return !cpu.stopped;
            }

            const bool running = cpuCore.executeInstruction(cpu);
            schedulePendingDma();
            ++totalInstructions;
            ++totalCycles;
            return running;
        }

        uint32_t runCpu(CpuState &cpu, uint32_t instructionBudget)
        {
            CpuState *previous = activeCpu;
            activeCpu = &cpu;
            const uint64_t start = totalInstructions;
            while (!cpu.stopped && !cpu.yielded && totalInstructions - start < instructionBudget)
            {
                if (!step(cpu))
                    break;
                if (!servicingDmaInterrupts && !pendingDmaInterrupts.empty())
                    servicePendingDmaInterrupts();
                if (!servicingGuestCallbacks && !pendingGuestCallbacks.empty())
                    servicePendingGuestCallbacks();
            }
            activeCpu = previous;
            return static_cast<uint32_t>(totalInstructions - start);
        }

        uint32_t callFunction(uint32_t address,
                              uint32_t a0,
                              uint32_t a1,
                              uint32_t a2,
                              uint32_t a3,
                              uint32_t gp,
                              uint32_t budget = kMaxCallInstructions)
        {
            struct CallDepthGuard
            {
                uint32_t &depth;
                ~CallDepthGuard() { --depth; }
            };

            const uint32_t depth = callDepth++;
            const CallDepthGuard depthGuard{callDepth};
            CpuState cpu{};
            cpu.pc = address;
            cpu.gpr[4] = a0;
            cpu.gpr[5] = a1;
            cpu.gpr[6] = a2;
            cpu.gpr[7] = a3;
            cpu.gpr[28] = gp;
            if (depth < kCallStackCapacity)
            {
                const uint32_t stackTop = kCallStackLimit - depth * kCallStackSize;
                cpu.gpr[29] = stackTop - 32u;
            }
            else if (activeCpu && activeCpu->gpr[29] > kCallStackBase + kStackGuardBytes)
            {
                // Extremely deep re-entrancy borrows unused space below the
                // suspended caller's live frame. Stack growth remains away
                // from the caller, so its saved registers stay intact.
                cpu.gpr[29] = (activeCpu->gpr[29] - kStackGuardBytes) & ~15u;
            }
            else
            {
                cpu.gpr[29] = kCallStackBase - 32u;
            }
            cpu.gpr[31] = kCallReturnSentinel;
            runCpu(cpu, budget);
            return cpu.gpr[2];
        }

        uint32_t executeGuestFunction(uint32_t address,
                                      uint32_t a0,
                                      uint32_t a1,
                                      uint32_t a2,
                                      uint32_t a3,
                                      uint32_t gp) override
        {
            return callFunction(address, a0, a1, a2, a3, gp);
        }

        // [cz-recomp] 2026-11-21: a module's block stream (sceSdBlockTrans, taken by the host): its transfer interrupt
        // handler is called once for each half of the ring the host has played, as the console's DMA interrupt calls
        // it. Crisis Zone's music driver refills that half from the disc when it is called.
        void serviceSdTransInterrupts()
        {
            for (uint32_t core = 0; core < 2u; ++core)
            {
                SdTransHandler &handler = sdTransHandler[core];
                if (handler.function == 0u)
                    continue;
                const uint32_t played = host.libsdTransInterrupts(static_cast<int>(core));
                if (played < handler.serviced)
                {
                    handler.serviced = played; // the stream stopped or restarted
                    continue;
                }
                while (handler.serviced < played && handler.function != 0u)
                {
                    ++handler.serviced;
                    idleSkipUntil = 0;
                    const uint32_t returned = callFunction(handler.function, core, handler.argument, 0u, 0u, handler.gp, 100000u);
                    static const bool trace = std::getenv("TC3_SD_TRACE") != nullptr;
                    static uint32_t shown = 0;
                    if (trace && shown++ < 400u)
                    {
                        uint64_t halves[2] = {0u, 0u}; // FNV-1a of each half of the ring, to see whether it is refilled
                        for (uint32_t half = 0; half < 2u && handler.size >= 2u; ++half)
                        {
                            std::vector<uint8_t> bytes(handler.size / 2u);
                            if (memory.readRam(handler.base + half * (handler.size / 2u), bytes.data(), bytes.size()))
                            {
                                halves[half] = 14695981039346656037ull;
                                for (const uint8_t byte : bytes)
                                    halves[half] = (halves[half] ^ byte) * 1099511628211ull;
                            }
                        }
                        std::fprintf(stderr, "[sd-trace] IOP cycle %llu: transfer interrupt %u on core %u, handler 0x%x returned %u; ring halves %016llx %016llx\n",
                                     static_cast<unsigned long long>(totalCycles), handler.serviced, core, handler.function, returned,
                                     static_cast<unsigned long long>(halves[0]), static_cast<unsigned long long>(halves[1]));
                    }
                }
            }
        }

        uint32_t executeGuestFunctionWithBudget(uint32_t address,
                                                uint32_t a0,
                                                uint32_t a1,
                                                uint32_t a2,
                                                uint32_t a3,
                                                uint32_t gp,
                                                uint32_t instructionBudget) override
        {
            return callFunction(address, a0, a1, a2, a3, gp, instructionBudget);
        }

        // Not that good to use exception handling for control flow but will do for now
        void servicePendingDmaInterrupts()
        {
            if (servicingDmaInterrupts || pendingDmaInterrupts.empty())
                return;

            servicingDmaInterrupts = true;

            std::vector<int> completed;
            for (auto it = pendingDmaInterrupts.begin(); it != pendingDmaInterrupts.end();)
            {
                if (it->second > totalCycles)
                {
                    ++it;
                    continue;
                }
                completed.push_back(it->first);
                it = pendingDmaInterrupts.erase(it);
            }
            try
            {
                for (const int irq : completed)
                    (void)intrman.dispatchInterrupt(irq, *this);
            }
            catch (...)
            {
                servicingDmaInterrupts = false;
                throw;
            }
            servicingDmaInterrupts = false;
        }

        void servicePendingGuestCallbacks()
        {
            if (servicingGuestCallbacks || pendingGuestCallbacks.empty())
                return;

            std::vector<ScheduledGuestCallback> callbacks;
            for (auto it = pendingGuestCallbacks.begin(); it != pendingGuestCallbacks.end();)
            {
                if (it->first > totalCycles)
                    break;
                callbacks.push_back(it->second);
                it = pendingGuestCallbacks.erase(it);
            }
            if (callbacks.empty())
                return;

            servicingGuestCallbacks = true;
            try
            {
                for (const ScheduledGuestCallback &callback : callbacks)
                {
                    if (callback.function != 0u)
                    {
                        (void)callFunction(callback.function,
                                           callback.argument,
                                           0u,
                                           0u,
                                           0u,
                                           callback.gp,
                                           100000u);
                    }
                }
            }
            catch (...)
            {
                servicingGuestCallbacks = false;
                throw;
            }
            servicingGuestCallbacks = false;
        }

        bool dispatchUsbGun(uint16_t ordinal, CpuState &cpu)
        {
            // on by default since 2026-11-27 (the user); TC3_GUNCON=0: no gun, the game's own controller support
            static const bool enabled = [] { const char *v = std::getenv("TC3_GUNCON"); return !(v && v[0] == '0'); }();
            if (!enabled)
                return false;
            usbGun.on = true;
            const uint32_t a0 = cpu.gpr[4], a1 = cpu.gpr[5], a2 = cpu.gpr[6], a3 = cpu.gpr[7];
            const auto say = [&](const char *what, uint32_t x = 0u, uint32_t y = 0u, uint32_t z = 0u)
            {
                if (usbGun.logged++ < 40u)
                {
                    std::fprintf(stderr, "[tc3:guncon] %s %x %x %x\n", what, x, y, z);
                    std::fflush(stderr);
                }
            };
            const auto say2 = [&](const char *what, uint32_t x = 0u, uint32_t y = 0u, uint32_t z = 0u)
            {
                static uint32_t logged2 = 0u;   // TEST: the second gun's own lines
                if (logged2++ < 30u)
                {
                    std::fprintf(stderr, "[tc3:guncon] %s %x %x %x\n", what, x, y, z);
                    std::fflush(stderr);
                }
            };
            switch (ordinal)
            {
            case 4: // sceUsbdRegisterLdd(ops): next, prev, name, probe, connect, disconnect, 5 reserved words, gp
            {
                usbGun.ops = a0;
                usbGun.gp = memory.read32(a0 + 0x2Cu);
                if (usbGun.descriptors == 0u)
                {
                    static const uint8_t descriptors[] = {
                        0x12, 0x01, 0x00, 0x01, 0xFF, 0x00, 0x00, 0x08, 0x9A, 0x0B, 0x6A, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, // device
                        0x09, 0x02, 0x19, 0x00, 0x01, 0x01, 0x00, 0x80, 0x19,                                                   // configuration
                        0x09, 0x04, 0x00, 0x00, 0x01, 0xFF, 0x6A, 0x00, 0x00,                                                   // interface
                        0x07, 0x05, 0x81, 0x03, 0x08, 0x00, 0x08};                                                              // endpoint 1 in, interrupt
                    usbGun.descriptors = memory.allocate(64u, 16u);
                    for (uint32_t i = 0; i < sizeof(descriptors); ++i)
                        memory.write8(usbGun.descriptors + i, descriptors[i]);
                    usbGun.descriptorsEnd = usbGun.descriptors + static_cast<uint32_t>(sizeof(descriptors));
                }
                pendingUsbCalls.emplace(totalCycles + kIopClockHz / 100u, UsbCall{memory.read32(a0 + 0x0Cu), kUsbGunDevice, 0u, 0u, 1});
                say("driver registered, probe/connect", memory.read32(a0 + 0x0Cu), memory.read32(a0 + 0x10u), usbGun.gp);
                cpu.gpr[2] = 0u;
                return true;
            }
            case 6: // sceUsbdScanStaticDescriptor(device, after, type): the next descriptor of that type
            {
                uint32_t at = a1 ? a1 + memory.read8(a1) : usbGun.descriptors;
                uint32_t found = 0u;
                while (usbGun.descriptors && at + 2u <= usbGun.descriptorsEnd && memory.read8(at) != 0u)
                {
                    if (memory.read8(at + 1u) == (a2 & 0xFFu))
                    {
                        found = at;
                        break;
                    }
                    at += memory.read8(at);
                }
                cpu.gpr[2] = found;
                return true;
            }
            case 7: // sceUsbdSetPrivateData(device, data)
                (a0 == kUsbGun2Device ? usbGun.second.privateData : usbGun.privateData) = a1;
                cpu.gpr[2] = 0u;
                return true;
            case 8: // sceUsbdGetPrivateData(device)
                cpu.gpr[2] = a0 == kUsbGun2Device ? usbGun.second.privateData : usbGun.privateData;
                return true;
            case 9:  // sceUsbdOpenPipe(device, endpoint descriptor or 0 for the control pipe)
            case 12: // sceUsbdOpenPipeAligned
                if (a0 == kUsbGun2Device)
                {
                    say2("second gun: pipe opened", a0, a1);
                    cpu.gpr[2] = a1 ? kUsbGun2InterruptPipe : kUsbGun2ControlPipe;
                    return true;
                }
                cpu.gpr[2] = a1 ? kUsbGunInterruptPipe : kUsbGunControlPipe;
                return true;
            case 11: // sceUsbdTransferPipe(pipe, data, length, setup, done, argument)
            {
                const uint32_t done = memory.read32(cpu.gpr[29] + 16u), argument = memory.read32(cpu.gpr[29] + 20u);
                if (a0 == kUsbGun2InterruptPipe)
                {
                    // TEST: the second gun's report from a script, on gun 1's read count as its clock.
                    struct Aim2 { uint64_t first; double u, v; };
                    struct Press2 { uint64_t first, reads; unsigned mask; };
                    static const auto aims = [] {
                        std::vector<Aim2> list;
                        if (const char *v = std::getenv("TC3_GUNCON2_AIM"))
                            for (const char *p = v; *p;)
                            {
                                unsigned long long a = 0; double x = 0, y = 0; int used = 0;
                                if (std::sscanf(p, "%llu:%lf:%lf%n", &a, &x, &y, &used) != 3)
                                    break;
                                list.push_back(Aim2{a, x, y});
                                p += used;
                                if (*p == ';')
                                    ++p;
                            }
                        return list;
                    }();
                    static const auto presses2 = [] {
                        std::vector<Press2> list;
                        if (const char *v = std::getenv("TC3_GUNCON2_PRESS"))
                            for (const char *p = v; *p;)
                            {
                                unsigned long long a = 0, n = 0; unsigned m = 0; int used = 0;
                                if (std::sscanf(p, "%llu:%llu:%x%n", &a, &n, &m, &used) != 3)
                                    break;
                                list.push_back(Press2{a, n, m});
                                p += used;
                                if (*p == ';')
                                    ++p;
                            }
                        return list;
                    }();
                    const uint64_t clock = usbGun.interruptReads;
                    static const bool scripted = [] { const char *v = std::getenv("TC3_GUNCON2"); return v && *v; }();
                    uint8_t report[6] = {0xFF, 0xFF, 0x86, 0x01, 0x9A, 0x00}; // nothing pressed, the screen's centre
                    if (scripted)
                    {
                        double u = 0.5, v = 0.5;
                        for (const Aim2 &aim : aims)
                            if (clock >= aim.first)
                            {
                                u = aim.u;
                                v = aim.v;
                            }
                        int32_t sx = 0, sy = 0; // (0, 0): no light, pointing away
                        if (u >= 0.0 && v >= 0.0)
                        {
                            sx = static_cast<int32_t>(std::lround((u * 640.0 - 320.0) * 0.9025 + 390.0));
                            sy = static_cast<int32_t>(std::lround((v * 240.0 - 120.0) * 0.975 + 154.0));
                        }
                        report[2] = static_cast<uint8_t>(sx); report[3] = static_cast<uint8_t>(sx >> 8);
                        report[4] = static_cast<uint8_t>(sy); report[5] = static_cast<uint8_t>(sy >> 8);
                        for (const Press2 &press : presses2)
                            if (press.reads && clock >= press.first && clock < press.first + press.reads)
                            {
                                report[0] &= static_cast<uint8_t>(~press.mask);
                                report[1] &= static_cast<uint8_t>(~(press.mask >> 8));
                            }
                    }
                    else
                        (void)host.gunconReport2(report);
                    {
                        // as the first gun: the offsets the game sent this gun come off; (0, 0) stays "no light"
                        int32_t x = static_cast<int16_t>(report[2] | report[3] << 8), y = static_cast<int16_t>(report[4] | report[5] << 8);
                        if (x != 0 || y != 0)
                        {
                            const bool progressive = (usbGun.second.parameterMode & 0x100u) != 0u;
                            x -= progressive ? usbGun.second.parameterX / 2 : usbGun.second.parameterX;
                            y -= progressive ? usbGun.second.parameterY / 2 : usbGun.second.parameterY;
                            report[2] = static_cast<uint8_t>(x); report[3] = static_cast<uint8_t>(x >> 8);
                            report[4] = static_cast<uint8_t>(y); report[5] = static_cast<uint8_t>(y >> 8);
                        }
                    }
                    for (uint32_t i = 0; i < 6u && i < a2; ++i)
                        memory.write8(a1 + i, report[i]);
                    if (usbGun.second.interruptReads++ < 2u)
                        say2("second gun: report read", a1, a2, done);
                    if (done)
                        pendingUsbCalls.emplace(totalCycles + kIopClockHz * 8u / 1000u,
                                                UsbCall{done, 0u, std::min<uint32_t>(a2, 6u), argument, 0, kUsbGun2Device});
                }
                else if (a0 == kUsbGun2ControlPipe)
                {
                    if (a3)
                        say2("second gun: control request", memory.read32(a3), memory.read32(a3 + 4u), a2);
                    if (a3 && a1 && a2 >= 6u && (memory.read8(a3) & 0x80u) == 0u)
                    {
                        usbGun.second.parameterX = static_cast<int16_t>(memory.read8(a1) | memory.read8(a1 + 1u) << 8);
                        usbGun.second.parameterY = static_cast<int16_t>(memory.read8(a1 + 2u) | memory.read8(a1 + 3u) << 8);
                        usbGun.second.parameterMode = static_cast<uint16_t>(memory.read8(a1 + 4u) | memory.read8(a1 + 5u) << 8);
                        std::fprintf(stderr, "[tc3:guncon] gun 2 offsets now x %d y %d mode %x\n", usbGun.second.parameterX, usbGun.second.parameterY,
                                     usbGun.second.parameterMode);
                        std::fflush(stderr);
                    }
                    if (done)
                        pendingUsbCalls.emplace(totalCycles + kIopClockHz / 1000u, UsbCall{done, 0u, a2, argument, 0, kUsbGun2Device});
                }
                else if (a0 == kUsbGunInterruptPipe)
                {
                    uint8_t report[6] = {0xFF, 0xFF, 0x86, 0x01, 0x9A, 0x00}; // nothing pressed, X 390, Y 154 (screen centre)
                    (void)host.gunconReport(report);
                    {
                        // The gun subtracts the offsets the game sent it (half of them with the progressive flag
                        // 0x100 set), as PCSX2's GunCon2State::CalculatePosition does; (0, 0) means "no light" and
                        // stays as it is.
                        int32_t x = static_cast<int16_t>(report[2] | report[3] << 8), y = static_cast<int16_t>(report[4] | report[5] << 8);
                        if (x != 0 || y != 0)
                        {
                            const bool progressive = (usbGun.parameterMode & 0x100u) != 0u;
                            x -= progressive ? usbGun.parameterX / 2 : usbGun.parameterX;
                            y -= progressive ? usbGun.parameterY / 2 : usbGun.parameterY;
                            report[2] = static_cast<uint8_t>(x); report[3] = static_cast<uint8_t>(x >> 8);
                            report[4] = static_cast<uint8_t>(y); report[5] = static_cast<uint8_t>(y >> 8);
                        }
                    }
                    // Diagnostic: TC3_GUNCON_CALIB=<first read>:<period>:<count> fires calibration shots (reads are 125 a
                    // second). A calibration shot is what PCSX2's guncon2.cpp does for the Time Crisis games: the
                    // trigger held for 12 reports at the aim position, the last 5 of them reporting (0, 0), which is
                    // what a real gun reports during the black frame the game shows after the trigger is pulled.
                    static const auto calib = [] { struct { uint64_t first = 0, period = 0, count = 0; } c; if (const char *v = std::getenv("TC3_GUNCON_CALIB")) { unsigned long long a = 0, b = 0, n = 0; if (std::sscanf(v, "%llu:%llu:%llu", &a, &b, &n) == 3) { c.first = a; c.period = b; c.count = n; } } return c; }();
                    if (calib.count && calib.period >= 12u && usbGun.interruptReads >= calib.first)
                    {
                        const uint64_t since = usbGun.interruptReads - calib.first;
                        if (since / calib.period < calib.count && since % calib.period < 12u)
                        {
                            report[1] &= static_cast<uint8_t>(~0x20u); // trigger: bit 13, active low
                            if (since % calib.period >= 7u)
                                report[2] = report[3] = report[4] = report[5] = 0u;
                        }
                    }
                    // Diagnostic: TC3_GUNCON_PRESS=<first read>:<reads>:<hex mask> holds those report bits down (active
                    // low): 8 = A, 4 = B, 2 = C, 2000 = trigger, 8000 = Start, 4000 = Select.
                    // [tc2-recomp] Several presses: entries separated by ';' (for walking menus in a background run).
                    struct Press { uint64_t first = 0, reads = 0; unsigned mask = 0; };
                    static const auto presses = [] {
                        std::vector<Press> list;
                        if (const char *v = std::getenv("TC3_GUNCON_PRESS"))
                        {
                            for (const char *p = v; *p;)
                            {
                                unsigned long long a = 0, n = 0; unsigned m = 0; int used = 0;
                                if (std::sscanf(p, "%llu:%llu:%x%n", &a, &n, &m, &used) != 3)
                                    break;
                                list.push_back(Press{a, n, m});
                                p += used;
                                if (*p == ';')
                                    ++p;
                            }
                        }
                        return list;
                    }();
                    for (const Press &press : presses)
                    {
                        if (press.reads && usbGun.interruptReads >= press.first && usbGun.interruptReads < press.first + press.reads)
                        {
                            report[0] &= static_cast<uint8_t>(~press.mask);
                            report[1] &= static_cast<uint8_t>(~(press.mask >> 8));
                        }
                    }
                    g_tc2GunButtons.store(static_cast<uint16_t>(report[0] | (report[1] << 8)), std::memory_order_relaxed);
                    for (uint32_t i = 0; i < 6u && i < a2; ++i)
                        memory.write8(a1 + i, report[i]);
                    if (usbGun.interruptReads++ < 2u)
                        say("report read", a1, a2, done);
                    {   // The second gun: plugged in (the driver's probe, then its connect) or unplugged (its disconnect)
                        // when what the game side wants changes; in tests at the reads the switches give.
                        static const long long plugAt = [] { const char *v = std::getenv("TC3_GUNCON2"); return v && *v ? std::atoll(v) : -1ll; }();
                        static const long long unplugAt = [] { const char *v = std::getenv("TC3_GUNCON2_UNPLUG"); return v && *v ? std::atoll(v) : -1ll; }();
                        const uint64_t reads = usbGun.interruptReads;
                        const bool wanted = plugAt >= 0 ? reads >= static_cast<uint64_t>(plugAt) && !(unplugAt >= 0 && reads >= static_cast<uint64_t>(unplugAt))
                                                        : host.gunconSecond();
                        if (usbGun.ops && wanted != usbGun.second.attached)
                        {
                            const bool plug = wanted;
                            // The record is cleared when the gun is plugged in, not when it is pulled out: the driver's
                            // disconnect runs a millisecond later and asks for the gun's private data (its own unit). With
                            // that already zero it dropped unit 0, player 1's gun, and the game fell back to the pad
                            // (Time Crisis 3, 2026-11-28: player 2 removed in the Quick Menu).
                            if (plug)
                                usbGun.second = UsbGun::Second{};
                            usbGun.second.attached = plug;
                            std::fprintf(stderr, "[tc3:guncon] second gun %s at gun 1 read %llu\n", plug ? "plugged in" : "unplugged",
                                         static_cast<unsigned long long>(reads));
                            std::fflush(stderr);
                            pendingUsbCalls.emplace(totalCycles + kIopClockHz / 1000u,
                                                    UsbCall{memory.read32(usbGun.ops + (plug ? 0x0Cu : 0x14u)), kUsbGun2Device, 0u, 0u, plug ? 1 : 3});
                        }
                    }
                    if (done)
                        pendingUsbCalls.emplace(totalCycles + kIopClockHz * 8u / 1000u, UsbCall{done, 0u, std::min<uint32_t>(a2, 6u), argument, 0});
                }
                else
                {
                    if (a3)
                        say("control request", memory.read32(a3), memory.read32(a3 + 4u), a2);
                    if (a3 && a1 && a2 >= 6u && (memory.read8(a3) & 0x80u) == 0u)
                    {
                        uint8_t parameters[6];
                        for (uint32_t i = 0; i < 6u; ++i)
                            parameters[i] = memory.read8(a1 + i);
                        host.gunconParameters(parameters);
                        const int16_t beforeX = usbGun.parameterX, beforeY = usbGun.parameterY;
                        const uint16_t beforeMode = usbGun.parameterMode;
                        usbGun.parameterX = static_cast<int16_t>(parameters[0] | parameters[1] << 8);
                        usbGun.parameterY = static_cast<int16_t>(parameters[2] | parameters[3] << 8);
                        usbGun.parameterMode = static_cast<uint16_t>(parameters[4] | parameters[5] << 8);
                        if (usbGun.parameterX != beforeX || usbGun.parameterY != beforeY || usbGun.parameterMode != beforeMode)
                        {   // every change, whatever the log's line limit: the offsets decide where the gun aims
                            std::fprintf(stderr, "[tc3:guncon] gun 1 offsets now x %d y %d mode %x\n", usbGun.parameterX, usbGun.parameterY, usbGun.parameterMode);
                            std::fflush(stderr);
                        }
                        say("parameters x y mode", static_cast<uint32_t>(parameters[0] | parameters[1] << 8), static_cast<uint32_t>(parameters[2] | parameters[3] << 8),
                            static_cast<uint32_t>(parameters[4] | parameters[5] << 8));
                    }
                    if (done)
                        pendingUsbCalls.emplace(totalCycles + kIopClockHz / 1000u, UsbCall{done, 0u, a2, argument, 0});
                }
                cpu.gpr[2] = 0u;
                return true;
            }
            case 13: // sceUsbdGetDeviceLocation(device, path[7]): port 1 of the root hub
            {
                // TC3_GUNCON_PORT=<n> (default 2): the root-hub port the gun is on. The game takes the player slot
                // from the first byte of the location (FUN_00128780: location[0] & 1): port 2 is player 1, port 1
                // player 2.
                static const uint8_t port = [] { const char *v = std::getenv("TC3_GUNCON_PORT"); return static_cast<uint8_t>(v ? std::atoi(v) : 2); }();
                memory.write8(a1, a0 == kUsbGun2Device ? static_cast<uint8_t>(3u - port) : port);   // the second gun: the other port
                for (uint32_t i = 1; i < 7u; ++i)
                    memory.write8(a1 + i, 0u);
                cpu.gpr[2] = 0u;
                return true;
            }
            default:
                say("other usbd call", ordinal, a0, a1);
                cpu.gpr[2] = 0u;
                return true;
            }
        }

        void servicePendingUsbCalls()
        {
            if (servicingUsbCalls || pendingUsbCalls.empty() || pendingUsbCalls.begin()->first > totalCycles)
                return;
            std::vector<UsbCall> calls;
            for (auto it = pendingUsbCalls.begin(); it != pendingUsbCalls.end() && it->first <= totalCycles;)
            {
                calls.push_back(it->second);
                it = pendingUsbCalls.erase(it);
            }
            servicingUsbCalls = true;
            try
            {
                for (const UsbCall &call : calls)
                {
                    if (call.function == 0u)
                        continue;
                    if (call.kind == 0 && call.device == kUsbGun2Device && !usbGun.second.attached)
                        continue; // a transfer of the second gun, unplugged since
                    const uint32_t result = callFunction(call.function, call.a0, call.a1, call.a2, 0u, usbGun.gp, 100000u);
                    if (call.kind == 1)
                    {
                        std::fprintf(stderr, "[tc3:guncon] probe (device %u) -> %u\n", call.a0, result);
                        if (result != 0u)
                            pendingUsbCalls.emplace(totalCycles + kIopClockHz / 1000u, UsbCall{memory.read32(usbGun.ops + 0x10u), call.a0, 0u, 0u, 2});
                    }
                    else if (call.kind == 2)
                        std::fprintf(stderr, "[tc3:guncon] connect (device %u) -> %d\n", call.a0, static_cast<int32_t>(result));
                    else if (call.kind == 3)
                        std::fprintf(stderr, "[tc3:guncon] disconnect (device %u) -> %d\n", call.a0, static_cast<int32_t>(result));
                    if (call.kind != 0)
                        std::fflush(stderr);
                }
            }
            catch (...)
            {
                servicingUsbCalls = false;
                throw;
            }
            servicingUsbCalls = false;
        }

        void runCycles(uint64_t cycles) noexcept
        {
            // [tc2-recomp] 2026-11-18: the EE hands the IOP its cycles in small pieces, 1.8-2.6 million a second in
            // play, and the IOP is nearly always idle then: every piece serviced the DMA, callback, USB and timer
            // queues and asked the scheduler, about 6% of the game's thread. After a pass with no thread ready,
            // idleSkipUntil holds the earliest cycle anything is due (a delayed thread, a DMA completion, a guest
            // callback, a USB call, a timer); a later call that ends before it only moves the clock, which is all
            // the loop would do. Anything from the EE side (every IopEmulator call but runEeCycles) and every pass
            // that runs a thread clears it. TC2_IOP_IDLE_SKIP=0: off; TC2_IOP_IDLE_SKIP_VERIFY=1: the loop runs
            // anyway where it would skip, and is checked to have done nothing but move the clock.
            // [cz-recomp] TC3_IOP_THREADS=1: the IOP's threads every 5 s of IOP time (36.864 MHz)
            static const bool dumpThreads = [] { const char *v = std::getenv("TC3_IOP_THREADS"); return v && v[0] == '1'; }();
            static uint64_t nextDump = 0;
            if (dumpThreads && totalCycles >= nextDump)
            {
                nextDump = totalCycles + 5ull * 36864000ull;
                kernel.tc3DumpThreads(totalCycles);
            }
            serviceSdTransInterrupts(); // [cz-recomp] before the idle skip: a handler wakes a thread
            static const bool skipOn = [] { const char *v = std::getenv("TC2_IOP_IDLE_SKIP"); return !(v && v[0] == '0'); }();
            static const bool skipVerify = [] { const char *v = std::getenv("TC2_IOP_IDLE_SKIP_VERIFY"); return v && v[0] == '1'; }();
            const bool wouldSkip = skipOn && totalCycles + cycles < idleSkipUntil;
            if (wouldSkip && !skipVerify)
            {
                totalCycles += cycles;
                return;
            }
            const uint64_t checkInstructions = totalInstructions;
            const size_t checkDma = pendingDmaInterrupts.size(), checkCallbacks = pendingGuestCallbacks.size(), checkUsb = pendingUsbCalls.size();
            try
            {
                const uint64_t target = totalCycles + cycles;
                while (totalCycles < target)
                {
                    servicePendingDmaInterrupts();
                    servicePendingGuestCallbacks();
                    servicePendingUsbCalls();
                    timrman.serviceDue(totalCycles, *this);
                    uint64_t nextWake=UINT64_MAX; // (was target: the full wake is kept for idleSkipUntil, then capped below)
                    IopThread *next = kernel.beginNextReady(totalCycles,&nextWake);
                    if (!next)
                    {
                        // Earliest delayed-thread wake was collected while selecting the runnable thread.
                        for (const auto &[irq, completionCycle] : pendingDmaInterrupts)
                            nextWake = std::min(nextWake, completionCycle);
                        if (!pendingGuestCallbacks.empty())
                            nextWake = std::min(nextWake, pendingGuestCallbacks.begin()->first);
                        if (!pendingUsbCalls.empty())
                            nextWake = std::min(nextWake, pendingUsbCalls.begin()->first);
                        nextWake = timrman.nextEventCycle(nextWake);
                        idleSkipUntil = nextWake;
                        totalCycles = std::max(totalCycles + 1u, std::min(target, nextWake));
                        continue;
                    }
                    idleSkipUntil = 0;
                    const uint64_t before = totalCycles;
                    runCpu(next->cpu, static_cast<uint32_t>(std::min<uint64_t>(kDefaultSlice, target - totalCycles)));
                    kernel.endTimeslice(*next, kThreadReturnSentinel);
                    if (totalCycles == before)
                        ++totalCycles;
                }
            }
            catch (...)
            {
                // Runtime scheduling must never throw through EeScheduler::accountCycles().
            }
            if (wouldSkip)
            {
                static uint64_t checks = 0, differed = 0;
                ++checks;
                if (totalInstructions != checkInstructions || pendingDmaInterrupts.size() != checkDma ||
                    pendingGuestCallbacks.size() != checkCallbacks || pendingUsbCalls.size() != checkUsb)
                {
                    if (++differed <= 20u)
                        std::fprintf(stderr, "[tc2:iop-idle-skip] DIFFERS: a skipped piece ran %llu instructions, queues %zu/%zu %zu/%zu %zu/%zu\n",
                                     static_cast<unsigned long long>(totalInstructions - checkInstructions), checkDma, pendingDmaInterrupts.size(),
                                     checkCallbacks, pendingGuestCallbacks.size(), checkUsb, pendingUsbCalls.size());
                }
                if ((checks & 0xFFFFFu) == 0u)
                    std::fprintf(stderr, "[tc2:iop-idle-skip] verify: %llu pieces that would be skipped, %llu did more than move the clock\n",
                                 static_cast<unsigned long long>(checks), static_cast<unsigned long long>(differed));
            }
        }

        ModuleLoadResult loadImage(std::string path, std::span<const uint8_t> image, const void *arguments, uint32_t argumentSize)
        {
            ModuleLoadResult result{true, -1, -1};
            const IopImageLoadResult loaded = IopModuleLoader::load(image, memory, moduleCursor);
            moduleCursor = loaded.nextModuleCursor;
            if (!loaded)
            {
                if (loaded.error == IopImageLoadError::InvalidElf)
                    log(LogLevel::Error, "[IOP] rejected invalid/non-MIPS IRX ELF");
                else if (loaded.error == IopImageLoadError::ArenaExhausted)
                    log(LogLevel::Error, "[IOP] module arena exhausted");
                return result;
            }
            if (!loaded.relocationsComplete)
                log(LogLevel::Warning, "[IOP] one or more IRX relocations were unsupported");

            Module module;
            module.id = nextModuleId++;
            module.path = std::move(path);
            const size_t slash = module.path.find_last_of("/\\:");
            module.name = slash == std::string::npos ? module.path : module.path.substr(slash + 1u);
            module.base = loaded.base;
            module.size = loaded.size;
            module.entry = loaded.entry;
            module.gp = loaded.gp;

            uint32_t args = 0u;
            if (arguments && argumentSize)
            {
                args = allocate(argumentSize + 1u, 16u);
                if (args)
                {
                    writeRam(args, arguments, argumentSize);
                    write8(args + argumentSize, 0u);
                }
            }
            const uint32_t startResult = callFunction(module.entry, argumentSize, args, 0u, 0u, module.gp);
            if (args)
                freeAllocation(args);
            module.resident = startResult == 0u || startResult == 2u;
            result.moduleId = module.id;
            result.startResult = static_cast<int32_t>(startResult);
            modules[module.id] = std::move(module);

            std::ostringstream out;
            out << "[IOP] loaded IRX id=" << result.moduleId
                << " entry=0x" << std::hex << modules[result.moduleId].entry
                << " base=0x" << modules[result.moduleId].base
                << " start=" << std::dec << result.startResult;
            log(LogLevel::Info, out.str());
            return result;
        }

        ModuleLoadResult loadModule(std::string_view path, const void *arguments, uint32_t argumentSize)
        {
            std::vector<uint8_t> image;
            if (!IopModuleLoader::readWholeHostFile(host, path, image))
            {
                log(LogLevel::Warning, std::string("[IOP] failed to open IRX '") + std::string(path) + "'");
                return {true, -1, -1};
            }
            return loadImage(std::string(path), image, arguments, argumentSize);
        }

        ModuleLoadResult loadModuleBuffer(uint32_t guestAddress, const void *arguments, uint32_t argumentSize)
        {
            std::vector<uint8_t> image;
            if (!IopModuleLoader::readElfFromGuest(host, guestAddress, image))
                return {true, -1, -1};
            std::ostringstream tag;
            tag << "buffer@0x" << std::hex << guestAddress;
            return loadImage(tag.str(), image, arguments, argumentSize);
        }

        bool stopModule(int32_t moduleId, int32_t *result)
        {
            auto it = modules.find(moduleId);
            if (it == modules.end())
                return false;
            // A removable IRX normally exposes a stop entry through module metadata. We do not guess it; terminate owned execution and release the image cleanly.
            kernel.terminateThreadsInRange(it->second.base, it->second.size);
            rpc.removeServersInRange(it->second.base, it->second.size);
            imports.eraseRange(it->second.base, it->second.size);
            modules.erase(it);
            kernel.cleanupDeadThreads();
            if (result)
                *result = 0;
            return true;
        }

        IopHost &host;
        IopMemory memory;
        IopSysmem sysmem;
        IopKernel kernel;
        IopCdvd cdvd;
        IopVblank vblank;
        IopRpcBridge rpc;
        IopSysclib sysclib;
        IopStdio stdio;
        IopHeaplib heaplib;
        IopIntrman intrman;
        IopTimrman timrman;
        IopIoman ioman;
        IopCpuCore cpuCore;
        IopImportRegistry imports;
        IopLoadcore loadcore;
        std::map<int, Module> modules;
        uint64_t idleSkipUntil = 0; // [tc2-recomp] see runCycles
        uint64_t sdTransEnd[2] = {0, 0}; // [cz-recomp] when each core's last sceSdVoiceTrans would end on the console
        // [cz-recomp] a module's sceSdSetTransIntrHandler per core, and how many of the host's block-stream half
        // interrupts (IopHost::libsdTransInterrupts) it has been called for
        struct SdTransHandler
        {
            uint32_t function = 0, argument = 0, gp = 0, serviced = 0;
            uint32_t base = 0, size = 0; // the stream's ring (for the trace)
        };
        SdTransHandler sdTransHandler[2];
        std::map<int, uint64_t> pendingDmaInterrupts;
        std::multimap<uint64_t, ScheduledGuestCallback> pendingGuestCallbacks;
        std::multimap<uint64_t, UsbCall> pendingUsbCalls;
        UsbGun usbGun;
        bool servicingUsbCalls = false;
        uint32_t nextModuleId = 1;
        uint32_t moduleCursor = kModuleLoadBase;
        uint64_t totalCycles = 0;
        uint64_t totalInstructions = 0;
        uint64_t eeCycleCarry = 0;
        CpuState *activeCpu = nullptr;
        std::string lastError;
        bool servicingDmaInterrupts = false;
        bool servicingGuestCallbacks = false;
        uint32_t callDepth = 0u;
        GuestCallback secrMcCommandHandler;
        GuestCallback secrMcDevIdHandler;
        GuestCallback checkKelfPathCallback;
    };

    IopEmulator::IopEmulator(IopHost &host)
        : m_impl(std::make_unique<Impl>(host))
    {
    }

    IopEmulator::~IopEmulator() = default;

    void IopEmulator::reset()
    {
        m_impl->idleSkipUntil = 0; // [tc2-recomp] the EE side may have changed what the IOP waits for
        m_impl->reset();
    }

    ModuleLoadResult IopEmulator::loadModule(std::string_view path, const void *arguments, uint32_t argumentSize)
    {
        m_impl->idleSkipUntil = 0; // [tc2-recomp] the EE side may have changed what the IOP waits for
        return m_impl->loadModule(path, arguments, argumentSize);
    }

    ModuleLoadResult IopEmulator::loadModuleBuffer(uint32_t guestAddress, const void *arguments, uint32_t argumentSize)
    {
        m_impl->idleSkipUntil = 0; // [tc2-recomp] the EE side may have changed what the IOP waits for
        return m_impl->loadModuleBuffer(guestAddress, arguments, argumentSize);
    }

    bool IopEmulator::stopModule(int32_t moduleId, int32_t *result)
    {
        m_impl->idleSkipUntil = 0; // [tc2-recomp] the EE side may have changed what the IOP waits for
        return m_impl->stopModule(moduleId, result);
    }

    void IopEmulator::runEeCycles(uint64_t eeCycles) noexcept
    {
        const uint64_t total = m_impl->eeCycleCarry + eeCycles;
        const uint64_t iopCycles = total / 8u;
        m_impl->eeCycleCarry = total % 8u;
        if (iopCycles)
            m_impl->runCycles(iopCycles);
    }

    RpcResult IopEmulator::handleRpc(const RpcRequest &request)
    {
        m_impl->idleSkipUntil = 0; // [tc2-recomp] the EE side may have changed what the IOP waits for
        return m_impl->rpc.handleRpc(request, *m_impl);
    }

    bool IopEmulator::deliverEeCommand(uint32_t commandId, const void *packet, size_t packetSize)
    {
        m_impl->idleSkipUntil = 0; // [tc2-recomp] the EE side may have changed what the IOP waits for
        return m_impl->rpc.deliverEeCommand(commandId, packet, packetSize, *m_impl);
    }

    bool IopEmulator::hasRpcServer(uint32_t sid) const noexcept
    {
        return m_impl->rpc.hasServer(sid);
    }

    void IopEmulator::onSifTransfer(const SifTransfer &transfer)
    {
        m_impl->idleSkipUntil = 0; // [tc2-recomp] the EE side may have changed what the IOP waits for
        m_impl->rpc.onSifTransfer(transfer);
    }

    uint32_t IopEmulator::allocateMemory(uint32_t size, uint32_t alignment)
    {
        m_impl->idleSkipUntil = 0; // [tc2-recomp] the EE side may have changed what the IOP waits for
        return m_impl->memory.allocate(size, alignment);
    }

    bool IopEmulator::freeMemory(uint32_t address)
    {
        m_impl->idleSkipUntil = 0; // [tc2-recomp] the EE side may have changed what the IOP waits for
        return m_impl->memory.freeAllocation(address);
    }

    bool IopEmulator::readMemory(uint32_t address, void *destination, size_t size) const
    {
        return isMemoryRange(address, size) &&
               m_impl->memory.readRam(address, destination, size);
    }

    bool IopEmulator::writeMemory(uint32_t address, const void *source, size_t size)
    {
        m_impl->idleSkipUntil = 0; // [tc2-recomp] the EE side may have changed what the IOP waits for
        return isMemoryRange(address, size) &&
               m_impl->memory.writeRam(address, source, size);
    }

    bool IopEmulator::zeroMemory(uint32_t address, size_t size)
    {
        m_impl->idleSkipUntil = 0; // [tc2-recomp] the EE side may have changed what the IOP waits for
        return isMemoryRange(address, size) &&
               m_impl->memory.zeroRam(address, size);
    }

    bool IopEmulator::isMemoryRange(uint32_t address, size_t size) const
    {
        const bool physicalSegment = address < IopMemory::RamSize;
        const bool cachedSegment = address >= 0x80000000u && address < 0x80200000u;
        const bool uncachedSegment = address >= 0xA0000000u && address < 0xA0200000u;
        if (!physicalSegment && !cachedSegment && !uncachedSegment)
            return false;
        const uint32_t physical = IopMemory::physicalAddress(address);
        return physical <= IopMemory::RamSize && size <= IopMemory::RamSize - physical;
    }

    uint64_t IopEmulator::cycles() const noexcept
    {
        return m_impl->totalCycles;
    }

    uint64_t IopEmulator::instructions() const noexcept
    {
        return m_impl->totalInstructions;
    }

    uint32_t IopEmulator::loadedModuleCount() const noexcept
    {
        return static_cast<uint32_t>(m_impl->modules.size());
    }

    uint32_t IopEmulator::threadCount() const noexcept
    {
        return static_cast<uint32_t>(m_impl->kernel.threadCount());
    }

    uint32_t IopEmulator::rpcServerCount() const noexcept
    {
        return static_cast<uint32_t>(m_impl->rpc.serverCount());
    }

}
