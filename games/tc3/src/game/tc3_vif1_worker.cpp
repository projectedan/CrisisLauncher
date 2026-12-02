// Trial (TC3_VIF1_ASYNC=1): VIF1 chains, the VU1 programs they start and the GS packets those kick run on their
// own thread, beside the EE. Measured on the demo (TC3_VIF1_TIMING): the game starts a chain about 1 ms after a
// VSync, that work takes 15-21 ms, and the EE then needs only 6-10 ms before the next VSync.
//
// The game still sees the DMA as finished at once (as before). What keeps order:
//   - the chain's bytes are copied when the game starts it (the runtime already did that for chains);
//   - one chain at a time; a new one waits for the previous;
//   - the EE waits for the worker ("sync") before anything that must come after the chain's work: the guest VSync
//     (frame boundary for the GS), any GIF packet the EE sends itself (PATH3), any VIF1 register access, a write
//     to the VIF1 FIFO.
// Not covered: EE code that reads or writes VU1 memory directly while a chain runs (not seen in TC3 so far).
#include "tc3_recorder.h"
#include "ps2_runtime.h"
#include "runtime/ps2_ipu.h"
#include "runtime/ps2_memory.h"
#include <string>
#include <algorithm>
#include <functional>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

std::atomic<uint64_t> g_tc3LastVsyncNs{0}; // steady-clock ns of the last guest VSync (read by tc3_profiler.cpp)
std::atomic<uint32_t> g_tc3GunPressedSeen{0}; // gun buttons pressed since the last VSync (tc3_guncon.cpp sets, the frame trace takes)
// TC3_PROFILE_TEST_SPIKE=<from s>:<to s>:<ms>:<every n frames> (test of the profiling session itself): the game
// thread spends that long here on every n-th frame of that stretch, so the session report can be shown to find
// a cost that falls on some frames only (tools\profile_session.py --spikes must name this function).
__declspec(noinline) void tc3ProfileTestSpikeBurn(double ms)
{
    volatile uint64_t sink = 0;
    for (const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double, std::milli>(ms); std::chrono::steady_clock::now() < until;)
        sink = sink + 1;
}
std::atomic<uint64_t> g_tc3VsyncCount{0};   // guest VSyncs so far = the frame trace's frame number of the frame now running (tc3_profiler.cpp)
std::atomic<uint32_t> g_tc3VsyncThreadId{0}; // the thread that reports guest VSyncs (read by tc3_profiler.cpp)
#if defined(_WIN32)
extern "C" __declspec(dllimport) unsigned long __stdcall GetCurrentThreadId(); // without <windows.h> (min/max macros)
extern "C" __declspec(dllimport) void* __stdcall GetCurrentThread();
extern "C" __declspec(dllimport) int __stdcall QueryThreadCycleTime(void* thread, unsigned long long* cycles);
#endif
// Trace only: processor cycles the calling thread has actually run for. Against the clock it shows time a thread
// was held off the processor (waiting for a lock, or pushed aside by Windows).
static uint64_t threadCycles() {
#if defined(_WIN32)
    unsigned long long cycles = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles);
    return cycles;
#else
    return 0;
#endif
}
extern std::atomic<uint64_t> g_tc3IdleWaitNs, g_tc3PacingWaitNs, g_tc3SpinWaitNs; // ps2_memory.cpp: the EE thread's waits for real time
std::atomic<uint64_t> g_tc3GsLockWaitNs{0};                      // tc3_gs_pcsx2.cpp adds: time blocked on its queue lock
std::atomic<uint64_t> g_tc3LastPadState{0}; // ps2_pad.cpp (from Time Crisis II's engine): buttons (active low) | sticks << 16, for a camera trace

void tc3GsPcsx2Flush(); // tc3_gs_pcsx2.cpp
void tc3DlCounts(uint64_t out[3]); // tc3_dl.cpp
extern std::atomic<const uint8_t *> g_tc3CrashChainData[2]; // tc3_crash.cpp
extern std::atomic<size_t> g_tc3CrashChainSize[2];
void tc3InstallCrashCapture(PS2Runtime *runtime);
void tc3ReturnChainBuffer(std::vector<uint8_t>&& buffer); // ps2_memory.cpp: the chain's bytes go back for the next chain
void tc2CorpusBefore(PS2Memory&, VU1Interpreter&, size_t); // tc2_vif1_bench.cpp (from Time Crisis II)
void tc2CorpusAfter(PS2Memory&, VU1Interpreter&, const std::vector<uint8_t>&, double, uint64_t);

