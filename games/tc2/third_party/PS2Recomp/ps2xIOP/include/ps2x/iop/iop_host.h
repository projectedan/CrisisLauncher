#pragma once

#include "ps2x/iop/iop_types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace ps2x::iop
{
    enum class HostPathKind : uint32_t
    {
        ElfDirectory = 0,
        CdRoot = 1,
        CdImage = 2,
        HostRoot = 3,
        MemoryCardRoot = 4,
    };

    enum class LogLevel : uint32_t
    {
        Debug = 0,
        Info = 1,
        Warning = 2,
        Error = 3,
    };

    enum class MemoryCardOperation : uint32_t
    {
        Init,
        GetInfo,
        Open,
        Close,
        Seek,
        Read,
        Write,
        Flush,
        Chdir,
        GetDir,
        SetFileInfo,
        Delete,
        Format,
        Unformat,
        Mkdir,
    };

    struct MemoryCardRequest
    {
        MemoryCardOperation operation = MemoryCardOperation::Init;
        // The fifth argument is carried in $t0 by the EE n32 ABI
        std::array<uint32_t, 5> arguments{};
    };

    class IopHost
    {
    public:
        virtual ~IopHost() = default;

        virtual bool readGuest(uint32_t address, void *destination, size_t size) const = 0;
        virtual bool writeGuest(uint32_t address, const void *source, size_t size) = 0;
        virtual bool zeroGuest(uint32_t address, size_t size) = 0;
        virtual bool normalizeGuestAddress(uint32_t address, uint32_t &normalized) const = 0;

        // IOP RAM is a distinct address space from the EE guest. TODO remove this later
        virtual bool readIopMemory(uint32_t address, void *destination, size_t size) const
        {
            (void)address;
            (void)destination;
            (void)size;
            return false;
        }
        virtual bool writeIopMemory(uint32_t address, const void *source, size_t size)
        {
            (void)address;
            (void)source;
            (void)size;
            return false;
        }
        virtual bool zeroIopMemory(uint32_t address, size_t size)
        {
            (void)address;
            (void)size;
            return false;
        }
        virtual bool normalizeIopAddress(uint32_t address, uint32_t &normalized) const
        {
            (void)address;
            normalized = 0u;
            return false;
        }
        virtual uint32_t allocateIopHandle(IopHandleKind kind) = 0;
        virtual uint32_t allocateGuest(uint32_t size, uint32_t alignment) = 0;
        virtual void freeGuest(uint32_t address) = 0;

        virtual void audioCommand(uint32_t sid, uint32_t function, GuestBuffer send, GuestBuffer receive) = 0;
        // [tc3-recomp] Sectors of a file the EE-side disc layer found with sceCdSearchFile. That layer hands out
        // sector numbers of its own (from 0x100000 up) which the game passes on to IOP modules; Time Crisis 3's
        // music player reads its track by such a number. False = not one of those sectors.
        virtual bool readEeMappedCdSectors(uint32_t lsn, uint32_t sectors, void *destination)
        {
            (void)lsn;
            (void)sectors;
            (void)destination;
            return false;
        }
        // [tc3-recomp] A libsd call made by a module running on the IOP itself (Time Crisis 3's music player,
        // IOCDVD.IRX). args: a0..a3 and the fifth argument from the stack. True = handled, result goes to v0;
        // false = the call runs the guest's own LIBSD as before (whose register writes reach no sound core).
        virtual bool libsdImport(uint32_t ordinal, const uint32_t *args, uint32_t &result)
        {
            (void)ordinal;
            (void)args;
            (void)result;
            return false;
        }

        // [cz-recomp] 2026-11-21: how many halves of the ring a module's sceSdBlockTrans plays (taken by libsdImport)
        // have been played on that core since the transfer started; the IOP calls the module's transfer interrupt
        // handler (sceSdSetTransIntrHandler) once for each, as the console's DMA interrupt does.
        virtual uint32_t libsdTransInterrupts(int core)
        {
            (void)core;
            return 0u;
        }

        virtual std::string hostPath(HostPathKind kind) const = 0;
        virtual std::string translateGuestPath(std::string_view path) const = 0;
        virtual uint64_t openHostFile(std::string_view path) = 0;
        virtual bool hostFileSize(uint64_t handle, uint64_t &size) const = 0;
        virtual bool readHostFile(uint64_t handle,
                                  uint64_t offset,
                                  void *destination,
                                  size_t size,
                                  size_t &bytesRead) = 0;
        virtual void closeHostFile(uint64_t handle) = 0;

        virtual int32_t memoryCard(const MemoryCardRequest &request) = 0;

        virtual bool hasGuestFunction(uint32_t address) const = 0;
        // [tc3-recomp] The pretend GunCon 2 (iop_emulator.cpp): fill the 6-byte report (buttons active low, X, Y)
        // and return true, or leave the default (nothing pressed, screen centre). gunconParameters receives the
        // 6 bytes the game sends the gun (X offset, Y offset, mode).
        virtual bool gunconReport(uint8_t report[6]) { (void)report; return false; }
        // A second gun (two players): gunconSecond says whether one is to be plugged in now (asked at every read of
        // the first gun), gunconReport2 fills its report like gunconReport.
        virtual bool gunconSecond() { return false; }
        virtual bool gunconReport2(uint8_t report[6]) { (void)report; return false; }
        virtual void gunconParameters(const uint8_t parameters[6]) { (void)parameters; }
        virtual bool invokeGuestFunction(uint64_t callToken,
                                         uint32_t address,
                                         uint32_t a0,
                                         uint32_t a1,
                                         uint32_t a2,
                                         uint32_t a3,
                                         uint32_t *resultAddress) = 0;

        // Deliver an IOP -> EE SIF command packet. The default keeps hosts
        // which do not emulate the EE command dispatcher source-compatible.
        virtual bool sendSifCommand(uint32_t commandId,
                                    const void *packet,
                                    size_t packetSize)
        {
            (void)commandId;
            (void)packet;
            (void)packetSize;
            return false;
        }

        // [cz-recomp] 2026-11-20: an IOP module's sceSifCallRpc to a server the game registered on the EE (sid). The
        // data is handed to the server's function on the EE; no reply data comes back to the IOP. The default keeps
        // other hosts source-compatible.
        // [cz-recomp] 2026-11-21: *ticket (if given) names the call for eeRpcDone, 0 if there is nothing to wait for.
        virtual bool callEeRpc(uint32_t sid, uint32_t function, const void *data, size_t size, uint64_t *ticket)
        {
            (void)sid;
            (void)function;
            (void)data;
            (void)size;
            if (ticket)
                *ticket = 0u;
            return false;
        }

        // [cz-recomp] 2026-11-21: whether the call that gave this ticket has finished on the EE (its server function
        // returned). An IOP module's sceSifCheckStatRpc answers "busy" until then, as on the console.
        virtual bool eeRpcDone(uint64_t ticket)
        {
            (void)ticket;
            return true;
        }

        virtual void log(LogLevel level, std::string_view message) = 0;
    };
}
