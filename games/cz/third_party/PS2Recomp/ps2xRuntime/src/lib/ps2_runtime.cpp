#include <map>
#include "ps2_runtime.h"
#include "ps2_log.h"
#include "ps2_stubs.h"
#include "ps2_syscalls.h"
#include "game_overrides.h"
#include "runtime/ps2_ipu.h" // [tc3-recomp] IPU probe
#include "ps2_runtime_macros.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ee_scheduler.h"
#include "ThreadNaming.h"
#include "Kernel/Stubs/Audio.h"
#include "Kernel/Stubs/GS.h"
#include "Kernel/Stubs/MPEG.h"
#include "ps2_host_backend.h"
#include "ps2_iop_host.h"
#include "ps2x/iop/iop_subsystem.h"

#include <iostream>
#include <stdexcept>
#include <fstream>
#include <algorithm>
#include <array>
#include <optional>
#include <cstring>
#include <limits>
#include <chrono>
#include <atomic>
#include <thread>
#include <unordered_map>
#include <sstream>

namespace ps2_stubs
{
    void resetSifState();
}

#define ELF_MAGIC 0x464C457F // "\x7FELF" in little endian
#define ET_EXEC 2            // Executable file
#define EM_MIPS 8            // MIPS architecture
#define PT_LOAD 1            // Loadable segment

static constexpr int FB_WIDTH = 640;
static constexpr int FB_HEIGHT = 512;
static constexpr int DEFAULT_DISPLAY_HEIGHT = 448;
static constexpr uint32_t DEFAULT_FB_SIZE = FB_WIDTH * FB_HEIGHT * 4;
static constexpr uint32_t DEFAULT_FB_ADDR = (PS2_RAM_SIZE - DEFAULT_FB_SIZE - 0x10000u);
#if defined(PLATFORM_VITA)
static constexpr int HOST_WINDOW_WIDTH = 960;
static constexpr int HOST_WINDOW_HEIGHT = 544;
#else
static constexpr int HOST_WINDOW_WIDTH = FB_WIDTH;
static constexpr int HOST_WINDOW_HEIGHT = DEFAULT_DISPLAY_HEIGHT;
#endif
struct ElfHeader
{
    uint32_t magic;
    uint8_t elf_class;
    uint8_t endianness;
    uint8_t version;
    uint8_t os_abi;
    uint8_t abi_version;
    uint8_t padding[7];
    uint16_t type;
    uint16_t machine;
    uint32_t version2;
    uint32_t entry;
    uint32_t phoff;
    uint32_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
};

struct ProgramHeader
{
    uint32_t type;
    uint32_t offset;
    uint32_t vaddr;
    uint32_t paddr;
    uint32_t filesz;
    uint32_t memsz;
    uint32_t flags;
    uint32_t align;
};

namespace
{
    constexpr uint32_t kGuestHeapDefaultBase = 0x00100000u;
    constexpr uint32_t kGuestHeapDefaultAlignment = 16u;
    constexpr uint32_t kGuestHeapSafetyPad = 0x1000u;
    constexpr uint32_t kGuestHeapHardLimit = 0x01F00000u;

    constexpr uint32_t COP0_CAUSE_EXCCODE_MASK = 0x0000007Cu;
    constexpr uint32_t COP0_CAUSE_BD = 0x80000000u;
    constexpr uint32_t COP0_STATUS_EXL = 0x00000002u;
    constexpr uint32_t COP0_STATUS_BEV = 0x00400000u;
    constexpr uint32_t EXCEPTION_VECTOR_GENERAL = 0x80000080u;
    constexpr uint32_t EXCEPTION_VECTOR_TLB_REFILL = 0x80000000u;
    constexpr uint32_t EXCEPTION_VECTOR_BOOT = 0xBFC00200u;

    struct DispatchHistory
    {
        std::array<uint32_t, 64> pcs{};
        uint32_t next = 0u;
        bool wrapped = false;
    };

    thread_local DispatchHistory g_dispatchHistory;

    bool computeFileCrc32(const std::string &path, uint32_t &crcOut)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
        {
            return false;
        }

        static const std::array<uint32_t, 256> table = []
        {
            std::array<uint32_t, 256> values{};
            for (uint32_t i = 0; i < values.size(); ++i)
            {
                uint32_t value = i;
                for (uint32_t bit = 0; bit < 8; ++bit)
                {
                    value = (value & 1u) ? (0xEDB88320u ^ (value >> 1u)) : (value >> 1u);
                }
                values[i] = value;
            }
            return values;
        }();

        uint32_t crc = 0xFFFFFFFFu;
        std::array<uint8_t, 16 * 1024> buffer{};
        while (file.good())
        {
            file.read(reinterpret_cast<char *>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
            const std::streamsize count = file.gcount();
            for (std::streamsize i = 0; i < count; ++i)
            {
                crc = table[(crc ^ buffer[static_cast<size_t>(i)]) & 0xFFu] ^ (crc >> 8u);
            }
        }
        if (file.bad())
        {
            return false;
        }
        crcOut = ~crc;
        return true;
    }

    void pushDispatchPc(uint32_t pc)
    {
        DispatchHistory &h = g_dispatchHistory;
        h.pcs[h.next] = pc;
        h.next = (h.next + 1u) % static_cast<uint32_t>(h.pcs.size());
        if (h.next == 0u)
        {
            h.wrapped = true;
        }
    }

    std::string formatDispatchHistory()
    {
        const DispatchHistory &h = g_dispatchHistory;
        const uint32_t count = h.wrapped ? static_cast<uint32_t>(h.pcs.size()) : h.next;
        if (count == 0u)
        {
            return "(empty)";
        }

        std::ostringstream oss;
        bool first = true;
        for (uint32_t i = 0u; i < count; ++i)
        {
            const uint32_t idx = (h.next + h.pcs.size() - count + i) % static_cast<uint32_t>(h.pcs.size());
            if (!first)
            {
                oss << " -> ";
            }
            first = false;
            oss << "0x" << std::hex << h.pcs[idx];
        }
        return oss.str();
    }

    uint32_t selectExceptionVector(const R5900Context *ctx, bool tlbRefill)
    {
        if (ctx->cop0_status & COP0_STATUS_BEV)
        {
            return EXCEPTION_VECTOR_BOOT;
        }
        return tlbRefill ? EXCEPTION_VECTOR_TLB_REFILL : EXCEPTION_VECTOR_GENERAL;
    }

    void seedVu0IdleSuccess(R5900Context *ctx)
    {
        if (!ctx)
        {
            return;
        }

        ctx->vu0_clip_flags = 0;
        ctx->vu0_clip_flags2 = 0;
        ctx->vu0_mac_flags = 0;
        ctx->vu0_status = 0;
        ctx->vu0_q = 1.0f;
        ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32(0x3F800000));
        ctx->vu0_vpu_stat = 0;
        ctx->vu0_vpu_stat2 = 0;
    }

    void copyVu0ContextToState(const R5900Context *ctx, VU1State &state)
    {
        std::memset(&state, 0, sizeof(state));

        for (uint32_t i = 0; i < 32u; ++i)
        {
            _mm_storeu_ps(state.vf[i], ctx->vu0_vf[i]);
        }
        for (uint32_t i = 0; i < 16u; ++i)
        {
            state.vi[i] = static_cast<int16_t>(ctx->vi[i]);
        }

        _mm_storeu_ps(state.acc, ctx->vu0_acc);
        state.q = ctx->vu0_q;
        state.p = ctx->vu0_p;
        state.i = ctx->vu0_i;
        alignas(16) uint32_t rWords[4]{};
        _mm_storeu_si128(reinterpret_cast<__m128i *>(rWords), _mm_castps_si128(ctx->vu0_r));
        state.r = 0x3F800000u | (rWords[0] & 0x007FFFFFu);
        state.pc = ctx->vu0_pc;
        state.mac = ctx->vu0_mac_flags;
        state.clip = ctx->vu0_clip_flags;
        state.status = ctx->vu0_status;
        state.itop = ctx->vu0_itop;
        state.dBitEnabled = (ctx->vu0_fbrst & (1u << 2)) != 0u;
        state.tBitEnabled = (ctx->vu0_fbrst & (1u << 3)) != 0u;

        state.vf[0][0] = 0.0f;
        state.vf[0][1] = 0.0f;
        state.vf[0][2] = 0.0f;
        state.vf[0][3] = 1.0f;
        state.vi[0] = 0;
    }

    void copyVu0StateToContext(const VU1State &state, R5900Context *ctx)
    {
        for (uint32_t i = 0; i < 32u; ++i)
        {
            ctx->vu0_vf[i] = _mm_loadu_ps(state.vf[i]);
        }
        for (uint32_t i = 0; i < 16u; ++i)
        {
            ctx->vi[i] = static_cast<uint16_t>(state.vi[i]);
        }

        ctx->vu0_acc = _mm_loadu_ps(state.acc);
        ctx->vu0_q = state.q;
        ctx->vu0_p = state.p;
        ctx->vu0_i = state.i;
        ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32(static_cast<int32_t>(state.r)));
        ctx->vu0_mac_flags = state.mac;
        ctx->vu0_clip_flags = state.clip;
        ctx->vu0_clip_flags2 = state.clip;
        ctx->vu0_status = static_cast<uint16_t>(state.status);
        ctx->vu0_itop = state.itop;
        ctx->vu0_pc = state.pc;
        ctx->vu0_tpc = state.pc;
        ctx->vu0_vpu_stat = (ctx->vu0_vpu_stat & 0xFF00u) | (state.stoppedByD ? (1u << 1) : 0u) | (state.stoppedByT ? (1u << 2) : 0u);
        ctx->vu0_vpu_stat2 = 0;

        ctx->vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
        ctx->vi[0] = 0;
    }

    void raiseCop0Exception(R5900Context *ctx, uint32_t exceptionCode, bool tlbRefill = false)
    {
        if (ctx->in_delay_slot)
        {
            ctx->cop0_epc = ctx->branch_pc;
            ctx->cop0_cause = (ctx->cop0_cause & ~COP0_CAUSE_EXCCODE_MASK) |
                              ((exceptionCode << 2) & COP0_CAUSE_EXCCODE_MASK) |
                              COP0_CAUSE_BD;
        }
        else
        {
            ctx->cop0_epc = ctx->pc;
            ctx->cop0_cause = (ctx->cop0_cause & ~(COP0_CAUSE_EXCCODE_MASK | COP0_CAUSE_BD)) |
                              ((exceptionCode << 2) & COP0_CAUSE_EXCCODE_MASK);
        }

        ctx->cop0_status |= COP0_STATUS_EXL;
        ctx->pc = selectExceptionVector(ctx, tlbRefill);
        ctx->in_delay_slot = false;
    }

    std::filesystem::path normalizeAbsolutePath(const std::filesystem::path &path)
    {
        if (path.empty())
        {
            return {};
        }

#if defined(PLATFORM_VITA)
        const std::string generic = path.generic_string();
        const std::size_t colon = generic.find(':');
        if (colon != std::string::npos && colon != 0u)
        {
            const std::size_t slash = generic.find_first_of("/\\");
            if (slash == std::string::npos || colon < slash)
            {
                return path.lexically_normal();
            }
        }
#endif

        std::error_code ec;
        const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
        if (ec)
        {
            return path.lexically_normal();
        }
        return absolute.lexically_normal();
    }

    PS2Runtime::IoPaths &runtimeIoPaths()
    {
        static PS2Runtime::IoPaths paths = []()
        {
            PS2Runtime::IoPaths defaults;
            std::error_code ec;
            const std::filesystem::path cwd = std::filesystem::current_path(ec);
            defaults.elfDirectory = ec ? std::filesystem::path(".") : cwd.lexically_normal();
            defaults.hostRoot = defaults.elfDirectory;
            defaults.cdRoot = defaults.elfDirectory;
            defaults.mcRoot = defaults.elfDirectory / "mc0";
            return defaults;
        }();

        return paths;
    }

    std::string readGuestPrintableString(const uint8_t *rdram, uint32_t addr, size_t maxLen)
    {
        std::string out;
        if (!rdram || maxLen == 0)
        {
            return out;
        }

        out.reserve(std::min<size_t>(maxLen, 64));
        for (size_t i = 0; i < maxLen; ++i)
        {
            const char ch = static_cast<char>(rdram[(addr + static_cast<uint32_t>(i)) & PS2_RAM_MASK]);
            if (ch == '\0')
            {
                break;
            }
            if (ch >= 0x20 && ch < 0x7F)
            {
                out.push_back(ch);
            }
            else
            {
                out.push_back('.');
            }
        }
        return out;
    }
}

static void UploadFrame(Texture2D &tex, PS2Runtime *rt, uint32_t &outWidth, uint32_t &outHeight)
{
    static uint64_t s_lastPresentationTick = std::numeric_limits<uint64_t>::max();
    static bool s_hasLatchedInitialFrame = false;
    static uint32_t s_lastDisplayFbp = std::numeric_limits<uint32_t>::max();
    static uint32_t s_lastSourceFbp = std::numeric_limits<uint32_t>::max();
    static bool s_lastPreferred = false;
    static uint32_t s_lastWidth = 0u;
    static uint32_t s_lastHeight = 0u;
    static bool s_hasUploadedFrame = false;
    static std::vector<uint8_t> s_scratch;
    static std::vector<uint8_t> s_uploadBuffer(DEFAULT_FB_SIZE, 0u);

    const uint64_t currentTick = rt->eeScheduler().currentVSyncTick();
    const bool needsLatch = !s_hasLatchedInitialFrame || currentTick != s_lastPresentationTick;
    if (needsLatch)
    {
        rt->gs().latchHostPresentationFrame();
        s_lastPresentationTick = currentTick;
        s_hasLatchedInitialFrame = true;
    }
    else if (s_hasUploadedFrame)
    {
        outWidth = (s_lastWidth != 0u) ? s_lastWidth : FB_WIDTH;
        outHeight = (s_lastHeight != 0u) ? s_lastHeight : DEFAULT_DISPLAY_HEIGHT;
        return;
    }

    s_scratch.clear();
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t displayFbp = 0u;
    uint32_t sourceFbp = 0u;
    bool usedPreferredDisplaySource = false;
    if (!rt->gs().copyLatchedHostPresentationFrame(s_scratch,
                                                   width,
                                                   height,
                                                   &displayFbp,
                                                   &sourceFbp,
                                                   &usedPreferredDisplaySource))
    {
        // [tc3-recomp] black, as a PS2 shows with both display circuits off (upstream: MAGENTA placeholder)
        Image blank = GenImageColor(FB_WIDTH, FB_HEIGHT, BLACK);
        UpdateTexture(tex, blank.data);
        UnloadImage(blank);
        outWidth = FB_WIDTH;
        outHeight = DEFAULT_DISPLAY_HEIGHT;
        s_lastWidth = outWidth;
        s_lastHeight = outHeight;
        s_hasUploadedFrame = true;
        return;
    }

    PS2_IF_AGRESSIVE_LOGS({
        static uint32_t s_uploadDebugCount = 0u;
        if (s_uploadDebugCount < 128u ||
            displayFbp != s_lastDisplayFbp ||
            sourceFbp != s_lastSourceFbp ||
            usedPreferredDisplaySource != s_lastPreferred ||
            width != s_lastWidth ||
            height != s_lastHeight)
        {
            std::cout << "[frame:upload] idx=" << s_uploadDebugCount
                      << " tick=" << currentTick
                      << " displayFbp=" << displayFbp
                      << " sourceFbp=" << sourceFbp
                      << " size=" << width << "x" << height
                      << " preferred=" << static_cast<uint32_t>(usedPreferredDisplaySource ? 1u : 0u)
                      << std::endl;
        }
        ++s_uploadDebugCount;
    });
    s_lastDisplayFbp = displayFbp;
    s_lastSourceFbp = sourceFbp;
    s_lastPreferred = usedPreferredDisplaySource;
    s_lastWidth = width;
    s_lastHeight = height;

    std::fill(s_uploadBuffer.begin(), s_uploadBuffer.end(), 0u);
    if (!s_scratch.empty() && width != 0u && height != 0u)
    {
        const uint32_t copyWidth = std::min<uint32_t>(width, FB_WIDTH);
        const uint32_t copyHeight = std::min<uint32_t>(height, FB_HEIGHT);
        const size_t srcRowBytes = static_cast<size_t>(width) * 4u;
        const size_t dstRowBytes = static_cast<size_t>(FB_WIDTH) * 4u;
        const size_t copyRowBytes = static_cast<size_t>(copyWidth) * 4u;
        for (uint32_t y = 0; y < copyHeight; ++y)
        {
            const size_t srcOffset = static_cast<size_t>(y) * srcRowBytes;
            const size_t dstOffset = static_cast<size_t>(y) * dstRowBytes;
            if (srcOffset + copyRowBytes > s_scratch.size() ||
                dstOffset + copyRowBytes > s_uploadBuffer.size())
            {
                break;
            }
            std::memcpy(s_uploadBuffer.data() + dstOffset, s_scratch.data() + srcOffset, copyRowBytes);
        }
    }

    UpdateTexture(tex, s_uploadBuffer.data());
    outWidth = width;
    outHeight = height;
    s_hasUploadedFrame = true;
}