// tc3_log_writer.cpp: a FILE whose writes reach the disk on a thread of its own
std::FILE* tc3OpenAsyncLog(const char* path);

namespace {
// For the flight recorder: the chains before the kept one, oldest first, with their numbers and work times. They are
// the buffers that used to go straight back to the pool, so keeping them copies nothing.
struct RecentChain { std::vector<uint8_t> data; uint64_t number = 0; double ms = 0; };
constexpr size_t kRecentChains = 12;
std::deque<RecentChain> g_recent;
uint64_t g_keptNumber = 0; double g_keptMs = 0;
std::atomic<int> g_dumpNext{0}, g_dumpMark{0};            // F8: chains still to write, and the mark's number
using Clock = std::chrono::steady_clock;
// `work` set (no data): not a chain but work to run in its place in the queue (tc3Vif1RunInOrder).
struct Job { PS2Memory* memory; std::vector<uint8_t> data; std::function<void()> work; };
// Work to run once the chains in flight are done, in the order asked (under g_mutex). [cz] 2026-11-26: a list (was
// one slot, whose earlier occupant a second caller ran at once, out of order): the held field and the picture
// read-back (tc3_gs_pcsx2.cpp) can both wait for the same chain.
std::vector<std::function<void()>> g_whenIdle;
    std::vector<uint8_t> g_keptChain; // the chain before the current one (worker thread only)
std::atomic<uint64_t> g_lastPresentNs{0};
void notePresent();

std::mutex g_mutex;
std::condition_variable g_toWorker, g_idle;
std::deque<Job> g_queue;
std::atomic<uint32_t> g_pending{0}; // queued + running
bool g_stop = false;
std::thread g_thread;
thread_local bool t_worker = false;

constexpr int kSites = 5;
const char* const kSiteNames[kSites] = {"vsync", "gif", "vif1reg", "nextChain", "fifo"};
std::atomic<uint64_t> g_waitNs[kSites], g_waits[kSites], g_workNs{0}, g_chains{0}, g_bytes{0};
std::atomic<uint64_t> g_submitNs{0}, g_firstWaitBeginNs{0}, g_firstWaitEndNs{0}, g_longestChainNs{0};
uint64_t g_shapeBeforeNs = 0, g_shapeWaitNs = 0, g_shapeAfterNs = 0, g_shapeFrames = 0;
// TC3_VIF1_TRACE=<file>: one line per chain (worker time, bytes) and per VSync (interval), to find long frames.
// Written through tc3OpenAsyncLog (tc3_log_writer.cpp: a thread of its own does the disk writes, 2026-11-20). Every
// 300 VSyncs a line "clock <unix ms> vsync <n>" ties the trace to the wall clock (profiling sessions).
std::FILE* g_trace = [] { const char* p = std::getenv("TC3_VIF1_TRACE"); return (p && *p) ? tc3OpenAsyncLog(p) : nullptr; }();
PS2Runtime* g_runtime = nullptr;
std::thread::id g_eeThread; // the thread that starts chains: the EE executor

void workerMain() {
    t_worker = true;
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(g_mutex);
            g_toWorker.wait(lock, [] { return !g_queue.empty() || g_stop; });
            if (g_queue.empty()) return;
            job = std::move(g_queue.front());
            g_queue.pop_front();
        }
        // [cz] 2026-11-27: work queued in order with the chains (tc3Vif1RunInOrder), such as a picture read-back: it
        // runs after the chains sent before it and before those sent after it.
        if (job.work) {
            job.work();
            std::vector<std::function<void()>> whenIdle;
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                g_pending.fetch_sub(1);
                if (g_pending.load() == 0) whenIdle.swap(g_whenIdle);
            }
            for (auto& work : whenIdle) work();
            g_idle.notify_all();
            continue;
        }
        // TC3_VIF1_CHAIN_REPLAY=<file>[,<file>...] (test): every chain the game sends is replaced by the next of
        // these dumped chains, in turn. The picture is nonsense (the game's textures and state do not belong to
        // them) but the worker does those chains' work, so a slow moment captured with F8 can be timed again and
        // again without playing to it. Game data: the files stay local.
        {
            static const std::vector<std::vector<uint8_t>> replay = [] {
                std::vector<std::vector<uint8_t>> out;
                if (const char* v = std::getenv("TC3_VIF1_CHAIN_REPLAY")) {
                    std::string list = v;
                    for (size_t at = 0; at < list.size();) {
                        size_t end = list.find(',', at); if (end == std::string::npos) end = list.size();
                        const std::string path = list.substr(at, end - at); at = end + 1;
                        if (std::FILE* f = std::fopen(path.c_str(), "rb")) {
                            std::fseek(f, 0, SEEK_END); const long size = std::ftell(f); std::fseek(f, 0, SEEK_SET);
                            std::vector<uint8_t> bytes(size > 0 ? static_cast<size_t>(size) : 0);
                            if (!bytes.empty() && std::fread(bytes.data(), 1, bytes.size(), f) == bytes.size()) out.push_back(std::move(bytes));
                            std::fclose(f);
                        }
                    }
                    std::fprintf(stderr, "[vif1-async] replaying %zu dumped chains in place of the game's\n", out.size());
                }
                return out; }();
            static size_t turn = 0;
            if (!replay.empty()) { const std::vector<uint8_t>& chain = replay[turn++ % replay.size()]; job.data.assign(chain.begin(), chain.end()); }
        }
        // TC3_VIF1_CHAIN_DUMP=<n>[:<count>]: write chains n .. n+count-1 as the worker gets them to logs\chain_<n>.bin
        // (game data: local only), to study a frame's draw commands offline.
        static const struct DumpRange { uint64_t first = ~0ull, count = 1; DumpRange() {
            if (const char* v = std::getenv("TC3_VIF1_CHAIN_DUMP")) { unsigned long long a = 0, b = 1; if (std::sscanf(v, "%llu:%llu", &a, &b) >= 1) { first = a; count = b ? b : 1; } } } } dumpRange;
        if (const uint64_t index = g_chains.load(); index >= dumpRange.first && index - dumpRange.first < dumpRange.count) {
            char path[96];
            std::snprintf(path, sizeof(path), "..\\..\\logs\\chain_%llu.bin", static_cast<unsigned long long>(index));
            if (std::FILE* f = std::fopen(path, "wb")) { std::fwrite(job.data.data(), 1, job.data.size(), f); std::fclose(f); }
        }
        // F8 in the game (tc3Vif1WorkerDumpNext, from the Quick Menu's key handling): the next three chains to
        // logs\chain_f8_<mark>_<0..2>.bin, for a slow moment the player has just seen.
        if (const int left = g_dumpNext.load(std::memory_order_relaxed); left > 0) {
            g_dumpNext.store(left - 1, std::memory_order_relaxed);
            char path[96];
            std::snprintf(path, sizeof(path), "..\\..\\logs\\chain_f8_%d_%d.bin", g_dumpMark.load(std::memory_order_relaxed), 3 - left);
            if (std::FILE* f = std::fopen(path, "wb")) { std::fwrite(job.data.data(), 1, job.data.size(), f); std::fclose(f); }
            std::fprintf(stderr, "[vif1-async] chain written: %s, %zu bytes\n", path, job.data.size());
        }
        // TC3_VIF1_CHAIN_DUMP_AT=<seconds>: the first chain that many seconds after the first one, to
        // logs\chain_at_<seconds>.bin (chain numbers differ between routes; times do not).
        {
            static const double dumpAt = [] { const char* v = std::getenv("TC3_VIF1_CHAIN_DUMP_AT"); return v ? std::atof(v) : -1.0; }();
            static const auto firstChain = Clock::now();
            static const size_t dumpMin = [] { const char* v = std::getenv("TC3_VIF1_CHAIN_DUMP_MIN"); return v ? static_cast<size_t>(std::atoll(v)) : size_t(1u << 20); }(); // bytes; menus are small
            static bool dumped = false;
            if (dumpAt >= 0.0 && !dumped && std::chrono::duration<double>(Clock::now() - firstChain).count() >= dumpAt && job.data.size() > dumpMin) {
                dumped = true;
                char path[96];
                std::snprintf(path, sizeof(path), "..\\..\\logs\\chain_at_%d.bin", static_cast<int>(dumpAt));
                if (std::FILE* f = std::fopen(path, "wb")) { std::fwrite(job.data.data(), 1, job.data.size(), f); std::fclose(f); }
            }
        }
        const auto begin = Clock::now();
        const uint64_t cyclesBegin = g_trace ? threadCycles() : 0, lockBegin = g_tc3GsLockWaitNs.load(std::memory_order_relaxed);
        // for tc3_crash.cpp: this chain and the one before stay readable until the next chain replaces them
        g_tc3CrashChainData[1] = g_keptChain.data(); g_tc3CrashChainSize[1] = g_keptChain.size();
        g_tc3CrashChainData[0] = job.data.data(); g_tc3CrashChainSize[0] = job.data.size();
        if ((g_chains.load() % 600u) == 0u) tc3InstallCrashCapture(nullptr);
        tc3RecTestStall(1);
        // [tc2] TC3_VIF1_CORPUS=<folder>: frames for the drawing test bench (src/game/tc2_vif1_bench.cpp)
        if (g_runtime) tc2CorpusBefore(*job.memory, g_runtime->vu1(), job.data.size());
        const auto corpusBegin = Clock::now();
        try {
            // [tc2] the chain's objects on several threads (PS2Memory::tc2Vif1RunParallel), as Time Crisis II's worker
            // calls it. This game draws on one thread unless TC3_VIF1_THREADS=<n> asks for more (2026-11-27: a test
            // on the heavy chains); TC3_VIF1_MT_VERIFY=1 checks each chain against one thread.
            static const int threads = [] { const char* v = std::getenv("TC3_VIF1_THREADS"); return v ? std::max(1, std::atoi(v)) : 1; }();
            static const bool mtVerify = [] { const char* v = std::getenv("TC3_VIF1_MT_VERIFY"); return v && v[0] == '1'; }();
            if (!(threads >= 2 && g_runtime &&
                  job.memory->tc2Vif1RunParallel(job.data.data(), static_cast<uint32_t>(job.data.size()), g_runtime->vu1(), threads, mtVerify)))
                job.memory->processVIF1Data(job.data.data(), static_cast<uint32_t>(job.data.size()));
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[vif1-async] chain failed: %s\n", e.what());
        } catch (...) {
            std::fprintf(stderr, "[vif1-async] chain failed\n");
        }
        if (g_runtime) tc2CorpusAfter(*job.memory, g_runtime->vu1(), job.data, std::chrono::duration<double, std::milli>(Clock::now() - corpusBegin).count(), g_chains.load());
        const uint64_t chainNs = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - begin).count();
        g_workNs.fetch_add(chainNs);
        { uint64_t counts[3]; ::tc3DlCounts(counts); tc3RecChain(chainNs * 1e-6, static_cast<uint32_t>(job.data.size()), counts, static_cast<uint32_t>(g_chains.load())); }
        if (chainNs > g_longestChainNs.load()) g_longestChainNs = chainNs;
        if (g_trace) std::fprintf(g_trace, "chain %llu us %zu bytes cycles %llu lock %llu us\n", static_cast<unsigned long long>(chainNs / 1000), job.data.size(),
                                  static_cast<unsigned long long>(threadCycles() - cyclesBegin),
                                  static_cast<unsigned long long>((g_tc3GsLockWaitNs.load(std::memory_order_relaxed) - lockBegin) / 1000));
        g_chains.fetch_add(1);
        g_bytes.fetch_add(job.data.size());
        ::tc3GsPcsx2Flush();
        g_tc3CrashChainSize[1] = 0; g_tc3CrashChainData[1] = nullptr;
        if (g_keptChain.capacity()) {
            g_recent.push_back(RecentChain{std::move(g_keptChain), g_keptNumber, g_keptMs});
            if (g_recent.size() > kRecentChains) { ::tc3ReturnChainBuffer(std::move(g_recent.front().data)); g_recent.pop_front(); }
        }
        g_keptChain = std::move(job.data);
        g_keptNumber = g_chains.load() - 1; g_keptMs = chainNs * 1e-6;
        // An incident has just fired (tc3_recorder.cpp): the slowest of the recent chains and the one on each side of
        // it go to logs\incidents\, written on a thread of their own. The buffers leave the ring (no copy here).
        if (const int incident = tc3RecChainsWanted(); incident && !g_recent.empty()) {
            size_t slowest = 0;
            for (size_t i = 1; i < g_recent.size(); ++i) if (g_recent[i].ms > g_recent[slowest].ms) slowest = i;
            const size_t first = slowest ? slowest - 1 : 0, last = std::min(slowest + 1, g_recent.size() - 1);
            std::vector<RecentChain> out;
            for (size_t i = first; i <= last; ++i) out.push_back(std::move(g_recent[i]));
            g_recent.erase(g_recent.begin() + first, g_recent.begin() + last + 1);
            std::thread([incident](std::vector<RecentChain> chains) {
                for (RecentChain& chain : chains) {
                    char tail[48], path[160];
                    std::snprintf(tail, sizeof(tail), "chain_%llu.bin", static_cast<unsigned long long>(chain.number));
                    tc3RecPath(path, sizeof(path), incident, tail);
                    if (std::FILE* f = std::fopen(path, "wb")) { std::fwrite(chain.data.data(), 1, chain.data.size(), f); std::fclose(f); }
                    std::fprintf(stderr, "[tc3:rec] incident %d chain #%llu (%.2f ms, %zu bytes): %s\n", incident,
                                 static_cast<unsigned long long>(chain.number), chain.ms, chain.data.size(), path);
                    ::tc3ReturnChainBuffer(std::move(chain.data));
                }
            }, std::move(out)).detach();
        }
        g_tc3CrashChainData[1] = g_keptChain.data(); g_tc3CrashChainSize[1] = g_keptChain.size();
        g_tc3CrashChainSize[0] = 0;
        std::vector<std::function<void()>> whenIdle;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_pending.fetch_sub(1);
            if (g_pending.load() == 0) whenIdle.swap(g_whenIdle);
        }
        for (auto& work : whenIdle) work(); // what waited for this chain (tc3_gs_pcsx2.cpp: the held field, a read-back)
        g_idle.notify_all();
    }
}

