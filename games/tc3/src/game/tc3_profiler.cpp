// Sampling profiler for test runs (Windows only), off unless TC3_PROFILE is set.
//   TC3_PROFILE=<start>,<seconds>   e.g. "22,10": from 22 s after start, for 10 s
// About every millisecond each thread of the process (except this one) is suspended briefly and its instruction
// pointer recorded. At the end, logs\profile.txt gets: module base, then "tid rip count" lines; tools\profile.py
// names them with the linker map (out\game\ps2xRuntime\ps2EntryRunner.map).
#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

extern std::atomic<uint64_t> g_tc3LastVsyncNs; // tc3_vif1_worker.cpp: steady-clock ns of the last guest VSync
extern std::atomic<uint64_t> g_tc3VsyncCount; // tc3_vif1_worker.cpp: guest VSyncs so far (the frame trace's frame number)
extern std::atomic<uint32_t> g_tc3VsyncThreadId; // tc3_vif1_worker.cpp: the thread that reports guest VSyncs
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
    std::atomic<bool> g_profiling{false};
    void runProfiler(double startSeconds, double durationSeconds, std::string outPath)
    {
        const DWORD self = GetCurrentThreadId();
        const DWORD pid = GetCurrentProcessId();
        std::this_thread::sleep_for(std::chrono::duration<double>(startSeconds));

        // Exe image range: a sample outside it (a DLL, e.g. a Windows wait) is attributed to the first return
        // address on the thread's stack that lies inside the exe ("caller").
        const uintptr_t exeBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(exeBase);
        const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(exeBase + dos->e_lfanew);
        const uintptr_t exeEnd = exeBase + nt->OptionalHeader.SizeOfImage;
        std::map<std::tuple<DWORD, uint64_t, uint64_t>, uint32_t> hits;
        std::map<DWORD, uint32_t> perThread;
        std::vector<std::pair<DWORD, HANDLE>> threads;
        auto refresh = [&]()
        {
            for (auto &t : threads)
                CloseHandle(t.second);
            threads.clear();
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            if (snap == INVALID_HANDLE_VALUE)
                return;
            THREADENTRY32 te{};
            te.dwSize = sizeof(te);
            for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
            {
                if (te.th32OwnerProcessID != pid || te.th32ThreadID == self)
                    continue;
                HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                                      te.th32ThreadID);
                if (h)
                    threads.emplace_back(te.th32ThreadID, h);
            }
            CloseHandle(snap);
        };

        const auto t0 = std::chrono::steady_clock::now();
        auto lastRefresh = t0 - std::chrono::seconds(1);
        uint32_t rounds = 0;
        while (std::chrono::steady_clock::now() - t0 < std::chrono::duration<double>(durationSeconds))
        {
            if (std::chrono::steady_clock::now() - lastRefresh > std::chrono::milliseconds(500))
            {
                refresh();
                lastRefresh = std::chrono::steady_clock::now();
            }
            // TC3_PROFILE_LATE=1: sample only while a frame is overdue (over 20 ms since the last guest VSync;
            // the timestamp comes from tc3_vif1_worker.cpp, so the VIF1 worker must be on). Shows what a long
            // frame is spending its extra time on.
            static const bool lateOnly = std::getenv("TC3_PROFILE_LATE") != nullptr;
            if (lateOnly)
            {
                const uint64_t nowNs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                                 std::chrono::steady_clock::now().time_since_epoch()).count());
                const uint64_t last = g_tc3LastVsyncNs.load(std::memory_order_relaxed);
                if (last == 0 || nowNs - last < 20000000ull)
                {
                    std::this_thread::sleep_for(std::chrono::microseconds(300));
                    continue;
                }
            }
            for (auto &t : threads)
            {
                if (SuspendThread(t.second) == static_cast<DWORD>(-1))
                    continue;
                CONTEXT ctx{};
                ctx.ContextFlags = CONTEXT_CONTROL;
                uint64_t caller = 0;
                bool got = GetThreadContext(t.second, &ctx) != 0;
                if (got && (ctx.Rip < exeBase || ctx.Rip >= exeEnd))
                {
                    // Scan up to 16384 stack slots (across committed regions) for a value inside the exe's code
                    // (heuristic return address).
                    const uint64_t *sp = reinterpret_cast<const uint64_t *>(ctx.Rsp);
                    uintptr_t regionEnd = 0;
                    for (int i = 0; i < 16384; ++i)
                    {
                        const uintptr_t slot = reinterpret_cast<uintptr_t>(sp + i);
                        if (slot + sizeof(uint64_t) > regionEnd)
                        {
                            MEMORY_BASIC_INFORMATION mbi{};
                            if (!VirtualQuery(reinterpret_cast<const void *>(slot), &mbi, sizeof(mbi)) ||
                                mbi.State != MEM_COMMIT)
                                break;
                            regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
                        }
                        if (sp[i] >= exeBase + 0x1000u && sp[i] < exeEnd)
                        {
                            caller = sp[i];
                            break;
                        }
                    }
                }
                ResumeThread(t.second);
                if (got)
                {
                    ++hits[{t.first, ctx.Rip, caller}];
                    ++perThread[t.first];
                }
            }
            ++rounds;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        for (auto &t : threads)
            CloseHandle(t.second);

        if (FILE *f = std::fopen(outPath.c_str(), "w"))
        {
            std::fprintf(f, "base %llx rounds %u\n",
                         static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))), rounds);
            for (const auto &[tid, n] : perThread)
                std::fprintf(f, "thread %lu %u\n", static_cast<unsigned long>(tid), n);
            std::map<uintptr_t, std::string> modules;
            for (const auto &[key, n] : hits)
            {
                const uint64_t rip = std::get<1>(key);
                char modName[MAX_PATH] = "exe";
                HMODULE mod = nullptr;
                if ((rip < exeBase || rip >= exeEnd) &&
                    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       reinterpret_cast<LPCSTR>(rip), &mod))
                {
                    char path[MAX_PATH] = {};
                    GetModuleFileNameA(mod, path, MAX_PATH);
                    const char *slash = std::strrchr(path, '\\');
                    std::snprintf(modName, sizeof(modName), "%s+%llx", slash ? slash + 1 : path,
                                  static_cast<unsigned long long>(rip - reinterpret_cast<uintptr_t>(mod)));
                }
                std::fprintf(f, "%lu %llx %u %llx %s\n", static_cast<unsigned long>(std::get<0>(key)),
                             static_cast<unsigned long long>(rip), n,
                             static_cast<unsigned long long>(std::get<2>(key)), modName);
            }
            std::fclose(f);
        }
        g_profiling.store(false);
    }

    // TC3_PROFILE_FRAMES=1 (with TC3_PROFILE=<start>,<seconds> and the VIF1 worker on): samples only the thread
    // that reports guest VSyncs (the game thread), several thousand times a second, and files every sample under
    // the frame it fell in. At the end the frames are split into long (over 20 ms) and normal, and
    // logs\profile_frames.txt gets both sets; tools\profile_frames.py shows, per function, the time per long
    // frame against the time per normal frame, i.e. what a long frame spends its extra time on.
    void runFrameProfiler(double startSeconds, double durationSeconds)
    {
        std::this_thread::sleep_for(std::chrono::duration<double>(startSeconds));
        const uintptr_t exeBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(exeBase);
        const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(exeBase + dos->e_lfanew);
        const uintptr_t exeEnd = exeBase + nt->OptionalHeader.SizeOfImage;
        const DWORD tid = g_tc3VsyncThreadId.load(std::memory_order_relaxed);
        HANDLE thread = tid ? OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid) : nullptr;
        if (!thread)
        {
            std::fprintf(stderr, "[profile-frames] no VSync thread yet (is TC3_VIF1_ASYNC on?)\n");
            return;
        }
        struct Sample { uint64_t vsync, rip, caller, cycles; };
        std::vector<Sample> samples;
        samples.reserve(1u << 21);
        const auto t0 = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - t0 < std::chrono::duration<double>(durationSeconds) && samples.size() < (1u << 21))
        {
            const uint64_t vsync = g_tc3LastVsyncNs.load(std::memory_order_relaxed);
            if (SuspendThread(thread) != static_cast<DWORD>(-1))
            {
                CONTEXT ctx{};
                ctx.ContextFlags = CONTEXT_CONTROL;
                uint64_t caller = 0;
                const bool got = GetThreadContext(thread, &ctx) != 0;
                if (got && (ctx.Rip < exeBase || ctx.Rip >= exeEnd))
                {
                    const uint64_t *sp = reinterpret_cast<const uint64_t *>(ctx.Rsp);
                    uintptr_t regionEnd = 0;
                    for (int i = 0; i < 16384; ++i)
                    {
                        const uintptr_t slot = reinterpret_cast<uintptr_t>(sp + i);
                        if (slot + sizeof(uint64_t) > regionEnd)
                        {
                            MEMORY_BASIC_INFORMATION mbi{};
                            if (!VirtualQuery(reinterpret_cast<const void *>(slot), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT)
                                break;
                            regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
                        }
                        if (sp[i] >= exeBase + 0x1000u && sp[i] < exeEnd)
                        {
                            caller = sp[i];
                            break;
                        }
                    }
                }
                ResumeThread(thread);
                ULONG64 cycles = 0;
                QueryThreadCycleTime(thread, &cycles);
                if (got && vsync)
                    samples.push_back({vsync, ctx.Rip, caller, cycles});
            }
            const auto pause = std::chrono::steady_clock::now();
            while (std::chrono::steady_clock::now() - pause < std::chrono::microseconds(150))
                YieldProcessor();
        }
        const double elapsedUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        CloseHandle(thread);
        if (samples.empty())
            return;

        // A frame is the stretch between two VSync timestamps; its length is known once the next one is seen.
        std::map<uint64_t, uint64_t> length;
        for (size_t i = 1; i < samples.size(); ++i)
            if (samples[i].vsync != samples[i - 1].vsync)
                length[samples[i - 1].vsync] = samples[i].vsync - samples[i - 1].vsync;
        // TC3_PROFILE_HEAVY_MCYCLES=<n> (2026-11-20): split the frames by the game thread's own processor use instead,
        // over n million cycles = "long". Unlike a frame's length it is not moved by other programs on the PC or by
        // this sampling. The heavy play frames: 35-52 M against 16-23 M.
        static const uint64_t heavyCycles = [] { const char *v = std::getenv("TC3_PROFILE_HEAVY_MCYCLES"); return v ? std::strtoull(v, nullptr, 10) * 1000000ull : 0ull; }();
        if (heavyCycles)
        {
            std::map<uint64_t, std::pair<uint64_t, uint64_t>> used;   // per frame: the first and last sample's cycles
            for (const Sample &sample : samples)
            {
                auto [it, fresh] = used.try_emplace(sample.vsync, sample.cycles, sample.cycles);
                if (!fresh) it->second.second = sample.cycles;
            }
            for (auto &[vsync, ns] : length)
                ns = used[vsync].second - used[vsync].first > heavyCycles ? 1000000000ull : 0ull;
        }
        static const uint64_t longNs = heavyCycles ? 1ull : 20000000ull;
        std::map<std::tuple<int, uint64_t, uint64_t>, uint32_t> hits;
        uint32_t frames[2]{};
        for (const auto &[vsync, ns] : length)
            ++frames[ns > longNs ? 0 : 1];
        for (const Sample &sample : samples)
        {
            const auto it = length.find(sample.vsync);
            if (it != length.end())
                ++hits[{it->second > longNs ? 0 : 1, sample.rip, sample.caller}];
        }
        if (FILE *f = std::fopen("..\\..\\logs\\profile_frames.txt", "w"))
        {
            std::fprintf(f, "base %llx period_us %.3f long_frames %u normal_frames %u\n", static_cast<unsigned long long>(exeBase),
                         elapsedUs / static_cast<double>(samples.size()), frames[0], frames[1]);
            for (const auto &[key, n] : hits)
            {
                const uint64_t rip = std::get<1>(key);
                char modName[MAX_PATH] = "exe";
                HMODULE mod = nullptr;
                if ((rip < exeBase || rip >= exeEnd) &&
                    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       reinterpret_cast<LPCSTR>(rip), &mod))
                {
                    char path[MAX_PATH] = {};
                    GetModuleFileNameA(mod, path, MAX_PATH);
                    const char *slash = std::strrchr(path, '\\');
                    std::snprintf(modName, sizeof(modName), "%s+%llx", slash ? slash + 1 : path,
                                  static_cast<unsigned long long>(rip - reinterpret_cast<uintptr_t>(mod)));
                }
                std::fprintf(f, "%c %llx %llx %u %s\n", std::get<0>(key) == 0 ? 'L' : 'N', static_cast<unsigned long long>(rip),
                             static_cast<unsigned long long>(std::get<2>(key)), n, modName);
            }
            std::fclose(f);
        }
        std::fprintf(stderr, "[profile-frames] %zu samples, %u long frames, %u normal frames\n", samples.size(), frames[0], frames[1]);
    }

    struct THREAD_BASIC_INFORMATION_LITE { LONG exitStatus; void *teb; void *process; void *thread; ULONG_PTR affinity; LONG priority; LONG basePriority; };
    bool tc3ThreadTeb(HANDLE thread, THREAD_BASIC_INFORMATION_LITE &info)
    {
        using Query = LONG(WINAPI *)(HANDLE, int, void *, ULONG, ULONG *);
        static const Query query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
        return query && query(thread, 0, &info, sizeof(info), nullptr) >= 0 && info.teb;
    }
    // The session sampler's stack walk (2026-11-28). A sample outside the exe (a Windows or runtime DLL: a copy, a
    // clock read, a wait) is credited to the exe function that called into it. The older profiles above take the
    // first exe address found anywhere on the stack, which can be a stale one left by an earlier call (a planted
    // 6 ms test cost was credited half to a game function that never ran it). Here the stack is unwound properly
    // with each module's own unwind tables, read once from the module images: nothing in the walk takes a lock or
    // allocates, so it is safe while the game thread is stopped.
    struct WalkModule { uintptr_t base, end; const RUNTIME_FUNCTION *table; uint32_t count; };
    void walkModules(std::vector<WalkModule> &out)
    {
        out.clear();
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
        if (snap == INVALID_HANDLE_VALUE)
            return;
        MODULEENTRY32W me{};
        me.dwSize = sizeof(me);
        for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me))
        {
            const uintptr_t base = reinterpret_cast<uintptr_t>(me.modBaseAddr);
            const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE)
                continue;
            const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
            const IMAGE_DATA_DIRECTORY &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
            out.push_back({base, base + nt->OptionalHeader.SizeOfImage,
                           dir.Size ? reinterpret_cast<const RUNTIME_FUNCTION *>(base + dir.VirtualAddress) : nullptr,
                           static_cast<uint32_t>(dir.Size / sizeof(RUNTIME_FUNCTION))});
        }
        CloseHandle(snap);
    }
    // The first return address inside the exe, walking up from ctx (a copy). 0: none found. how: 1 walked, 0 not.
    uint64_t walkToExe(CONTEXT ctx, const std::vector<WalkModule> &modules, uintptr_t exeBase, uintptr_t exeEnd, uintptr_t stackLow, uintptr_t stackHigh)
    {
        __try
        {
            for (int depth = 0; depth < 96; ++depth)
            {
                if (depth != 0 && ctx.Rip >= exeBase && ctx.Rip < exeEnd)
                    return ctx.Rip;
                const WalkModule *module = nullptr;
                for (const WalkModule &m : modules)
                    if (ctx.Rip >= m.base && ctx.Rip < m.end) { module = &m; break; }
                if (!module)
                    return 0;
                const RUNTIME_FUNCTION *entry = nullptr;
                const uint32_t rva = static_cast<uint32_t>(ctx.Rip - module->base);
                for (uint32_t low = 0, high = module->count; low < high;)
                {
                    const uint32_t mid = (low + high) / 2u;
                    if (rva < module->table[mid].BeginAddress) high = mid;
                    else if (rva >= module->table[mid].EndAddress) low = mid + 1u;
                    else { entry = &module->table[mid]; break; }
                }
                if (ctx.Rsp < stackLow || ctx.Rsp + 8u > stackHigh)
                    return 0;
                if (!entry)
                {   // a leaf function: the return address is on top of the stack
                    ctx.Rip = *reinterpret_cast<const uint64_t *>(ctx.Rsp);
                    ctx.Rsp += 8u;
                    continue;
                }
                void *handlerData = nullptr;
                DWORD64 frame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, module->base, ctx.Rip, const_cast<RUNTIME_FUNCTION *>(entry), &ctx, &handlerData, &frame, nullptr);
                if (!ctx.Rip)
                    return 0;
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
        return 0;
    }

    // TC3_PROFILE_SESSION=<file> (2026-11-27, for the profiling sessions: run_pcsx2_gs.ps1 -Session): the game thread
    // alone, sampled about 220 times a second for the whole run, so any stretch of a play session can be named
    // afterwards (tools\profile_session.py <session> <from s> <to s>). Unlike the recorder's all-thread profile
    // (TC3_REC_PROFILE, off in play since 2026-11-16: long frames turned up inside it) only one thread is ever
    // stopped, for the time of one context read, and nothing is allocated while it is. The file: "base <hex>
    // first_vsync_ns <n>", then per second "T <seconds since that VSync>" and "<rip> <caller> <count> <module> <frame>"
    // (frame: the frame trace's number of the frame the sample fell in).
    void runSessionSampler(std::string outPath)
    {
        DWORD tid = 0;
        while ((tid = g_tc3VsyncThreadId.load(std::memory_order_relaxed)) == 0u)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const uint64_t firstVsyncNs = g_tc3LastVsyncNs.load(std::memory_order_relaxed);
        HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
        FILE *f = thread ? std::fopen(outPath.c_str(), "w") : nullptr;
        if (!f)
        {
            std::fprintf(stderr, "[profile-session] off: cannot open the thread or %s\n", outPath.c_str());
            return;
        }
        const uintptr_t exeBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(exeBase);
        const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(exeBase + dos->e_lfanew);
        const uintptr_t exeEnd = exeBase + nt->OptionalHeader.SizeOfImage;
        std::fprintf(f, "base %llx first_vsync_ns %llu\n", static_cast<unsigned long long>(exeBase), static_cast<unsigned long long>(firstVsyncNs));
        std::fprintf(stderr, "[profile-session] the game thread, about 220 samples a second, to %s\n", outPath.c_str());
        std::map<std::tuple<uint64_t, uint64_t, uint64_t>, uint32_t> hits; // rip, caller, frame
        uint64_t second = 0, worstNs = 0, sumNs = 0, count = 0;
        const auto nowNs = [] { return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                                 std::chrono::steady_clock::now().time_since_epoch()).count()); };
        const auto write = [&](uint64_t at)
        {
            if (hits.empty())
                return;
            std::fprintf(f, "T %llu\n", static_cast<unsigned long long>(at));
            for (const auto &[key, n] : hits)
            {
                char modName[MAX_PATH] = "exe";
                HMODULE mod = nullptr;
                const uint64_t rip = std::get<0>(key);
                if ((rip < exeBase || rip >= exeEnd) &&
                    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       reinterpret_cast<LPCSTR>(rip), &mod))
                {
                    char path[MAX_PATH] = {};
                    GetModuleFileNameA(mod, path, MAX_PATH);
                    const char *slash = std::strrchr(path, '\\');
                    std::snprintf(modName, sizeof(modName), "%s+%llx", slash ? slash + 1 : path,
                                  static_cast<unsigned long long>(rip - reinterpret_cast<uintptr_t>(mod)));
                }
                std::fprintf(f, "%llx %llx %u %s %llu\n", static_cast<unsigned long long>(rip), static_cast<unsigned long long>(std::get<1>(key)), n, modName,
                             static_cast<unsigned long long>(std::get<2>(key)));
            }
            hits.clear();
            if ((at % 10u) == 9u)
                std::fflush(f);
        };
        std::vector<WalkModule> modules;
        uintptr_t stackLow = 0, stackHigh = 0;
        uint64_t unwalked = 0;
        for (uint32_t round = 0;; ++round)
        {
            if ((round & 1023u) == 0u)
            {   // the loaded modules (every ~5 s: a DLL may load later) and the game thread's stack, not while it is stopped
                walkModules(modules);
                NT_TIB tib{};
                THREAD_BASIC_INFORMATION_LITE info{};
                if (tc3ThreadTeb(thread, info) && ReadProcessMemory(GetCurrentProcess(), info.teb, &tib, sizeof(tib), nullptr))
                {
                    stackLow = reinterpret_cast<uintptr_t>(tib.StackLimit);
                    stackHigh = reinterpret_cast<uintptr_t>(tib.StackBase);
                }
            }
            // 3, 4, 5, 6 ms in turn: no fixed step against the 16.7 ms frame
            // TC3_PROFILE_SESSION_FAST=1 (scripted test runs, not play): about a thousand samples a second
            static const bool fast = [] { const char *v = std::getenv("TC3_PROFILE_SESSION_FAST"); return v && v[0] == '1'; }();
            std::this_thread::sleep_for(fast ? std::chrono::microseconds(700 + 100 * (round & 3u)) : std::chrono::microseconds(3000 + 1000 * (round & 3u)));
            const uint64_t before = nowNs();
            const uint64_t frame = g_tc3VsyncCount.load(std::memory_order_relaxed);
            if (SuspendThread(thread) == static_cast<DWORD>(-1))
                break; // the game thread has gone
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
            uint64_t caller = 0;
            const bool got = GetThreadContext(thread, &ctx) != 0;
            if (got && (ctx.Rip < exeBase || ctx.Rip >= exeEnd))
            {
                caller = walkToExe(ctx, modules, exeBase, exeEnd, stackLow, stackHigh);
                if (!caller)
                    ++unwalked;
            }
            ResumeThread(thread);
            const uint64_t after = nowNs();
            worstNs = (std::max)(worstNs, after - before);
            sumNs += after - before;
            ++count;
            const uint64_t at = (before - (std::min)(before, firstVsyncNs)) / 1000000000ull;
            if (at != second)
            {
                write(second);
                second = at;
                if ((at % 60u) == 0u)
                {
                    // how long the game thread was held: the whole cost of this sampler to the game
                    std::fprintf(stderr, "[profile-session] %llu samples, the game thread held %.1f us each on average, %.0f us at most; %llu outside the exe could not be walked back to it\n",
                                 static_cast<unsigned long long>(count), sumNs * 1e-3 / static_cast<double>(count), worstNs * 1e-3, static_cast<unsigned long long>(unwalked));
                    unwalked = 0;
                    worstNs = sumNs = count = 0;
                }
            }
            if (got)
                ++hits[{ctx.Rip, caller, frame}];
        }
        write(second);
        std::fclose(f);
        CloseHandle(thread);
    }

    struct ProfilerStarter
    {
        ProfilerStarter()
        {
            if (const char *session = std::getenv("TC3_PROFILE_SESSION"); session && *session)
                std::thread(runSessionSampler, std::string(session)).detach();
            const char *env = std::getenv("TC3_PROFILE");
            if (!env)
                return;
            double start = 0.0, duration = 10.0;
            // "<start>,<seconds>" or "<start>:<seconds>" (tools\run_pcsx2_gs.ps1 splits its -Set list on commas)
            if (std::sscanf(env, "%lf,%lf", &start, &duration) < 2 && std::sscanf(env, "%lf:%lf", &start, &duration) < 1)
                return;
            if (std::getenv("TC3_PROFILE_FRAMES"))
            {
                std::thread(runFrameProfiler, start, duration).detach();
                return;
            }
            g_profiling.store(true);
            std::thread(runProfiler, start, duration, std::string("..\\..\\logs\\profile.txt")).detach();
        }
    } g_profilerStarter;
}

// For the flight recorder: sample every thread for that long, starting now, into that file (tools\profile.py
// --file names the samples; the addresses belong to this build, so name them before the next build). Does
// nothing while another profile is running.
void tc3ProfileNow(const char *path, double seconds)
{
    if (g_profiling.exchange(true)) return;
    std::thread(runProfiler, 0.0, seconds, std::string(path)).detach();
}
#else
void tc3ProfileNow(const char *, double) {}
#endif
