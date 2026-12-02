// [tc2] The drawing test bench: recorded frames, replayed without the game. HANDOVER "Test bench".
//
// A frame's drawing work is one VIF1 chain (the bytes the game sends) run on the VIF1 + VU1 as the frame before
// left them. A recorded frame is that state and that chain in one file, so the work can be done again, alone,
// as often as wanted: to time it, to rank the frames, to check that a change leaves the GS packets as they were.
//
// Recording (in the game, from the VIF1 worker): TC3_VIF1_CORPUS=<folder>. Of every TC3_VIF1_CORPUS_EVERY chains
// (default 60, a second of play) over 256 KB, the one the worker took longest over is written to
// <folder>\f<number>.tc2frame. Game data: local only (logs\ is ignored).
//
// Replaying: TC3_VIF1_BENCH=<folder> makes the program run every frame in the folder and exit, before any window,
// game file or renderer is touched (PS2Runtime::initialize). TC3_VIF1_BENCH_REPEATS=<n> (default 7; the least and
// the middle time are reported, so a busy PC does not spoil it), TC3_VIF1_THREADS as in the game.
// Checks: the state after the chain against the state the game itself ended that chain in (recorded as a hash: the
// replay is the same work), and the GS packets against <folder>\reference.txt, which TC3_VIF1_BENCH_REF=1 writes.
#include "ps2_runtime.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu1.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

extern thread_local std::vector<uint8_t> *g_tc2GifCapture; // ps2_vif1_interpreter.cpp: packets collected, not sent
#if defined(_WIN32)
extern "C" __declspec(dllimport) void *__stdcall GetCurrentThread(); // without <windows.h> (min/max macros)
extern "C" __declspec(dllimport) unsigned long long __stdcall SetThreadAffinityMask(void *thread, unsigned long long mask);
#endif

namespace
{
    constexpr char kMagic[8] = {'T', 'C', '2', 'F', 'R', 'M', '1', 0};
    struct Header
    {
        char magic[8];
        uint32_t headerBytes, stateBytes, chainBytes, imageQwc;
        uint64_t number;   // the chain's number in that run
        double ms;         // the worker's time for it in the game
        uint64_t endHash;  // the state the game ended it in
        uint8_t imageHl, imageRaw, idle, pad[5];
        VIFRegisters regs;
        VU1State vu;
    };
    struct Frame
    {
        Header header{};
        uint8_t data[PS2_VU1_DATA_SIZE], code[PS2_VU1_CODE_SIZE], live[sizeof(PS2Memory::m_vu1CodeLive)];
        std::vector<uint8_t> chain;
    };

    uint64_t hashBytes(const void *bytes, size_t count, uint64_t h = 14695981039346656037ull)
    {
        const uint8_t *p = static_cast<const uint8_t *>(bytes);
        size_t at = 0;
        for (; at + 8 <= count; at += 8)
        {
            uint64_t word;
            std::memcpy(&word, p + at, 8);
            h = (h ^ word) * 1099511628211ull;
            h ^= h >> 29;
        }
        for (; at < count; ++at)
            h = (h ^ p[at]) * 1099511628211ull;
        return h;
    }

    // The VIF1 + VU1 as a value, all but the VU's cycle counter (it only counts) and its MAC / status flags: the
    // fast paths do not keep those (only a program that tests them computes them, for the instruction it tests:
    // vu1_recomp.py "keeps_flags"), so what is left in them after a program is not part of the machine's state here.
    uint64_t stateHash(PS2Memory &memory, VU1Interpreter &vu)
    {
        VU1State state = vu.state();
        state.cycles = 0;
        state.mac = state.status = 0;
        uint64_t h = hashBytes(&memory.vif1_regs, sizeof(VIFRegisters));
        h = hashBytes(memory.m_vu1Data, PS2_VU1_DATA_SIZE, h);
        h = hashBytes(memory.m_vu1Code, PS2_VU1_CODE_SIZE, h);
        h = hashBytes(memory.m_vu1CodeLive, sizeof(memory.m_vu1CodeLive), h);
        h = hashBytes(&memory.m_vif1PendingPath2ImageQwc, 4, h);
        return hashBytes(&state, sizeof(state), h);
    }