// When a VSync reaches the renderer (on either thread): the intervals are what the screen gets.
void notePresent() {
    const uint64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
    const uint64_t last = g_lastPresentNs.exchange(now);
    if (g_trace && last) std::fprintf(g_trace, "present %llu us\n", static_cast<unsigned long long>((now - last) / 1000));
}

void report() {
    static uint64_t lastChains = 0, lastWork = 0, lastWaitNs[kSites]{}, lastWaits[kSites]{}, calls = 0;
    if (++calls % 120 != 0) return;
    const uint64_t chains = g_chains.load(), work = g_workNs.load();
    const uint64_t n = chains - lastChains;
    char text[400]; int at = 0;
    at += std::snprintf(text + at, sizeof(text) - at, "[vif1-async] chains=%llu workMsPerChain=%.2f waits per 120 vsyncs:",
                        static_cast<unsigned long long>(n), n ? (work - lastWork) * 1e-6 / n : 0.0);
    for (int s = 0; s < kSites; ++s) {
        const uint64_t ns = g_waitNs[s].load(), count = g_waits[s].load();
        at += std::snprintf(text + at, sizeof(text) - at, " %s=%llu/%.1fms", kSiteNames[s],
                            static_cast<unsigned long long>(count - lastWaits[s]), (ns - lastWaitNs[s]) * 1e-6);
        lastWaitNs[s] = ns; lastWaits[s] = count;
    }
    std::fprintf(stderr, "%s\n", text);
    lastChains = chains; lastWork = work;
}
}

