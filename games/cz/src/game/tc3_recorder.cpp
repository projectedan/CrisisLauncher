// Flight recorder: every frame the game thread, the VIF1 worker and the renderer thread each leave one small record
// in a ring that holds the last seconds. When a frame or a field comes late (or F8 is pressed) the ten seconds
// before and the two after are written to logs\incidents\<run>_<n>_<reason>.txt on a thread of their own, so a
// slowdown seen once deep in a run is on disk without replaying it. Cost per record: one uncontended lock and a
// 40-byte store. TC3_RECORDER=0 turns it off.
//
// What fires an incident:
//   frame    a game frame over half a refresh longer than the recent ones, with normal frames again within eight
//            (a section that simply runs at 30 does not fire: every frame there is long)
//   field    a field finished more than 25 ms after the one before (a whole field missed)
//   slow     60 fields took over 1.08 s (the whole game running slow, sound and all)
//   late     four fields in two seconds each finished over 1.8 ms late (pictures that can miss their refresh
//            while no frame is lost: the game and the draw worker together over one frame)
// Every incident also samples all threads for two seconds from the trigger into <run>_<n>_profile.txt
// (tc3_profiler.cpp; TC3_REC_PROFILE=0 turns that off), so what the game thread and the worker were doing is
// on disk too.
//   f8       the player's mark
// Nothing fires in the first 20 s (start-up), within 15 s of the last incident, or after 60 incidents in a run.
//
// Test: TC3_REC_TEST_STALL=<seconds>:<ms>:<site> sleeps once, that long, that many seconds after the first frame,
// on the game thread (site 0) or in the VIF1 worker (site 1).
#include "tc3_recorder.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

void tc3ProfileNow(const char *path, double seconds); // tc3_profiler.cpp

namespace
{
    enum Kind : uint32_t { kFrame, kField, kChain, kMark, kShot };
    struct Event { int64_t ns; uint32_t kind; float f[4]; uint32_t u[4]; uint32_t number; };
    constexpr size_t kRing = 8192;                 // about 180 records a second: over 40 s
    constexpr int64_t kBeforeNs = 10'000'000'000ll, kAfterNs = 2'000'000'000ll, kCooldownNs = 15'000'000'000ll, kQuietStartNs = 20'000'000'000ll;
    // TC3_RECORDER_MAX (2026-11-20): more for a long profiling session (run_pcsx2_gs.ps1 -Session sets 120)
    const int kMaxIncidents = [] { const char *v = std::getenv("TC3_RECORDER_MAX"); const int n = v ? std::atoi(v) : 0; return n > 0 ? n : 60; }();
    constexpr double kRefreshMs = 1000.0 / 60.0;

    const bool g_on = [] { const char *v = std::getenv("TC3_RECORDER"); return !(v && v[0] == '0'); }();
    std::mutex g_mutex;
    Event g_ring[kRing];
    uint64_t g_count = 0;                          // records ever written
    int64_t g_firstNs = 0, g_fireNs = 0, g_lastIncidentNs = 0;
    char g_reason[16] = "", g_detail[96] = "";
    int g_incidents = 0, g_number = 0;
    std::atomic<int> g_chainsWanted{0};
    int g_profileWanted = 0;
    const bool g_profileOn = [] { const char *v = std::getenv("TC3_REC_PROFILE"); return !(v && v[0] == '0'); }();
    // late trigger: which of the last 120 fields came over 18.5 ms after the one before
    bool g_lateRing[120]{}; int g_lateAt = 0, g_lateCount = 0;
    // frame trigger
    float g_periods[8]{}; int g_periodAt = 0, g_periodsSeen = 0;
    int g_candidateLeft = 0; int64_t g_candidateNs = 0; float g_candidateMs = 0, g_candidateBase = 0;
    // slow trigger
    float g_gaps[60]{}; int g_gapAt = 0, g_gapsSeen = 0; double g_gapSum = 0;

    int64_t nowNs() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