    void take(PS2Memory &memory, VU1Interpreter &vu, Frame &frame)
    {
        Header &h = frame.header;
        std::memset(&h, 0, sizeof(h));
        std::memcpy(h.magic, kMagic, 8);
        h.headerBytes = sizeof(Header);
        h.stateBytes = sizeof(frame.data) + sizeof(frame.code) + sizeof(frame.live);
        h.imageQwc = memory.m_vif1PendingPath2ImageQwc;
        h.imageHl = memory.m_vif1PendingPath2DirectHl;
        h.imageRaw = memory.m_vif1PendingImageRaw;
        h.idle = vu.tc2Idle();
        h.regs = memory.vif1_regs;
        h.vu = vu.state();
        std::memcpy(frame.data, memory.m_vu1Data, sizeof(frame.data));
        std::memcpy(frame.code, memory.m_vu1Code, sizeof(frame.code));
        std::memcpy(frame.live, memory.m_vu1CodeLive, sizeof(frame.live));
    }

    void restore(PS2Memory &memory, VU1Interpreter &vu, const Frame &frame)
    {
        const Header &h = frame.header;
        memory.vif1_regs = h.regs;
        std::memcpy(memory.m_vu1Data, frame.data, sizeof(frame.data));
        std::memcpy(memory.m_vu1Code, frame.code, sizeof(frame.code));
        std::memcpy(memory.m_vu1CodeLive, frame.live, sizeof(frame.live));
        memory.tc2Vu1CodeReplaced();
        memory.m_vif1PendingPath2ImageQwc = h.imageQwc;
        memory.m_vif1PendingPath2DirectHl = h.imageHl != 0;
        memory.m_vif1PendingImageRaw = h.imageRaw != 0;
        vu.reset();
        vu.state() = h.vu;
        vu.tc2SetClip(h.vu.clip);
    }

    bool writeFrame(const std::string &path, const Frame &frame)
    {
        std::FILE *f = std::fopen(path.c_str(), "wb");
        if (!f)
            return false;
        bool ok = std::fwrite(&frame.header, sizeof(Header), 1, f) == 1;
        ok = ok && std::fwrite(frame.data, sizeof(frame.data), 1, f) == 1;
        ok = ok && std::fwrite(frame.code, sizeof(frame.code), 1, f) == 1;
        ok = ok && std::fwrite(frame.live, sizeof(frame.live), 1, f) == 1;
        ok = ok && std::fwrite(frame.chain.data(), 1, frame.chain.size(), f) == frame.chain.size();
        std::fclose(f);
        return ok;
    }

    bool readFrame(const std::string &path, Frame &frame)
    {
        std::FILE *f = std::fopen(path.c_str(), "rb");
        if (!f)
            return false;
        Header &h = frame.header;
        bool ok = std::fread(&h, sizeof(Header), 1, f) == 1 && std::memcmp(h.magic, kMagic, 8) == 0 &&
                  h.headerBytes == sizeof(Header) && h.stateBytes == sizeof(frame.data) + sizeof(frame.code) + sizeof(frame.live);
        ok = ok && std::fread(frame.data, sizeof(frame.data), 1, f) == 1;
        ok = ok && std::fread(frame.code, sizeof(frame.code), 1, f) == 1;
        ok = ok && std::fread(frame.live, sizeof(frame.live), 1, f) == 1;
        if (ok)
        {
            frame.chain.resize(h.chainBytes);
            ok = std::fread(frame.chain.data(), 1, frame.chain.size(), f) == frame.chain.size();
        }
        std::fclose(f);
        return ok;
    }

    const char *corpusFolder()
    {
        static const char *const folder = [] { const char *v = std::getenv("TC3_VIF1_CORPUS"); return (v && *v) ? v : nullptr; }();
        return folder;
    }
    Frame g_now, g_slowest; // the worker thread only
    bool g_haveNow = false;
    uint32_t g_inWindow = 0;
}

// The VIF1 worker, before a chain's work: the state it starts from.
void tc2CorpusBefore(PS2Memory &memory, VU1Interpreter &vu, size_t chainBytes)
{
    g_haveNow = false;
    if (!corpusFolder() || chainBytes < (256u << 10))
        return;
    take(memory, vu, g_now);
    g_haveNow = true;
}