bool tc3Vif1AsyncEnabled() {
    static const bool on = [] { const char* v = std::getenv("TC3_VIF1_ASYNC"); return v && v[0] == '1'; }();
    return on;
}

bool tc3Vif1OnWorker() { return t_worker; }

void tc3InstallVif1Worker(PS2Runtime& runtime) { g_runtime = &runtime; }

// Waits until the worker has nothing queued or running. Site: 0 vsync, 1 gif, 2 vif1 register, 3 next chain, 4 fifo.
void tc3Vif1Sync(int site) {
    if (t_worker) return;
    if (g_pending.load(std::memory_order_acquire) != 0) {
        const auto begin = Clock::now();
        {
            std::unique_lock<std::mutex> lock(g_mutex);
            g_idle.wait(lock, [] { return g_pending.load() == 0 || g_stop; });
        }
        const auto end = Clock::now();
        g_waitNs[site].fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count());
        g_waits[site].fetch_add(1);
        // TC3_VIF1_CHARGE_WAIT=1: on a console the EE spends this wait spinning, and the emulated clock moves.
        // Here the EE thread slept, so the VBlank's cycle deadline fell behind real time and the game then had to
        // burn the missing cycles (about 3 ms a frame, measured as "EE after"). Charge the real time waited, at
        // the EE's 294.912 MHz, when the waiter is the EE thread inside guest code (not the VBlank handler).
        static const bool chargeWait = [] { const char* v = std::getenv("TC3_VIF1_CHARGE_WAIT"); return v && v[0] == '1'; }();
        if (chargeWait && g_runtime && site != 0 && std::this_thread::get_id() == g_eeThread) {
            uint64_t cycles = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count() * 0.294912);
            while (cycles != 0) {
                const uint32_t chunk = static_cast<uint32_t>(cycles < 0x1000000u ? cycles : 0x1000000u);
                g_runtime->eeCheckpointDue(chunk);
                cycles -= chunk;
            }
        }
        // Frame shape: EE time from the chain's start to this first wait, and (at the VSync) from its end on.
        if (g_firstWaitBeginNs.load() == 0) {
            g_firstWaitBeginNs = std::chrono::duration_cast<std::chrono::nanoseconds>(begin.time_since_epoch()).count();
            g_firstWaitEndNs = std::chrono::duration_cast<std::chrono::nanoseconds>(end.time_since_epoch()).count();
        }
    }
    if (site == 0 && tc3Vif1AsyncEnabled()) {
        notePresent(); // the caller sends this VSync to the renderer right after
        const uint64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
        const uint64_t submit = g_submitNs.exchange(0), waitBegin = g_firstWaitBeginNs.exchange(0), waitEnd = g_firstWaitEndNs.exchange(0);
        if (submit && waitBegin) {
            g_shapeBeforeNs += waitBegin - submit; g_shapeWaitNs += waitEnd - waitBegin; g_shapeAfterNs += now - waitEnd; ++g_shapeFrames;
        }
        // Long frames: VSync-to-VSync intervals over 20 ms, with the longest worker chain in the same window.
        static uint64_t lastVsyncNs = 0, longFrames = 0, longestNs = 0;
        if (lastVsyncNs && now - lastVsyncNs > 20000000ull) { ++longFrames; }
        if (lastVsyncNs && now - lastVsyncNs > longestNs) longestNs = now - lastVsyncNs;
        g_tc3LastVsyncNs.store(now, std::memory_order_relaxed);
        g_tc3VsyncCount.fetch_add(1, std::memory_order_relaxed);
#if defined(_WIN32)
        if (g_tc3VsyncThreadId.load(std::memory_order_relaxed) == 0u)
            g_tc3VsyncThreadId.store(GetCurrentThreadId(), std::memory_order_relaxed);
#endif
        if (g_trace) {
            static uint64_t traceVsyncs = 0;
            if (traceVsyncs++ % 300u == 0u)
                std::fprintf(g_trace, "clock %lld vsync %llu\n", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::system_clock::now().time_since_epoch()).count()), static_cast<unsigned long long>(traceVsyncs - 1u));
        }
        if (g_trace && lastVsyncNs) {
            static uint64_t lastIpuNs = 0;
            const uint64_t ipuNs = ps2ipu::hostNanoseconds();
            // idle: this thread's waits for real time since the last VSync (the frame's headroom on the game thread).
            static uint64_t lastIdleNs = 0, lastCycles = 0, lastSpinNs = 0;
            const uint64_t idleNs = g_tc3IdleWaitNs.load(std::memory_order_relaxed) + g_tc3PacingWaitNs.load(std::memory_order_relaxed);
            const uint64_t cycles = threadCycles();
            const uint64_t spinNs = g_tc3SpinWaitNs.load(std::memory_order_relaxed); // of the idle time: spent spinning (it uses cycles)
            std::fprintf(g_trace, "vsync %llu us (EE beside %llu, wait %llu) ipu %llu us idle %llu us cycles %llu spin %llu us gun %x\n", static_cast<unsigned long long>((now - lastVsyncNs) / 1000),
                         static_cast<unsigned long long>(submit && waitBegin ? (waitBegin - submit) / 1000 : 0),
                         static_cast<unsigned long long>(waitBegin ? (waitEnd - waitBegin) / 1000 : 0),
                         static_cast<unsigned long long>((ipuNs - lastIpuNs) / 1000),
                         static_cast<unsigned long long>((idleNs - lastIdleNs) / 1000), static_cast<unsigned long long>(cycles - lastCycles),
                         static_cast<unsigned long long>((spinNs - lastSpinNs) / 1000), g_tc3GunPressedSeen.exchange(0, std::memory_order_relaxed));
            lastIpuNs = ipuNs; lastIdleNs = idleNs; lastCycles = cycles; lastSpinNs = spinNs;
        }
        lastVsyncNs = now;
        if (g_shapeFrames == 120) {
            std::fprintf(stderr, "[vif1-async] frame shape: EE beside worker %.2f ms, wait for worker %.2f ms, EE after %.2f ms; "
                                 "frames over 20 ms: %llu, longest %.1f ms, longest chain %.1f ms\n",
                         g_shapeBeforeNs / 120e6, g_shapeWaitNs / 120e6, g_shapeAfterNs / 120e6,
                         static_cast<unsigned long long>(longFrames), longestNs / 1e6, g_longestChainNs.exchange(0) / 1e6);
            g_shapeBeforeNs = g_shapeWaitNs = g_shapeAfterNs = 0; g_shapeFrames = 0; longFrames = 0; longestNs = 0;
        }
        report();
    }
}