    // [tc2] Shots (Time Crisis II, 2026-11-16: the user saw a frame-time spike on every gun shot, of a size that
    // changed with the scene). Each trigger pull (gun trigger, or the pad's cross) is a kShot event; 0.6 s later one
    // line goes to logs\shots.txt with the worst of each timing from 0.1 s before the shot to 0.6 s after, and the
    // same for the 0.5 s before that as a baseline.
    std::vector<int64_t> g_shotsPending;           // under g_mutex
    int g_shotNumber = 0;
    // Caller holds g_mutex.
    void writeShot(int64_t shotNs)
    {
        static std::FILE *const file = [] {
            std::error_code ec; std::filesystem::create_directories("..\\..\\logs", ec);
            std::FILE *f = std::fopen("..\\..\\logs\\shots.txt", "w");
            if (f) std::fprintf(f, "Per shot: the worst game frame period, chain (VIF1/VU1) work, renderer work, field gap (picture to picture), lag and present call,\n"
                                   "in ms, from 0.1 s before the shot to 0.6 s after; then the same for the 0.5 s before as a baseline.\n\n"
                                   "  shot      at s   frame  chain  render    gap    lag   call  |  base: frame  chain  render    gap   bytes/chain\n");
            return f; }();
        if (!file) return;
        struct Worst { double frame = 0, chain = 0, render = 0, gap = 0, lag = 0, call = 0, bytes = 0; int chains = 0; };
        auto measure = [](int64_t from, int64_t to) {
            Worst w; const uint64_t have = std::min<uint64_t>(g_count, kRing);
            for (uint64_t i = g_count - have; i < g_count; ++i) {
                const Event &e = g_ring[i % kRing];
                if (e.ns < from || e.ns >= to) continue;
                if (e.kind == kFrame) w.frame = std::max<double>(w.frame, e.f[0]);
                else if (e.kind == kChain) { w.chain = std::max<double>(w.chain, e.f[0]); w.bytes += e.u[0]; ++w.chains; }
                else if (e.kind == kField) { w.gap = std::max<double>(w.gap, e.f[0]); w.render = std::max<double>(w.render, e.f[1]); w.lag = std::max<double>(w.lag, e.f[2]); w.call = std::max<double>(w.call, e.f[3]); }
            }
            return w; };
        const Worst at = measure(shotNs - 100'000'000ll, shotNs + 600'000'000ll), base = measure(shotNs - 600'000'000ll, shotNs - 100'000'000ll);
        std::fprintf(file, "%6d %9.2f  %6.1f %6.2f  %6.2f %6.1f %6.2f %6.2f  |        %6.1f %6.2f  %6.2f %6.1f  %8.0f%s\n", ++g_shotNumber, (shotNs - g_firstNs) * 1e-9,
                     at.frame, at.chain, at.render, at.gap, at.lag, at.call, base.frame, base.chain, base.render, base.gap,
                     base.chains ? base.bytes / base.chains : 0.0, at.gap > base.gap + 4.0 || at.frame > base.frame + 4.0 ? "   <<< spike" : "");
        std::fflush(file);
    }

    const std::string &runStamp()
    {
        static const std::string stamp = [] {
            const std::time_t t = std::time(nullptr); std::tm tm{}; localtime_s(&tm, &t);
            char text[32]; std::strftime(text, sizeof(text), "%Y%m%d_%H%M%S", &tm); return std::string(text); }();
        return stamp;
    }