PS2Runtime::PS2Runtime()
{
    m_iopHost = std::make_unique<PS2IopHostAdapter>(*this);
    m_iopSubsystem = std::make_unique<ps2x::iop::IopSubsystem>(*m_iopHost);

    m_eeScheduler = std::make_unique<EeScheduler>(*this);

    // Assign rather than memset: R5900Context's constructor zeroes itself and
    // then applies the COP0 reset values, which a memset here would discard.
    m_cpuContext = R5900Context{};

    // R0 is always zero in MIPS
    m_cpuContext.r[0] = _mm_set1_epi32(0);
    m_cpuContext.vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
    m_cpuContext.vu0_q = 1.0f;
    m_cpuContext.vu0_r = _mm_castsi128_ps(_mm_set1_epi32(0x3F800000));

    // Stack pointer (SP) and global pointer (GP) will be set by the loaded ELF

    m_loadedModules.clear();
    m_guestHeapBlocks.clear();
    m_guestHeapBase = kGuestHeapDefaultBase;
    m_guestHeapEnd = kGuestHeapDefaultBase;
    m_guestHeapLimit = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
    m_guestHeapSuggestedBase = kGuestHeapDefaultBase;
    m_guestHeapConfigured = false;
    m_asyncCallbackStackFloor = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
    m_asyncCallbackStackTop = PS2_RAM_SIZE;
    m_lowCallbackStackTop = 0x00100000u;
    m_lowCallbackStacksFull = false;
}

void PS2Runtime::setDebugUiCallbacks(DebugUiCallback initCallback,
                                     DebugUiCallback drawCallback,
                                     DebugUiCallback shutdownCallback,
                                     void *userData)
{
    if (m_debugUiInitialized && m_debugUiShutdownCallback)
    {
        m_debugUiShutdownCallback(*this, m_debugUiUserData);
        m_debugUiInitialized = false;
    }

    m_debugUiInitCallback = initCallback;
    m_debugUiDrawCallback = drawCallback;
    m_debugUiShutdownCallback = shutdownCallback;
    m_debugUiUserData = userData;
}

PS2Runtime::~PS2Runtime()
{
    try
    {
        requestStop();
        m_iopSubsystem.reset();
        m_iopHost.reset();
#if defined(PLATFORM_VITA)
        m_audioBackend.stopAll();
        m_audioBackend.setAudioReady(false);
#else
        if (IsAudioDeviceReady())
        {
            CloseAudioDevice();
            m_audioBackend.setAudioReady(false);
        }
#endif
        if (m_debugUiInitialized && m_debugUiShutdownCallback)
        {
            m_debugUiShutdownCallback(*this, m_debugUiUserData);
            m_debugUiInitialized = false;
        }

        if (IsWindowReady())
        {
            CloseWindow();
        }

        m_loadedModules.clear();
    }
    catch (const std::exception &e)
    {
        std::cerr << "[~PS2Runtime] cleanup exception: " << e.what() << std::endl;
    }
    catch (...)
    {
        std::cerr << "[~PS2Runtime] cleanup exception: unknown" << std::endl;
    }
}

// [tc3-recomp] TC3_IOP_QUANTUM=<EE cycles>: the IOP was stepped at every EE checkpoint (a few dozen cycles each,
// thousands of times a frame; its timer, callback and thread scans were 5% of the EE thread). With a quantum the
// cycles are collected and handed over once that many have passed, and always before anything else reaches the
// IOP (an RPC, a SIF transfer, module or memory calls), so it has run exactly as far as before at each of those.
// Only what the IOP does on its own (timers, sound driver threads) can be up to one quantum of EE time late.
namespace
{
    uint64_t g_tc3IopPendingCycles = 0u;
    const uint64_t g_tc3IopQuantum = [] { const char *v = std::getenv("TC3_IOP_QUANTUM"); return v ? std::strtoull(v, nullptr, 10) : 0ull; }();
    template <typename Subsystem>
    inline void tc3FlushIopCycles(Subsystem &subsystem)
    {
        if (g_tc3IopPendingCycles != 0u && subsystem)
        {
            const uint64_t cycles = g_tc3IopPendingCycles;
            g_tc3IopPendingCycles = 0u;
            subsystem->runEeCycles(cycles);
        }
    }
}

ps2x::iop::ModuleLoadResult PS2Runtime::loadIopModule(std::string_view path, const void *arguments, uint32_t argumentSize)
{
    tc3FlushIopCycles(m_iopSubsystem);
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->loadModule(path, arguments, argumentSize);
}

ps2x::iop::ModuleLoadResult PS2Runtime::loadIopModuleBuffer(uint32_t guestAddress, const void *arguments, uint32_t argumentSize)
{
    tc3FlushIopCycles(m_iopSubsystem);
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->loadModuleBuffer(guestAddress, arguments, argumentSize);
}

bool PS2Runtime::stopIopModule(int32_t moduleId, int32_t *result)
{
    tc3FlushIopCycles(m_iopSubsystem);
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->stopModule(moduleId, result);
}

ps2x::iop::RpcAbi PS2Runtime::selectIopRpcAbi(const ps2x::iop::RpcAbiRequest &request) const
{
    return m_iopSubsystem->selectRpcAbi(request);
}

bool PS2Runtime::canBindIopRpc(uint32_t sid) const noexcept
{
    return m_iopSubsystem->canBindRpc(sid);
}

ps2x::iop::RpcResult PS2Runtime::handleIopRpc(uint8_t *rdram, R5900Context *ctx, ps2x::iop::RpcRequest request)
{
    auto scope = m_iopHost->enterCall(ctx, rdram);
    request.callToken = scope.token();
    tc3FlushIopCycles(m_iopSubsystem);
    return m_iopSubsystem->handleRpc(request);
}

void PS2Runtime::notifyIopSifTransfer(uint8_t *rdram, const ps2x::iop::SifTransfer &transfer)
{
    tc3FlushIopCycles(m_iopSubsystem);
    auto scope = m_iopHost->enterCall(nullptr, rdram);
    m_iopSubsystem->onSifTransfer(transfer);
}

namespace
{
    uint64_t g_tc3IopPrepaidCycles = 0u;
}

void PS2Runtime::tc3PrepayIopEeCycles(uint64_t eeCycles) noexcept
{
    if (eeCycles <= g_tc3IopPrepaidCycles)
        return;
    const uint64_t run = eeCycles - g_tc3IopPrepaidCycles;
    g_tc3IopPrepaidCycles = eeCycles;
    tc3FlushIopCycles(m_iopSubsystem);
    m_iopSubsystem->runEeCycles(run);
}

void PS2Runtime::advanceIopEeCycles(uint64_t eeCycles) noexcept
{
    if (g_tc3IopPrepaidCycles != 0u)
    {
        const uint64_t paid = eeCycles < g_tc3IopPrepaidCycles ? eeCycles : g_tc3IopPrepaidCycles;
        g_tc3IopPrepaidCycles -= paid;
        eeCycles -= paid;
        if (eeCycles == 0u)
            return;
    }
    if (g_tc3IopQuantum == 0u)
    {
        m_iopSubsystem->runEeCycles(eeCycles);
        return;
    }
    g_tc3IopPendingCycles += eeCycles;
    if (g_tc3IopPendingCycles >= g_tc3IopQuantum)
        tc3FlushIopCycles(m_iopSubsystem);
}

void PS2Runtime::resetIop()
{
    tc3FlushIopCycles(m_iopSubsystem);
    m_iopSubsystem->reset();
}

ps2x::iop::DebugSnapshot PS2Runtime::iopDebugSnapshot() const
{
    tc3FlushIopCycles(m_iopSubsystem);
    return m_iopSubsystem->debugSnapshot();
}

uint32_t PS2Runtime::allocateIopMemory(uint32_t size, uint32_t alignment)
{
    tc3FlushIopCycles(m_iopSubsystem);
    return m_iopSubsystem ? m_iopSubsystem->allocateMemory(size, alignment) : 0u;
}

bool PS2Runtime::freeIopMemory(uint32_t address)
{
    tc3FlushIopCycles(m_iopSubsystem);
    return m_iopSubsystem && m_iopSubsystem->freeMemory(address);
}

bool PS2Runtime::readIopMemory(uint32_t address, void *destination, size_t size) const
{
    tc3FlushIopCycles(m_iopSubsystem);
    return m_iopSubsystem && m_iopSubsystem->readMemory(address, destination, size);
}

bool PS2Runtime::peekIopMemory(uint32_t address, void *destination, size_t size) const
{
    return m_iopSubsystem && m_iopSubsystem->readMemory(address, destination, size);
}

bool PS2Runtime::sendIopSifCommand(uint8_t *rdram, uint32_t commandId, const void *packet, size_t packetSize)
{
    if (!m_iopSubsystem)
        return false;
    tc3FlushIopCycles(m_iopSubsystem);
    auto scope = m_iopHost->enterCall(nullptr, rdram);
    return m_iopSubsystem->deliverEeCommand(commandId, packet, packetSize);
}

bool PS2Runtime::writeIopMemory(uint32_t address, const void *source, size_t size)
{
    tc3FlushIopCycles(m_iopSubsystem);
    return m_iopSubsystem && m_iopSubsystem->writeMemory(address, source, size);
}

bool PS2Runtime::zeroIopMemory(uint32_t address, size_t size)
{
    tc3FlushIopCycles(m_iopSubsystem);
    return m_iopSubsystem && m_iopSubsystem->zeroMemory(address, size);
}

bool PS2Runtime::isIopMemoryRange(uint32_t address, size_t size) const
{
    tc3FlushIopCycles(m_iopSubsystem);
    return m_iopSubsystem && m_iopSubsystem->isMemoryRange(address, size);
}

bool PS2Runtime::syncCoreSubsystems()
{
    uint8_t *const rdram = m_memory.getRDRAM();
    uint8_t *const gsVram = m_memory.getGSVRAM();
    if (!rdram || !gsVram)
    {
        return false;
    }

    if (m_boundRdram == rdram && m_boundGSVram == gsVram)
    {
        return true;
    }

    m_gs.init(gsVram, static_cast<uint32_t>(PS2_GS_VRAM_SIZE), &m_memory.gs());
    m_gifArbiter.setProcessPacketFn([this](const uint8_t *data, uint32_t size)
                                    { m_gs.processGIFPacket(data, size); });
    m_memory.setGifArbiter(&m_gifArbiter);
    m_memory.setVu1MscalCallback([this](uint32_t startPC, uint32_t top, uint32_t itop)
                                 {
                                     // [tc3-recomp] On the VIF1 worker the EE scheduler's current context is not ours to read.
                                     extern bool tc3Vif1OnWorker();
                                     // [tc2-recomp] a helper thread's own VU1 (Tc2Vif1Context); its stop bits are not reported
                                     Tc2Vif1Context *const unit = t_tc2Vif1Context;
                                     VU1Interpreter &m_vu1 = unit ? *unit->vu : this->m_vu1;
                                     R5900Context *cpuContext = (m_eeScheduler && !unit && !tc3Vif1OnWorker()) ? m_eeScheduler->currentContext() : nullptr;
                                     if (!cpuContext)
                                     {
                                         cpuContext = &m_cpuContext;
                                     }
                                     m_vu1.control().dBitEnabled =
                                         (cpuContext->vu0_fbrst & (1u << 10)) != 0u;
                                     m_vu1.control().tBitEnabled =
                                         (cpuContext->vu0_fbrst & (1u << 11)) != 0u;
                                     m_vu1.execute(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                                                   m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                                                   m_gs, &m_memory, startPC, top, itop, 65536);
                                     if (unit)
                                         return;
                                     cpuContext->vu0_vpu_stat =
                                         (cpuContext->vu0_vpu_stat & ~0x0600u) |
                                         (m_vu1.control().stoppedByD ? 0x0200u : 0u) |
                                         (m_vu1.control().stoppedByT ? 0x0400u : 0u); });
    m_memory.setVu1MscntCallback([this](uint32_t top, uint32_t itop)
                                 {
                                     extern bool tc3Vif1OnWorker(); // [tc3-recomp] as above
                                     Tc2Vif1Context *const unit = t_tc2Vif1Context; // [tc2-recomp] as above
                                     VU1Interpreter &m_vu1 = unit ? *unit->vu : this->m_vu1;
                                     R5900Context *cpuContext = (m_eeScheduler && !unit && !tc3Vif1OnWorker()) ? m_eeScheduler->currentContext() : nullptr;
                                     if (!cpuContext)
                                     {
                                         cpuContext = &m_cpuContext;
                                     }
                                     m_vu1.control().dBitEnabled =
                                         (cpuContext->vu0_fbrst & (1u << 10)) != 0u;
                                     m_vu1.control().tBitEnabled =
                                         (cpuContext->vu0_fbrst & (1u << 11)) != 0u;
                                     m_vu1.resume(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                                                  m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                                                  m_gs, &m_memory, top, itop, 65536);
                                     if (unit)
                                         return;
                                     cpuContext->vu0_vpu_stat =
                                         (cpuContext->vu0_vpu_stat & ~0x0600u) |
                                         (m_vu1.control().stoppedByD ? 0x0200u : 0u) |
                                         (m_vu1.control().stoppedByT ? 0x0400u : 0u); });
    resetIop();
    m_vu0.reset();
    m_vu1.reset();

    m_boundRdram = rdram;
    m_boundGSVram = gsVram;
    return true;
}