// ... and after it: the slowest chain of each window goes to the folder.
void tc2CorpusAfter(PS2Memory &memory, VU1Interpreter &vu, const std::vector<uint8_t> &chain, double ms, uint64_t number)
{
    if (!g_haveNow)
        return;
    static const uint32_t every = [] { const char *v = std::getenv("TC3_VIF1_CORPUS_EVERY"); const int n = v ? std::atoi(v) : 0; return n > 0 ? static_cast<uint32_t>(n) : 60u; }();
    if (g_inWindow == 0u || ms > g_slowest.header.ms)
    {
        std::swap(g_now.header, g_slowest.header);
        std::memcpy(g_slowest.data, g_now.data, sizeof(g_now.data));
        std::memcpy(g_slowest.code, g_now.code, sizeof(g_now.code));
        std::memcpy(g_slowest.live, g_now.live, sizeof(g_now.live));
        g_slowest.chain.assign(chain.begin(), chain.end());
        g_slowest.header.chainBytes = static_cast<uint32_t>(chain.size());
        g_slowest.header.number = number;
        g_slowest.header.ms = ms;
        g_slowest.header.endHash = stateHash(memory, vu);
    }
    if (++g_inWindow < every)
        return;
    g_inWindow = 0;
    // The file is written by a thread of its own: 3-5 MB to disc must not hold the drawing thread up. Sessions add
    // to the folder, so the name carries the session's start as well as the chain's number.
    static const long long session = static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    char name[80];
    std::snprintf(name, sizeof(name), "\\f%lld_%08llu.tc2frame", session, static_cast<unsigned long long>(g_slowest.header.number));
    static uint32_t written = 0;
    if ((++written & (written - 1u)) == 0u)
        std::fprintf(stderr, "[tc2:bench] %u frames recorded in %s (latest: chain %llu, %.2f ms, %zu bytes)\n", written, corpusFolder(),
                     static_cast<unsigned long long>(g_slowest.header.number), g_slowest.header.ms, g_slowest.chain.size());
    auto out = std::make_unique<Frame>();
    out->header = g_slowest.header;
    std::memcpy(out->data, g_slowest.data, sizeof(out->data));
    std::memcpy(out->code, g_slowest.code, sizeof(out->code));
    std::memcpy(out->live, g_slowest.live, sizeof(out->live));
    out->chain = std::move(g_slowest.chain);
    g_slowest.chain.clear();
    std::thread([path = std::string(corpusFolder()) + name](std::unique_ptr<Frame> frame) {
        if (!writeFrame(path, *frame))
            std::fprintf(stderr, "[tc2:bench] could not write %s\n", path.c_str());
    }, std::move(out)).detach();
}