    void write(std::vector<Event> events, int64_t fireNs, int number, std::string reason, std::string detail)
    {
        char path[160];
        tc3RecPath(path, sizeof(path), number, (reason + ".txt").c_str());
        std::FILE *f = std::fopen(path, "w");
        if (!f) { std::fprintf(stderr, "[tc3:rec] cannot write %s\n", path); return; }
        std::sort(events.begin(), events.end(), [](const Event &a, const Event &b) { return a.ns < b.ns; });
        std::fprintf(f, "incident %d: %s  %s\nat %.1f s after the first frame; times below are seconds from the trigger\n\n", number, reason.c_str(), detail.c_str(),
                     (fireNs - g_firstNs) * 1e-9);
        // one line per second: what to look at first
        std::fprintf(f, "second  frames worstFrame  chains avgChain worstChain  MB/chain  fast   shape  otherProgram  fields worstGap worstLag worstCall  state  screen view0 view1 ticks  staleFields\n");
        for (int s = -10; s < 2; ++s)
        {
            int frames = 0, chains = 0, fields = 0; double worstFrame = 0, chainSum = 0, worstChain = 0, bytes = 0, worstGap = 0, worstLag = 0, worstCall = 0;
            uint64_t counts[3]{}; uint32_t state = 0, screen = 0; int view0 = 0, view1 = 0, ticks = 0, stale = 0;
            for (const Event &e : events)
            {
                const double t = (e.ns - fireNs) * 1e-9;
                if (t < s || t >= s + 1) continue;
                if (e.kind == kFrame) { ++frames; worstFrame = std::max<double>(worstFrame, e.f[0]); state = e.u[0]; screen = e.u[1]; view0 += e.u[2] & 1; view1 += (e.u[2] >> 1) & 1; ticks += static_cast<int>(e.u[3]); }
                else if (e.kind == kChain) { ++chains; chainSum += e.f[0]; worstChain = std::max<double>(worstChain, e.f[0]); bytes += e.u[0]; for (int i = 0; i < 3; ++i) counts[i] += e.u[1 + i]; }
                else if (e.kind == kField) { ++fields; worstGap = std::max<double>(worstGap, e.f[0]); worstLag = std::max<double>(worstLag, e.f[2]); worstCall = std::max<double>(worstCall, e.f[3]); stale += e.u[1] ? 0 : 1; }
            }
            std::fprintf(f, "%+4d    %4d   %7.1f    %4d  %6.2f    %6.2f    %6.2f  %6llu %6llu  %6llu       %4d   %6.1f   %6.1f    %6.1f    %-5x  %-6x %5d %5d %5d  %5d\n", s, frames, worstFrame, chains,
                         chains ? chainSum / chains : 0.0, worstChain, chains ? bytes / chains / 1048576.0 : 0.0,
                         static_cast<unsigned long long>(counts[0]), static_cast<unsigned long long>(counts[1]), static_cast<unsigned long long>(counts[2]),
                         fields, worstGap, worstLag, worstCall, state, screen, view0, view1, ticks, stale);
        }
        std::fprintf(f, "\nThe slowest recent chain and its neighbours are beside this file as <run>_<incident>_chain_<#>.bin (replay: TC3_VIF1_CHAIN_REPLAY).\n");
        std::fprintf(f, "\nframe: period ms, game state word, screen mode (0 one view, else two views on alternate frames), views drawn (1 = view 0, 2 = view 1, 3 = both), game ticks.\nfield: ... then the frame buffer page shown, and \"stale\" when the game drew nothing into it since the field before.\nchain: VIF1/VU1 work ms, bytes, batches on the fast path / wrong shape / other program.\n"
                        "field: ms since the field before, renderer work ms, ms from the game's VSync to the renderer taking it, ms in the present call.\n\n");
        for (const Event &e : events)
        {
            const double t = (e.ns - fireNs) * 1e-9;
            switch (e.kind)
            {
            case kFrame: std::fprintf(f, "%+9.4f frame %6.1f  state %x  screen %x views %u ticks %u%s\n", t, e.f[0], e.u[0], e.u[1], e.u[2], e.u[3], e.f[0] > e.f[1] + 9.0f ? "   <<< long" : ""); break;
            case kChain: std::fprintf(f, "%+9.4f chain %6.2f  %7u bytes  fast %u shape %u other %u  #%u%s\n", t, e.f[0], e.u[0], e.u[1], e.u[2], e.u[3], e.number, e.f[0] > 12.0f ? "   <<< long" : ""); break;
            case kField: std::fprintf(f, "%+9.4f field gap %5.1f work %5.2f lag %5.2f call %5.2f  page %x%s%s\n", t, e.f[0], e.f[1], e.f[2], e.f[3], e.u[0], e.u[1] ? "" : " stale", e.f[0] > 18.5f ? "   <<< late" : ""); break;
            case kMark:  std::fprintf(f, "%+9.4f mark %u (F8)\n", t, e.u[0]); break;
            case kShot:  std::fprintf(f, "%+9.4f shot\n", t); break;
            }
        }
        std::fclose(f);
        std::fprintf(stderr, "[tc3:rec] incident %d written: %s (%s)\n", number, path, detail.c_str());
        std::fflush(stderr);
    }