// Runs `work` on the worker once the chains in flight are done; false if there are none (the caller runs it).
bool tc3Vif1RunWhenIdle(std::function<void()> work) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_pending.load() == 0) return false;
    g_whenIdle.push_back(std::move(work));
    return true;
}

// [cz] 2026-11-27: runs `work` on the worker after the chains already sent and before any sent later; false if none
// are queued or running (the caller runs it, which keeps the same order). For a picture read-back (tc3_gs_pcsx2.cpp):
// on the console the display list waits for the read before its next entry, so the read sees the drawing up to it
// and nothing after it. tc3Vif1RunWhenIdle waits for the queue to empty, so later chains (Crisis Zone: the sun's flare
// and a full-screen sprite that writes every pixel's alpha) would come first.
bool tc3Vif1RunInOrder(std::function<void()> work) {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_pending.load() == 0) return false;
        g_pending.fetch_add(1);
        g_queue.push_back(Job{nullptr, {}, std::move(work)});
    }
    g_toWorker.notify_one();
    return true;
}

void tc3Vif1Submit(PS2Memory& memory, std::vector<uint8_t>&& data) {
    if (data.empty()) return;
    {   // TC3_PROFILE_TEST_SPIKE (see tc3ProfileTestSpikeBurn): here the game thread is in its own work, before any wait
        static const struct Spike { double from = -1, to = 0, ms = 0; int every = 5; Spike() {
            if (const char* v = std::getenv("TC3_PROFILE_TEST_SPIKE")) std::sscanf(v, "%lf:%lf:%lf:%d", &from, &to, &ms, &every); } } spike;
        if (spike.from >= 0 && spike.every > 0) {
            static uint64_t firstNs = 0, burned = 0;
            const uint64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
            if (!firstNs) firstNs = now;
            const double at = (now - firstNs) * 1e-9;
            const uint64_t frame = g_tc3VsyncCount.load(std::memory_order_relaxed);
            if (at >= spike.from && at < spike.to && frame != burned && frame % static_cast<uint64_t>(spike.every) == 0u) {
                burned = frame;
                tc3ProfileTestSpikeBurn(spike.ms);
            }
        }
    }
    tc3Vif1Sync(3);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_thread.joinable()) {
            g_thread = std::thread(workerMain);
            std::fprintf(stderr, "[vif1-async] VIF1/VU1 worker thread started\n");
        }
        g_pending.fetch_add(1);
        g_eeThread = std::this_thread::get_id();
        g_queue.push_back(Job{&memory, std::move(data)});
        g_submitNs = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
    }
    g_toWorker.notify_one();
}

void tc3Vif1Shutdown() {
    if (!g_thread.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_stop = true;
    }
    g_toWorker.notify_all();
    g_idle.notify_all();
    g_thread.join();
    if (g_trace) { std::fclose(g_trace); g_trace = nullptr; }
}

// The next three chains go to logs\chain_f8_<mark>_<n>.bin (the Quick Menu's F8).
void tc3Vif1WorkerDumpNext(int mark) { g_dumpMark.store(mark, std::memory_order_relaxed); g_dumpNext.store(3, std::memory_order_relaxed); }