bool PS2Runtime::initialize(const char *title)
{
    try
    {
        if (!m_memory.initialize())
        {
            std::cerr << "Failed to initialize PS2 memory" << std::endl;
            return false;
        }

        if (!syncCoreSubsystems())
        {
            std::cerr << "Failed to bind runtime core subsystems" << std::endl;
            return false;
        }
        {
            // [tc2-recomp] TC3_VIF1_BENCH=<folder>: the drawing test bench (src/game/tc2_vif1_bench.cpp) runs the
            // recorded frames and the program ends here: no window, no game file, no renderer.
            extern bool tc2Vif1Bench(PS2Runtime &runtime);
            if (tc2Vif1Bench(*this))
                std::_Exit(0);
        }
#if defined(PLATFORM_VITA)
        InitWindow(HOST_WINDOW_WIDTH, HOST_WINDOW_HEIGHT, title); // raylib vita does not support audio
#else
        // [cz-recomp] 2026-11-30: TC3_PREPARE_SHADERS (the launcher's shader step: the renderer builds its pipeline
        // list and the program ends, src/game/tc3_gs_pcsx2.cpp) keeps the window hidden: nothing is to be seen.
        SetConfigFlags(FLAG_WINDOW_RESIZABLE | (std::getenv("TC3_PREPARE_SHADERS") ? FLAG_WINDOW_HIDDEN : 0));
        {
            // [tc3-recomp] TC3_WINDOW=<width>x<height> sets the window's client size (diagnostic; no Quick Menu yet).
            int windowWidth = std::getenv("TC3_GS_720P") ? 1280 : HOST_WINDOW_WIDTH;
            int windowHeight = std::getenv("TC3_GS_720P") ? 720 : HOST_WINDOW_HEIGHT;
            if (const char *size = std::getenv("TC3_WINDOW"))
            {
                int w = 0, h = 0;
                if (std::sscanf(size, "%dx%d", &w, &h) == 2 && w >= 320 && h >= 224 && w <= 7680 && h <= 4320)
                {
                    windowWidth = w;
                    windowHeight = h;
                }
            }
            InitWindow(windowWidth, windowHeight, title);
            // [tc3-recomp] With the pretend GunCon (the default since 2026-11-27; TC3_GUNCON=0 turns it off) Esc is the
            // gun's Start button, so raylib must not take it for "close the window".
            if (const char *gun = std::getenv("TC3_GUNCON"); !(gun && gun[0] == '0'))
            {
                SetExitKey(KEY_NULL);
                // The crosshair is drawn in the picture (src/game/tc3_crosshair.cpp), so the system pointer is hidden
                // over the window unless the crosshair is switched off.
                if (const char *crosshair = std::getenv("TC3_CROSSHAIR"); !(crosshair && crosshair[0] == '0'))
                    HideCursor();
            }
        }
        InitAudioDevice();
        // [tc2-recomp] TC2_MUTE=1 (test runs while the PC is in use): silent, the device and its timing unchanged
        if (const char *mute = std::getenv("TC2_MUTE"); mute && mute[0] == '1')
            SetMasterVolume(0.0f);
        m_audioBackend.setAudioReady(IsAudioDeviceReady());
#endif
        SetTargetFPS(60);
        if (m_debugUiInitCallback)
        {
            m_debugUiInitCallback(*this, m_debugUiUserData);
            m_debugUiInitialized = true;
        }

        return true;
    }
    catch (const std::exception &e)
    {
        std::cerr << "Failed to initialize PS2 runtime: " << e.what() << std::endl;
    }
    catch (...)
    {
        std::cerr << "Failed to initialize PS2 runtime: unknown exception" << std::endl;
    }

    return false;
}

bool PS2Runtime::loadELF(const std::string &elfPath)
{
    configureIoPathsFromElf(elfPath);

    std::ifstream file(elfPath, std::ios::binary);
    if (!file)
    {
        std::cerr << "Failed to open ELF file: " << elfPath << std::endl;
        return false;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff fileSize = file.tellg();
    if (fileSize < static_cast<std::streamoff>(sizeof(ElfHeader)))
    {
        std::cerr << "ELF file is too small: " << elfPath << std::endl;
        return false;
    }
    file.seekg(0, std::ios::beg);

    ElfHeader header{};
    if (!file.read(reinterpret_cast<char *>(&header), sizeof(header)))
    {
        std::cerr << "Failed to read ELF header from: " << elfPath << std::endl;
        return false;
    }

    if (header.magic != ELF_MAGIC)
    {
        std::cerr << "Invalid ELF magic number" << std::endl;
        return false;
    }

    if (header.elf_class != 1u || header.endianness != 1u)
    {
        std::cerr << "Unsupported ELF format (expected 32-bit little-endian)." << std::endl;
        return false;
    }

    if (header.machine != EM_MIPS || header.type != ET_EXEC)
    {
        std::cerr << "Not a MIPS executable ELF file" << std::endl;
        return false;
    }

    if (header.phnum != 0u && header.phentsize < sizeof(ProgramHeader))
    {
        std::cerr << "Unsupported ELF program-header entry size: " << header.phentsize << std::endl;
        return false;
    }

    const uint64_t programHeaderTableEnd =
        static_cast<uint64_t>(header.phoff) +
        static_cast<uint64_t>(header.phnum) * static_cast<uint64_t>(header.phentsize);
    if (programHeaderTableEnd > static_cast<uint64_t>(fileSize))
    {
        std::cerr << "ELF program-header table is out of range." << std::endl;
        return false;
    }

    m_cpuContext.pc = header.entry;
    m_debugPc.store(m_cpuContext.pc, std::memory_order_relaxed);

    uint32_t maxLoadedRdramEnd = kGuestHeapDefaultBase;
    uint32_t moduleBase = std::numeric_limits<uint32_t>::max();
    uint32_t moduleEnd = 0u;
    bool loadedAnySegment = false;

    for (uint16_t i = 0; i < header.phnum; i++)
    {
        const uint64_t phOffset =
            static_cast<uint64_t>(header.phoff) +
            static_cast<uint64_t>(i) * static_cast<uint64_t>(header.phentsize);
        if (phOffset + sizeof(ProgramHeader) > static_cast<uint64_t>(fileSize))
        {
            std::cerr << "ELF program header " << i << " is out of range." << std::endl;
            return false;
        }

        ProgramHeader ph{};
        file.seekg(static_cast<std::streamoff>(phOffset), std::ios::beg);
        if (!file.read(reinterpret_cast<char *>(&ph), sizeof(ph)))
        {
            std::cerr << "Failed to read ELF program header " << i << std::endl;
            return false;
        }

        if (ph.type != PT_LOAD || ph.memsz == 0u)
        {
            continue;
        }

        if (ph.filesz > ph.memsz)
        {
            std::cerr << "ELF segment " << i << " has filesz > memsz." << std::endl;
            return false;
        }

        const uint64_t segmentFileEnd = static_cast<uint64_t>(ph.offset) + static_cast<uint64_t>(ph.filesz);
        if (segmentFileEnd > static_cast<uint64_t>(fileSize))
        {
            std::cerr << "ELF segment " << i << " exceeds file bounds." << std::endl;
            return false;
        }

        const bool scratch =
            ph.vaddr >= PS2_SCRATCHPAD_BASE &&
            ph.vaddr < (PS2_SCRATCHPAD_BASE + PS2_SCRATCHPAD_SIZE);

        uint32_t physAddr = 0u;
        try
        {
            physAddr = m_memory.translateAddress(ph.vaddr);
        }
        catch (const std::exception &e)
        {
            std::cerr << "Failed to translate ELF segment " << i
                      << " virtual address 0x" << std::hex << ph.vaddr
                      << std::dec << ": " << e.what() << std::endl;
            return false;
        }
        const uint64_t regionSize = scratch ? static_cast<uint64_t>(PS2_SCRATCHPAD_SIZE)
                                            : static_cast<uint64_t>(PS2_RAM_SIZE);
        const uint64_t segmentMemEnd = static_cast<uint64_t>(physAddr) + static_cast<uint64_t>(ph.memsz);
        if (segmentMemEnd > regionSize)
        {
            std::cerr << "ELF segment " << i << " exceeds "
                      << (scratch ? "scratchpad" : "RDRAM")
                      << " bounds (vaddr=0x" << std::hex << ph.vaddr
                      << " memsz=0x" << ph.memsz << std::dec << ")." << std::endl;
            return false;
        }

        uint8_t *destBase = scratch ? m_memory.getScratchpad() : m_memory.getRDRAM();
        if (!destBase)
        {
            std::cerr << "ELF segment " << i << " has no destination memory backing." << std::endl;
            return false;
        }

        uint8_t *dest = destBase + physAddr;
        if (ph.filesz > 0u)
        {
            file.seekg(static_cast<std::streamoff>(ph.offset), std::ios::beg);
            if (!file.read(reinterpret_cast<char *>(dest), ph.filesz))
            {
                std::cerr << "Failed to read ELF segment " << i << " payload." << std::endl;
                return false;
            }
        }

        if (ph.memsz > ph.filesz)
        {
            std::memset(dest + ph.filesz, 0, ph.memsz - ph.filesz);
        }

        RUNTIME_LOG("Loading segment: 0x" << std::hex << ph.vaddr
                                          << " - 0x" << (static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.memsz))
                                          << " (filesz: 0x" << ph.filesz
                                          << ", memsz: 0x" << ph.memsz << ")"
                                          << std::dec << std::endl);

        if (!scratch)
        {
            maxLoadedRdramEnd = std::max(maxLoadedRdramEnd, static_cast<uint32_t>(segmentMemEnd));
        }

        if (ph.flags & 0x1u) // PF_X
        {
            const uint64_t execEnd = static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.filesz);
            if (execEnd <= std::numeric_limits<uint32_t>::max())
            {
                m_memory.registerCodeRegion(ph.vaddr, static_cast<uint32_t>(execEnd));
            }
        }

        loadedAnySegment = true;
        moduleBase = std::min(moduleBase, ph.vaddr);
        const uint64_t segmentVirtualEnd = static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.memsz);
        const uint32_t clampedVirtualEnd =
            (segmentVirtualEnd > std::numeric_limits<uint32_t>::max())
                ? std::numeric_limits<uint32_t>::max()
                : static_cast<uint32_t>(segmentVirtualEnd);
        moduleEnd = std::max(moduleEnd, clampedVirtualEnd);
    }

    if (!loadedAnySegment)
    {
        std::cerr << "ELF contains no loadable PT_LOAD segments." << std::endl;
        return false;
    }

    if (maxLoadedRdramEnd > PS2_RAM_SIZE)
    {
        maxLoadedRdramEnd = PS2_RAM_SIZE;
    }

    const uint32_t paddedEnd = (maxLoadedRdramEnd > (PS2_RAM_SIZE - kGuestHeapSafetyPad))
                                   ? PS2_RAM_SIZE
                                   : (maxLoadedRdramEnd + kGuestHeapSafetyPad);
    const uint32_t suggestedHeapBase = alignGuestHeapValue(paddedEnd, kGuestHeapDefaultAlignment);
    {
        std::lock_guard<std::mutex> lock(m_guestHeapMutex);
        if (!m_guestHeapConfigured)
        {
            const uint32_t hardLimit = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
            m_guestHeapSuggestedBase = std::min(suggestedHeapBase, hardLimit);
            m_guestHeapBase = m_guestHeapSuggestedBase;
            m_guestHeapEnd = m_guestHeapSuggestedBase;
            m_guestHeapLimit = hardLimit;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_asyncCallbackStackMutex);
        const uint32_t hardLimit = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
        m_asyncCallbackStackFloor = std::min(std::max(hardLimit, suggestedHeapBase), PS2_RAM_SIZE);
        m_asyncCallbackStackTop = PS2_RAM_SIZE;
        m_lowCallbackStackTop = 0x00100000u;
        m_lowCallbackStacksFull = false;
    }

    LoadedModule module;
    module.name = elfPath.substr(elfPath.find_last_of("/\\") + 1);
    module.baseAddress = (moduleBase == std::numeric_limits<uint32_t>::max()) ? 0x00100000u : moduleBase;
    module.size = (moduleEnd > module.baseAddress) ? static_cast<size_t>(moduleEnd - module.baseAddress) : 0u;
    module.active = true;

    m_loadedModules.push_back(module);

    uint32_t elfCrc32 = 0u;
    const bool elfCrc32Valid = computeFileCrc32(elfPath, elfCrc32);
    if (!elfCrc32Valid)
    {
        std::cerr << "[ps2xIOP] failed to compute ELF CRC32 for '" << elfPath << "'" << std::endl;
    }
    ps2x::iop::GameIdentity identity;
    identity.elfName = module.name;
    identity.entryPoint = m_cpuContext.pc;
    identity.crc32 = elfCrc32;
    std::string romError;
    if (!m_romDevice.configure(identity, &romError))
    {
        std::cerr << "[ROM0] failed to configure profile: " << romError << std::endl;
        return false;
    }

    m_iopSubsystem->reset();

    ps2_game_overrides::applyMatching(*this,
                                      elfPath,
                                      m_cpuContext.pc,
                                      elfCrc32,
                                      elfCrc32Valid);

    RUNTIME_LOG("ELF file loaded successfully. Entry point: 0x" << std::hex << m_cpuContext.pc << std::dec);
    return true;
}

const PS2Runtime::IoPaths &PS2Runtime::getIoPaths()
{
    return runtimeIoPaths();
}

void PS2Runtime::setIoPaths(const IoPaths &paths)
{
    IoPaths normalized = paths;
    normalized.elfPath = normalizeAbsolutePath(normalized.elfPath);
    normalized.elfDirectory = normalizeAbsolutePath(normalized.elfDirectory);
    normalized.hostRoot = normalizeAbsolutePath(normalized.hostRoot);
    normalized.cdRoot = normalizeAbsolutePath(normalized.cdRoot);
    normalized.mcRoot = normalizeAbsolutePath(normalized.mcRoot);
    normalized.cdImage = normalizeAbsolutePath(normalized.cdImage);

    if (normalized.elfDirectory.empty() && !normalized.elfPath.empty())
    {
        normalized.elfDirectory = normalized.elfPath.parent_path();
    }

    if (normalized.hostRoot.empty())
    {
        normalized.hostRoot = normalized.elfDirectory;
    }
    if (normalized.cdRoot.empty())
    {
        normalized.cdRoot = normalized.elfDirectory;
    }
    if (normalized.mcRoot.empty())
    {
        normalized.mcRoot = normalized.elfDirectory / "mc0";
    }

    runtimeIoPaths() = normalized;
}

void PS2Runtime::configureIoPathsFromElf(const std::string &elfPath)
{
    IoPaths paths = runtimeIoPaths();
    paths.elfPath = normalizeAbsolutePath(std::filesystem::path(elfPath));
    if (!paths.elfPath.empty())
    {
        paths.elfDirectory = paths.elfPath.parent_path();
    }

    if (!paths.elfDirectory.empty())
    {
        paths.hostRoot = paths.elfDirectory;
        paths.cdRoot = paths.elfDirectory;
        paths.mcRoot = paths.elfDirectory / "mc0";
    }

    setIoPaths(paths);
}