    // Caller holds g_mutex.
    void fire(int64_t ns, const char *reason, const char *detail)
    {
        if (g_fireNs || g_incidents >= kMaxIncidents) return;
        const bool mark = reason[0] == 'f' && reason[1] == '8';
        if (!mark && (ns - g_firstNs < kQuietStartNs || (g_lastIncidentNs && ns - g_lastIncidentNs < kCooldownNs))) return;
        g_fireNs = ns;
        g_number = ++g_incidents;
        g_chainsWanted.store(g_number, std::memory_order_relaxed);
        g_profileWanted = g_number;
        std::snprintf(g_reason, sizeof(g_reason), "%s", reason);
        std::snprintf(g_detail, sizeof(g_detail), "%s", detail);
    }

    void push(Event e)
    {
        std::vector<Event> events; int64_t fireNs = 0; int number = 0, profile = 0; std::string reason, detail;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (!g_firstNs) g_firstNs = e.ns;
            char text[96];
            if (e.kind == kFrame)
            {
                // What frames have been taking lately, in whole refreshes: the shortest of the last eight.
                float base = 1e9f;
                for (int i = 0; i < std::min(g_periodsSeen, 8); ++i) base = std::min(base, g_periods[i]);
                if (g_periodsSeen < 8) base = static_cast<float>(kRefreshMs);
                base = static_cast<float>(std::max(1.0, std::round(base / kRefreshMs)) * kRefreshMs);
                e.f[1] = base;
                if (g_candidateLeft > 0)
                {
                    if (e.f[0] < g_candidateBase + 4.0f)
                    {
                        std::snprintf(text, sizeof(text), "a %.1f ms frame where frames were taking %.1f", g_candidateMs, g_candidateBase);
                        fire(g_candidateNs, "frame", text);
                        g_candidateLeft = 0;
                    }
                    else --g_candidateLeft;
                }
                else if (e.f[0] > base + 9.0f) { g_candidateLeft = 8; g_candidateNs = e.ns; g_candidateMs = e.f[0]; g_candidateBase = base; }
                g_periods[g_periodAt] = e.f[0]; g_periodAt = (g_periodAt + 1) % 8; ++g_periodsSeen;
            }
            else if (e.kind == kField)
            {
                if (e.f[0] > 25.0f) { std::snprintf(text, sizeof(text), "a field %.1f ms after the one before", e.f[0]); fire(e.ns, "field", text); }
                g_gapSum += e.f[0] - g_gaps[g_gapAt]; g_gaps[g_gapAt] = e.f[0]; g_gapAt = (g_gapAt + 1) % 60; ++g_gapsSeen;
                if (g_gapsSeen >= 60 && g_gapSum > 1080.0) { std::snprintf(text, sizeof(text), "60 fields took %.0f ms", g_gapSum); fire(e.ns, "slow", text); }
                const bool late = e.f[0] > 18.5f;
                g_lateCount += (late ? 1 : 0) - (g_lateRing[g_lateAt] ? 1 : 0); g_lateRing[g_lateAt] = late; g_lateAt = (g_lateAt + 1) % 120;
                if (g_lateCount >= 4) { std::snprintf(text, sizeof(text), "%d fields in two seconds finished late", g_lateCount); fire(e.ns, "late", text); }
            }
            else if (e.kind == kMark) { std::snprintf(text, sizeof(text), "mark %u", e.u[0]); fire(e.ns, "f8", text); }
            else if (e.kind == kShot) g_shotsPending.push_back(e.ns);
            profile = g_profileWanted; g_profileWanted = 0;
            g_ring[g_count++ % kRing] = e;
            while (!g_shotsPending.empty() && e.ns >= g_shotsPending.front() + 600'000'000ll)
            {
                writeShot(g_shotsPending.front());
                g_shotsPending.erase(g_shotsPending.begin());
            }
            if (g_fireNs && e.ns >= g_fireNs + kAfterNs)
            {
                const uint64_t have = std::min<uint64_t>(g_count, kRing);
                events.reserve(have);
                for (uint64_t i = g_count - have; i < g_count; ++i)
                    if (const Event &old = g_ring[i % kRing]; old.ns >= g_fireNs - kBeforeNs) events.push_back(old);
                fireNs = g_fireNs; number = g_number; reason = g_reason; detail = g_detail;
                g_lastIncidentNs = e.ns; g_fireNs = 0;
            }
        }
        if (profile && g_profileOn) { char path[160]; tc3RecPath(path, sizeof(path), profile, "profile.txt"); tc3ProfileNow(path, 2.0); }
        if (fireNs) std::thread(write, std::move(events), fireNs, number, std::move(reason), std::move(detail)).detach();
    }
}