// TC3_VIF1_BENCH=<folder>: every recorded frame in it, then the program ends. true: it ran (the caller exits).
bool tc2Vif1Bench(PS2Runtime &runtime)
{
    const char *const folder = std::getenv("TC3_VIF1_BENCH");
    if (!folder || !*folder)
        return false;
    PS2Memory &memory = runtime.memory();
    VU1Interpreter &vu = runtime.vu1();
    const int repeats = [] { const char *v = std::getenv("TC3_VIF1_BENCH_REPEATS"); const int n = v ? std::atoi(v) : 0; return n > 0 ? n : 7; }();
    const int threads = PS2Memory::tc2Vif1Threads(); // as in the game: on by default, TC3_VIF1_THREADS=1 for one thread
    const bool writeReference = [] { const char *v = std::getenv("TC3_VIF1_BENCH_REF"); return v && v[0] == '1'; }();

    // TC3_VIF1_BENCH_NEIGHBOURS=<n>[:<MB>] (test): n threads kept busy beside the bench, each walking a buffer of
    // that many MB (default 32; 0 = arithmetic only, no memory traffic), as the game thread and the renderer are
    // beside the drawing thread in the game. For the question "why is the same chain slower in the game?".
    if (const char *v = std::getenv("TC3_VIF1_BENCH_NEIGHBOURS"))
    {
        int count = 0, megabytes = 32;
        std::sscanf(v, "%d:%d", &count, &megabytes);
        for (int n = 0; n < count; ++n)
            std::thread([megabytes] {
                std::vector<uint64_t> buffer(megabytes > 0 ? static_cast<size_t>(megabytes) * 131072u : 1024u, 1u);
                uint64_t sum = 0;
                for (;;)
                    for (size_t i = 0; i < buffer.size(); i += (megabytes > 0 ? 8u : 1u))
                        sum += buffer[i] += sum | 1u;
            }).detach();
        std::printf("%d busy neighbour thread(s), %d MB each\n", count, megabytes);
    }
    int restMs = 0;
    bool restSpin = false;
    if (const char *v = std::getenv("TC3_VIF1_BENCH_REST"))
    {
        restMs = std::atoi(v);
        restSpin = std::strstr(v, ":spin") != nullptr;
        std::printf("a pause of %d ms (%s) before every run\n", restMs, restSpin ? "busy" : "asleep");
    }
#if defined(_WIN32)
    // TC3_VIF1_BENCH_PIN=<logical processor> (test): the bench thread stays on that one
    if (const char *v = std::getenv("TC3_VIF1_BENCH_PIN"))
    {
        const unsigned long long mask = 1ull << (std::atoi(v) & 63);
        std::printf("pinned to logical processor %d: %s\n", std::atoi(v), SetThreadAffinityMask(GetCurrentThread(), mask) ? "ok" : "failed");
    }
#endif
    std::vector<std::string> names;
    std::error_code error;
    for (const auto &entry : std::filesystem::directory_iterator(folder, error))
        if (entry.path().extension() == ".tc2frame")
            names.push_back(entry.path().filename().string());
    std::sort(names.begin(), names.end());
    const std::string referencePath = std::string(folder) + "\\reference.txt";
    std::map<std::string, uint64_t> reference;
    if (std::FILE *f = std::fopen(referencePath.c_str(), "r"))
    {
        char name[128];
        unsigned long long hash;
        while (std::fscanf(f, "%127s %llx", name, &hash) == 2)
            reference[name] = hash;
        std::fclose(f);
    }

    struct Row
    {
        std::string name;
        double game, least, middle;
        size_t bytes, packetBytes;
        bool stateSame, steady;
        int packets; // 1 same as the reference, 0 differ, -1 no reference
        double first = 0; // the first run's ms
    };
    std::vector<Row> rows;
    std::vector<uint8_t> capture;
    auto frame = std::make_unique<Frame>();
    using Clock = std::chrono::steady_clock;
    for (const std::string &name : names)
    {
        if (!readFrame(std::string(folder) + "\\" + name, *frame))
        {
            std::printf("%s: not a frame of this build (skipped)\n", name.c_str());
            continue;
        }
        Row row{name, frame->header.ms, 0, 0, frame->chain.size(), 0, true, true, -1};
        std::vector<double> times;
        uint64_t packetHash = 0;
        for (int repeat = 0; repeat <= repeats; ++repeat) // the first is a warm-up
        {
            // TC3_VIF1_BENCH_REST=<ms>[:spin] (test): a pause before every run, asleep or (":spin") busy, as the
            // drawing thread in the game works a few ms of every 16.7 and waits for the rest
            if (restMs > 0)
            {
                if (restSpin)
                    for (const auto until = Clock::now() + std::chrono::milliseconds(restMs); Clock::now() < until;) {}
                else
                    std::this_thread::sleep_for(std::chrono::milliseconds(restMs));
            }
            restore(memory, vu, *frame);
            capture.clear();
            g_tc2GifCapture = &capture;
            const auto begin = Clock::now();
            const uint8_t *const data = frame->chain.data();
            const uint32_t size = static_cast<uint32_t>(frame->chain.size());
            if (!(threads >= 2 && memory.tc2Vif1RunParallel(data, size, vu, threads, false)))
                memory.processVIF1Data(data, size);
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
            g_tc2GifCapture = nullptr;
            const uint64_t hash = hashBytes(capture.data(), capture.size());
            if (repeat == 0)
            {
                packetHash = hash;
                row.first = ms; // the frame as the game meets it: its data and programs not in the processor's caches
            }
            else
                times.push_back(ms);
            row.steady = row.steady && hash == packetHash;
            row.stateSame = row.stateSame && stateHash(memory, vu) == frame->header.endHash;
        }
        // TC3_VIF1_BENCH_REHASH=1 (once, after the definition of stateHash changes): the frame's recorded end state
        // is replaced by this build's. Only on a build known to do the chains as the game did when they were recorded.
        static const bool rehash = [] { const char *v = std::getenv("TC3_VIF1_BENCH_REHASH"); return v && v[0] == '1'; }();
        if (rehash)
        {
            frame->header.endHash = stateHash(memory, vu);
            writeFrame(std::string(folder) + "\\" + name, *frame);
        }
        std::sort(times.begin(), times.end());
        row.least = times.front();
        row.middle = times[times.size() / 2];
        row.packetBytes = capture.size();
        if (writeReference)
            reference[name] = packetHash;
        else if (const auto found = reference.find(name); found != reference.end())
            row.packets = found->second == packetHash ? 1 : 0;
        rows.push_back(row);
    }
    if (writeReference)
    {
        if (std::FILE *f = std::fopen(referencePath.c_str(), "w"))
        {
            for (const auto &entry : reference)
                std::fprintf(f, "%s %016llx\n", entry.first.c_str(), static_cast<unsigned long long>(entry.second));
            std::fclose(f);
        }
    }

    std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) { return a.least > b.least; });
    size_t stateDiffer = 0, packetsDiffer = 0, unsteady = 0, unchecked = 0;
    std::printf("frame                 chain MB  packets MB  in game ms  least ms  middle ms  state  packets\n");
    for (const Row &row : rows)
    {
        stateDiffer += !row.stateSame;
        packetsDiffer += row.packets == 0;
        unchecked += row.packets < 0;
        unsteady += !row.steady;
        std::printf("%-20s  %8.2f  %10.2f  %10.2f  %8.2f  %9.2f  %-5s  %s%s\n", row.name.c_str(), row.bytes / 1048576.0, row.packetBytes / 1048576.0,
                    row.game, row.least, row.middle, row.stateSame ? "same" : "DIFF", row.packets > 0 ? "same" : row.packets == 0 ? "DIFF" : "-",
                    row.steady ? "" : "  (changes between runs)");
    }
    if (!rows.empty())
    {
        std::vector<double> least;
        for (const Row &row : rows)
            least.push_back(row.least);
        std::sort(least.begin(), least.end());
        const auto at = [&](double share) { return least[std::min(least.size() - 1, static_cast<size_t>(share * static_cast<double>(least.size())))]; };
        size_t over = 0;
        for (const double ms : least)
            over += ms > 12.0;
        std::printf("\n%zu frames, %d thread%s, %d runs each: worst %.2f ms, 99%% %.2f, 90%% %.2f, half %.2f; over 12 ms: %zu\n", rows.size(),
                    threads >= 2 ? threads : 1, threads >= 2 ? "s" : "", repeats, least.back(), at(0.99), at(0.90), at(0.50), over);
        // each frame's first run (nothing of it in the caches) against its least, and the game's own time against both
        std::vector<double> cold, gameOverLeast, gameOverFirst;
        for (const Row &row : rows)
        {
            cold.push_back(row.first / row.least);
            gameOverLeast.push_back(row.game / row.least);
            gameOverFirst.push_back(row.game / row.first);
        }
        std::sort(cold.begin(), cold.end());
        std::sort(gameOverLeast.begin(), gameOverLeast.end());
        std::sort(gameOverFirst.begin(), gameOverFirst.end());
        std::printf("first run / least (half of the frames): %.2f; in the game / least: %.2f; in the game / first run: %.2f\n",
                    cold[cold.size() / 2], gameOverLeast[gameOverLeast.size() / 2], gameOverFirst[gameOverFirst.size() / 2]);
        std::printf("end state against the game's own: %zu differ; packets against the reference: %zu differ, %zu not in it; not the same twice: %zu%s\n",
                    stateDiffer, packetsDiffer, unchecked, unsteady, writeReference ? "  (reference written)" : "");
    }
    else
        std::printf("no frames in %s\n", folder);
    std::fflush(stdout);
    return true;
}