#ifdef PS2X_SPLIT_GAME
const PS2GameCodeTable &ps2GameCodeTable(); // ps2_game_code.cpp: loads the game code DLL on first use
extern std::atomic<const PS2GameCodeTable *> g_ps2GameCodeLoaded; // set once it is loaded
#endif

namespace
{
    // [cz-recomp] 2026-11-26: the generated function table. Built normally it is register_functions.cpp's, linked into
    // this executable; with PS2X_SPLIT_GAME it is in the game code DLL built on the player's PC, which hands it over
    // when it is loaded (ps2_game_code.cpp).
    struct FunctionTableView
    {
        uint32_t base;
        uint32_t end;
        uint32_t slotCount;
        PS2Runtime::RecompiledFunction *slots;
    };

    inline FunctionTableView functionTable()
    {
#ifdef PS2X_SPLIT_GAME
        // Every dispatch comes here: once loaded, one plain load (an acquire load is a plain mov on x86), as cheap as
        // reading the linked table's bounds.
        const PS2GameCodeTable *table = g_ps2GameCodeLoaded.load(std::memory_order_acquire);
        if (table == nullptr) [[unlikely]]
            table = &ps2GameCodeTable();
        return {table->base, table->end, table->slotCount, table->slots};
#else
        return {g_ps2RecompiledFunctionTableBase, g_ps2RecompiledFunctionTableEnd, g_ps2RecompiledFunctionTableSlotCount,
                g_ps2RecompiledFunctionTable};
#endif
    }

    bool generatedFunctionTableSlot(uint32_t address, uint32_t &slot)
    {
        const FunctionTableView table = functionTable();
        if ((address & 3u) != 0u || table.slotCount == 0u)
        {
            return false;
        }

        if (address < table.base || address >= table.end)
        {
            return false;
        }

        const uint32_t offset = address - table.base;
        slot = offset >> 2;
        return slot < table.slotCount;
    }
}

bool PS2Runtime::replaceFunction(uint32_t address, RecompiledFunction func)
{
    uint32_t slot = 0u;
    if (!generatedFunctionTableSlot(address, slot))
    {
        std::cerr << "[function-table] cannot replace guest PC 0x" << std::hex << address
                  << ": outside generated dense table [0x" << functionTable().base
                  << ", 0x" << functionTable().end << ")"
                  << std::dec << std::endl;
        return false;
    }

    functionTable().slots[slot] = func;
    return true;
}

bool PS2Runtime::registerFunction(uint32_t address, RecompiledFunction func)
{
    return replaceFunction(address, func);
}

bool PS2Runtime::hasFunction(uint32_t address) const
{
    uint32_t slot = 0u;
    return generatedFunctionTableSlot(address, slot) && functionTable().slots[slot] != nullptr;
}

const char *describeGuestBranchKind(PS2Runtime::GuestBranchKind kind)
{
    switch (kind)
    {
    case PS2Runtime::GuestBranchKind::DirectJump:
        return "DirectJump";
    case PS2Runtime::GuestBranchKind::DirectCall:
        return "DirectCall";
    case PS2Runtime::GuestBranchKind::IndirectJump:
        return "IndirectJump";
    case PS2Runtime::GuestBranchKind::IndirectCall:
        return "IndirectCall";
    case PS2Runtime::GuestBranchKind::Return:
        return "Return";
    default:
        return "Unknown";
    }
}

PS2Runtime::RecompiledFunction PS2Runtime::lookupFunction(uint32_t address)
{
    pushDispatchPc(address);

    uint32_t slot = 0u;
    if (generatedFunctionTableSlot(address, slot))
    {
        RecompiledFunction fn = functionTable().slots[slot];
        if (fn != nullptr)
        {
            return fn;
        }
    }

    std::cerr << "Error: No exact recompiled function for guest PC 0x" << std::hex << address
              << " tableBase=0x" << functionTable().base
              << " tableEnd=0x" << functionTable().end
              << " codeRegion=" << (m_memory.isCodeAddress(address) ? "yes" : "no")
              << " trace=" << formatDispatchHistory()
              << std::dec << std::endl;

    static RecompiledFunction missingFunction = [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t badPc = ctx->pc;
        runtime->reportMissingFunction(rdram,
                                       ctx,
                                       badPc,
                                       0u,
                                       PS2Runtime::GuestBranchKind::IndirectJump,
                                       "dispatch");
    };

    return missingFunction;
}

void PS2Runtime::setMissingFunctionPolicy(MissingFunctionPolicy policy)
{
    m_missingFunctionPolicy.store(static_cast<uint32_t>(policy), std::memory_order_release);
}

PS2Runtime::MissingFunctionPolicy PS2Runtime::missingFunctionPolicy() const
{
    return static_cast<MissingFunctionPolicy>(m_missingFunctionPolicy.load(std::memory_order_acquire));
}

void PS2Runtime::resetMissingFunctionReportOnce()
{
    m_missingFunctionReported.store(false, std::memory_order_release);
}

void PS2Runtime::reportMissingFunction(uint8_t *rdram,
                                       R5900Context *ctx,
                                       uint32_t targetPc,
                                       uint32_t sourcePc,
                                       GuestBranchKind kind,
                                       const char *debugName)
{
    const MissingFunctionPolicy policy = missingFunctionPolicy();
    const bool firstReport = !m_missingFunctionReported.exchange(true, std::memory_order_acq_rel);

    const uint32_t pc = ctx->pc;
    const uint32_t ra = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[31], 0));
    const uint32_t sp = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[29], 0));
    const uint32_t gp = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[28], 0));
    const uint32_t a0 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[4], 0));
    const uint32_t a1 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[5], 0));
    const uint32_t a2 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[6], 0));
    const uint32_t a3 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[7], 0));
    const uint32_t s0 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[16], 0));
    const uint32_t s1 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[17], 0));
    const uint32_t v0 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[2], 0));
    const uint32_t v1 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[3], 0));

    auto readGuestU32At = [rdram](uint32_t addr, uint32_t &out) -> bool
    {
        // TODO this !rdram exist only because of test fix those test later
        if (!rdram || addr > PS2_RAM_SIZE - sizeof(uint32_t))
        {
            out = 0u;
            return false;
        }

        std::memcpy(&out, rdram + addr, sizeof(uint32_t));
        return true;
    };

    auto readGuestU32Offset = [&readGuestU32At](uint32_t base, uint32_t offset, uint32_t &out) -> bool
    {
        if (base > PS2_RAM_SIZE - sizeof(uint32_t) || offset > PS2_RAM_SIZE - sizeof(uint32_t) - base)
        {
            out = 0u;
            return false;
        }

        return readGuestU32At(base + offset, out);
    };

    uint32_t a0Word0 = 0u;
    uint32_t a0Word4 = 0u;
    uint32_t a0Word8 = 0u;
    uint32_t a0WordC = 0u;
    const bool a0Readable =
        readGuestU32Offset(a0, 0x00u, a0Word0) &&
        readGuestU32Offset(a0, 0x04u, a0Word4) &&
        readGuestU32Offset(a0, 0x08u, a0Word8) &&
        readGuestU32Offset(a0, 0x0cu, a0WordC);

    uint32_t s0Word0 = 0u;
    uint32_t s0Word4 = 0u;
    uint32_t s0Word8 = 0u;
    uint32_t s0WordC = 0u;
    const bool s0Readable =
        readGuestU32Offset(s0, 0x00u, s0Word0) &&
        readGuestU32Offset(s0, 0x04u, s0Word4) &&
        readGuestU32Offset(s0, 0x08u, s0Word8) &&
        readGuestU32Offset(s0, 0x0cu, s0WordC);

    uint32_t recordWord0 = 0u;
    uint32_t recordWord4 = 0u;
    uint32_t recordWord8 = 0u;
    uint32_t recordWordC = 0u;
    const bool recordReadable =
        s0Readable && s0Word4 != 0u &&
        readGuestU32Offset(s0Word4, 0x00u, recordWord0) &&
        readGuestU32Offset(s0Word4, 0x04u, recordWord4) &&
        readGuestU32Offset(s0Word4, 0x08u, recordWord8) &&
        readGuestU32Offset(s0Word4, 0x0cu, recordWordC);

    uint32_t vtableSlot0 = 0u;
    uint32_t vtableSlot4 = 0u;
    uint32_t vtableSlot8 = 0u;
    uint32_t vtableSlotC = 0u;
    const bool vtableReadable =
        a0Readable && a0Word0 != 0u &&
        readGuestU32Offset(a0Word0, 0x00u, vtableSlot0) &&
        readGuestU32Offset(a0Word0, 0x04u, vtableSlot4) &&
        readGuestU32Offset(a0Word0, 0x08u, vtableSlot8) &&
        readGuestU32Offset(a0Word0, 0x0cu, vtableSlotC);

    if (firstReport)
    {
        std::ostringstream oss;
        oss << "[guest-branch:missing-target] kind=" << describeGuestBranchKind(kind)
            << " op=" << (debugName ? debugName : "<unknown>")
            << " source=0x" << std::hex << sourcePc
            << " target=0x" << targetPc
            << " pc=0x" << pc
            << " ra=0x" << ra
            << " sp=0x" << sp
            << " gp=0x" << gp
            << " a0=0x" << a0
            << " a1=0x" << a1
            << " a2=0x" << a2
            << " a3=0x" << a3
            << " s0=0x" << s0
            << " s1=0x" << s1
            << " v0=0x" << v0
            << " v1=0x" << v1
            << " a0Readable=" << (a0Readable ? "yes" : "no")
            << " a0[0]=0x" << a0Word0
            << " a0[4]=0x" << a0Word4
            << " a0[8]=0x" << a0Word8
            << " a0[c]=0x" << a0WordC
            << " s0Readable=" << (s0Readable ? "yes" : "no")
            << " s0[0]=0x" << s0Word0
            << " s0[4]=0x" << s0Word4
            << " s0[8]=0x" << s0Word8
            << " s0[c]=0x" << s0WordC
            << " recordReadable=" << (recordReadable ? "yes" : "no")
            << " record[0]=0x" << recordWord0
            << " record[4]=0x" << recordWord4
            << " record[8]=0x" << recordWord8
            << " record[c]=0x" << recordWordC
            << " vtableReadable=" << (vtableReadable ? "yes" : "no")
            << " vtbl[0]=0x" << vtableSlot0
            << " vtbl[4]=0x" << vtableSlot4
            << " vtbl[8]=0x" << vtableSlot8
            << " vtbl[c]=0x" << vtableSlotC
            << " codeRegion=" << (m_memory.isCodeAddress(targetPc) ? "yes" : "no")
            << " policy=" << static_cast<uint32_t>(policy)
            << " trace=" << formatDispatchHistory()
            << std::dec;

        static std::mutex s_missingFunctionLogMutex;
        {
            std::lock_guard<std::mutex> lock(s_missingFunctionLogMutex);
            std::cerr << oss.str() << std::endl;
        }
    }

    if (firstReport && policy == MissingFunctionPolicy::BreakOnce)
    {
#if defined(_MSC_VER)
        __debugbreak();
#endif // TODO others breakpoints
    }

    if (ctx)
    {
        ctx->pc = targetPc;
    }

    if (policy == MissingFunctionPolicy::Stop)
    {
        requestStop();
    }
}

bool PS2Runtime::dispatchGuestBranch(uint8_t *rdram,
                                     R5900Context *ctx,
                                     uint32_t targetPc,
                                     uint32_t sourcePc,
                                     uint32_t fallthroughPc,
                                     GuestBranchKind kind,
                                     const char *debugName)
{
    ctx->pc = targetPc;
    const bool isCall = (kind == GuestBranchKind::DirectCall || kind == GuestBranchKind::IndirectCall);

    // Every inter-function transfer is also a deterministic EE safe point.
    // Backward edges inside generated functions use eeCheckpointDue(), while
    // this charge bounds straight-line call chains that have no local loop.
    if (m_eeScheduler && m_eeScheduler->checkpointDue(EeScheduler::kGuestDispatchCycles))
    {
        return false;
    }

    if (!isCall)
    {
        if (!hasFunction(targetPc))
        {
            reportMissingFunction(rdram, ctx, targetPc, sourcePc, kind, debugName);
        }

        ctx->pc = targetPc;
        return false;
    }

    if (!hasFunction(targetPc))
    {
        reportMissingFunction(rdram, ctx, targetPc, sourcePc, kind, debugName);

        const MissingFunctionPolicy policy = missingFunctionPolicy();

        if (policy == MissingFunctionPolicy::SkipCallDebug && isCall)
        {
            ctx->pc = fallthroughPc;
            return true;
        }

        if (policy == MissingFunctionPolicy::ContinueToTarget)
        {
            ctx->pc = targetPc;
            // if you need the app to keep open to open debug pannel change this to false
            return false;
        }

        return false;
    }

    RecompiledFunction targetFn = lookupFunction(targetPc);
    const uint32_t entryPc = ctx->pc;
    targetFn(rdram, ctx, this);

    if (isStopRequested() || ctx->pc == 0u)
    {
        return false;
    }

    if (ctx->pc == entryPc)
    {
        ctx->pc = fallthroughPc;
    }

    return ctx->pc == fallthroughPc;
}

void PS2Runtime::SignalException(R5900Context *ctx, PS2Exception exception)
{
    if (exception == EXCEPTION_INTEGER_OVERFLOW)
    {
        HandleIntegerOverflow(ctx);
        return;
    }

    raiseCop0Exception(ctx, static_cast<uint32_t>(exception),
                       exception == EXCEPTION_TLB_REFILL);
}