extern std::atomic<uint16_t> g_tc2GunButtons;   // iop_emulator.cpp: gun report buttons, active low (trigger 0x2000)
extern std::atomic<uint64_t> g_tc3LastPadState;  // tc3_vif1_worker.cpp: pad buttons, active low (cross 0x4000)

void tc3RecFrame(double periodMs, uint32_t state, uint32_t screen, uint32_t views, uint32_t ticks)
{
    if (!g_on) return;
    Event e{}; e.ns = nowNs(); e.kind = kFrame; e.f[0] = static_cast<float>(periodMs); e.u[0] = state; e.u[1] = screen; e.u[2] = views; e.u[3] = ticks; push(e);
    // [tc2] a trigger pull since the last frame (gun trigger or pad cross going down) is a shot event. Time Crisis II
    // calls this from tc3Vif1Submit (one drawing list a game frame; period = time since the list before).
    static bool gunWas = false, padWas = false;
    const bool gun = (g_tc2GunButtons.load(std::memory_order_relaxed) & 0x2000u) == 0;
    const bool pad = (g_tc3LastPadState.load(std::memory_order_relaxed) & 0x4000u) == 0;
    if ((gun && !gunWas) || (pad && !padWas)) { Event s{}; s.ns = e.ns; s.kind = kShot; push(s); }
    gunWas = gun; padWas = pad;
}

void tc3RecField(double gapMs, double workMs, double lagMs, double callMs, uint32_t shown, bool fresh)
{
    if (!g_on) return;
    Event e{}; e.ns = nowNs(); e.kind = kField;
    e.f[0] = static_cast<float>(gapMs); e.f[1] = static_cast<float>(workMs); e.f[2] = static_cast<float>(lagMs); e.f[3] = static_cast<float>(callMs); e.u[0] = shown; e.u[1] = fresh ? 1u : 0u; push(e);
}

void tc3RecChain(double workMs, uint32_t bytes, const uint64_t counts[3], uint32_t number)
{
    if (!g_on) return;
    static uint64_t last[3]{};                     // one worker thread
    Event e{}; e.ns = nowNs(); e.kind = kChain; e.f[0] = static_cast<float>(workMs); e.u[0] = bytes; e.number = number;
    for (int i = 0; i < 3; ++i) { e.u[1 + i] = static_cast<uint32_t>(counts[i] - last[i]); last[i] = counts[i]; }
    push(e);
}

int tc3RecChainsWanted() { return g_chainsWanted.load(std::memory_order_relaxed) ? g_chainsWanted.exchange(0, std::memory_order_relaxed) : 0; }

void tc3RecPath(char *out, size_t size, int incident, const char *tail)
{
    // TC3_RECORDER_DIR (2026-11-20, profiling sessions: run_pcsx2_gs.ps1 -Session): the session's own folder
    static const std::string dir = [] { const char *v = std::getenv("TC3_RECORDER_DIR"); return std::string(v && *v ? v : "..\\..\\logs\\incidents"); }();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    std::snprintf(out, size, "%s\\%s_%02d_%s", dir.c_str(), runStamp().c_str(), incident, tail);
}

void tc3RecMark(int number)
{
    if (!g_on) return;
    Event e{}; e.ns = nowNs(); e.kind = kMark; e.u[0] = static_cast<uint32_t>(number); push(e);
}

void tc3RecTestStall(int site)
{
    static const struct Plan { double at = -1, ms = 0; int site = 0; Plan() {
        if (const char *v = std::getenv("TC3_REC_TEST_STALL")) std::sscanf(v, "%lf:%lf:%d", &at, &ms, &site); } } plan;
    static std::atomic<bool> done{false};
    if (plan.at < 0 || site != plan.site || done.load(std::memory_order_relaxed)) return;
    int64_t first; { std::lock_guard<std::mutex> lock(g_mutex); first = g_firstNs; }
    if (!first || (nowNs() - first) * 1e-9 < plan.at) return;
    done = true;
    std::fprintf(stderr, "[tc3:rec] test stall: %.0f ms at site %d\n", plan.ms, site);
    std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(plan.ms));
}
