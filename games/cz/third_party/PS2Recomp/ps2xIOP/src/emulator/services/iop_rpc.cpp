#include "iop_rpc.h"

#include "../core/iop_cpu.h"
#include "../core/iop_kernel.h"
#include "../core/iop_memory.h"
#include "ps2x/iop/iop_host.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <set>
#include <cstring>
#include <limits>
#include <vector>

namespace ps2x::iop::detail
{
    IopRpcBridge::IopRpcBridge(IopHost &host, IopMemory &memory, IopKernel &kernel) noexcept
        : m_host(host), m_memory(memory), m_kernel(kernel)
    {
    }

    void IopRpcBridge::reset()
    {
        m_servers.clear();
        m_eeClients.clear();
        m_cmdHandlers.clear();
        m_cmdReceiveBuffer = 0u;
        m_nextDmaId = 1u;
        m_sifInitialized = false;
    }

    bool IopRpcBridge::dispatchSifManImport(uint16_t ordinal, IopCpuState &cpu)
    {
        const auto setV0 = [&](uint32_t value)
        {
            cpu.gpr[2] = value;
        };
        switch (ordinal)
        {
        case 4: // sceSifDma2Init
        case 5: // sceSifInit
            m_sifInitialized = true;
            setV0(0u);
            return true;
        case 7: // sceSifSetDma
        {
            constexpr uint32_t kDescriptorSize = 16u;
            constexpr uint32_t kMaxDescriptors = 32u;
            const uint32_t descriptorAddress = cpu.gpr[4];
            const uint32_t descriptorCount = cpu.gpr[5];
            if (descriptorAddress == 0u || descriptorCount == 0u || descriptorCount > kMaxDescriptors)
            {
                setV0(0u);
                return true;
            }

            struct PendingTransfer
            {
                uint32_t source = 0u;
                uint32_t destination = 0u;
                uint32_t size = 0u;
            };

            std::array<uint32_t, kMaxDescriptors * 4u> descriptorWords{};
            const size_t descriptorBytes = static_cast<size_t>(descriptorCount) * kDescriptorSize;
            if (!m_memory.readRam(descriptorAddress, descriptorWords.data(), descriptorBytes))
            {
                setV0(0u);
                return true;
            }

            std::array<PendingTransfer, kMaxDescriptors> pending{};
            uint32_t pendingCount = 0u;
            uint32_t largestTransfer = 0u;
            for (uint32_t i = 0u; i < descriptorCount; ++i)
            {
                const uint32_t source = descriptorWords[i * 4u + 0u];
                const uint32_t destination = descriptorWords[i * 4u + 1u];
                const int32_t signedSize = static_cast<int32_t>(descriptorWords[i * 4u + 2u]);
                if (signedSize <= 0)
                    continue;

                const uint32_t size = static_cast<uint32_t>(signedSize);
                if (!m_memory.ownsRamRange(source, size))
                {
                    setV0(0u);
                    return true;
                }
                pending[pendingCount++] = {source, destination, size};
                largestTransfer = std::max(largestTransfer, size);
            }

            // IOP-side sceSifSetDma sends IOP RAM to the EE. Validate all EE
            // destinations before committing any write so a bad chain cannot
            // partially update guest memory, but maybe we could skip this check if we trust the EE-side SIF driver to validate the chain ?!
            // TODO check later
            std::vector<uint8_t> scratch(largestTransfer);
            for (uint32_t i = 0u; i < pendingCount; ++i)
            {
                const PendingTransfer &transfer = pending[i];
                if (!m_host.readGuest(transfer.destination, scratch.data(), transfer.size))
                {
                    setV0(0u);
                    return true;
                }
            }

            for (uint32_t i = 0u; i < pendingCount; ++i)
            {
                const PendingTransfer &transfer = pending[i];
                if (!m_memory.readRam(transfer.source, scratch.data(), transfer.size) || !m_host.writeGuest(transfer.destination, scratch.data(), transfer.size))
                {
                    setV0(0u);
                    return true;
                }
            }

            const uint32_t dmaId = m_nextDmaId++;
            if (m_nextDmaId == 0u || m_nextDmaId > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()))
            {
                m_nextDmaId = 1u;
            }
            setV0(dmaId);
            return true;
        }
        case 8: // sceSifDmaStat
            setV0(0xFFFFFFFFu);
            return true;
        case 29: // sceSifCheckInit
            setV0(m_sifInitialized ? 1u : 0u);
            return true;
        default:
            setV0(0u);
            return true;
        }
    }

    bool IopRpcBridge::dispatchSifCmdImport(uint16_t ordinal, IopCpuState &cpu)
    {
        const auto setV0 = [&](uint32_t value)
        {
            cpu.gpr[2] = value;
        };
        switch (ordinal)
        {
        case 10: // sceSifAddCmdHandler(cid, handler, data)
        {
            // [cz-recomp] 2026-11-20: kept, so a command the EE sends reaches it (deliverEeCommand). Crisis Zone's IOP
            // side answers the game's loader this way; nothing ran the handler and the game waited for ever.
            CmdHandler handler;
            handler.function = cpu.gpr[5];
            handler.data = cpu.gpr[6];
            handler.gp = cpu.gpr[28];
            m_cmdHandlers[cpu.gpr[4]] = handler;
            static std::set<uint32_t> said;
            if (said.insert(cpu.gpr[4]).second)
                std::fprintf(stderr, "[iop-sif] SIF command 0x%x is handled on the IOP by 0x%x\n", cpu.gpr[4], handler.function);
            setV0(0);
            return true;
        }
        case 11: // sceSifRemoveCmdHandler(cid)
            m_cmdHandlers.erase(cpu.gpr[4]);
            setV0(0);
            return true;
        case 4: // InitCmd
        case 5:
        case 6:
        case 7:
        case 8:
        case 9:
        case 14: // InitRpc
            setV0(0);
            return true;
        case 15: // sceSifBindRpc(client, sid, mode)
        {
            // [cz-recomp] 2026-11-20: an IOP module as the client of a server the game registered on the EE (Crisis
            // Zone's YGYCDVD reports finished reads to the EE's 0x12348 and binds in a loop until the client's server
            // field, offset 0x24, is set). The bind succeeds at once, with the client's own address as that non-zero
            // field (the module only tests it), and the server is looked up when a call is made: the module start
            // that binds runs inside the EE's synchronous module load, before the game's server thread has run. A
            // server on the IOP itself is left as before (nothing done).
            const uint32_t client = cpu.gpr[4];
            const uint32_t sid = cpu.gpr[5];
            if (client != 0u && m_servers.find(sid) == m_servers.end() && m_memory.ownsRamRange(client, 0x28u))
            {
                m_eeClients[client] = sid;
                m_memory.write32(client + 0x24u, client);
            }
            setV0(0);
            return true;
        }
        case 16: // sceSifCallRpc(client, function, mode, send, sendSize, receive, receiveSize, endFunction, endParameter)
        {
            // [cz-recomp] 2026-11-20: a call on a client bound above goes to the game's server function on the EE
            // (IopHost::callEeRpc), which runs at the EE's next safe point. Treated as complete at once: no reply data
            // is returned (Crisis Zone's calls ask for none) and the receive buffer is left as it is.
            const uint32_t client = cpu.gpr[4];
            const auto bound = m_eeClients.find(client);
            if (bound == m_eeClients.end())
            {
                setV0(0);
                return true;
            }
            const uint32_t function = cpu.gpr[5];
            const uint32_t send = cpu.gpr[7];
            const uint32_t stackPointer = cpu.gpr[29];
            const uint32_t sendSize = m_memory.read32(stackPointer + 16u);
            const uint32_t receiveSize = m_memory.read32(stackPointer + 24u);
            std::vector<uint8_t> data;
            if (send != 0u && sendSize != 0u && sendSize <= 0x10000u && m_memory.ownsRamRange(send, sendSize))
            {
                data.resize(sendSize);
                if (!m_memory.readRam(send, data.data(), sendSize))
                    data.clear();
            }
            // [cz-recomp] 2026-11-21: the call stays "busy" for sceSifCheckStatRpc until the server function has run
            uint64_t ticket = 0u;
            const bool delivered = m_host.callEeRpc(bound->second, function, data.data(), data.size(), &ticket);
            m_eeClientCalls[client] = delivered ? ticket : 0u;
            static std::set<uint32_t> said;
            if (said.insert(bound->second).second)
                std::fprintf(stderr, "[iop-rpc] a module calls the EE's server 0x%x (function %u, %zu bytes, reply %u bytes not returned): %s\n",
                             bound->second, function, data.size(), receiveSize, delivered ? "delivered" : "NOT delivered");
            setV0(0);
            return true;
        }
        case 12: // sceSifSendCmd
        case 13: // isceSifSendCmd
        {
            constexpr uint32_t kHeaderSize = 16u;
            constexpr uint32_t kMaxPacketSize = 112u;
            const uint32_t commandId = cpu.gpr[4];
            const uint32_t packetAddress = cpu.gpr[5];
            const uint32_t packetSize = cpu.gpr[6];
            const uint32_t extraSource = cpu.gpr[7];
            const uint32_t stackPointer = cpu.gpr[29];
            const uint32_t extraDestination = m_memory.read32(stackPointer + 16u);
            const int32_t signedExtraSize = static_cast<int32_t>(m_memory.read32(stackPointer + 20u));

            if (packetAddress == 0u || packetSize < kHeaderSize || packetSize > kMaxPacketSize ||
                !m_memory.ownsRamRange(packetAddress, packetSize))
            {
                setV0(0u);
                return true;
            }

            std::array<uint8_t, kMaxPacketSize> packet{};
            if (!m_memory.readRam(packetAddress, packet.data(), packetSize))
            {
                setV0(0u);
                return true;
            }

            uint32_t extraSize = 0u;
            if (signedExtraSize > 0)
            {
                extraSize = static_cast<uint32_t>(signedExtraSize);
                if (extraSource == 0u || extraDestination == 0u ||
                    !m_memory.ownsRamRange(extraSource, extraSize) ||
                    !m_host.writeGuest(extraDestination, m_memory.ram().data() + IopMemory::physicalAddress(extraSource), extraSize))
                {
                    setV0(0u);
                    return true;
                }
            }

            const uint32_t sizeWord = packetSize | (extraSize << 8u);
            std::memcpy(packet.data() + 0u, &sizeWord, sizeof(sizeWord));
            std::memcpy(packet.data() + 4u, &extraDestination, sizeof(extraDestination));
            std::memcpy(packet.data() + 8u, &commandId, sizeof(commandId));

            if (!m_host.sendSifCommand(commandId, packet.data(), packetSize))
            {
                // A command without an EE handler is still a completed DMA on  real hardware. Only malformed packets fail above.
            }

            const uint32_t dmaId = m_nextDmaId++;
            if (m_nextDmaId == 0u || m_nextDmaId > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()))
                m_nextDmaId = 1u;
            setV0(dmaId);
            return true;
        }
        case 17: // sceSifRegisterRpc
        {
            RpcServer server;
            server.serverData = cpu.gpr[4];
            server.sid = cpu.gpr[5];
            server.function = cpu.gpr[6];
            server.gp = cpu.gpr[28];
            server.buffer = cpu.gpr[7];
            const uint32_t stackPointer = cpu.gpr[29];
            server.callback = m_memory.read32(stackPointer + 16u);
            server.callbackBuffer = m_memory.read32(stackPointer + 20u);
            server.queue = m_memory.read32(stackPointer + 24u);
            m_servers[server.sid] = server;
            if (server.serverData != 0u)
            {
                m_memory.write32(server.serverData + 0x20u, server.sid);
                m_memory.write32(server.serverData + 0x28u, server.function);
                m_memory.write32(server.serverData + 0x2Cu, server.buffer);
            }
            setV0(server.serverData);
            return true;
        }
        case 18: // sceSifCheckStatRpc(client): 1 while the client's call is still being served
        {
            // [cz-recomp] 2026-11-21: a call to a server on the EE is busy until its server function has returned
            // (Crisis Zone's sound driver polls this before uploading the data the call asks for). Other clients: 0.
            const auto call = m_eeClientCalls.find(cpu.gpr[4]);
            setV0(call != m_eeClientCalls.end() && call->second != 0u && !m_host.eeRpcDone(call->second) ? 1u : 0u);
            return true;
        }
        case 19: // SetRpcQueue
            setV0(cpu.gpr[4]);
            return true;
        case 20:
        case 21:
            setV0(0);
            return true;
        case 22: // RpcLoop
            m_kernel.sleepCurrent(cpu);
            setV0(0);
            return true;
        case 23:
            setV0(0);
            return true;
        case 24: // RemoveRpc
        {
            const uint32_t serverData = cpu.gpr[4];
            for (auto server = m_servers.begin(); server != m_servers.end(); ++server)
            {
                if (server->second.serverData == serverData)
                {
                    m_servers.erase(server);
                    break;
                }
            }
            setV0(0);
            return true;
        }
        case 25:
        case 26:
        case 27:
        case 28:
        case 29:
            setV0(0);
            return true;
        default:
            return false;
        }
    }

    RpcResult IopRpcBridge::handleRpc(const RpcRequest &request, IopGuestExecutor &executor)
    {
        RpcResult result{};
        const auto serverIt = m_servers.find(request.sid);
        if (serverIt == m_servers.end() || serverIt->second.function == 0u)
            return result;

        RpcServer &server = serverIt->second;
        if (request.send.size != 0u && server.buffer != 0u)
        {
            const uint32_t copySize = std::min<uint32_t>(request.send.size, IopMemory::RamSize - std::min(server.buffer, IopMemory::RamSize));
            if (copySize != 0u)
            {
                std::vector<uint8_t> payload(copySize);
                if (m_host.readGuest(request.send.address, payload.data(), payload.size()))
                    (void)m_memory.writeRam(server.buffer, payload.data(), payload.size());
            }
        }

        uint32_t returnPointer = executor.executeGuestFunction(server.function,
                                                               request.function,
                                                               server.buffer,
                                                               request.send.size,
                                                               0u,
                                                               server.gp);
        if (returnPointer == 0u)
            returnPointer = server.buffer;
        if (request.receive.address != 0u && request.receive.size != 0u && returnPointer != 0u)
        {
            const uint32_t physical = IopMemory::physicalAddress(returnPointer);
            if (physical < IopMemory::RamSize)
            {
                const uint32_t copySize = std::min<uint32_t>(request.receive.size, IopMemory::RamSize - physical);
                (void)m_host.writeGuest(request.receive.address, m_memory.ram().data() + physical, copySize);
                if (copySize < request.receive.size)
                    (void)m_host.zeroGuest(request.receive.address + copySize, request.receive.size - copySize);
            }
        }

        result.handled = true;
        result.resultAddress = request.receive.address;
        result.serverDispatchPolicy = ServerDispatchPolicy::Suppress;
        result.signalNowaitCompletion = true;
        result.signalCompletion = true;
        return result;
    }

    bool IopRpcBridge::deliverEeCommand(uint32_t commandId, const void *packet, size_t packetSize, IopGuestExecutor &executor)
    {
        // [cz-recomp] 2026-11-20: the packet goes to one receive buffer, as on the console (sifcmd's handlers read it
        // before the next command arrives), and the handler runs now, as the SIF interrupt would run it, with (packet,
        // the data it was registered with). What it does there (signal a thread, send a command back) takes effect as
        // usual.
        const auto handler = m_cmdHandlers.find(commandId);
        if (handler == m_cmdHandlers.end() || handler->second.function == 0u || !packet || packetSize < 16u || packetSize > 128u)
            return false;
        if (m_cmdReceiveBuffer == 0u)
            m_cmdReceiveBuffer = m_memory.allocate(128u, 16u);
        if (m_cmdReceiveBuffer == 0u || !m_memory.writeRam(m_cmdReceiveBuffer, packet, packetSize))
            return false;
        const CmdHandler call = handler->second; // the handler may replace or remove itself
        (void)executor.executeGuestFunctionWithBudget(call.function, m_cmdReceiveBuffer, call.data, 0u, 0u, call.gp, 100000u);
        return true;
    }

    void IopRpcBridge::onSifTransfer(const SifTransfer &transfer)
    {
        // The EE SIF transport owns the actual directional memory movement.
        // Services still receive both phases through IopSubsystem, but mirroring
        // IOP bytes through an equal-numbered EE address would alias two distinct
        // PS2 address spaces and can overwrite live game data.
        (void)transfer;
    }

    void IopRpcBridge::removeServersInRange(uint32_t base, uint32_t size)
    {
        for (auto server = m_servers.begin(); server != m_servers.end();)
        {
            const uint32_t function = IopMemory::physicalAddress(server->second.function);
            if (function >= base && function < base + size)
                server = m_servers.erase(server);
            else
                ++server;
        }
    }

    bool IopRpcBridge::hasServer(uint32_t sid) const noexcept
    {
        const auto server = m_servers.find(sid);
        return server != m_servers.end() && server->second.function != 0u;
    }
}