PS2_HOST_DATA bool (*g_tc3Vu0Native)(VU1State&,uint8_t*,const uint8_t*,uint32_t,uint64_t,uint32_t,uint32_t)=nullptr;
PS2_HOST_DATA bool (*g_tc3Vu0Direct)(R5900Context*,uint8_t*,const uint8_t*,uint32_t,uint64_t)=nullptr;
// [tc3-recomp] 2026-11-28: the hit-test loop of the game-code DLL (tc3_vu0_native.cpp hitStripRun), for the split build
PS2_HOST_DATA int (*g_tc3Vu0HitStripMode)()=nullptr;
PS2_HOST_DATA bool (*g_tc3Vu0HitStrip)(uint8_t*,R5900Context*,PS2Runtime*,const uint8_t*,uint8_t*,uint64_t,const uint8_t*)=nullptr;
PS2_HOST_DATA bool (*g_tc3Vu0DirectAny)(R5900Context*,uint8_t*,const uint8_t*,uint32_t,uint64_t,uint32_t)=nullptr; // [tc3-recomp] TC3_VU0_DIRECT_ALL
void PS2Runtime::executeVU0Microprogram(uint8_t *rdram, R5900Context *ctx, uint32_t address)
{
    (void)rdram;

    uint8_t *const vu0Code = m_memory.getVU0Code();
    uint8_t *const vu0Data = m_memory.getVU0Data();
    const uint32_t startPC = address & ~0x7u;

    if (!vu0Code || !vu0Data || startPC + 8u > PS2_VU0_CODE_SIZE)
    {
        seedVu0IdleSuccess(ctx);
        return;
    }

    static const bool profile=std::getenv("TC3_VU0_PROFILE")!=nullptr;
    // [tc3-recomp] TC3_VU0_DIRECT=1: the hand-written entry 0 works on the context itself (src/game/tc3_vu0_native.cpp
    // runDirect0); 2 = run it on a copy and compare the whole context with the usual path's result.
    static const int direct=[] {const char* p=std::getenv("TC3_VU0_DIRECT");return p?std::atoi(p):0;}();
    // [tc3-recomp] 2026-11-20: built only in the compare mode. As a plain local its constructor cleared the whole EE
    // context (a memset of about 2 KB) on every VU0 call, thousands a frame.
    std::optional<R5900Context> directShadow;bool directShadowDone=false;
    // [tc3-recomp] 2026-11-20: the other generated programs go direct too (TC3_VU0_DIRECT_ALL=1, runDirectAny; it
    // declines when off). Compare mode: the direct run works on a copy of the context and of VU0 data memory (a program
    // may write it), the data is put back for the usual path, and both the context and the data are compared after.
    static std::array<uint8_t,PS2_VU0_DATA_SIZE> directDataBefore,directData;
    if(direct!=0&&g_tc3Vu0Direct&&!profile) {
        const uint64_t generation=m_memory.getVU0CodeGeneration();
        if(direct==1) {
            if(startPC==0u&&g_tc3Vu0Direct(ctx,vu0Data,vu0Code,PS2_VU0_CODE_SIZE,generation)) return;
            if(g_tc3Vu0DirectAny&&g_tc3Vu0DirectAny(ctx,vu0Data,vu0Code,PS2_VU0_CODE_SIZE,generation,startPC)) return;
        } else {
            directShadow.emplace(*ctx);
            std::memcpy(directDataBefore.data(),vu0Data,PS2_VU0_DATA_SIZE);
            directShadowDone=(startPC==0u&&g_tc3Vu0Direct(&*directShadow,vu0Data,vu0Code,PS2_VU0_CODE_SIZE,generation))||
                             (g_tc3Vu0DirectAny&&g_tc3Vu0DirectAny(&*directShadow,vu0Data,vu0Code,PS2_VU0_CODE_SIZE,generation,startPC));
            if(directShadowDone) {
                std::memcpy(directData.data(),vu0Data,PS2_VU0_DATA_SIZE);
                std::memcpy(vu0Data,directDataBefore.data(),PS2_VU0_DATA_SIZE);
            }
        }
    }
    const auto profileStart=profile?std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
    static const bool native=[] {const char* p=std::getenv("TC3_VU0_NATIVE");return p&&p[0]=='1';}();
    static const bool verifyNative=std::getenv("TC3_VU0_NATIVE_VERIFY")!=nullptr;
    static bool nativeFailed=false;bool usedNative=false;
    // [tc3-recomp] TC3_VU0_LIGHT_RESET=1: a native VU0 program only uses the register state, so the interpreter's
    // scheduler and pipelines are not cleared for it (reset() was 1.3% of the game thread); if the native code
    // declines the call, the full reset is done before the interpreter runs.
    static const bool lightResetOn=[] {const char* p=std::getenv("TC3_VU0_LIGHT_RESET");return p&&p[0]=='1';}();
    const bool lightReset=lightResetOn&&native&&!nativeFailed&&g_tc3Vu0Native&&!verifyNative;
    if(lightReset) m_vu0.tc3ResetStateOnly(); else m_vu0.reset();
    copyVu0ContextToState(ctx, m_vu0.state());
    VU1State inputState;if(native&&verifyNative) inputState=m_vu0.state();
    std::array<uint8_t,PS2_VU0_DATA_SIZE> inputData;
    if(native&&verifyNative) std::memcpy(inputData.data(),vu0Data,inputData.size());
    if(native&&!nativeFailed&&g_tc3Vu0Native) {m_vu0.state().top=0;m_vu0.state().itop=ctx->vu0_itop;usedNative=g_tc3Vu0Native(m_vu0.state(),vu0Data,vu0Code,PS2_VU0_CODE_SIZE,m_memory.getVU0CodeGeneration(),startPC,4096);}
    if(lightReset&&!usedNative) {m_vu0.reset();copyVu0ContextToState(ctx, m_vu0.state());}
    {
        // [tc3-recomp] probe (TC3_VU0_MISS=1): which VU0 entry points still run in the interpreter, and how often.
        static const bool missProbe=std::getenv("TC3_VU0_MISS")!=nullptr;
        if(missProbe&&!usedNative) {
            static std::map<uint32_t,uint64_t> misses;static uint64_t total=0;
            ++misses[startPC];
            // and its code image, once per distinct image at that entry, at its 300th interpreted call:
            // logs/vu0_miss_<entry>_<hash>.bin for tools/generate_vu0.py
            {
                // [tc2-recomp] the image's hash only when the game has loaded new microcode (it was every call)
                static uint64_t hashedGeneration=~0ull,h=0;
                if(m_memory.getVU0CodeGeneration()!=hashedGeneration) {
                    hashedGeneration=m_memory.getVU0CodeGeneration();
                    h=0xcbf29ce484222325ull;for(uint32_t i=0;i<PS2_VU0_CODE_SIZE;++i) h=(h^vu0Code[i])*0x100000001b3ull;
                }
                static std::map<std::pair<uint32_t,uint64_t>,uint32_t> seen;
                if(++seen[{startPC,h}]==300u) {
                    char name[96];std::snprintf(name,sizeof(name),"..\\..\\logs\\vu0_miss_%04x_%08x.bin",startPC,static_cast<uint32_t>(h));
                    if(FILE* f=std::fopen(name,"wb")) {std::fwrite(vu0Code,1,PS2_VU0_CODE_SIZE,f);std::fclose(f);}
                }
            }
            if((++total&0x3FFu)==0u) {
                std::fprintf(stderr,"[tc3:vu0-miss] %llu interpreted calls:",static_cast<unsigned long long>(total));
                for(const auto& [pc,n]:misses) std::fprintf(stderr," 0x%03x:%llu",pc,static_cast<unsigned long long>(n));
                std::fprintf(stderr," (code generation %llu)\n",static_cast<unsigned long long>(m_memory.getVU0CodeGeneration()));
            }
        }
    }
    if(usedNative&&verifyNative) {
        static VU1Interpreter reference(VU1Interpreter::Unit::VU0);reference.reset();reference.state()=inputState;
        reference.execute(vu0Code,PS2_VU0_CODE_SIZE,inputData.data(),PS2_VU0_DATA_SIZE,m_gs,&m_memory,startPC,0,ctx->vu0_itop,4096);
        auto expected=reference.state();auto actual=m_vu0.state();
        static bool fuzzDone=false;
        if(!fuzzDone&&std::getenv("TC3_VU0_NATIVE_FUZZ")) {
            fuzzDone=true;uint32_t rng=0x65e80317u;auto random=[&] {rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;};
            const uint32_t edge[]={0u,0x80000000u,1u,0x80000001u,0x007fffffu,0x00800000u,0x7f7fffffu,0xff7fffffu,0x7f800000u,0xff800000u,0x7fc00001u,0x3f800000u};
            uint32_t failures=0;auto oracle=std::make_unique<VU1Interpreter>(VU1Interpreter::Unit::VU0);
            for(uint32_t trial=0;trial<2048;++trial) {
                VU1State input=inputState;input.top=0;input.itop=ctx->vu0_itop;
                for(auto& reg:input.vf) for(float& lane:reg) {uint32_t bits=(trial&1)?edge[random()%std::size(edge)]:random();std::memcpy(&lane,&bits,4);}
                for(int32_t& vi:input.vi) vi=int16_t(random());
                for(float& lane:input.acc) {uint32_t bits=edge[random()%std::size(edge)];std::memcpy(&lane,&bits,4);}
                input.status=random()&0xfff;input.mac=random()&0xffff;
                std::array<uint8_t,PS2_VU0_DATA_SIZE> candidateData,refData;
                for(size_t at=0;at<candidateData.size();at+=4) {uint32_t bits=(trial&2)?edge[random()%std::size(edge)]:random();std::memcpy(candidateData.data()+at,&bits,4);}
                refData=candidateData;auto candidate=input;
                const bool accepted=g_tc3Vu0Native(candidate,candidateData.data(),vu0Code,PS2_VU0_CODE_SIZE,m_memory.getVU0CodeGeneration(),startPC,4096);
                oracle->reset();oracle->state()=input;
                oracle->execute(vu0Code,PS2_VU0_CODE_SIZE,refData.data(),PS2_VU0_DATA_SIZE,m_gs,&m_memory,startPC,0,ctx->vu0_itop,4096);
                if(!accepted||std::memcmp(&candidate,&oracle->state(),sizeof(candidate))||candidateData!=refData) {
                    ++failures;std::fprintf(stderr,"[tc3:vu0-fuzz] trial%u DIFFERED\n",trial);break;
                }
            }
            auto rejected=inputState;auto untouched=rejected;auto smallData=inputData;
            if(g_tc3Vu0Native(rejected,smallData.data(),vu0Code,PS2_VU0_CODE_SIZE,m_memory.getVU0CodeGeneration(),startPC,1)||
               std::memcmp(&rejected,&untouched,sizeof(rejected))||smallData!=inputData) ++failures;
            rejected=inputState;untouched=rejected;smallData=inputData;
            if(g_tc3Vu0Native(rejected,smallData.data(),vu0Code,PS2_VU0_CODE_SIZE,m_memory.getVU0CodeGeneration(),startPC,51)||
               std::memcmp(&rejected,&untouched,sizeof(rejected))||smallData!=inputData) ++failures;
            auto exactBudget=inputState;exactBudget.top=0;exactBudget.itop=ctx->vu0_itop;auto exactData=inputData;
            oracle->reset();oracle->state()=inputState;
            oracle->execute(vu0Code,PS2_VU0_CODE_SIZE,inputData.data(),PS2_VU0_DATA_SIZE,m_gs,&m_memory,startPC,0,ctx->vu0_itop,52);
            if(!g_tc3Vu0Native(exactBudget,exactData.data(),vu0Code,PS2_VU0_CODE_SIZE,m_memory.getVU0CodeGeneration(),startPC,52)||
               std::memcmp(&exactBudget,&oracle->state(),sizeof(exactBudget))||exactData!=inputData) ++failures;
            // Restore the real-call reference data used by the surrounding verification.
            std::memcpy(inputData.data(),vu0Data,inputData.size());
            std::array<uint8_t,PS2_VU0_CODE_SIZE> badCode;std::memcpy(badCode.data(),vu0Code,badCode.size());badCode[0]^=1;
            if(g_tc3Vu0Native(rejected,smallData.data(),badCode.data(),PS2_VU0_CODE_SIZE,m_memory.getVU0CodeGeneration(),startPC,4096)||
               std::memcmp(&rejected,&untouched,sizeof(rejected))||smallData!=inputData) ++failures;
            std::fprintf(stderr,"[tc3:vu0-fuzz] 2048 perturbed inputs +budget/code guards: %u failures\n",failures);
            if(failures) nativeFailed=true;
        }

        // execute() publishes TOP/ITOP before the first pair.
        actual.top=0;actual.itop=ctx->vu0_itop;m_vu0.state().top=0;m_vu0.state().itop=ctx->vu0_itop;
        static uint64_t checks=0,bad=0;++checks;
        if(std::memcmp(&expected,&actual,sizeof(actual))||std::memcmp(inputData.data(),vu0Data,inputData.size())) {
            ++bad;nativeFailed=true;std::fprintf(stderr,"[tc3:vu0-verify] MISMATCH pc=%x cycles=%llu/%llu mac=%x/%x status=%x/%x\n",startPC,
            static_cast<unsigned long long>(expected.cycles),static_cast<unsigned long long>(actual.cycles),expected.mac,actual.mac,expected.status,actual.status);
            m_vu0.state()=expected;std::memcpy(vu0Data,inputData.data(),inputData.size());
            const auto* a=reinterpret_cast<const uint8_t*>(&expected);const auto* b=reinterpret_cast<const uint8_t*>(&actual);
            for(size_t i=0;i<sizeof(actual);++i) if(a[i]!=b[i]) std::fprintf(stderr,"[tc3:vu0-diff] byte%zu %02x/%02x\n",i,a[i],b[i]);
        }
        if((checks&4095)==0||bad) std::fprintf(stderr,"[tc3:vu0-verify] %llu checked, %llu differed\n",static_cast<unsigned long long>(checks),static_cast<unsigned long long>(bad));
    }
    if(!usedNative) m_vu0.execute(vu0Code, PS2_VU0_CODE_SIZE,
                  vu0Data, PS2_VU0_DATA_SIZE,
                  m_gs, &m_memory,
                  startPC, 0u, ctx->vu0_itop, 4096);
    copyVu0StateToContext(m_vu0.state(), ctx);
    if(directShadowDone) {
        static uint64_t checked=0,differ=0;
        ++checked;
        const bool dataDiffer=std::memcmp(directData.data(),vu0Data,PS2_VU0_DATA_SIZE)!=0;
        const bool contextDiffer=std::memcmp(&*directShadow,ctx,sizeof(R5900Context))!=0;
        if(dataDiffer||contextDiffer) ++differ;
        if(dataDiffer&&differ<=5) std::fprintf(stderr,"[tc3:vu0-direct] VU0 data memory differs after entry 0x%03x\n",startPC);
        if(contextDiffer&&differ<=5) {
            const uint8_t* a=reinterpret_cast<const uint8_t*>(&*directShadow);const uint8_t* b=reinterpret_cast<const uint8_t*>(ctx);
            size_t at=0;while(a[at]==b[at]) ++at;
            std::fprintf(stderr,"[tc3:vu0-direct] entry 0x%03x: context differs at byte %zu of %zu (vu0_vf at %zu, vi at %zu)\n",startPC,at,sizeof(R5900Context),
                         static_cast<size_t>(reinterpret_cast<const uint8_t*>(&ctx->vu0_vf[0])-b),static_cast<size_t>(reinterpret_cast<const uint8_t*>(&ctx->vi[0])-b));
        }
        if((checked&0x3FFFFu)==0u) std::fprintf(stderr,"[tc3:vu0-direct] checked=%llu differ=%llu\n",static_cast<unsigned long long>(checked),static_cast<unsigned long long>(differ));
    }
    if(profile) {
        struct Stat {uint64_t calls=0,ns=0,cycles=0;};static std::array<Stat,512> stats{};
        static const auto began=profileStart;static auto last=began;static bool dumped=false;
        const auto now=std::chrono::steady_clock::now();auto& row=stats[startPC/8];
        ++row.calls;row.ns+=std::chrono::duration_cast<std::chrono::nanoseconds>(now-profileStart).count();row.cycles+=m_vu0.state().cycles;
        // [tc3-recomp] The game loads different VU0 microcode at different times, so each entry point gets its own
        // image, taken at its 2000th call: logs/vu0_code_<entry>.bin (read by tools/generate_vu0.py).
        if(row.calls==2000) {
            char path[64];std::snprintf(path,sizeof(path),"../../logs/vu0_code_%04x.bin",startPC);
            if(FILE* f=std::fopen(path,"wb")) {std::fwrite(vu0Code,1,PS2_VU0_CODE_SIZE,f);std::fclose(f);}
        }
        if(!dumped&&std::chrono::duration<double>(now-began).count()>20) {
            if(FILE* f=std::fopen("../../logs/vu0_profile_code.bin","wb")) {std::fwrite(vu0Code,1,PS2_VU0_CODE_SIZE,f);std::fclose(f);dumped=true;}
        }
        if(std::chrono::duration<double>(now-last).count()>5) {
            if(FILE* f=std::fopen("../../logs/vu0_entry_profile.txt","w")) {
                for(uint32_t i=0;i<stats.size();++i) if(stats[i].calls) std::fprintf(f,"%04x calls=%llu ns=%llu cycles=%llu\n",i*8,
                    static_cast<unsigned long long>(stats[i].calls),static_cast<unsigned long long>(stats[i].ns),static_cast<unsigned long long>(stats[i].cycles));
                std::fclose(f);
            }last=now;
        }
    }

}

