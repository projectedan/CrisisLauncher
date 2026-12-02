#pragma once

#include <cstdint>
#include <memory>
#include <optional>

namespace ps2x::iop
{
    class IopHost;
}

namespace ps2x::iop::detail
{
    struct IopCpuState;
    class IopKernel;
    class IopMemory;

    class IopCdvd
    {
    public:
        struct CompletionCallback
        {
            uint32_t address = 0u;
            uint32_t gp = 0u;
            uint32_t reason = 0u;
        };

        IopCdvd(IopHost &host, IopMemory &memory, IopKernel &kernel);
        ~IopCdvd();

        IopCdvd(const IopCdvd &) = delete;
        IopCdvd &operator=(const IopCdvd &) = delete;

        void reset() noexcept;

        // [cz-recomp] currentCycle: the IOP clock, for timed reads (TC3_CD_TIMING=1, iop_cdvd.cpp)
        [[nodiscard]] bool dispatchImport(uint16_t ordinal, IopCpuState &cpu, uint64_t currentCycle = 0u);
        [[nodiscard]] std::optional<CompletionCallback> takeCompletionCallback() noexcept;
        // [cz-recomp] the cycle a timed read ends (0 when none is under way or reads are instant)
        [[nodiscard]] uint64_t busyUntilCycle() const noexcept;

    private:
        class Impl;
        std::unique_ptr<Impl> m_impl;
    };
}