void PS2Runtime::vu0StartMicroProgram(uint8_t *rdram, R5900Context *ctx, uint32_t address)
{
    // VCALLMS and VCALLMSR both route here.
    // [tc2-recomp] The program is not run here but at the next point the EE would wait for VU0 (vu0Sync: an
    // interlocked move, any other COP2 operation, a read of VPU_STAT, the next VCALLMS). On the console VU0 runs
    // alongside the EE, and Time Crisis II's sprite routine (FUN_001000c8) relies on it: it starts a program with
    // VCALLMS and writes that program's inputs with non-interlocked QMTC2 on the next four instructions, and reads
    // the previous program's results with non-interlocked QMFC2 just after starting the next one. Run to completion
    // at the VCALLMS, every program saw the inputs of the element before (the main menu's sprites collapsed to
    // dots and its discs to bursts of lines). TC3_VU0_DEFER=0 runs programs at the VCALLMS as before.
    static const bool defer = [] { const char *v = std::getenv("TC3_VU0_DEFER"); return !(v && v[0] == '0'); }();
    vu0Sync(rdram, ctx);
    if (defer)
    {
        ctx->vu0_pending_start = address + 1u;
        return;
    }
    executeVU0Microprogram(rdram, ctx, address);
}

void PS2Runtime::vu0Sync(uint8_t *rdram, R5900Context *ctx)
{
    if (const uint32_t pending = ctx->vu0_pending_start)
    {
        ctx->vu0_pending_start = 0u;
        executeVU0Microprogram(rdram, ctx, pending - 1u);
    }
}

void PS2Runtime::handleSyscall(uint8_t *rdram, R5900Context *ctx)
{
    handleSyscall(rdram, ctx, 0);
}

void PS2Runtime::handleSyscall(uint8_t *rdram, R5900Context *ctx, uint32_t encodedSyscallId)
{
    if (ctx->in_delay_slot)
    {
        throw std::runtime_error("Attempted to execute a syscall inside a branch delay slot! "
                                 "This breaks the atomic basic block model and is structurally unsupported by the emulator.");
    }

    const uint32_t syscallId = (encodedSyscallId != 0u)
                                   ? encodedSyscallId
                                   : getRegU32(ctx, 3); // $v1 / $3 is the EE kernel syscall number

    if (ps2_syscalls::dispatchNumericSyscall(syscallId, rdram, ctx, this))
    {
        return;
    }

    // God help you
    ps2_syscalls::TODO(rdram, ctx, this, encodedSyscallId);
}

void PS2Runtime::handleBreak(uint8_t *rdram, R5900Context *ctx)
{
    raiseCop0Exception(ctx, EXCEPTION_BREAKPOINT);
}

void PS2Runtime::drainCompletedDmacHandlers(uint8_t *rdram)
{
    for (uint32_t cause : m_memory.consumeCompletedDmacCauses())
    {
        ps2_syscalls::dispatchDmacHandlersForCause(rdram, this, cause);
    }
}

void PS2Runtime::handleTrap(uint8_t *rdram, R5900Context *ctx)
{
    raiseCop0Exception(ctx, EXCEPTION_TRAP);
}

void PS2Runtime::handleTLBR(uint8_t *rdram, R5900Context *ctx)
{
    uint32_t vpn = 0;
    uint32_t pfn = 0;
    uint32_t mask = 0;
    bool valid = false;

    const uint32_t index = ctx->cop0_index & 0x3Fu;
    if (!m_memory.tlbRead(index, vpn, pfn, mask, valid))
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    // Preserve low ASID bits in EntryHi.
    ctx->cop0_entryhi = (ctx->cop0_entryhi & 0x00000FFFu) | (vpn & 0xFFFFF000u);
    ctx->cop0_entrylo0 = (ctx->cop0_entrylo0 & ~0x03FFFFC2u) |
                         ((pfn & 0x000FFFFFu) << 6) |
                         (valid ? 0x2u : 0u);
    ctx->cop0_pagemask = mask & 0x01FFE000u;
}

void PS2Runtime::handleTLBWI(uint8_t *rdram, R5900Context *ctx)
{
    const uint32_t index = ctx->cop0_index & 0x3Fu;
    const uint32_t vpn = ctx->cop0_entryhi & 0xFFFFF000u;
    const uint32_t pfn = (ctx->cop0_entrylo0 >> 6) & 0x000FFFFFu;
    const uint32_t mask = ctx->cop0_pagemask & 0x01FFE000u;
    const bool valid = (ctx->cop0_entrylo0 & 0x2u) != 0u;

    if (!m_memory.tlbWrite(index, vpn, pfn, mask, valid))
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
    }
}

void PS2Runtime::handleTLBWR(uint8_t *rdram, R5900Context *ctx)
{
    const uint32_t entryCount = static_cast<uint32_t>(m_memory.tlbEntryCount());
    if (entryCount == 0)
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    const uint32_t wired = std::min(ctx->cop0_wired, entryCount - 1);
    uint32_t random = ctx->cop0_random % entryCount;
    if (random < wired)
    {
        random = wired;
    }

    const uint32_t vpn = ctx->cop0_entryhi & 0xFFFFF000u;
    const uint32_t pfn = (ctx->cop0_entrylo0 >> 6) & 0x000FFFFFu;
    const uint32_t mask = ctx->cop0_pagemask & 0x01FFE000u;
    const bool valid = (ctx->cop0_entrylo0 & 0x2u) != 0u;

    if (!m_memory.tlbWrite(random, vpn, pfn, mask, valid))
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    // Keep COP0 bookkeeping in sync with the selected slot.
    ctx->cop0_index = (ctx->cop0_index & ~0x3Fu) | (random & 0x3Fu);
    ctx->cop0_random = (random <= wired) ? (entryCount - 1) : (random - 1);
}

void PS2Runtime::handleTLBP(uint8_t *rdram, R5900Context *ctx)
{
    const int32_t index = m_memory.tlbProbe(ctx->cop0_entryhi & 0xFFFFF000u);
    if (index >= 0)
    {
        ctx->cop0_index = (ctx->cop0_index & ~0x8000003Fu) |
                          (static_cast<uint32_t>(index) & 0x3Fu);
    }
    else
    {
        // MIPS sets probe failure bit (P) in Index[31].
        ctx->cop0_index |= 0x80000000u;
    }
}

void PS2Runtime::clearLLBit(R5900Context *ctx)
{
    // LL/SC reservation is tracked separately from COP0 Status.
    ctx->llbit = 0;
    ctx->lladdr = 0;
}

uint32_t PS2Runtime::alignGuestHeapValue(uint32_t value, uint32_t alignment)
{
    if (alignment == 0)
    {
        return value;
    }

    const uint32_t mask = alignment - 1u;
    if (value > (std::numeric_limits<uint32_t>::max() - mask))
    {
        return std::numeric_limits<uint32_t>::max();
    }
    return (value + mask) & ~mask;
}

bool PS2Runtime::isGuestHeapAlignmentValid(uint32_t alignment)
{
    return alignment != 0u && (alignment & (alignment - 1u)) == 0u;
}

uint32_t PS2Runtime::normalizeGuestHeapAlignment(uint32_t alignment)
{
    if (!isGuestHeapAlignmentValid(alignment))
    {
        return kGuestHeapDefaultAlignment;
    }
    return std::max(alignment, kGuestHeapDefaultAlignment);
}

uint32_t PS2Runtime::clampGuestHeapBase(uint32_t guestBase) const
{
    uint32_t normalized = guestBase;
    if (normalized >= PS2_RAM_SIZE)
    {
        normalized &= PS2_RAM_MASK;
    }
    const uint32_t hardLimit = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
    return std::min(normalized, hardLimit);
}

uint32_t PS2Runtime::clampGuestHeapLimit(uint32_t guestLimit) const
{
    const uint32_t hardLimit = std::min(kGuestHeapHardLimit, PS2_RAM_SIZE);
    if (guestLimit == 0u || guestLimit > hardLimit)
    {
        return hardLimit;
    }
    return guestLimit;
}

void PS2Runtime::resetGuestHeapLocked(uint32_t guestBase, uint32_t guestLimit)
{
    uint32_t base = alignGuestHeapValue(clampGuestHeapBase(guestBase), kGuestHeapDefaultAlignment);
    uint32_t limit = clampGuestHeapLimit(guestLimit);
    if (base == 0u)
    {
        const uint32_t fallbackBase = (m_guestHeapSuggestedBase != 0u) ? m_guestHeapSuggestedBase : kGuestHeapDefaultBase;
        base = alignGuestHeapValue(clampGuestHeapBase(fallbackBase), kGuestHeapDefaultAlignment);
    }

    if (limit <= base)
    {
        base = alignGuestHeapValue(clampGuestHeapBase(m_guestHeapSuggestedBase), kGuestHeapDefaultAlignment);
        limit = clampGuestHeapLimit(0u);
    }

    if (limit <= base)
    {
        base = 0u;
        limit = 0u;
    }

    m_guestHeapBlocks.clear();
    if (limit > base)
    {
        m_guestHeapBlocks.push_back({base, limit - base, true});
    }

    m_guestHeapBase = base;
    m_guestHeapEnd = base;
    m_guestHeapLimit = limit;
    m_guestHeapConfigured = true;
}

void PS2Runtime::ensureGuestHeapInitializedLocked()
{
    if (m_guestHeapConfigured)
    {
        return;
    }

    const uint32_t suggested = (m_guestHeapSuggestedBase == 0u) ? kGuestHeapDefaultBase : m_guestHeapSuggestedBase;
    resetGuestHeapLocked(suggested, clampGuestHeapLimit(0u));
}

int32_t PS2Runtime::findGuestHeapBlockIndexLocked(uint32_t guestAddr) const
{
    const uint32_t normalizedAddr = guestAddr & PS2_RAM_MASK;
    for (size_t i = 0; i < m_guestHeapBlocks.size(); ++i)
    {
        const GuestHeapBlock &block = m_guestHeapBlocks[i];
        if (!block.free && block.addr == normalizedAddr)
        {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

uint32_t PS2Runtime::allocateGuestBlockLocked(uint32_t size, uint32_t alignment)
{
    if (size == 0u)
    {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    if (size > (std::numeric_limits<uint32_t>::max() - (kGuestHeapDefaultAlignment - 1u)))
    {
        return 0u;
    }

    const uint32_t allocSize = alignGuestHeapValue(size, kGuestHeapDefaultAlignment);
    if (allocSize == 0u)
    {
        return 0u;
    }

    for (size_t i = 0; i < m_guestHeapBlocks.size(); ++i)
    {
        const GuestHeapBlock block = m_guestHeapBlocks[i];
        if (!block.free)
        {
            continue;
        }

        const uint64_t blockStart = block.addr;
        const uint64_t blockEnd = blockStart + static_cast<uint64_t>(block.size);
        const uint32_t alignedAddr = alignGuestHeapValue(block.addr, normalizedAlignment);
        if (alignedAddr < block.addr)
        {
            continue;
        }

        const uint64_t alignedStart = alignedAddr;
        if (alignedStart > blockEnd)
        {
            continue;
        }

        const uint64_t allocEnd = alignedStart + static_cast<uint64_t>(allocSize);
        if (allocEnd > blockEnd)
        {
            continue;
        }

        const uint32_t prefixSize = static_cast<uint32_t>(alignedStart - blockStart);
        const uint32_t suffixSize = static_cast<uint32_t>(blockEnd - allocEnd);

        std::vector<GuestHeapBlock> replacement;
        replacement.reserve(3);
        if (prefixSize > 0u)
        {
            replacement.push_back({block.addr, prefixSize, true});
        }
        replacement.push_back({alignedAddr, allocSize, false});
        if (suffixSize > 0u)
        {
            replacement.push_back({static_cast<uint32_t>(allocEnd), suffixSize, true});
        }

        m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i));
        m_guestHeapBlocks.insert(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i),
                                 replacement.begin(),
                                 replacement.end());

        m_guestHeapEnd = std::max(m_guestHeapEnd, static_cast<uint32_t>(allocEnd));
        return alignedAddr;
    }

    return 0u;
}

void PS2Runtime::coalesceGuestHeapLocked()
{
    if (m_guestHeapBlocks.empty())
    {
        return;
    }

    size_t i = 1;
    while (i < m_guestHeapBlocks.size())
    {
        GuestHeapBlock &prev = m_guestHeapBlocks[i - 1];
        GuestHeapBlock &curr = m_guestHeapBlocks[i];
        const uint64_t prevEnd = static_cast<uint64_t>(prev.addr) + static_cast<uint64_t>(prev.size);
        if (prev.free && curr.free && prevEnd == curr.addr)
        {
            prev.size += curr.size;
            m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

void PS2Runtime::freeGuestBlockLocked(uint32_t guestAddr)
{
    const int32_t index = findGuestHeapBlockIndexLocked(guestAddr);
    if (index < 0)
    {
        return;
    }

    m_guestHeapBlocks[static_cast<size_t>(index)].free = true;
    coalesceGuestHeapLocked();
}

void PS2Runtime::configureGuestHeap(uint32_t guestBase, uint32_t guestLimit)
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    uint32_t normalizedBase = alignGuestHeapValue(clampGuestHeapBase(guestBase), kGuestHeapDefaultAlignment);
    if (normalizedBase == 0u)
    {
        normalizedBase = (m_guestHeapSuggestedBase != 0u) ? m_guestHeapSuggestedBase : kGuestHeapDefaultBase;
    }
    m_guestHeapSuggestedBase = normalizedBase;
    resetGuestHeapLocked(normalizedBase, guestLimit);
}

uint32_t PS2Runtime::guestMalloc(uint32_t size, uint32_t alignment)
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();
    return allocateGuestBlockLocked(size, alignment);
}

uint32_t PS2Runtime::guestCalloc(uint32_t count, uint32_t size, uint32_t alignment)
{
    if (count == 0u || size == 0u)
    {
        return 0u;
    }
    if (count > (std::numeric_limits<uint32_t>::max() / size))
    {
        return 0u;
    }

    const uint32_t totalSize = count * size;
    const uint32_t guestAddr = guestMalloc(totalSize, alignment);
    if (guestAddr != 0u)
    {
        uint8_t *rdram = m_memory.getRDRAM();
        if (rdram)
        {
            uint32_t physAddr = guestAddr & PS2_RAM_MASK;
            if (physAddr + totalSize <= PS2_RAM_SIZE)
                std::memset(rdram + physAddr, 0, totalSize);
        }
    }

    return guestAddr;
}

uint32_t PS2Runtime::guestRealloc(uint32_t guestAddr, uint32_t newSize, uint32_t alignment)
{
    if (guestAddr == 0u)
    {
        return guestMalloc(newSize, alignment);
    }
    if (newSize == 0u)
    {
        guestFree(guestAddr);
        return 0u;
    }

    if (newSize > (std::numeric_limits<uint32_t>::max() - (kGuestHeapDefaultAlignment - 1u)))
    {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    const uint32_t requestedSize = alignGuestHeapValue(newSize, kGuestHeapDefaultAlignment);

    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();

    const int32_t index = findGuestHeapBlockIndexLocked(guestAddr);
    if (index < 0)
    {
        return 0u;
    }

    const size_t blockIndex = static_cast<size_t>(index);
    const uint32_t oldAddr = m_guestHeapBlocks[blockIndex].addr;
    const uint32_t oldSize = m_guestHeapBlocks[blockIndex].size;

    if (requestedSize <= oldSize)
    {
        if (requestedSize < oldSize)
        {
            const uint32_t tailAddr = oldAddr + requestedSize;
            const uint32_t tailSize = oldSize - requestedSize;
            m_guestHeapBlocks[blockIndex].size = requestedSize;
            m_guestHeapBlocks.insert(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(blockIndex + 1u),
                                     GuestHeapBlock{tailAddr, tailSize, true});
            coalesceGuestHeapLocked();
        }
        return oldAddr;
    }

    if (blockIndex + 1u < m_guestHeapBlocks.size())
    {
        GuestHeapBlock &next = m_guestHeapBlocks[blockIndex + 1u];
        const uint64_t blockEnd = static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].addr) +
                                  static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].size);
        if (next.free && blockEnd == next.addr)
        {
            const uint64_t combined = static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].size) +
                                      static_cast<uint64_t>(next.size);
            if (combined >= requestedSize)
            {
                const uint32_t extraNeeded = requestedSize - m_guestHeapBlocks[blockIndex].size;
                m_guestHeapBlocks[blockIndex].size = requestedSize;
                if (next.size == extraNeeded)
                {
                    m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(blockIndex + 1u));
                }
                else
                {
                    next.addr += extraNeeded;
                    next.size -= extraNeeded;
                }
                m_guestHeapEnd = std::max(m_guestHeapEnd, oldAddr + requestedSize);
                return oldAddr;
            }
        }
    }

    const uint32_t newAddr = allocateGuestBlockLocked(newSize, normalizedAlignment);
    if (newAddr == 0u)
    {
        return 0u;
    }

    uint8_t *rdram = m_memory.getRDRAM();
    if (rdram)
    {
        const uint32_t copyBytes = std::min(oldSize, newSize);
        uint32_t dstPhys = newAddr & PS2_RAM_MASK;
        uint32_t srcPhys = oldAddr & PS2_RAM_MASK;
        if (dstPhys + copyBytes <= PS2_RAM_SIZE && srcPhys + copyBytes <= PS2_RAM_SIZE)
            std::memmove(rdram + dstPhys, rdram + srcPhys, copyBytes);
    }

    freeGuestBlockLocked(oldAddr);
    return newAddr;
}

void PS2Runtime::guestFree(uint32_t guestAddr)
{
    if (guestAddr == 0u)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();
    freeGuestBlockLocked(guestAddr);
}

uint32_t PS2Runtime::guestHeapBase() const
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapBase : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::guestHeapEnd() const
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapEnd : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::guestHeapLimit() const
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapLimit : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::reserveAsyncCallbackStack(uint32_t size, uint32_t alignment)
{
    if (size == 0u)
    {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    const uint32_t allocSize = alignGuestHeapValue(size, kGuestHeapDefaultAlignment);
    if (allocSize == 0u)
    {
        return 0u;
    }

    std::lock_guard<std::mutex> lock(m_asyncCallbackStackMutex);
    // [cz-recomp] First from 0xC0000-0xFFFFF, below the executable (State.h says why): the old area at the top of RAM
    // lies inside Crisis Zone's heap.
    if (!m_lowCallbackStacksFull)
    {
        constexpr uint32_t kLowCallbackStackFloor = 0x000C0000u;
        const uint32_t lowTop = m_lowCallbackStackTop & ~(kGuestHeapDefaultAlignment - 1u);
        if (lowTop > allocSize)
        {
            const uint32_t lowBase = (lowTop - allocSize) & ~(normalizedAlignment - 1u);
            if (lowBase >= kLowCallbackStackFloor && lowBase < lowTop)
            {
                m_lowCallbackStackTop = lowBase;
                return lowTop - 0x10u;
            }
        }
        m_lowCallbackStacksFull = true;
        std::fprintf(stderr, "[runtime] callback stacks: 0xC0000-0xFFFFF is full, the next come from the top of RAM\n");
    }
    uint32_t top = m_asyncCallbackStackTop;
    if (top > PS2_RAM_SIZE)
    {
        top = PS2_RAM_SIZE;
    }
    top &= ~(kGuestHeapDefaultAlignment - 1u);

    if (top <= allocSize)
    {
        return 0u;
    }

    uint32_t base = top - allocSize;
    base &= ~(normalizedAlignment - 1u);
    if (base < m_asyncCallbackStackFloor || base >= top)
    {
        return 0u;
    }

    m_asyncCallbackStackTop = base;
    return top - 0x10u;
}

uint8_t PS2Runtime::Load8(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read8(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint16_t PS2Runtime::Load16(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read16(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint32_t PS2Runtime::Load32(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read32(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint64_t PS2Runtime::Load64(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read64(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

__m128i PS2Runtime::Load128(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    try
    {
        return m_memory.read128(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return _mm_setzero_si128();
    }
}

void PS2Runtime::Store8(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint8_t value)
{
    ps2TraceGuestWrite(rdram, vaddr, 1u, value, 0u, "WRITE8", ctx);
    try
    {
        m_memory.write8(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store16(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint16_t value)
{
    ps2TraceGuestWrite(rdram, vaddr, 2u, value, 0u, "WRITE16", ctx);
    try
    {
        m_memory.write16(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store32(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint32_t value)
{
    ps2TraceGuestWrite(rdram, vaddr, 4u, value, 0u, "WRITE32", ctx);
    try
    {
        m_memory.write32(vaddr, value);
        drainCompletedDmacHandlers(rdram);
    }
    catch (const std::exception &e)
    {
        // [cz-recomp] 2026-11-20: said, not only raised as a guest exception (a store to a register that started a
        // transfer can throw from deep inside it)
        static unsigned said = 0;
        if (said < 16u)
        {
            ++said;
            std::fprintf(stderr, "[store32] 0x%08x = 0x%08x at pc 0x%x threw: %s\n", vaddr, value, ctx ? ctx->pc : 0u, e.what());
        }
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store64(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint64_t value)
{
    ps2TraceGuestWrite(rdram, vaddr, 8u, value, 0u, "WRITE64", ctx);
    try
    {
        m_memory.write64(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store128(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, __m128i value)
{
    alignas(16) uint64_t _parts[2];
    _mm_storeu_si128(reinterpret_cast<__m128i *>(_parts), value);
    ps2TraceGuestWrite(rdram, vaddr, 16u, _parts[0], _parts[1], "WRITE128", ctx);
    try
    {
        m_memory.write128(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::kickGifDmaChainFromMMIO(uint8_t *rdram,
                                         R5900Context *ctx,
                                         uint32_t dPcrValue,
                                         uint32_t dStatValue,
                                         uint32_t tadr,
                                         uint32_t chcr)
{
    constexpr uint32_t D_PCR = 0x1000E020u;
    constexpr uint32_t D_STAT = 0x1000E010u;
    constexpr uint32_t GIF_TADR = 0x1000A030u;
    constexpr uint32_t GIF_CHCR = 0x1000A000u;

    ps2TraceGuestWrite(rdram, D_PCR, 4u, dPcrValue, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(D_PCR, dPcrValue);
    ps2TraceGuestWrite(rdram, D_STAT, 4u, dStatValue, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(D_STAT, dStatValue);
    ps2TraceGuestWrite(rdram, GIF_TADR, 4u, tadr, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(GIF_TADR, tadr);
    ps2TraceGuestWrite(rdram, GIF_CHCR, 4u, chcr, 0u, "WRITE32", ctx);
    // [tc3-recomp] The two native shortcuts bypass GS::processGIFPacket; a GS dump needs every packet.
    extern bool tc3GsDumpActive();
    extern bool tc3GsPcsx2Active();
    const bool tc3Dumping = tc3GsDumpActive() || tc3GsPcsx2Active();
    if (!tc3Dumping && m_memory.tryProcessNativeGifImageUploadChain(m_gs, tadr, chcr))
    {
        drainCompletedDmacHandlers(rdram);
        return;
    }
    if (!tc3Dumping && m_memory.tryProcessNativeGifPackedChain(m_gs, tadr, chcr))
    {
        drainCompletedDmacHandlers(rdram);
        return;
    }
    m_memory.writeIORegister(GIF_CHCR, chcr);
    m_memory.processPendingTransfers();
    drainCompletedDmacHandlers(rdram);
}

void PS2Runtime::requestStop()
{
    m_stopRequested.store(true, std::memory_order_relaxed);
    if (m_eeScheduler)
    {
        m_eeScheduler->requestStop();
    }
}

bool PS2Runtime::isStopRequested() const
{
    return m_stopRequested.load(std::memory_order_relaxed);
}

EeScheduler &PS2Runtime::eeScheduler()
{
    return *m_eeScheduler;
}

const EeScheduler &PS2Runtime::eeScheduler() const
{
    return *m_eeScheduler;
}

void PS2Runtime::postEeEvent(EeEvent event)
{
    m_eeScheduler->postEvent(event);
}

uint8_t *PS2Runtime::scratchDirectBase() noexcept
{
    return m_memory.scratchDirect() ? m_memory.getScratchpad() : nullptr;
}

bool PS2Runtime::eeCheckpointDue(uint32_t cycles) noexcept
{
    return m_eeScheduler->checkpointDue(cycles);
}

[[noreturn]] void PS2Runtime::eeWaitVSyncTicks(uint32_t ticks, uint32_t resumePc)
{
    const uint64_t currentTick = m_eeScheduler->currentVSyncTick();
    const uint64_t waitTicks = std::max<uint64_t>(1u, ticks);
    m_eeScheduler->waitVSync(currentTick + waitTicks - 1u,
                             0,
                             [resumePc](R5900Context &context)
                             {
                                 context.pc = resumePc;
                             });
}

void PS2Runtime::addEeExitHandler(int threadId, uint32_t function, uint32_t argument)
{
    std::lock_guard lock(m_eeKernelStateMutex);
    m_eeExitHandlers[threadId].push_back({function, argument});
}

std::vector<PS2Runtime::EeExitHandlerRegistration> PS2Runtime::takeEeExitHandlers(int threadId)
{
    std::lock_guard lock(m_eeKernelStateMutex);
    auto it = m_eeExitHandlers.find(threadId);
    if (it == m_eeExitHandlers.end())
    {
        return {};
    }
    auto handlers = std::move(it->second);
    m_eeExitHandlers.erase(it);
    return handlers;
}

void PS2Runtime::removeEeExitHandlers(int threadId)
{
    std::lock_guard lock(m_eeKernelStateMutex);
    m_eeExitHandlers.erase(threadId);
}

bool PS2Runtime::findEeSyscallOverride(uint32_t syscallNumber, uint32_t &handler) const
{
    std::lock_guard lock(m_eeKernelStateMutex);
    const auto it = m_eeSyscallOverrides.find(syscallNumber);
    if (it == m_eeSyscallOverrides.end())
    {
        return false;
    }
    handler = it->second;
    return true;
}

void PS2Runtime::setEeSyscallOverride(uint8_t *rdram, uint32_t syscallNumber, uint32_t handler)
{
    constexpr uint32_t kTableBase = 0x80011F80u & 0x1FFFFFFFu;
    constexpr uint32_t kMirrorLimit = 0x00080000u;
    const int64_t offset = static_cast<int64_t>(static_cast<int32_t>(syscallNumber)) * 4;
    const int64_t address = static_cast<int64_t>(kTableBase) + offset;

    std::lock_guard lock(m_eeKernelStateMutex);
    if (handler == 0u)
    {
        m_eeSyscallOverrides.erase(syscallNumber);
    }
    else
    {
        m_eeSyscallOverrides[syscallNumber] = handler;
    }
    if (!rdram || address < 0 || address + 4 > kMirrorLimit)
    {
        return;
    }
    const uint32_t guestAddress = static_cast<uint32_t>(address);
    std::memcpy(rdram + guestAddress, &handler, sizeof(handler));
    if (handler == 0u)
    {
        m_eeSyscallMirrorAddresses.erase(guestAddress);
    }
    else
    {
        m_eeSyscallMirrorAddresses.insert(guestAddress);
    }
}

void PS2Runtime::initializeEeKernelState(uint8_t *rdram)
{
    if (!rdram)
    {
        return;
    }
    constexpr uint32_t kTableGuestBase = 0x80011F80u;
    constexpr uint32_t kTableBase = kTableGuestBase & 0x1FFFFFFFu;
    constexpr uint32_t kMirrorLimit = 0x00080000u;
    constexpr uint32_t kProbeBase = 0x000002F0u;

    std::lock_guard lock(m_eeKernelStateMutex);
    for (const uint32_t address : m_eeSyscallMirrorAddresses)
    {
        const uint32_t zero = 0u;
        std::memcpy(rdram + address, &zero, sizeof(zero));
    }
    m_eeSyscallMirrorAddresses.clear();
    const uint32_t high = kTableGuestBase >> 16;
    const uint32_t low = kTableGuestBase & 0xFFFFu;
    std::memcpy(rdram + kProbeBase, &high, sizeof(high));
    std::memcpy(rdram + kProbeBase + 8u, &low, sizeof(low));
    m_eeSyscallMirrorAddresses.insert(kProbeBase);
    m_eeSyscallMirrorAddresses.insert(kProbeBase + 8u);

    for (const auto &[syscallNumber, handler] : m_eeSyscallOverrides)
    {
        const int64_t offset = static_cast<int64_t>(static_cast<int32_t>(syscallNumber)) * 4;
        const int64_t address = static_cast<int64_t>(kTableBase) + offset;
        if (address < 0 || address + 4 > kMirrorLimit)
        {
            continue;
        }
        const uint32_t guestAddress = static_cast<uint32_t>(address);
        std::memcpy(rdram + guestAddress, &handler, sizeof(handler));
        m_eeSyscallMirrorAddresses.insert(guestAddress);
    }
}

void PS2Runtime::HandleIntegerOverflow(R5900Context *ctx)
{
    raiseCop0Exception(ctx, EXCEPTION_INTEGER_OVERFLOW);
}

void PS2Runtime::run()
{
    m_stopRequested.store(false, std::memory_order_relaxed);
    ps2_stubs::resetSifState();
    resetIop();
    ps2_stubs::resetAudioStubState();
    ps2_stubs::resetMpegStubState();
    initializeEeKernelState(m_memory.getRDRAM());
    m_cpuContext.r[4] = _mm_setzero_si128();
    m_cpuContext.r[5] = _mm_setzero_si128();
    m_cpuContext.r[29] = _mm_set_epi64x(0, static_cast<int64_t>(PS2_RAM_SIZE - 0x10u));
    m_debugPc.store(m_cpuContext.pc, std::memory_order_relaxed);
    m_debugRa.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[31], 0)), std::memory_order_relaxed);
    m_debugSp.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[29], 0)), std::memory_order_relaxed);
    m_debugGp.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[28], 0)), std::memory_order_relaxed);

    RUNTIME_LOG("Starting execution at address 0x" << std::hex << m_cpuContext.pc << std::dec);

    // A blank image to use as a framebuffer
    Image blank = GenImageColor(FB_WIDTH, FB_HEIGHT, BLANK);
    Texture2D frameTex = LoadTextureFromImage(blank);
    UnloadImage(blank);

    std::atomic<bool> gameThreadFinished{false};

    std::thread gameThread([&]()
                           {
        ThreadNaming::SetCurrentThreadName("GameThread");
        try
        {
            m_eeScheduler->reset(m_memory.getRDRAM(), m_cpuContext);
            m_eeScheduler->run();
            uint32_t pc = m_debugPc.load(std::memory_order_relaxed);
            RUNTIME_LOG("Game thread returned. PC=0x" << std::hex << pc
                      << " RA=0x" << static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[31], 0)) << std::dec << std::endl);
        }
        catch (const std::exception &e)
        {
            std::cerr << "Error during program execution: " << e.what() << std::endl;
        }
        catch (...)
        {
            std::cerr << "Error during program execution: unknown exception" << std::endl;
        }
        gameThreadFinished.store(true, std::memory_order_release); });

    // [tc3-recomp] Real elapsed time for rate measurements; window ticks slow down too.
    const auto tc3WallStart = std::chrono::steady_clock::now();
    uint64_t tick = 0;
    while (!isStopRequested() && !gameThreadFinished.load(std::memory_order_acquire))
    {
        PS2_IF_AGRESSIVE_LOGS({
            tick++;
            if ((tick % 120) == 0)
            {
                uint64_t curDma = m_memory.dmaStartCount();
                uint64_t curGif = m_memory.gifCopyCount();
                uint64_t curGs = m_memory.gsWriteCount();
                uint64_t curVif = m_memory.vifWriteCount();
                const GSRegisters &gs = m_memory.gs();
                const uint32_t dbgPc = m_debugPc.load(std::memory_order_relaxed);
                const uint32_t dbgRa = m_debugRa.load(std::memory_order_relaxed);
                const uint32_t dbgSp = m_debugSp.load(std::memory_order_relaxed);
                const uint32_t dbgGp = m_debugGp.load(std::memory_order_relaxed);
                const auto eeSnapshot = m_eeScheduler->snapshot();

                RUNTIME_LOG("[run:tick] tick=" << tick
                                               << " pc=0x" << std::hex << dbgPc
                                               << " ra=0x" << dbgRa
                                               << " sp=0x" << dbgSp
                                               << " gp=0x" << dbgGp
                                               << " dispfb1=0x" << gs.dispfb1
                                               << " display1=0x" << gs.display1
                                               << std::dec
                                               << " activeThreads=" << eeSnapshot.threads.size()
                                               << " dma=" << curDma
                                               << " gif=" << curGif
                                               << " gsw=" << curGs
                                               << " vif=" << curVif
                                               << std::endl);
                // [tc3-recomp] probe: TC3's state-machine index (gp-0x7484 = 0x43AC6C, table at 0x3102C0).
                {
                    uint32_t tc3State = 0;
                    std::memcpy(&tc3State, m_memory.getRDRAM() + 0x43AC6Cu, sizeof(tc3State));
                    extern std::atomic<uint32_t> g_tc3GifStartWrites;
                    extern std::atomic<uint32_t> g_tc3Vif1StartWrites;
                    extern std::atomic<uint32_t> g_tc3LastDctrl;
                    extern std::atomic<uint64_t> g_tc3XferNs;
                    extern std::atomic<uint64_t> g_tc3PacingWaitNs;
                    extern std::atomic<uint64_t> g_tc3MoviePictures;
                    extern std::atomic<uint64_t> g_tc3IdleWaitNs;
                    extern std::atomic<uint64_t> g_tc3IdleWaits;
                    extern std::atomic<uint64_t> g_tc3IdleLateNs;
                    RUNTIME_LOG("[run:tc3] vsync=" << m_eeScheduler->currentVSyncTick()
                                  << " hostSeconds=" << std::chrono::duration<double>(std::chrono::steady_clock::now() - tc3WallStart).count()
                                << " xferMs=" << (g_tc3XferNs.load(std::memory_order_relaxed) / 1000000ull)
                                << " idleMs=" << (g_tc3PacingWaitNs.load(std::memory_order_relaxed) / 1000000ull)
                                << " waitEvMs=" << (g_tc3IdleWaitNs.load(std::memory_order_relaxed) / 1000000ull)
                                << " waitEvN=" << g_tc3IdleWaits.load(std::memory_order_relaxed)
                                << " waitEvLateMs=" << (g_tc3IdleLateNs.load(std::memory_order_relaxed) / 1000000ull)
                                << " pictures=" << g_tc3MoviePictures.load(std::memory_order_relaxed)
                                << " state=0x" << std::hex << tc3State << std::dec
                                << " gifStarts=" << g_tc3GifStartWrites.load(std::memory_order_relaxed)
                                << " vif1Starts=" << g_tc3Vif1StartWrites.load(std::memory_order_relaxed)
                                << " lastDctrl=0x" << std::hex << g_tc3LastDctrl.load(std::memory_order_relaxed)
                                << std::dec << std::endl);
                    {
                        // [tc3-recomp] probe: IPU emulation counters (commands by type, FIFO traffic, DMA completions).
                        const ps2ipu::Stats &ipu = ps2ipu::stats();
                        RUNTIME_LOG("[run:ipu] bclr=" << ipu.commands[0] << " idec=" << ipu.commands[1]
                                    << " bdec=" << ipu.commands[2] << " vdec=" << ipu.commands[3]
                                    << " fdec=" << ipu.commands[4] << " setiq=" << ipu.commands[5]
                                    << " setvq=" << ipu.commands[6] << " csc=" << ipu.commands[7]
                                    << " pack=" << ipu.commands[8] << " setth=" << ipu.commands[9]
                                    << " qwIn=" << ipu.qwordsIn << " qwOut=" << ipu.qwordsOut
                                    << " ch3done=" << ipu.channelCompletes[0] << " ch4done=" << ipu.channelCompletes[1]
                                    << " irq=" << ipu.interrupts << " pumpLimit=" << ipu.pumpLimitHits << std::endl);
                    }
                    {
                        // [tc3-recomp] probe: TC3 IPU image slots (16 x 0xB8 at 0x1910E80, decoded by FUN_00165440).
                        const uint8_t *ram = m_memory.getRDRAM();
                        auto rd = [&](uint32_t a) { uint32_t v; std::memcpy(&v, ram + a, 4); return v; };
                        std::ostringstream sl;
                        for (uint32_t i = 0; i < 16u; ++i)
                        {
                            const uint32_t s = 0x1910E80u + i * 0xB8u;
                            if ((rd(s + 0x24u) & 2u) == 0u)
                                continue;
                            sl << " [" << i << " flags=" << std::hex << rd(s + 0x24u) << " src=" << rd(s + 0x28u)
                               << " dst=" << rd(s + 0x2Cu) << std::dec << " w=" << rd(s + 0x94u) << " h=" << rd(s + 0x98u)
                               << " type=" << rd(s + 0xB0u) << " frame=" << rd(s + 0x88u) << "/" << rd(s + 0x84u);
                            const uint32_t src = rd(s + 0x28u) & 0x01FFFFFFu;
                            if (src + 0x20u < 0x2000000u)
                                sl << std::hex << " hdr=" << rd(src) << "," << rd(src + 4u) << "," << rd(src + 8u) << ","
                                   << rd(src + 12u) << "," << rd(src + 16u) << "," << rd(src + 20u) << std::dec;
                            sl << "]";
                        }
                        RUNTIME_LOG("[run:img] dlist=0x" << std::hex << rd(0x43B0D0u) << std::dec << sl.str() << std::endl);
                        // TC3_RAMDUMP="addr,size": write that guest RAM to logs/ramdump.bin once the slots are live.
                        static bool dumped = false;
                        if (!dumped && rd(0x1910EA8u) == 0x9C3700u)
                        {
                            if (const char *env = std::getenv("TC3_RAMDUMP"))
                            {
                                unsigned a = 0;
                                unsigned n = 0;
                                if (std::sscanf(env, "%x,%x", &a, &n) == 2)
                                {
                                    if (FILE *f = std::fopen("..\\..\\logs\\ramdump.bin", "wb"))
                                    {
                                        std::fwrite(ram + (a & 0x01FFFFFFu), 1, n, f);
                                        std::fclose(f);
                                    }
                                }
                            }
                            dumped = true;
                        }
                    }
                    {
                        // [tc3-recomp] probe: movie-player structures (pointers at gp-0x7200, -0x7210, -0x7204).
                        const uint8_t *ram = m_memory.getRDRAM();
                        std::ostringstream mv;
                        for (uint32_t ptrAddr : {0x43AEF0u, 0x43AEE0u, 0x43AEECu})
                        {
                            uint32_t p = 0;
                            std::memcpy(&p, ram + ptrAddr, 4);
                            mv << " [" << std::hex << ptrAddr << "]->" << p << ":";
                            if (p >= 0x100000u && p < 0x1FF0000u)
                                for (uint32_t o = 0; o < 0x40; o += 4)
                                {
                                    uint32_t w = 0;
                                    std::memcpy(&w, ram + p + o, 4);
                                    mv << " " << w;
                                }
                            mv << std::dec;
                        }
                        RUNTIME_LOG("[run:movie]" << mv.str() << std::endl);
                    }
                    extern std::atomic<uint32_t> g_tc3VifOpCounts[128];
                    std::ostringstream vifOps;
                    for (int op = 0; op < 128; ++op)
                    {
                        const uint32_t n = g_tc3VifOpCounts[op].load(std::memory_order_relaxed);
                        if (n)
                            vifOps << " 0x" << std::hex << op << std::dec << "=" << n;
                    }
                    RUNTIME_LOG("[run:vif]" << vifOps.str() << std::endl);
                    RUNTIME_LOG("[run:disp] pmode=0x" << std::hex << gs.pmode << " smode2=0x" << gs.smode2
                                << " dispfb1=0x" << gs.dispfb1 << " display1=0x" << gs.display1
                                << " dispfb2=0x" << gs.dispfb2 << " display2=0x" << gs.display2
                                << std::dec << std::endl);
                }
                // [tc3-recomp] probe: each guest thread's state, to see which one runs and which waits.
                for (const auto &t : eeSnapshot.threads)
                {
                    RUNTIME_LOG("[run:thread] id=" << t.id << " entry=0x" << std::hex << t.entry
                                                   << " pc=0x" << t.pc << " ra=0x" << t.ra << std::dec
                                                   << " prio=" << t.currentPriority
                                                   << " status=" << static_cast<int>(t.status)
                                                   << " wait=" << static_cast<int>(t.waitReason)
                                                   << " waitId=" << t.waitId << std::endl);
                }

            }
        });
        // [tc3-recomp] Trial renderer: PCSX2's GS presents to the window itself; only poll input here.
        {
            extern bool tc3GsPcsx2Active();
            extern bool tc3GsPcsx2Failed();
            extern void tc3GsPcsx2SetWindow(void *window);
            if (tc3GsPcsx2Active() || tc3GsPcsx2Failed())
            {
                tc3GsPcsx2SetWindow(GetWindowHandle());
                PollInputEvents();
                if (tc3GsPcsx2Failed() || WindowShouldClose()) { requestStop(); break; }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
        }
        // [tc3-recomp] Native Vulkan owns the window surface; do not swap the OpenGL back buffer.
        if(gs().nativePresentationRequested()) {
            gs().setNativeWindow(GetWindowHandle());
            static uint64_t nativeTick=std::numeric_limits<uint64_t>::max();
            static bool bootstrapQueued=false;static auto nativeLatchTime=std::chrono::steady_clock::now();
            const auto nativeNow=std::chrono::steady_clock::now();const uint64_t tick=eeScheduler().currentVSyncTick();
            // Keep the old 60Hz host capture cadence; keep polling input during cold GPU setup.
            if(tick!=nativeTick&&(!bootstrapQueued||gs().nativePresentationActive())&&nativeNow-nativeLatchTime>=std::chrono::duration<double>(1.0/60.0)) {
                const bool enabled=(m_memory.gs().pmode&3)!=0;gs().latchHostPresentationFrame();nativeTick=tick;nativeLatchTime=nativeNow;
                if(enabled) bootstrapQueued=true;
            }
            static bool titled=false;if(!titled&&gs().nativePresentationActive()) {SetWindowTitle("Time Crisis 3 | Vulkan");titled=true;}
            PollInputEvents();
            if(gs().nativePresentationFailed()||WindowShouldClose()) {requestStop();break;}
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        uint32_t presentWidth = FB_WIDTH;
        uint32_t presentHeight = DEFAULT_DISPLAY_HEIGHT;
        UploadFrame(frameTex, this, presentWidth, presentHeight);

        BeginDrawing();
        ClearBackground(BLACK);
        const float srcWidth = static_cast<float>(std::max<uint32_t>(1u, presentWidth));
        const float srcHeight = static_cast<float>(std::max<uint32_t>(1u, presentHeight));
        const float screenWidth = static_cast<float>(GetScreenWidth());
        const float screenHeight = static_cast<float>(GetScreenHeight());
        const float scale = std::min(screenWidth / srcWidth, screenHeight / srcHeight);
        const float dstWidth = srcWidth * scale;
        const float dstHeight = srcHeight * scale;
        const Rectangle srcRect{0.0f, 0.0f, srcWidth, srcHeight};
        const Rectangle dstRect{
            (screenWidth - dstWidth) * 0.5f,
            (screenHeight - dstHeight) * 0.5f,
            dstWidth,
            dstHeight};
        DrawTexturePro(frameTex, srcRect, dstRect, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
        if (m_debugUiInitialized && m_debugUiDrawCallback)
        {
            m_debugUiDrawCallback(*this, m_debugUiUserData);
        }
        EndDrawing();

        if (WindowShouldClose())
        {
            RUNTIME_LOG("[run] window close requested, breaking out of loop");
            requestStop();
            break;
        }
    }

    requestStop();
    if (gameThread.joinable())
    {
        gameThread.join();
    }

    if (m_debugUiInitialized && m_debugUiShutdownCallback)
    {
        m_debugUiShutdownCallback(*this, m_debugUiUserData);
        m_debugUiInitialized = false;
    }
    gs().shutdownNativePresentation();
    {
        extern void tc3Vif1Shutdown();    // [tc3-recomp] stops the VIF1/VU1 worker first (it feeds the GS worker)
        tc3Vif1Shutdown();
        extern void tc3GsPcsx2Shutdown(); // [tc3-recomp] stops the PCSX2 GS worker before the window goes
        tc3GsPcsx2Shutdown();
    }
    UnloadTexture(frameTex);
    CloseWindow();

    RUNTIME_LOG("[run] exiting loop");
}
