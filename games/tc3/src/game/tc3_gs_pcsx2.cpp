// Trial renderer: PCSX2 2.8.2's GS, loaded as rrv-pcsx2-gs-bridge.dll (Fukami's bridge, GPL-3;
// third_party/pcsx2_gs_bridge/UPSTREAM.md). Opt-in:
//   TC3_GS_PCSX2=<folder holding rrv-pcsx2-gs-bridge.dll>
//   TC3_GS_PCSX2_RENDERER=d3d11|vulkan|software   (default d3d11)
// The game thread copies every GIF packet and each VSync's privileged registers into a batch; one worker thread
// owns the bridge and replays the batches in order. The runtime's own GS front end still parses the packets (for
// FINISH/SIGNAL and its register state) but draws nothing: a do-nothing raster back end is installed.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <functional>
#include <windows.h>
#include <dwmapi.h>
#include "../../third_party/pcsx2_gs_bridge/rrv_pcsx2_gs_bridge.h"
#include "ps2_runtime.h"
#include "runtime/gs/gs_backend.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_memory.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "tc3_settings.h"
#include "tc3_recorder.h"
#include "tc3_vr.h"
bool tc3CrosshairPacket(uint64_t dispfb, uint64_t display, std::vector<uint8_t>& out); // tc3_crosshair.cpp
bool tc3BloomPacket(uint64_t dispfb, uint64_t display, uint32_t otherFbp, std::vector<uint8_t>& out); // tc3_effects.cpp
bool tc3QuickMenuPacket(uint64_t dispfb, uint64_t display, std::vector<uint8_t>& out); // tc3_quick_menu.cpp

void tc3QuickMenuOverlay(const RrvPcsx2GsBridgeUi* ui, bool newRenderer);   // tc3_quick_menu.cpp
bool tc3CrosshairOverlay(const RrvPcsx2GsBridgeUi* ui);                      // tc3_crosshair.cpp

// tc3_log_writer.cpp: a FILE whose writes reach the disk on a thread of its own
std::FILE* tc3OpenAsyncLog(const char* path);

namespace {
using Clock = std::chrono::steady_clock;

struct Api {
    decltype(&rrv_pcsx2_gs_bridge_version) version = nullptr;
    decltype(&rrv_pcsx2_gs_bridge_create) create = nullptr;
    decltype(&rrv_pcsx2_gs_bridge_destroy) destroy = nullptr;
    decltype(&rrv_pcsx2_gs_bridge_submit) submit = nullptr;
    decltype(&rrv_pcsx2_gs_bridge_vsync) vsync = nullptr;
    decltype(&rrv_pcsx2_gs_bridge_resize) resize = nullptr;
    int (*send_to_gpu)(RrvPcsx2GsBridge*) = nullptr;   // optional: a bridge with tc3-early-send.patch
    decltype(&rrv_pcsx2_gs_bridge_snapshot_local_memory) snapshot_local_memory = nullptr;
    decltype(&rrv_pcsx2_gs_bridge_restore_local_memory) restore_local_memory = nullptr;
    decltype(&rrv_pcsx2_gs_bridge_read_local_memory) read_local_memory = nullptr;   // optional
    decltype(&rrv_pcsx2_gs_bridge_read_local_memory_begin) read_begin = nullptr;       // optional (2026-11-27)
    decltype(&rrv_pcsx2_gs_bridge_read_local_memory_collect) read_collect = nullptr;   // optional
    decltype(&rrv_pcsx2_gs_bridge_pipeline_list_open) pipeline_list_open = nullptr;               // optional (2026-11-26)
    decltype(&rrv_pcsx2_gs_bridge_pipeline_list_precompile) pipeline_list_precompile = nullptr;   // optional
    decltype(&rrv_pcsx2_gs_bridge_pipeline_list_status) pipeline_list_status = nullptr;           // optional
    decltype(&rrv_pcsx2_gs_bridge_present_feedback) present_feedback = nullptr;                   // optional: when pictures reached the display
} api;

// A batch is a run of records: 16-byte header {kind, size, 0}, then the payload padded to 16 bytes, so GIF data
// stays 16-byte aligned for PCSX2.
enum : uint32_t { kSubmit = 0, kVSync = 1, kSendToGpu = 2, kSnapshotVram = 3, kReadLocal = 4 };
// [cz] 2026-11-26: a picture read-back (tc3GsPcsx2ReadBack): GS memory to guest RAM, after the TRXDIR = 1 packet
// that precedes it in the same batch.
struct ReadPayload { uint64_t bitbltbuf, trxpos, trxreg; uint8_t* dst; uint32_t bytes; uint32_t pad; };
// Reads whose pixels reached the game, failures, renderer-thread time in read calls (all, starting, collecting, the
// longest collect), reads copied on the GPU. [cz] 2026-11-27: CZ_READBACK_SYNC=1 (test) takes the old waiting read.
std::atomic<uint64_t> g_readBacks{0}, g_readBackFails{0}, g_readBackNs{0}, g_readBeginNs{0}, g_readCollectNs{0},
    g_readCollectWorstNs{0}, g_readBacksGpu{0};
const bool g_readSync = [] { const char* v = std::getenv("CZ_READBACK_SYNC"); return v && v[0] == '1'; }();
// What came back, for the first reads and every 120th: pixels whose alpha is the game's test mark 0xEE (FUN_0021D870).
void logReadBack(uint64_t n, const ReadPayload& rp, const char* how) {
    if (!(n < 6 || n % 120 == 0)) return;
    uint32_t marked = 0, words = rp.bytes / 4;
    for (uint32_t w = 0; w < words; ++w) marked += rp.dst[w * 4 + 3] == 0xEE;
    uint32_t px[5] = {};
    const uint32_t at[5] = {0, 31, 16 * 32 + 16, 31 * 32, 31 * 32 + 31};   // corners and the middle
    for (int k = 0; k < 5; ++k) if (at[k] < words) std::memcpy(&px[k], rp.dst + at[k] * 4, 4);
    std::fprintf(stderr, "[gs-pcsx2] read-back #%llu (%s): %u of %u pixels marked 0xEE (BITBLTBUF %llx TRXPOS %llx TRXREG %llx) "
                         "pixels (ABGR) %08x %08x mid %08x %08x %08x\n",
                 static_cast<unsigned long long>(n), how, marked, words, static_cast<unsigned long long>(rp.bitbltbuf),
                 static_cast<unsigned long long>(rp.trxpos), static_cast<unsigned long long>(rp.trxreg),
                 px[0], px[1], px[2], px[3], px[4]);
}
}
void tc3GsDumpPatchVram(const uint8_t* vram, size_t size);   // tc3_gs_dump.cpp: an F9 dump's starting GS memory
extern std::atomic<int64_t> g_tc3BeatShiftRequestNs, g_tc3BeatShiftTotalNs, g_tc3TickDeadlineNs;   // EeScheduler.cpp (see g_limiterHoldNs)
namespace {
struct VSyncPayload { uint64_t regs[RRV_PCSX2_GS_BRIDGE_PRIV_REG_COUNT]; uint64_t tick; uint64_t parity; uint64_t sentNs; uint32_t shown; uint32_t fresh;
                      int64_t dueNs; int64_t beatNs; };   // the last two: see g_limiterHoldNs
// TC3_GS_FIELD_TRACE=<file>: one line a field, written by the renderer thread: seconds since the first field, the
// time since the previous field was shown (gap), the game's own VSync-to-VSync time (game), how long after the game's
// VSync the renderer got to it (lag: drawing still queued) and how long the bridge's vsync call took (call: the
// last drawing, and the present).
// Written through tc3OpenAsyncLog (tc3_log_writer.cpp, 2026-11-20); its first line is "clock <unix ms> first field".
std::FILE* const g_fieldTrace = [] { const char* p = std::getenv("TC3_GS_FIELD_TRACE"); return p && *p ? tc3OpenAsyncLog(p) : nullptr; }();
inline uint64_t nowNs() { return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }
// How much drawing is collected before the renderer thread is given it. TC3_GS_FLUSH_KB=<n> (default 2048), and
// with it set the VIF1 worker also hands over what is left when a chain ends (tc3GsPcsx2Flush). At 2 MB with a
// 2.8 MB frame, the last 0.8 MB sat here until the VSync and the renderer then needed 1-2 ms, a different amount
// each frame, before it could show the picture (measured 2026-11-13, tools/gs_field_trace.py).
const bool g_earlyFlush = [] { const char* v = std::getenv("TC3_GS_FLUSH_KB"); return v && std::atoi(v) > 0; }();
const size_t kFlushBytes = g_earlyFlush ? static_cast<size_t>(std::atoi(std::getenv("TC3_GS_FLUSH_KB"))) << 10 : size_t(2u << 20);
constexpr size_t kMaxQueuedBytes = 96u << 20;

std::atomic<int> g_mode{0}; // 0 unknown, 1 on, 2 off (or failed)
std::string g_dir;
std::mutex g_mutex;
std::condition_variable g_toWorker, g_toProducer;
std::vector<uint8_t> g_current;               // filled under g_mutex
std::deque<std::vector<uint8_t>> g_queue;
std::vector<std::vector<uint8_t>> g_spare;
size_t g_queuedBytes = 0;
bool g_stop = false;
HWND g_window = nullptr;
std::thread g_worker;
std::atomic<uint64_t> g_fields{0}, g_workNs{0}, g_producerWaitNs{0}, g_bytes{0};
// Catching up (2026-12-01). The renderer took every field in turn and showed each one, so once it was behind the
// game it stayed behind for as long as showing a field took a whole refresh: on a BC250 under Proton, after V-Sync
// was switched off in the Quick Menu, the present call went from 0.7 to 16 ms and the picture then ran a constant
// 0.1-0.4 s behind the game (what had queued while the renderer restarted), more with every further switch, until
// the game was restarted. Now a field that is already old when the renderer reaches it, with a newer one waiting
// behind it, is drawn but not shown (no bridge vsync call: its drawing goes out with the next field's), so the
// renderer comes back to the newest field within a few fields. At most three in a row are left out, so the picture
// always moves. TC3_GS_CATCH_UP=0: every field shown, as before.
//   g_fieldsQueued: fields the game has sent. g_fieldsTaken: fields the renderer has reached, shown or not.
std::atomic<uint64_t> g_fieldsQueued{0}, g_fieldsTaken{0}, g_fieldsSkipped{0};
const bool g_catchUp = [] { const char* v = std::getenv("TC3_GS_CATCH_UP"); return !(v && v[0] == '0'); }();
// Test of the above (as TC3_PROFILE_TEST_SPIKE is of the profiling session): TC3_GS_TEST_PRESENT_BLOCK=1 makes every
// shown field wait for the next 60 Hz slot after the bridge's call, as a present that blocks on the display does.
// =2 is a frame limiter as SteamOS's behaves (BC250 reports, 2026-12-01): a picture is let through no sooner than
// 1/60 s after the one before, and one that arrives later than that goes straight through and restarts the count.
// A slow stretch for it is planted with TC3_PROFILE_TEST_SPIKE (22 ms on every frame makes the BC250's 24 ms frames).
//
// A frame limiter outside the game (TC3_LIMITER_HOLD_US=<us>, set by the Linux start file; 0 or unset: none of this).
// SteamOS's limiter holds each picture until 1/60 s after the one before; the time it holds them is delay to the
// screen, and while it holds none the game's own unevenness reaches the screen (the "unstable graph" the user saw
// on the BC250 until a V-Sync toggle). The hold is decided by the latest picture that arrived late: one that is L
// behind the game's beat leaves a hold of L for every picture after it, and after a gap (a field left out, a
// renderer restart, periods dropped) the hold is whatever that picture's lateness was. So here, on the renderer
// thread, for each field: how long the limiter will hold it (a period after the last picture left, less now) plus
// how late it is against the beat (how long after its VBlank was due it gets here, from the scheduler's time for
// that VBlank, compared with the usual) is the hold every on-time picture gets from now on. When that is over the wanted hold the beat is
// moved later once by the difference (g_tc3BeatShiftRequestNs, EeScheduler.cpp). The beat is never moved earlier,
// so with no limiter there all this does is give up catching up after a late frame. A hold under the wanted one is
// left alone: the game's own late frames raise it. The timer's period is exactly 1/60 s, so the hold then stays.
const int64_t g_limiterHoldNs = [] { const char* v = std::getenv("TC3_LIMITER_HOLD_US"); const long long us = v ? std::atoll(v) : 0;
    return us > 0 && us <= 12000 ? us * 1000ll : 0ll; }();
// When pictures reached the display (2026-12-01, RRV_PCSX2_GS_PRESENT_FEEDBACK=1: the bridge numbers each present and
// waits for it to be shown, VK_KHR_present_wait, as DXVK does). Step one is measurement only: each shown picture goes
// into the field trace as "shown <number> wait <us from the present call> gap <us since the one before> phase <us>",
// the phase being where that moment falls in Windows's own refresh (DwmGetCompositionTimingInfo), -1 when unknown:
// steady = the feedback is a true display clock on this system.
bool dwmRefresh(int64_t& vblankNs, int64_t& periodNs) {
    static const auto timing = [] { HMODULE dll = LoadLibraryA("dwmapi.dll");
        return dll ? reinterpret_cast<HRESULT(WINAPI*)(HWND, DWM_TIMING_INFO*)>(GetProcAddress(dll, "DwmGetCompositionTimingInfo")) : nullptr; }();
    static const int64_t freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart; }();
    const auto toNs = [](int64_t ticks) { return (ticks / freq) * 1000000000ll + (ticks % freq) * 1000000000ll / freq; };
    static const int64_t clockOffsetNs = [&] { LARGE_INTEGER q; QueryPerformanceCounter(&q);
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() - toNs(q.QuadPart); }();
    if (!timing) return false;
    DWM_TIMING_INFO ti{}; ti.cbSize = sizeof(ti);
    if (FAILED(timing(nullptr, &ti)) || !ti.qpcRefreshPeriod) return false;
    vblankNs = toNs(static_cast<int64_t>(ti.qpcVBlank)) + clockOffsetNs; periodNs = toNs(static_cast<int64_t>(ti.qpcRefreshPeriod));
    return periodNs > 0;
}
// The present lock (TC3_VSYNC_LOCK=present, 2026-12-01): the display as the game's clock where Windows's own
// refresh clock is not to be had (under Proton DwmGetCompositionTimingInfo is a stand-in). The method is
// DuckStation's (src/core/system.cpp, LockThrottlerToVBlank): the timer still makes the VBlanks, and its phase is
// moved a little each tick (an eighth of the error, at most 1/64 of a period, under 2% of speed) so that each picture
// is handed over a set margin before the refresh that shows it. The display's times come from the present feedback
// above. Each shown picture gives: how long it waited for the display (shown - present call), and the spacing of the
// shown times.
//   - Trust: the feedback is used only while it behaves as a display clock, i.e. at least 90% of the last 120
//     spacings are whole numbers of refreshes to within 0.4 ms. Where the driver answers at once (seen on NVIDIA under
//     Windows: 1.8 ms after every present) the spacings follow the game's own jitter, the test fails and nothing is
//     steered: the timer runs free as before.
//   - Margin: starts at 5 ms, or 45% of a refresh if that is less (99.5% of pictures arrive within 3.4 ms of the
//     beat, BC250 report of 2026-12-01, and a compositor takes its pictures a little before the refresh); 3.5 ms
//     with the timed hand-over. It is the delay to the screen, so it is kept as small as holds:
//       up 0.5 ms (to 8 ms or 60% of a refresh) only when three pictures miss their refresh within 10 s although
//       the game was on time: a margin too small misses again and again. One miss alone moves nothing: on the
//       BC250 a picture handed over in good time still missed about once in 40 s whatever the margin (3.5 to 8 ms
//       in one 16-minute run), and the first rule, a step for every miss, had the margin at 8 ms after 6 minutes.
//       down 0.5 ms after 60 s with fewer than two misses, never below where it started;
//       and if it has to go up again within 30 s of coming down, that value is kept as the lowest from then on,
//       so it does not try the same step twice.
//   - A backlog (pictures waiting longer than a refresh and a half, eight in a row: a queue has formed in front of
//     the display, as SteamOS's limiter makes) is cleared by leaving one field out, as DuckStation drops a frame.
// TC3_PRESENT_CLOCK_TEST=dwm (tests on Windows only): the shown times are taken from Windows's refresh clock, the
// first refresh after each present, in place of the driver's answer, so the lock can be run against a real display.
struct PresentLock {
    const bool wanted = [] { const char* v = std::getenv("TC3_VSYNC_LOCK"); return v && !std::strcmp(v, "present"); }();
    const bool testClock = [] { const char* v = std::getenv("TC3_PRESENT_CLOCK_TEST"); return v && !std::strcmp(v, "dwm"); }();
    // renderer thread
    int64_t nominalNs = 0, refreshNs = 0, marginNs = 5000000, marginMaxNs = 8000000;
    uint64_t lastShownNs = 0;
    uint32_t gaps = 0, onGrid = 0, misses = 0, leftOut = 0, backlog = 0, samples = 0, gameLate = 0;
    int64_t sumRefresh = 0, sumWait = 0, sumAbsError = 0; uint32_t refreshCount = 0;
    int64_t usualNs = 0;
    int64_t marginFloorNs = 0;                       // the lowest the margin may come down to
    uint64_t missNs[3] = {}, raisedNs = 0, loweredNs = 0;   // the last three misses (newest first), the last step up and down
    // tests of the margin's rules, with the test clock only: TC3_PRESENT_LOCK_TEST_MISS_S=<n> one picture misses every
    // n seconds whatever the margin; TC3_PRESENT_LOCK_TEST_NEED_US=<us> every 20th picture misses while the margin
    // is under that.
    const int testMissEveryS = [] { const char* v = std::getenv("TC3_PRESENT_LOCK_TEST_MISS_S"); return v ? std::atoi(v) : 0; }();
    const int64_t testNeedNs = [] { const char* v = std::getenv("TC3_PRESENT_LOCK_TEST_NEED_US"); return v ? std::atoll(v) * 1000ll : 0ll; }();
    bool valid = false, skipOne = false;
    bool settled = false;   // the last 120 pictures were within 0.5 ms of the wanted wait on average
    // to the game thread (presentLockSteer)
    std::atomic<int64_t> errorNs{0};
    std::atomic<uint32_t> seq{0};
} g_presentLock;

// The timed hand-over (TC3_HANDOVER_US=<us>, 2026-12-01; DuckStation's "optimal frame pacing": the video thread
// sleeps until the frame's present time, then presents). A field reaches the renderer's call 0.2 to 3.4 ms after its
// VBlank was due, as the game's work happens to fall (BC250: spacing of the hand-overs sd 0.43 ms, 1.3% over 1 ms
// off), while the display took them evenly. SteamOS's frame-time graph times the hand-overs when the game does not
// present through its queue (gamescope 3.16 commit_t::Signal), so it jumped although the screen did not. With this
// each field is handed over at a set time after its VBlank was due; one that arrives later than that goes at once.
// The present lock's margin starts lower with it (3.5 ms), since every picture now arrives at the same point.
const int64_t g_handoverNs = [] { const char* v = std::getenv("TC3_HANDOVER_US"); const long long us = v ? std::atoll(v) : 0;
    return us > 0 && us <= 8000 ? us * 1000ll : 0ll; }();
uint32_t g_handoverLate = 0;   // renderer thread: fields that arrived after their time, since the lock's last line
void waitUntilNs(int64_t targetNs) {
    // A high-resolution timer to a little before the time, then a spin. How much before follows how late the timer
    // has woken over its last 64 sleeps (+0.1 ms, between 0.3 and 2 ms), as the scheduler's own wait does
    // (EeScheduler.cpp, TC2_HIRES_WAIT): a fixed 0.3 ms was overshot by a few tenths in a background window.
    static const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
    static int64_t lateNs[64] = {}; static uint32_t lateCount = 0; static int64_t spinNs = 500000;
    for (;;) {
        const int64_t left = targetNs - static_cast<int64_t>(nowNs());
        if (left <= 0) return;
        if (left > spinNs + 100000 && timer) {
            const int64_t wakeNs = targetNs - spinNs;
            LARGE_INTEGER due; due.QuadPart = -((left - spinNs) / 100);
            if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
                WaitForSingleObject(timer, 50);
                lateNs[lateCount++ & 63u] = std::max<int64_t>(0, static_cast<int64_t>(nowNs()) - wakeNs);
                int64_t worst = 0; for (const int64_t late : lateNs) worst = std::max(worst, late);
                spinNs = std::clamp<int64_t>(worst + 100000, 300000, 2000000);
                continue;
            }
        }
        if (left > 2500000) Sleep(1); else YieldProcessor();
    }
}

// A field reached the bridge's call this long after its VBlank was due (the game was late if that is well over the
// usual): a miss within a few fields of a late one is the game's, not the margin's.
void presentLockField(int64_t afterDueNs) {
    PresentLock& l = g_presentLock;
    l.usualNs = l.usualNs ? std::min(afterDueNs, l.usualNs + 2000) : afterDueNs;
    // With the timed hand-over every field gets here at the same point, so any lateness at all is the game's.
    if (afterDueNs - l.usualNs > (g_handoverNs > 0 ? 300000 : 1500000)) l.gameLate = 4; else if (l.gameLate) --l.gameLate;
}

void presentLockSample(uint64_t presentNs, uint64_t shownNs) {
    PresentLock& l = g_presentLock;
    if (!l.nominalNs) {
        DEVMODEA mode{}; mode.dmSize = sizeof(mode);
        const int hz = EnumDisplaySettingsA(nullptr, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency >= 24 ? static_cast<int>(mode.dmDisplayFrequency) : 60;
        l.nominalNs = l.refreshNs = 1000000000ll / hz;
        if (g_handoverNs > 0) l.marginNs = 3500000;   // every picture arrives at the same point: see g_handoverNs
        l.marginNs = std::min<int64_t>(l.marginNs, l.refreshNs * 45 / 100); l.marginMaxNs = std::min<int64_t>(l.marginMaxNs, l.refreshNs * 60 / 100);
        l.marginFloorNs = l.marginNs;
        std::fprintf(stderr, "[tc3:lock] present lock: display said to be %d Hz, margin %.1f ms\n", hz, l.marginNs * 1e-6);
    }
    if (l.lastShownNs && shownNs > l.lastShownNs) {
        const int64_t gap = static_cast<int64_t>(shownNs - l.lastShownNs), k = (gap + l.refreshNs / 2) / l.refreshNs;
        ++l.gaps;
        if (k >= 1 && std::llabs(gap - k * l.refreshNs) < 400000) { ++l.onGrid; l.sumRefresh += gap / k; ++l.refreshCount; }
        const int64_t usualK = std::max<int64_t>(1, (16666667 + l.refreshNs / 2) / l.refreshNs);
        // a miss with the game on time and the lock settled (not while it is still finding its place after a start,
        // a restart or a slow stretch): see the margin's rules above
        if (l.valid && l.settled && k > usualK && !l.gameLate) {
            ++l.misses;
            l.missNs[2] = l.missNs[1]; l.missNs[1] = l.missNs[0]; l.missNs[0] = shownNs;
            if (l.missNs[2] && shownNs - l.missNs[2] < 10000000000ull && l.marginNs < l.marginMaxNs) {
                l.marginNs = std::min(l.marginNs + 500000, l.marginMaxNs);
                if (l.loweredNs && shownNs - l.loweredNs < 30000000000ull) l.marginFloorNs = l.marginNs;
                l.raisedNs = shownNs; l.missNs[0] = l.missNs[1] = l.missNs[2] = 0;
            }
        }
    }
    if (l.valid && l.marginNs > l.marginFloorNs && shownNs - std::max(l.raisedNs, l.loweredNs) > 60000000000ull &&
        (!l.missNs[1] || shownNs - l.missNs[1] > 60000000000ull)) {
        l.marginNs = std::max(l.marginNs - 500000, l.marginFloorNs); l.loweredNs = shownNs;
    }
    l.lastShownNs = shownNs;
    if (shownNs > presentNs) {
        const int64_t wait = static_cast<int64_t>(shownNs - presentNs);
        if (wait > l.refreshNs * 3 / 2) { if (++l.backlog >= 8) { l.backlog = 0; if (l.valid) l.skipOne = true; } } else l.backlog = 0;
        int64_t error = wait % l.refreshNs - l.marginNs;       // over: handed over too early, the VBlanks should come later
        if (error > l.refreshNs / 2) error -= l.refreshNs;
        ++l.samples; l.sumWait += wait; l.sumAbsError += std::llabs(error);
        if (l.valid) { l.errorNs.store(error, std::memory_order_relaxed); l.seq.fetch_add(1, std::memory_order_relaxed); }
    }
    if (l.gaps >= 120) {
        const bool valid = l.onGrid * 10 >= l.gaps * 9;
        if (l.refreshCount >= 60) { const int64_t r = l.sumRefresh / l.refreshCount; if (std::llabs(r - l.nominalNs) < l.nominalNs / 50) l.refreshNs = r; }
        std::fprintf(stderr, "[tc3:lock] present lock %s: refresh %.3f ms, %u of %u spacings on it; pictures wait %.2f ms for the display (wanted %.2f), off by avg %lld us; missed %u, left out %u, handed over late %u\n",
                     valid ? (l.valid ? "holding" : "starts") : (l.valid ? "STOPS (the feedback is not a display clock)" : "off (the feedback is not a display clock)"),
                     l.refreshNs * 1e-6, l.onGrid, l.gaps, l.samples ? l.sumWait * 1e-6 / l.samples : 0.0, l.marginNs * 1e-6,
                     static_cast<long long>(l.samples ? l.sumAbsError / l.samples / 1000 : 0), l.misses, l.leftOut, g_handoverLate);
        std::fflush(stderr);
        g_handoverLate = 0;
        l.settled = valid && l.samples && l.sumAbsError / l.samples < 500000;
        l.valid = valid;
        l.gaps = l.onGrid = l.samples = l.refreshCount = l.misses = l.leftOut = 0; l.sumRefresh = l.sumWait = l.sumAbsError = 0;
    }
}
// Renderer thread only: every move asked for so far; when the last picture left the bridge's call; the call's own time.
int64_t g_limiterAsked = 0, g_limiterWorkNs = 0, g_limiterUsualNs = 0;
uint64_t g_limiterLastEndNs = 0;
const int g_testPresentBlock = [] { const char* v = std::getenv("TC3_GS_TEST_PRESENT_BLOCK"); return v ? std::atoi(v) : 0; }();
// Which frame-buffer pages the game has written to since our own drawing last went into them: set here from the
// game's packets, cleared by sendField. A walk over the GIF tags only: A+D lists are read for BITBLTBUF (an upload's
// destination) and FRAME_1/FRAME_2 (where drawing goes); other tags are skipped by their size.
std::atomic<uint8_t> g_gameWrote[512];
std::atomic<uint32_t> g_gameZbp{0};                          // the depth buffer the game last selected (ZBUF_1/2)
void noteGameWrites(const uint8_t* data, uint32_t size) {
    uint32_t at = 0;
    while (at + 16 <= size) {
        uint64_t lo, hi;
        std::memcpy(&lo, data + at, 8); std::memcpy(&hi, data + at + 8, 8); at += 16;
        const uint32_t nloop = static_cast<uint32_t>(lo & 0x7FFFu), flg = static_cast<uint32_t>((lo >> 58) & 3u);
        const uint32_t nreg = static_cast<uint32_t>(lo >> 60) ? static_cast<uint32_t>(lo >> 60) : 16u;
        if (flg == 0 && nreg == 1 && (hi & 0xFu) == 0xEu) {
            for (uint32_t i = 0; i < nloop && at + 16 <= size; ++i, at += 16) {
                uint64_t value; std::memcpy(&value, data + at, 8);
                const uint8_t reg = data[at + 8];
                if (reg == 0x50) g_gameWrote[((value >> 32) & 0x3FFFu) >> 5].store(1, std::memory_order_relaxed);
                else if (reg == 0x4C || reg == 0x4D) g_gameWrote[value & 0x1FFu].store(1, std::memory_order_relaxed);
                else if (reg == 0x4E || reg == 0x4F) g_gameZbp.store(static_cast<uint32_t>(value & 0x1FFu), std::memory_order_relaxed);
            }
        } else if (flg == 0) at += nloop * nreg * 16u;
        else if (flg == 1) at = (at + nloop * nreg * 8u + 15u) & ~15u;
        else at += nloop * 16u;
    }
}

bool resolve(HMODULE dll) {
#define TC3_GET(field, name) api.field = reinterpret_cast<decltype(api.field)>(GetProcAddress(dll, name)); if (!api.field) { std::fprintf(stderr, "[gs-pcsx2] missing export %s\n", name); return false; }
    TC3_GET(version, "rrv_pcsx2_gs_bridge_version")
    TC3_GET(create, "rrv_pcsx2_gs_bridge_create")
    TC3_GET(destroy, "rrv_pcsx2_gs_bridge_destroy")
    TC3_GET(submit, "rrv_pcsx2_gs_bridge_submit")
    TC3_GET(vsync, "rrv_pcsx2_gs_bridge_vsync")
    TC3_GET(resize, "rrv_pcsx2_gs_bridge_resize")
    api.send_to_gpu = reinterpret_cast<decltype(api.send_to_gpu)>(GetProcAddress(dll, "rrv_pcsx2_gs_bridge_send_to_gpu"));
    TC3_GET(snapshot_local_memory, "rrv_pcsx2_gs_bridge_snapshot_local_memory")
    TC3_GET(restore_local_memory, "rrv_pcsx2_gs_bridge_restore_local_memory")
#undef TC3_GET
    api.read_local_memory = reinterpret_cast<decltype(api.read_local_memory)>(GetProcAddress(dll, "rrv_pcsx2_gs_bridge_read_local_memory"));
    api.read_begin = reinterpret_cast<decltype(api.read_begin)>(GetProcAddress(dll, "rrv_pcsx2_gs_bridge_read_local_memory_begin"));
    api.read_collect = reinterpret_cast<decltype(api.read_collect)>(GetProcAddress(dll, "rrv_pcsx2_gs_bridge_read_local_memory_collect"));
    api.pipeline_list_open = reinterpret_cast<decltype(api.pipeline_list_open)>(GetProcAddress(dll, "rrv_pcsx2_gs_bridge_pipeline_list_open"));
    api.pipeline_list_precompile = reinterpret_cast<decltype(api.pipeline_list_precompile)>(GetProcAddress(dll, "rrv_pcsx2_gs_bridge_pipeline_list_precompile"));
    api.pipeline_list_status = reinterpret_cast<decltype(api.pipeline_list_status)>(GetProcAddress(dll, "rrv_pcsx2_gs_bridge_pipeline_list_status"));
    api.present_feedback = reinterpret_cast<decltype(api.present_feedback)>(GetProcAddress(dll, "rrv_pcsx2_gs_bridge_present_feedback"));
    return true;
}

// [tc3-recomp] 2026-11-26: the pipeline list. PCSX2 builds a GPU pipeline the first time a draw needs that combination
// of state: SPIR-V compiled unless PCSX2's shader cache has it, then the driver's build unless the pipeline cache has
// it. On an empty cache that was 177 builds and late fields of up to 75 ms in the first 100 s of play (Crisis Zone,
// 2026-11-26). The bridge adds every pipeline it builds to the list, and here, as each renderer starts, all the listed
// ones are built first; the game's first field waits for that (tc3GsPcsx2VSync), so none is built for the first time
// in play. Every run adds what it meets for the first time, so the list fills from all play and testing; the field
// trace marks those fields ("pipes N") for the profiling report. Vulkan only.
//   TC3_PCSX2_GS_PIPELINES=<file>   the list (the launchers set it); =off: none
//   TC3_PCSX2_GS_DATA_DIR=<folder>  PCSX2's data folder with its caches (the bridge reads it)
// Unset, both are a development tree's own (this exe in <root>\out\game\ps2xRuntime: <root>\config\pcsx2_pipelines.bin
// and <root>\cache\pcsx2), so no launcher can leave a run out of the list.
std::atomic<bool> g_rendererReady{false};   // the first renderer is made and its pipelines are built
std::atomic<uint32_t> g_pipelinesTotal{0};   // listed now
std::atomic<uint64_t> g_pipelinesNew{0};     // built for the first time in play this run
bool g_pipelineListOpen = false;             // renderer thread only
uint32_t g_pipelinesNewSeen = 0;             // renderer thread only: the bridge's added + unsaved at the last look
const std::string& devTreeRoot() {
    static const std::string root = [] {
        char exe[MAX_PATH] = {};
        if (!GetModuleFileNameA(nullptr, exe, MAX_PATH)) return std::string();
        std::string path(exe);
        for (const char* part : {"ps2EntryRunner.exe", "ps2xRuntime", "game", "out"}) {
            const size_t slash = path.find_last_of("\\/");
            if (slash == std::string::npos || _stricmp(path.substr(slash + 1).c_str(), part) != 0) return std::string();
            path.resize(slash);
        }
        const DWORD config = GetFileAttributesA((path + "\\config").c_str());
        return config != INVALID_FILE_ATTRIBUTES && (config & FILE_ATTRIBUTE_DIRECTORY) ? path : std::string();
    }();
    return root;
}
std::string pipelineListPath() {
    if (const char* v = std::getenv("TC3_PCSX2_GS_PIPELINES"); v && *v) return _stricmp(v, "off") ? std::string(v) : std::string();
    return devTreeRoot().empty() ? std::string() : devTreeRoot() + "\\config\\pcsx2_pipelines.bin";
}
void setDefaultDataDir() {   // before the first bridge is made: the bridge reads it once
    if (const char* v = std::getenv("TC3_PCSX2_GS_DATA_DIR"); (v && *v) || devTreeRoot().empty()) return;
    const std::string dir = devTreeRoot() + "\\cache\\pcsx2";
    SetEnvironmentVariableA("TC3_PCSX2_GS_DATA_DIR", dir.c_str()); _putenv_s("TC3_PCSX2_GS_DATA_DIR", dir.c_str());
}
bool pipelineStatus(RrvPcsx2GsBridge* bridge, RrvPcsx2GsBridgePipelineListStatus& s) {
    s = {}; s.struct_size = sizeof(s);
    return api.pipeline_list_status && api.pipeline_list_status(bridge, &s) > 0;
}
// TC3_PREPARE_SHADERS=1 (2026-11-30, the Crisis Launcher's shader step): the program only builds the pipeline list
// and ends. The window stays hidden (ps2_runtime.cpp), the list's progress goes to the standard output as
// `progress <done> <total>` lines, then the renderer is closed properly (it writes its caches as it closes) and the
// process ends with `done`. A cache built this way serves every later start (PS2-PLAYBOOK "First run").
const bool g_prepareOnly = [] { const char* v = std::getenv("TC3_PREPARE_SHADERS"); return v && v[0] == '1'; }();
void precompilePipelines(RrvPcsx2GsBridge* bridge) {
    static const std::string path = pipelineListPath();
    static bool said = false;
    if (path.empty()) {
        if (!said) std::fprintf(stderr, "[gs-pcsx2] pipeline list: none (TC3_PCSX2_GS_PIPELINES=off, or unset outside a development tree)\n");
        said = true; return;
    }
    if (!api.pipeline_list_open || !api.pipeline_list_precompile || !api.pipeline_list_status) {
        if (!said) std::fprintf(stderr, "[gs-pcsx2] pipeline list: WARNING this bridge has no pipeline list calls: %s not used\n", path.c_str());
        said = true; return;
    }
    const auto begin = Clock::now();
    if (api.pipeline_list_open(bridge, path.c_str()) < 0) {
        std::fprintf(stderr, "[gs-pcsx2] pipeline list: WARNING %s not used (the Vulkan renderer only; or see the bridge's line above)\n", path.c_str());
        std::fflush(stderr);
        return;
    }
    uint32_t done = 0, total = 0;
    while (api.pipeline_list_precompile(bridge, 100, &done, &total) == 0) {
        if (g_prepareOnly) { std::printf("progress %u %u\n", done, total); std::fflush(stdout); }   // for the launcher's bar
    }
    if (g_prepareOnly) { std::printf("progress %u %u\n", done, total); std::fflush(stdout); }
    RrvPcsx2GsBridgePipelineListStatus s;
    if (!pipelineStatus(bridge, s)) return;
    g_pipelineListOpen = true;
    g_pipelinesTotal.store(s.entries, std::memory_order_relaxed);
    g_pipelinesNewSeen = s.added + s.unsaved;
    std::fprintf(stderr, "[gs-pcsx2] pipeline list: %u entries, %u built, %u skipped, in %.0f ms (%s)%s%s\n", s.entries, s.built,
                 s.skipped, std::chrono::duration<double, std::milli>(Clock::now() - begin).count(), path.c_str(),
                 s.read_only ? "; WARNING read-only: nothing new is added" : "",
                 s.set_aside ? "; WARNING a list from another bridge build was set aside (the line above)" : "");
    std::fflush(stderr);
}

// The Quick Menu is drawn by the bridge's overlay, at the window's resolution (tc3_quick_menu.cpp).
std::atomic<bool> g_overlayFonts{false};   // false: the renderer is new, the overlay's fonts must be loaded again
void overlayFrame(void*, const RrvPcsx2GsBridgeUi* ui) { tc3QuickMenuOverlay(ui, !g_overlayFonts.exchange(true)); tc3CrosshairOverlay(ui); }

std::atomic<uint64_t> g_sentToGpu{0};                      // early sends made (TC3_GS_EARLY_SEND)
const bool g_earlySend = [] { const char* v = std::getenv("TC3_GS_EARLY_SEND"); return v && v[0] == '1'; }();   // see tc3GsPcsx2Flush
std::atomic<int> g_scaleNow{2}, g_scaleWanted{2};          // the renderer's scale, and the one asked for
std::atomic<int> g_syncNow{1}, g_syncWanted{1};            // display sync (the bridge's RRV_PCSX2_GS_VSYNC, Vulkan mailbox), fixed when the renderer is made
void setSyncEnvironment(bool on) {
    SetEnvironmentVariableA("RRV_PCSX2_GS_VSYNC", on ? "1" : "0"); _putenv_s("RRV_PCSX2_GS_VSYNC", on ? "1" : "0");
    // The present lock (TC3_VSYNC_LOCK=present) needs the bridge's present feedback.
    if (const char* lock = std::getenv("TC3_VSYNC_LOCK"); lock && !std::strcmp(lock, "present")) {
        SetEnvironmentVariableA("RRV_PCSX2_GS_PRESENT_FEEDBACK", "1"); _putenv_s("RRV_PCSX2_GS_PRESENT_FEEDBACK", "1"); }
    // Vulkan: mailbox (its FIFO made the renderer thread wait for a blank per present). Direct3D 11: FIFO, the only
    // mode in which the bridge's present pacer works (GSDevice11::EndPresent, `rrv_fifo`): on a display at a whole
    // multiple of 60 Hz DXGI then holds every picture for that many refreshes (sync interval 2 at 120 Hz), and
    // nothing tears. With mailbox the Direct3D path presented at once, unpaced (2026-11-14: tearing; 2026-11-16:
    // 6 and 21 ms to the screen in turn). TC3_GS_PCSX2_SYNC=fifo|mailbox overrides, to measure one against the other.
    const char* renderer = std::getenv("TC3_GS_PCSX2_RENDERER");
    const char* mode = (renderer && !std::strcmp(renderer, "vulkan")) ? "mailbox" : "fifo";
    if (const char* v = std::getenv("TC3_GS_PCSX2_SYNC"); v && (!std::strcmp(v, "fifo") || !std::strcmp(v, "mailbox"))) mode = v;
    SetEnvironmentVariableA("RRV_PCSX2_GS_DISPLAY_SYNC", mode); _putenv_s("RRV_PCSX2_GS_DISPLAY_SYNC", mode);
    // FIFO queues pictures for the display, by default up to three: in play (2026-11-16) they reached the screen 14,
    // 22 and once 31 ms after the present call, in whole-refresh steps. RRV_DISPLAY_LOCK=1 makes the bridge ask
    // DXGI for one queued frame at most (RrvPresentPacerWin::Configure: SetMaximumFrameLatency(1); the variable does
    // nothing else in the bridge). Only on the first renderer of a run: the pacer configures itself once, so a
    // renderer restart (a new scale) is back at the default. TC3_GS_PCSX2_QUEUE=3 leaves the default, to compare.
    if (!std::strcmp(mode, "fifo")) {
        const char* queue = std::getenv("TC3_GS_PCSX2_QUEUE");
        const char* lock = (queue && queue[0] == '3') ? "0" : "1";
        SetEnvironmentVariableA("RRV_DISPLAY_LOCK", lock); _putenv_s("RRV_DISPLAY_LOCK", lock);
    }
}
std::atomic<int> g_stretchNow{0}, g_stretchWanted{0};      // the picture stretched to fill the window (bridge aspect "stretch")

void fail(const char* what, const char* detail) {
    std::fprintf(stderr, "[gs-pcsx2] %s: %s\n", what, detail ? detail : "");
    std::fflush(stderr);
    g_mode = 2;
    g_toProducer.notify_all();
}

void workerMain() {
    HWND window = nullptr;
    {
        std::unique_lock<std::mutex> lock(g_mutex);
        g_toWorker.wait(lock, [] { return g_window || g_stop; });
        if (g_stop) return;
        window = g_window;
    }
    const std::string path = g_dir + "\\rrv-pcsx2-gs-bridge.dll";
    // PCSX2 loads shaderc_shared.dll by name when it first compiles a Vulkan shader; it sits beside the bridge,
    // not beside this exe, so the bridge folder joins the DLL search path.
    SetDllDirectoryA(g_dir.c_str());
    HMODULE dll = LoadLibraryExA(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!dll) { fail("cannot load", path.c_str()); return; }
    if (!resolve(dll)) { g_mode = 2; return; }
    if (api.version() != RRV_PCSX2_GS_BRIDGE_ABI_VERSION) { fail("bridge version mismatch", path.c_str()); return; }

    RECT client{};
    GetClientRect(window, &client);
    // The saved resolution, if there is one, replaces the launcher's scale before the renderer is first made.
    tc3SettingsLoad();
    if (const int saved = tc3ResolutionScale(tc3Settings().resolution.load(), client.bottom - client.top)) {
        char digit[2] = {static_cast<char>('0' + saved), 0};
        SetEnvironmentVariableA("RRV_PCSX2_GS_FULL_SCALE", digit); _putenv_s("RRV_PCSX2_GS_FULL_SCALE", digit);
    }
    if (const char* v = std::getenv("RRV_PCSX2_GS_FULL_SCALE"); v && v[0] >= '1' && v[0] <= '8') g_scaleNow = v[0] - '0';
    g_scaleWanted = g_scaleNow.load();
    g_stretchNow = g_stretchWanted = tc3Settings().aspect.load() == 1;
    g_syncNow = g_syncWanted = tc3Settings().vsync.load() != 0;
    setSyncEnvironment(g_syncNow.load() != 0);
    SetEnvironmentVariableA("RRV_PCSX2_GS_ASPECT", g_stretchNow ? "stretch" : "auto"); _putenv_s("RRV_PCSX2_GS_ASPECT", g_stretchNow ? "stretch" : "auto");
    // VR (tc3_vr.cpp): the frame shown also goes into a picture the headset's side reads
    if (const char* r = std::getenv("TC3_GS_PCSX2_RENDERER"); r && !std::strcmp(r, "vulkan")) tc3VrBeforeRenderer(window, client.right - client.left, client.bottom - client.top);
    RrvPcsx2GsBridgeConfig config{};
    config.struct_size = sizeof(config);
    // TC3_GS_PCSX2_MODE=full: each field is drawn as a whole progressive frame at a higher internal scale (the
    // bridge's full-frame mode; TC3 draws its fields exactly as Ridge Racer V does, see the handover).
    const char* mode = std::getenv("TC3_GS_PCSX2_MODE");
    config.gs_render_mode = (mode && !std::strcmp(mode, "full")) ? RRV_PCSX2_GS_RENDER_MODE_FULL_FRAME
                                                                 : RRV_PCSX2_GS_RENDER_MODE_FIELD;
    config.presentation_mode = RRV_PCSX2_GS_PRESENTATION_DIRECT_GPU;
    const char* renderer = std::getenv("TC3_GS_PCSX2_RENDERER");
    config.renderer_kind = RRV_PCSX2_GS_RENDERER_D3D11;
    if (renderer && !std::strcmp(renderer, "vulkan")) config.renderer_kind = RRV_PCSX2_GS_RENDERER_VULKAN;
    if (renderer && !std::strcmp(renderer, "software")) config.renderer_kind = RRV_PCSX2_GS_RENDERER_SOFTWARE;
    config.surface.struct_size = sizeof(config.surface);
    config.surface.kind = RRV_PCSX2_GS_SURFACE_WIN32;
    config.surface.flags = RRV_PCSX2_GS_SURFACE_FLAG_CALLER_OWNS_HANDLES;
    config.surface.native_view = window;
    config.surface.native_layer = GetModuleHandleW(nullptr);
    config.surface.width_pixels = static_cast<uint32_t>(client.right - client.left);
    config.surface.height_pixels = static_cast<uint32_t>(client.bottom - client.top);
    config.surface.backing_scale = 1.0f;
    RrvPcsx2GsBridgeCapabilities caps{};
    caps.struct_size = sizeof(caps);
    char error[512] = "";
    setDefaultDataDir();
    RrvPcsx2GsBridge* bridge = api.create(&config, &caps, error, sizeof(error));
    if (!bridge) { fail("bridge create failed", error); return; }
    if (auto set = reinterpret_cast<void (*)(RrvPcsx2GsBridgeOverlayFrame, void*)>(GetProcAddress(dll, "rrv_pcsx2_gs_bridge_set_overlay"))) set(overlayFrame, nullptr);
    std::fprintf(stderr, "[gs-pcsx2] renderer: %s, window %ux%u\n", caps.renderer_name ? caps.renderer_name : "?",
                 config.surface.width_pixels, config.surface.height_pixels);
    if (g_earlySend) std::fprintf(stderr, "[gs-pcsx2] early send to the graphics card: %s\n", api.send_to_gpu ? "on" : "asked for, but this bridge has no such call");
    std::fflush(stderr);
    precompilePipelines(bridge);
    if (g_prepareOnly) {
        RrvPcsx2GsBridgePipelineListStatus s;
        const bool known = pipelineStatus(bridge, s);
        api.destroy(bridge);                                 // closes the renderer: its caches reach the disk
        if (known) std::printf("done %u %u %u\n", s.entries, s.built, s.skipped); else std::printf("failed the pipeline list was not used (see the game's log)\n");
        std::fflush(stdout); std::fflush(stderr);
        std::_Exit(known ? 0 : 1);
    }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_rendererReady.store(true, std::memory_order_release);
    }
    g_toProducer.notify_all();

    auto reportAt = Clock::now();
    uint64_t reportFields = 0, reportWork = 0, reportWait = 0, reportBytes = 0;
    // Per field, on this thread: the renderer's own work and the time from one finished field to the next (what the
    // screen gets). The worst of each and the count of late fields go on the report line.
    uint64_t fieldWorkNs = 0, worstFieldWorkNs = 0, worstFieldGapNs = 0, lateFields = 0;
    auto lastFieldDone = Clock::now();
    uint32_t surfaceW = config.surface.width_pixels, surfaceH = config.surface.height_pixels;
    std::vector<uint8_t> vram;
    // [cz] 2026-11-27: picture read-backs started without waiting (kReadLocal), collected at a later VSync. Each field's
    // GPU work is sent at its VSync, so a read started before the last VSync is finished on the GPU by now and the
    // collect waits for nothing. all = true: every one, before the renderer is remade.
    struct PendingRead { uint32_t ticket; ReadPayload rp; uint64_t field; };
    std::vector<PendingRead> pendingReads;
    auto collectReads = [&](bool all) {
        const uint64_t fieldsNow = g_fields.load(std::memory_order_relaxed);
        for (size_t i = 0; i < pendingReads.size();) {
            const PendingRead p = pendingReads[i];
            if (!all && p.field >= fieldsNow) { ++i; continue; }
            pendingReads.erase(pendingReads.begin() + static_cast<std::ptrdiff_t>(i));
            const uint64_t t0 = nowNs();
            const bool got = api.read_collect(bridge, p.ticket, p.rp.dst, p.rp.bytes, error, sizeof(error)) != 0;
            const uint64_t spent = nowNs() - t0;
            g_readCollectNs.fetch_add(spent, std::memory_order_relaxed);
            g_readBackNs.fetch_add(spent, std::memory_order_relaxed);
            if (spent > g_readCollectWorstNs.load(std::memory_order_relaxed)) g_readCollectWorstNs.store(spent, std::memory_order_relaxed);
            if (got) logReadBack(g_readBacks.fetch_add(1, std::memory_order_relaxed), p.rp, "collected");
            else if (g_readBackFails.fetch_add(1, std::memory_order_relaxed) < 5) std::fprintf(stderr, "[gs-pcsx2] read-back not collected: %s\n", error);
        }
    };
    for (;;) {
        // Between batches: follow the window's size (window mode changes, the user dragging an edge), and restart
        // the renderer when another resolution is asked for. PCSX2's scale is fixed when the renderer is made, so
        // a change means a new one: GS memory is copied out and back in, the game sets its drawing registers
        // again every frame and the display registers arrive with every field.
        {
            RECT now{};
            if (GetClientRect(window, &now) && now.right > 0 && now.bottom > 0 &&
                (static_cast<uint32_t>(now.right) != surfaceW || static_cast<uint32_t>(now.bottom) != surfaceH)) {
                surfaceW = static_cast<uint32_t>(now.right); surfaceH = static_cast<uint32_t>(now.bottom);
                if (!api.resize(bridge, surfaceW, surfaceH, 1.0f, error, sizeof(error))) std::fprintf(stderr, "[gs-pcsx2] resize failed: %s\n", error);
                else std::fprintf(stderr, "[gs-pcsx2] window now %ux%u\n", surfaceW, surfaceH);
                std::fflush(stderr);
            }
            // Diagnostic: TC3_SCALE_TEST=<seconds>:<scale>[,<seconds>:<scale>...] asks for scales at those times.
            {
                static const auto t0 = Clock::now();
                static std::vector<std::pair<double, int>> plan = [] { std::vector<std::pair<double, int>> out;
                    if (const char* v = std::getenv("TC3_SCALE_TEST")) { double at; int scale; int used = 0;
                        while (std::sscanf(v, "%lf:%d%n", &at, &scale, &used) == 2) { out.emplace_back(at, scale); v += used; if (*v == ',' || *v == '|') ++v; else break; } }
                    return out; }();
                const double t = std::chrono::duration<double>(Clock::now() - t0).count();
                while (!plan.empty() && t >= plan.front().first) { g_scaleWanted = plan.front().second; plan.erase(plan.begin()); }
            }
            const int wanted = g_scaleWanted.load(std::memory_order_relaxed);
            const int stretch = g_stretchWanted.load(std::memory_order_relaxed);
            const int sync = g_syncWanted.load(std::memory_order_relaxed);
            if (wanted >= 1 && wanted <= 8 && (wanted != g_scaleNow.load(std::memory_order_relaxed) || stretch != g_stretchNow.load(std::memory_order_relaxed) || sync != g_syncNow.load(std::memory_order_relaxed))) {
                setSyncEnvironment(sync != 0);
                collectReads(true);   // [cz] 2026-11-27: the old renderer's read-backs, before it goes
                vram.resize(4u << 20);
                const bool saved = api.snapshot_local_memory(bridge, vram.data(), static_cast<uint32_t>(vram.size()), error, sizeof(error)) != 0;
                api.destroy(bridge);
                char digit[2] = {static_cast<char>('0' + wanted), 0};
                SetEnvironmentVariableA("RRV_PCSX2_GS_FULL_SCALE", digit); _putenv_s("RRV_PCSX2_GS_FULL_SCALE", digit);
                SetEnvironmentVariableA("RRV_PCSX2_GS_ASPECT", stretch ? "stretch" : "auto"); _putenv_s("RRV_PCSX2_GS_ASPECT", stretch ? "stretch" : "auto");
                config.surface.width_pixels = surfaceW; config.surface.height_pixels = surfaceH;
                g_overlayFonts = false;
                bridge = api.create(&config, &caps, error, sizeof(error));
                if (!bridge) { fail("renderer restart failed", error); return; }
                if (saved && !api.restore_local_memory(bridge, vram.data(), static_cast<uint32_t>(vram.size()), error, sizeof(error)))
                    std::fprintf(stderr, "[gs-pcsx2] GS memory not restored: %s\n", error);
                precompilePipelines(bridge);   // the new renderer has none of them
                g_scaleNow = wanted; g_stretchNow = stretch; g_syncNow = sync;
                std::fprintf(stderr, "[gs-pcsx2] renderer restarted at scale %d, picture %s (GS memory %s)\n", wanted, stretch ? "stretched" : "4:3", saved ? "kept" : "lost");
                std::fflush(stderr);
            }
        }
        std::vector<uint8_t> batch;
        {
            std::unique_lock<std::mutex> lock(g_mutex);
            g_toWorker.wait(lock, [] { return !g_queue.empty() || g_stop; });
            if (g_queue.empty()) break;
            batch = std::move(g_queue.front());
            g_queue.pop_front();
            g_queuedBytes -= batch.size();
        }
        g_toProducer.notify_one();
        const auto begin = Clock::now();
        bool ok = true;
        for (size_t at = 0; ok && at + 16 <= batch.size();) {
            uint32_t kind, size;
            std::memcpy(&kind, batch.data() + at, 4);
            std::memcpy(&size, batch.data() + at + 4, 4);
            const uint8_t* payload = batch.data() + at + 16;
            {
                // TC3_GS_STREAM_HASH=<first field>:<fields> (test): a hash of what the renderer is given, in the order
                // it is given, over those fields (each record's kind and size, a packet's bytes too), printed once.
                // Two runs of a stretch the game plays the same way must print the same number, whichever way the
                // packets came (a GS dump is taken in front of the GS and does not see this side).
                static const struct Window { uint64_t first = ~0ull, count = 0; Window() {
                    if (const char* v = std::getenv("TC3_GS_STREAM_HASH")) { unsigned long long a = 0, n = 0; if (std::sscanf(v, "%llu:%llu", &a, &n) == 2) { first = a; count = n; } } } } window;
                if (window.count) {
                    static uint64_t fields = 0, hash = 0xcbf29ce484222325ull, records = 0, bytes = 0;
                    if (fields >= window.first && fields < window.first + window.count) {
                        const auto mix = [](uint64_t h, const uint8_t* p, size_t n) { for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001b3ull; return h; };
                        hash = mix(hash, batch.data() + at, 8);
                        if (kind == kSubmit) { hash = mix(hash, payload, size); bytes += size; }
                        ++records;
                    }
                    if (kind == kVSync && ++fields == window.first + window.count) {
                        std::fprintf(stderr, "[gs-pcsx2] stream hash, fields %llu-%llu: %016llx (%llu records, %llu packet bytes)\n",
                                     static_cast<unsigned long long>(window.first), static_cast<unsigned long long>(window.first + window.count),
                                     static_cast<unsigned long long>(hash), static_cast<unsigned long long>(records), static_cast<unsigned long long>(bytes));
                        std::fflush(stderr);
                    }
                }
            }
            if (kind == kSubmit) {
                ok = api.submit(bridge, 3, payload, size, error, sizeof(error)) != 0;
            } else if (kind == kSendToGpu) {
                if (api.send_to_gpu) { api.send_to_gpu(bridge); g_sentToGpu.fetch_add(1, std::memory_order_relaxed); }
            } else if (kind == kReadLocal) {
                // [cz] 2026-11-26: the pixels of a picture read-back, into guest RAM (the game reads them a frame later).
                // 2026-11-27: started without waiting for the GPU (the bridge records the copy at this point of the
                // drawing) and collected at a later field (collectReads), when the GPU has long finished it. The waiting
                // read (3-4 ms here, mid-frame) only with an older bridge, CZ_READBACK_SYNC=1, or if the start is refused.
                ReadPayload rp;
                std::memcpy(&rp, payload, sizeof(rp));
                const uint64_t readBegin = nowNs();
                uint32_t ticket = 0, onGpu = 0;
                const bool async = api.read_begin && api.read_collect && !g_readSync;
                if (async) {
                    ticket = api.read_begin(bridge, rp.bytes, rp.bitbltbuf, rp.trxpos, rp.trxreg, &onGpu, error, sizeof(error));
                    if (!ticket && g_readBackFails.load(std::memory_order_relaxed) < 5)
                        std::fprintf(stderr, "[gs-pcsx2] read-back not started (reading the waiting way): %s\n", error);
                }
                static bool told = false;
                if (!told) {
                    told = true;
                    std::fprintf(stderr, "[gs-pcsx2] picture read-backs: %s\n",
                                 ticket ? (onGpu ? "started without waiting, copied on the GPU, collected a field later"
                                                 : "started without waiting, read from GS memory, collected a field later")
                                        : async ? "the start was refused, waiting read"
                                                : g_readSync ? "waiting read (CZ_READBACK_SYNC=1)" : "waiting read (this bridge cannot start one)");
                }
                if (ticket) {
                    pendingReads.push_back(PendingRead{ticket, rp, g_fields.load(std::memory_order_relaxed)});
                    if (onGpu) g_readBacksGpu.fetch_add(1, std::memory_order_relaxed);
                    g_readBeginNs.fetch_add(nowNs() - readBegin, std::memory_order_relaxed);
                } else if (api.read_local_memory && api.read_local_memory(bridge, rp.dst, rp.bytes, rp.bitbltbuf, rp.trxpos, rp.trxreg, error, sizeof(error))) {
                    logReadBack(g_readBacks.fetch_add(1, std::memory_order_relaxed), rp, "waiting read");
                }
                else if (g_readBackFails.fetch_add(1, std::memory_order_relaxed) < 5)
                    std::fprintf(stderr, "[gs-pcsx2] read-back failed: %s\n", api.read_local_memory ? error : "the bridge has no read_local_memory");
                g_readBackNs.fetch_add(nowNs() - readBegin, std::memory_order_relaxed);
            } else if (kind == kSnapshotVram) {
                // [tc2-recomp] 2026-11-24: an F9 dump starts here: GS memory as it stands before the dump's first packet
                // goes into the dump's state block (tc3_gs_dump.cpp), so a dump taken mid-game replays with its textures.
                std::vector<uint8_t> memory(4u << 20);
                if (api.snapshot_local_memory(bridge, memory.data(), static_cast<uint32_t>(memory.size()), error, sizeof(error)))
                    tc3GsDumpPatchVram(memory.data(), memory.size());
                else
                    std::fprintf(stderr, "[gs-dump] GS memory not saved: %s\n", error);
            } else {
                VSyncPayload v;
                std::memcpy(&v, payload, sizeof(v));
                // Catching up (see g_catchUp): this field is more than a field old and a newer one is already queued.
                {
                    static int skippedInARow = 0;
                    const uint64_t taken = g_fieldsTaken.fetch_add(1, std::memory_order_relaxed) + 1;
                    const bool newerWaiting = g_fieldsQueued.load(std::memory_order_relaxed) > taken;
                    const bool lockLeavesOut = g_presentLock.skipOne;   // the present lock clears a backlog in front of the display
                    if (lockLeavesOut) { g_presentLock.skipOne = false; ++g_presentLock.leftOut; }
                    if (lockLeavesOut || (g_catchUp && newerWaiting && skippedInARow < 3 && nowNs() - v.sentNs > 20000000ull)) {
                        ++skippedInARow;
                        g_fieldsSkipped.fetch_add(1, std::memory_order_relaxed);
                        if (g_fieldTrace) std::fprintf(g_fieldTrace, "skipped lag %llu\n", static_cast<unsigned long long>((nowNs() - v.sentNs) / 1000));
                        at += 16 + ((size + 15u) & ~15u);
                        continue;
                    }
                    skippedInARow = 0;
                }
                collectReads(false);   // [cz] 2026-11-27: read-backs started in an earlier field
                if (g_handoverNs > 0 && v.dueNs) {   // the timed hand-over: see g_handoverNs
                    const int64_t left = v.dueNs + g_handoverNs - static_cast<int64_t>(nowNs());
                    if (left <= 0) ++g_handoverLate; else if (left < 12000000) waitUntilNs(v.dueNs + g_handoverNs);
                }
                const uint64_t callBeginNs = nowNs();
                bool limiterFree = false;   // this picture reaches the limiter after its time: it will not be held
                if (g_limiterHoldNs > 0 && v.dueNs != 0) {   // the hold of a frame limiter outside the game: see g_limiterHoldNs
                    const int64_t period = 16666667;
                    // how far behind today's beat this picture arrives (g_limiterAsked - v.beatNs: moves it was sent before)
                    // A field on time reaches this point a steady while after its VBlank was due (the game's VSync
                    // handler and the last of the drawing): the lowest seen, allowed to rise slowly.
                    const int64_t afterDue = static_cast<int64_t>(callBeginNs) - v.dueNs;
                    g_limiterUsualNs = g_limiterUsualNs ? std::min(afterDue, g_limiterUsualNs + 2000) : afterDue;
                    const int64_t late = afterDue - g_limiterUsualNs - (g_limiterAsked - v.beatNs);
                    // how long the limiter will hold it: until a period after the last picture left
                    int64_t held = g_limiterLastEndNs ? static_cast<int64_t>(g_limiterLastEndNs) + period - static_cast<int64_t>(callBeginNs) - g_limiterWorkNs : 0;
                    if (held <= 0) { held = 0; limiterFree = true; }
                    // so a picture that arrives on the beat is held this long from now on
                    const int64_t onBeat = held + late;
                    if (onBeat > g_limiterHoldNs + 500000) {
                        const int64_t move = std::min<int64_t>(onBeat - g_limiterHoldNs, 2 * period);
                        g_limiterAsked += move;
                        g_tc3BeatShiftRequestNs.fetch_add(move, std::memory_order_relaxed);
                        if (g_fieldTrace) std::fprintf(g_fieldTrace, "moved %lld late %lld held %lld\n", static_cast<long long>(move / 1000), static_cast<long long>(late / 1000), static_cast<long long>(held / 1000));
                    }
                }
                ok = api.vsync(bridge, v.regs, v.tick, static_cast<uint32_t>(v.parity), error, sizeof(error)) != 0;
                tc3VrFrameShown();                               // VR: when this picture went out (SMOOTH MOTION mixes by it)
                if (g_testPresentBlock == 2) {   // the planted frame limiter
                    // (not for its first 8 s: the fields that pile up while the game starts would leave the renderer a
                    // whole field behind for good, a state the BC250's reports do not show)
                    static const auto first = Clock::now();
                    static auto release = first;
                    const auto now = Clock::now();
                    if (now < release && now - first > std::chrono::seconds(8)) std::this_thread::sleep_until(release); else release = now;
                    release += std::chrono::nanoseconds(16666667);
                } else if (g_testPresentBlock) {   // the planted fault: wait for the next 60 Hz slot, as a blocking present does
                    static const auto origin = Clock::now();
                    const int64_t slot = 16666667, since = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - origin).count();
                    std::this_thread::sleep_until(origin + std::chrono::nanoseconds((since / slot + 1) * slot));
                }
                if (g_presentLock.wanted) {
                    if (v.dueNs) presentLockField(static_cast<int64_t>(callBeginNs) - v.dueNs);
                    int64_t vblankNs = 0, periodNs = 0;
                    if (g_presentLock.testClock && dwmRefresh(vblankNs, periodNs)) {   // the test clock: the first real refresh after this present
                        const int64_t since = static_cast<int64_t>(nowNs()) - vblankNs;
                        int64_t n = since >= 0 ? since / periodNs + 1 : -((-since) / periodNs);
                        {   // planted misses, for the margin's rules (see PresentLock)
                            static uint64_t firstNs = 0, count = 0; static int64_t lastMissS = 0;
                            const uint64_t now = nowNs(); if (!firstNs) firstNs = now; ++count;
                            const int64_t s = static_cast<int64_t>((now - firstNs) / 1000000000ull);
                            if (g_presentLock.testMissEveryS > 0 && s >= 10 && s / g_presentLock.testMissEveryS != lastMissS) { lastMissS = s / g_presentLock.testMissEveryS; ++n; }
                            else if (g_presentLock.testNeedNs > 0 && s >= 10 && g_presentLock.marginNs < g_presentLock.testNeedNs && count % 20 == 0) ++n;
                        }
                        presentLockSample(callBeginNs, static_cast<uint64_t>(vblankNs + n * periodNs));
                    }
                }
                if (api.present_feedback) {   // when pictures reached the display: see dwmRefresh
                    RrvPcsx2GsBridgePresentShown shown[16]; RrvPcsx2GsBridgePresentFeedback state{};
                    const uint32_t count = api.present_feedback(bridge, shown, 16, &state);
                    static uint64_t lastShownNs = 0; static bool said = false;
                    if (!said && state.in_use) { said = true; std::fprintf(stderr, "[gs-pcsx2] present feedback in use\n"); }
                    for (uint32_t i = 0; i < count; ++i) {
                        if (g_presentLock.wanted && !g_presentLock.testClock) presentLockSample(shown[i].present_ns, shown[i].shown_ns);
                        int64_t vblankNs = 0, periodNs = 0, phaseUs = -1;
                        if (dwmRefresh(vblankNs, periodNs)) { int64_t p = (static_cast<int64_t>(shown[i].shown_ns) - vblankNs) % periodNs; if (p < 0) p += periodNs; phaseUs = p / 1000; }
                        if (g_fieldTrace) std::fprintf(g_fieldTrace, "shown %llu wait %llu gap %llu phase %lld\n", static_cast<unsigned long long>(shown[i].id),
                            static_cast<unsigned long long>((shown[i].shown_ns - shown[i].present_ns) / 1000),
                            static_cast<unsigned long long>(lastShownNs ? (shown[i].shown_ns - lastShownNs) / 1000 : 0), static_cast<long long>(phaseUs));
                        lastShownNs = shown[i].shown_ns;
                    }
                }
                if (g_limiterHoldNs > 0) {
                    g_limiterLastEndNs = nowNs();
                    // the call's own time, learned from pictures that were not held (the lowest, allowed to rise slowly)
                    const int64_t took = static_cast<int64_t>(g_limiterLastEndNs - callBeginNs);
                    if (limiterFree) g_limiterWorkNs = g_limiterWorkNs ? std::min(took, g_limiterWorkNs + 20000) : std::min<int64_t>(took, 3000000);
                }
                g_fields.fetch_add(1, std::memory_order_relaxed);
                const auto done = Clock::now();
                fieldWorkNs += std::chrono::duration_cast<std::chrono::nanoseconds>(done - begin).count();
                const uint64_t gapNs = std::chrono::duration_cast<std::chrono::nanoseconds>(done - lastFieldDone).count();
                if (fieldWorkNs > worstFieldWorkNs) worstFieldWorkNs = fieldWorkNs;
                if (gapNs > worstFieldGapNs) worstFieldGapNs = gapNs;
                if (gapNs > 18500000ull) ++lateFields;
                tc3RecField(gapNs * 1e-6, fieldWorkNs * 1e-6, (callBeginNs - v.sentNs) * 1e-6, (nowNs() - callBeginNs) * 1e-6, v.shown, v.fresh != 0);
                // [tc3-recomp] 2026-11-26: pipelines built for the first time during this field (each one is a shader
                // compile and a driver build, and now on the list). Goes into the field trace, so a profiling
                // session's report can tell these from other late fields.
                uint32_t newPipelines = 0;
                if (g_pipelineListOpen) {
                    RrvPcsx2GsBridgePipelineListStatus s;
                    if (pipelineStatus(bridge, s)) {
                        const uint32_t seen = s.added + s.unsaved;
                        if (seen > g_pipelinesNewSeen) {
                            newPipelines = seen - g_pipelinesNewSeen;
                            g_pipelinesNewSeen = seen;
                            g_pipelinesNew.fetch_add(newPipelines, std::memory_order_relaxed);
                        }
                        g_pipelinesTotal.store(s.entries, std::memory_order_relaxed);
                    }
                }
                if (g_fieldTrace) {
                    static uint64_t firstNs = 0, lastSentNs = 0;
                    const uint64_t doneNs = nowNs();
                    if (!firstNs) {
                        firstNs = doneNs;
                        std::fprintf(g_fieldTrace, "clock %lld first field\n", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::system_clock::now().time_since_epoch()).count()));
                    }
                    std::fprintf(g_fieldTrace, "%.4f gap %llu game %llu lag %llu call %llu", (doneNs - firstNs) * 1e-9,
                                 static_cast<unsigned long long>(gapNs / 1000),
                                 static_cast<unsigned long long>(lastSentNs ? (v.sentNs - lastSentNs) / 1000 : 0),
                                 static_cast<unsigned long long>((callBeginNs - v.sentNs) / 1000),
                                 static_cast<unsigned long long>((doneNs - callBeginNs) / 1000));
                    if (newPipelines) std::fprintf(g_fieldTrace, " pipes %u", newPipelines);
                    std::fputc('\n', g_fieldTrace);
                    lastSentNs = v.sentNs;
                }
                // The batch's time up to here is counted; the batch-end addition below must not count it again.
                fieldWorkNs = 0 - static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(done - begin).count());
                lastFieldDone = done;
            }
            at += 16 + ((size + 15u) & ~15u);
        }
        const uint64_t batchNs = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - begin).count();
        fieldWorkNs += batchNs;
        g_workNs.fetch_add(batchNs, std::memory_order_relaxed);
        if (!ok) { fail("bridge call failed", error); break; }
        batch.clear();
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (g_spare.size() < 8) g_spare.push_back(std::move(batch));
        }
        const auto now = Clock::now();
        const double seconds = std::chrono::duration<double>(now - reportAt).count();
        if (seconds >= 2.0) {
            const uint64_t fields = g_fields.load(), work = g_workNs.load(), wait = g_producerWaitNs.load(),
                           bytes = g_bytes.load();
            const uint64_t n = fields - reportFields;
            std::fprintf(stderr, "[gs-pcsx2] fields/s=%.1f gsMsPerField=%.2f producerWaitMsPerField=%.2f MBperField=%.2f "
                                 "worstFieldMs=%.1f worstGapMs=%.1f lateFields=%llu\n",
                         n / seconds, n ? (work - reportWork) * 1e-6 / n : 0.0, n ? (wait - reportWait) * 1e-6 / n : 0.0,
                         n ? (bytes - reportBytes) * 1e-6 / n : 0.0, worstFieldWorkNs * 1e-6, worstFieldGapNs * 1e-6,
                         static_cast<unsigned long long>(lateFields));
            worstFieldWorkNs = worstFieldGapNs = lateFields = 0;
            reportAt = now; reportFields = fields; reportWork = work; reportWait = wait; reportBytes = bytes;
            // fields drawn but not shown in the last 2 s because the renderer was behind (g_catchUp), only when there were any
            static uint64_t lastSkipped = 0;
            const uint64_t skippedNow = g_fieldsSkipped.load(std::memory_order_relaxed);
            if (skippedNow != lastSkipped)
                std::fprintf(stderr, "[gs-pcsx2] catching up: %llu fields drawn but not shown in the last 2 s\n", static_cast<unsigned long long>(skippedNow - lastSkipped));
            lastSkipped = skippedNow;
            // [tc3-recomp] 2026-11-26: pipelines built for the first time in the last 2 s, only when there were any
            static uint64_t lastNewPipelines = 0;
            const uint64_t newPipelinesNow = g_pipelinesNew.load(std::memory_order_relaxed);
            if (newPipelinesNow != lastNewPipelines)
                std::fprintf(stderr, "[gs-pcsx2] pipelines built for the first time: %llu in the last 2 s (the list now has %u)\n",
                             static_cast<unsigned long long>(newPipelinesNow - lastNewPipelines), g_pipelinesTotal.load(std::memory_order_relaxed));
            lastNewPipelines = newPipelinesNow;
            // [cz] 2026-11-26: picture read-backs in the last 2 s, only when there were any. 2026-11-27: with the time
            // spent starting and collecting them (the longest collect shows whether one ever waited for the GPU).
            static uint64_t lastReads = 0, lastFails = 0, lastReadNs = 0, lastBeginNs = 0, lastCollectNs = 0, lastGpu = 0;
            const uint64_t reads = g_readBacks.load(), fails = g_readBackFails.load(), readNs = g_readBackNs.load(),
                           beginNs = g_readBeginNs.load(), collectNs = g_readCollectNs.load(), gpu = g_readBacksGpu.load();
            if (reads != lastReads || fails != lastFails) {
                const uint64_t n = reads + fails - lastReads - lastFails;
                std::fprintf(stderr, "[gs-pcsx2] read-backs %llu (%llu copied on the GPU, failed %llu), %.3f ms each on the renderer thread "
                                     "(starting %.3f, collecting %.3f, longest collect %.3f)\n",
                             static_cast<unsigned long long>(reads - lastReads), static_cast<unsigned long long>(gpu - lastGpu),
                             static_cast<unsigned long long>(fails - lastFails), n ? (readNs - lastReadNs) * 1e-6 / n : 0.0,
                             n ? (beginNs - lastBeginNs) * 1e-6 / n : 0.0, n ? (collectNs - lastCollectNs) * 1e-6 / n : 0.0,
                             g_readCollectWorstNs.exchange(0) * 1e-6);
            }
            lastReads = reads; lastFails = fails; lastReadNs = readNs; lastBeginNs = beginNs; lastCollectNs = collectNs; lastGpu = gpu;
        }
    }
    if (g_pipelineListOpen) {   // [tc3-recomp] 2026-11-26: what this run added to the pipeline list
        RrvPcsx2GsBridgePipelineListStatus s;
        if (pipelineStatus(bridge, s))
            std::fprintf(stderr, "[gs-pcsx2] pipeline list at the end: %u entries, %u added this run%s\n", s.entries, s.added,
                         s.unsaved ? " (WARNING: some new ones could not be written, see above)" : "");
        std::fflush(stderr);
    }
    api.destroy(bridge);
}

// Caller holds g_mutex. Hands the current batch to the worker; waits only when the queue is over its byte cap.
void flushLocked(std::unique_lock<std::mutex>& lock) {
    if (g_current.empty()) return;
    if (g_queuedBytes > kMaxQueuedBytes) {
        const auto begin = Clock::now();
        g_toProducer.wait(lock, [] { return g_queuedBytes <= kMaxQueuedBytes || g_mode.load() == 2 || g_stop; });
        g_producerWaitNs.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - begin).count(),
                                   std::memory_order_relaxed);
    }
    g_queuedBytes += g_current.size();
    g_queue.push_back(std::move(g_current));
    if (!g_spare.empty()) { g_current = std::move(g_spare.back()); g_spare.pop_back(); }
    else g_current = {};
    g_current.clear();
    g_toWorker.notify_one();
}

void append(uint32_t kind, const void* payload, uint32_t size) {
    const size_t padded = (size + 15u) & ~size_t(15);
    const size_t at = g_current.size();
    g_current.resize(at + 16 + padded);
    uint8_t* out = g_current.data() + at;
    std::memset(out, 0, 16);
    std::memcpy(out, &kind, 4);
    std::memcpy(out + 4, &size, 4);
    std::memcpy(out + 16, payload, size);
    if (padded != size) std::memset(out + 16 + size, 0, padded - size);
}

class NullBackend final : public GSRasterBackend {
public:
    void Initialize(uint8_t*, uint32_t) override {}
    void Reset() override {}
    void Submit(const GSPrimitiveBatch&) override {}
    void LoadClut(const GSTex0Reg&, const GSTexClutReg&) override {}
    void BeginTransfer(const GSTransferCommand&) override {}
    void UploadImage(const uint8_t*, uint32_t) override {}
    void Flush() override {}
    void TextureFlush() override {}
    void Sync(GSSyncReason) override {}
    PresentationFrame Present(const GSPresentationRequest&) override { return {}; }
    bool ClearFramebuffer(const GSContext&, uint32_t) override { return true; }
    uint32_t ConsumeLocalToHostBytes(uint8_t*, uint32_t) override { return 0; }
    uint32_t ReadVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) const override { return 0; }
    void WriteVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void SnapshotVram(std::vector<uint8_t>& out) const override { out.clear(); }
    GSTransferSnapshot GetTransferSnapshot() const override { return {}; }
};
}

bool tc3GsPcsx2Active() {
    int mode = g_mode.load(std::memory_order_relaxed);
    if (!mode) {
        std::lock_guard<std::mutex> lock(g_mutex);
        mode = g_mode.load();
        if (!mode) {
            const char* dir = std::getenv("TC3_GS_PCSX2");
            if (dir && *dir) { g_dir = dir; mode = 1; } else mode = 2;
            g_mode = mode;
        }
    }
    return mode == 1;
}

// Display lock (TC3_VSYNC_LOCK=1, trial 2026-11-14). The game's VSync comes from a free 16,667 us timer and pictures
// are presented without display sync, so the point in the display's refresh where they arrive drifts; near a refresh
// boundary a 120 Hz display then holds pictures for 1 and 3 refreshes in turn instead of 2 (uneven motion with
// steady frame times). Here each VSync is nudged (a tenth of the error, at most 100 us) so that it falls a fixed
// part of a refresh after the display's vertical blank: TC3_VSYNC_LOCK_PHASE, default 0.3. Pictures are finished some
// time after the VSync (measured 2026-11-14 with a counter since removed: 0.3 ms on average in the demos and in
// Stage 1, 2.6 ms at most outside loading); the phase should put that whole range inside one refresh. At 0.08 one
// picture every 2 s was held a wrong number of refreshes, at 0.3 five in 8,500. Only when the game's
// period is a whole number of refreshes to within 1% (60, 120, 180, 240 Hz); otherwise the timer runs free.
extern int64_t (*g_tc3VBlankSteerNs)(int64_t nextDeadlineNs); // EeScheduler.cpp
namespace {
int64_t displayLockSteer(int64_t deadlineNs) {
    static const auto timing = [] {
        HMODULE dll = LoadLibraryA("dwmapi.dll");
        return dll ? reinterpret_cast<HRESULT(WINAPI*)(HWND, DWM_TIMING_INFO*)>(GetProcAddress(dll, "DwmGetCompositionTimingInfo")) : nullptr;
    }();
    static const double phase = [] { const char* v = std::getenv("TC3_VSYNC_LOCK_PHASE"); const double p = v ? std::atof(v) : 0.3; return p >= 0.0 && p < 1.0 ? p : 0.3; }();
    static const int64_t freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart; }();
    const auto toNs = [](int64_t ticks) { return (ticks / freq) * 1000000000ll + (ticks % freq) * 1000000000ll / freq; };
    // steady_clock is the performance counter in this toolchain; the offset is measured once in case its zero differs.
    static const int64_t clockOffsetNs = [&] { LARGE_INTEGER q; QueryPerformanceCounter(&q);
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() - toNs(q.QuadPart); }();
    static uint64_t calls = 0, free = 0; static int64_t sumAbs = 0, worst = 0, worstCallNs = 0; static double lastPeriodMs = 0; static int lastK = 0;
    int64_t correction = 0;
    if (timing) {
        DWM_TIMING_INFO ti{}; ti.cbSize = sizeof(ti);
        LARGE_INTEGER before, after; QueryPerformanceCounter(&before);
        const bool ok = SUCCEEDED(timing(nullptr, &ti)) && ti.qpcRefreshPeriod;
        QueryPerformanceCounter(&after);
        worstCallNs = std::max(worstCallNs, toNs(after.QuadPart - before.QuadPart));
        if (ok) {
            const int64_t periodNs = toNs(static_cast<int64_t>(ti.qpcRefreshPeriod));
            const int64_t k = (16667000ll + periodNs / 2) / periodNs;
            lastPeriodMs = periodNs * 1e-6; lastK = static_cast<int>(k);
            if (k >= 1 && std::llabs(k * periodNs - 16667000ll) < 166670ll) {
                const int64_t wanted = toNs(static_cast<int64_t>(ti.qpcVBlank)) + clockOffsetNs + static_cast<int64_t>(phase * periodNs);
                int64_t error = (deadlineNs - wanted) % periodNs;      // how far after the wanted point this VSync falls
                if (error > periodNs / 2) error -= periodNs;
                if (error <= -periodNs / 2) error += periodNs;
                correction = std::clamp<int64_t>(-error / 10, -100000, 100000);
                sumAbs += std::llabs(error); worst = std::max(worst, std::llabs(error));
            } else ++free;
        } else ++free;
    } else ++free;
    if (++calls == 120) {
        std::fprintf(stderr, "[tc3:lock] display %.3f ms x %d: VSync off its point by avg %lld us, worst %lld us; %llu of 120 not steered; timing call worst %lld us\n",
                     lastPeriodMs, lastK, static_cast<long long>(sumAbs / 120 / 1000), static_cast<long long>(worst / 1000),
                     static_cast<unsigned long long>(free), static_cast<long long>(worstCallNs / 1000));
        std::fflush(stderr);
        calls = free = 0; sumAbs = worst = worstCallNs = 0;
    }
    return correction;
}
}
namespace {
// The present lock's part on the game thread (see PresentLock): each new error moves the next VBlank once.
int64_t presentLockSteer(int64_t) {
    static uint32_t seen = 0;
    const uint32_t seq = g_presentLock.seq.load(std::memory_order_relaxed);
    if (seq == seen) return 0;
    seen = seq;
    return std::clamp<int64_t>(g_presentLock.errorNs.load(std::memory_order_relaxed) / 8, -(16666667 / 64), 16666667 / 64);
}
}
void tc3InstallDisplayLock() {
    const char* v = std::getenv("TC3_VSYNC_LOCK");
    if (v && !std::strcmp(v, "present")) { g_tc3VBlankSteerNs = &presentLockSteer; std::fprintf(stderr, "[tc3:lock] present lock asked for%s\n", g_presentLock.testClock ? " (test clock: Windows's refresh)" : ""); return; }
    if (v && v[0] == '1') { g_tc3VBlankSteerNs = &displayLockSteer; std::fprintf(stderr, "[tc3:lock] display lock on\n"); }
}

void tc3InstallGsPcsx2(PS2Runtime& runtime) {
    if (!tc3GsPcsx2Active()) return;
    runtime.gs().setRasterBackend(std::make_unique<NullBackend>());
    g_worker = std::thread(workerMain);
    std::fprintf(stderr, "[gs-pcsx2] selected: PCSX2 GS bridge from %s\n", g_dir.c_str());
    tc3InstallDisplayLock();
}

// [tc2-recomp] tc3_gs_dump.cpp, as an F9 dump writes its first packet (under the GS front end's lock, just before that
// packet comes here): the renderer saves GS memory when it reaches this point of the stream. False: no renderer.
bool tc3GsPcsx2RequestVramSnapshot() {
    if (g_mode.load(std::memory_order_relaxed) != 1) return false;
    std::unique_lock<std::mutex> lock(g_mutex);
    const uint32_t none = 0;
    append(kSnapshotVram, &none, 0);
    return true;
}

void tc3GsPcsx2Submit(const uint8_t* data, uint32_t sizeBytes) {
    sizeBytes &= ~15u;
    if (!data || !sizeBytes) return;
    std::unique_lock<std::mutex> lock(g_mutex, std::try_to_lock);
    if (!lock.owns_lock()) { // held by the renderer thread taking a batch: time the wait (TC3_VIF1_TRACE shows it)
        extern std::atomic<uint64_t> g_tc3GsLockWaitNs;
        const uint64_t begin = nowNs();
        lock.lock();
        g_tc3GsLockWaitNs.fetch_add(nowNs() - begin, std::memory_order_relaxed);
    }
    append(kSubmit, data, sizeBytes);
    g_bytes.fetch_add(sizeBytes, std::memory_order_relaxed);
    noteGameWrites(data, sizeBytes);
    if (g_current.size() >= kFlushBytes) flushLocked(lock);
}

// [tc3-recomp] 2026-11-28: a packet of the draw path (tc3_dl.cpp) straight into the renderer's queue. Such a packet is
// one PACKED tag of vertex registers (texture coordinates, colour, position): it has no A+D register for the GS
// front end to follow (GS::processGIFPacket's scan) and none this file notes (noteGameWrites), so of the usual way
// (PS2Memory::submitGifPacket, the arbiter's function object, the front end under its lock, the two scans, then
// tc3GsPcsx2Submit) only the last step does anything. 20,000-27,000 packets a frame took it.
// false: not taken (no renderer, a GS dump being recorded, or the tag is not that shape): the caller goes the usual
// way. The caller has made sure nothing earlier is still queued in front of the GS.
bool tc3GsDumpActive();   // tc3_gs_dump.cpp
bool tc3GsPcsx2SubmitVertices(const uint8_t* data, uint32_t sizeBytes) {
    if (g_mode.load(std::memory_order_relaxed) != 1 || sizeBytes < 32u || (sizeBytes & 15u) != 0u || tc3GsDumpActive()) return false;
    uint64_t lo, hi;
    std::memcpy(&lo, data, 8); std::memcpy(&hi, data + 8, 8);
    const uint32_t nloop = static_cast<uint32_t>(lo & 0x7FFFu), flg = static_cast<uint32_t>((lo >> 58) & 3u), nreg = static_cast<uint32_t>(lo >> 60);
    // one PACKED tag that covers the whole packet, three registers, none of them A+D (0xE)
    if (flg != 0u || nreg != 3u || (16u + nloop * 48u) != sizeBytes) return false;
    if ((hi & 0xFu) == 0xEu || ((hi >> 4) & 0xFu) == 0xEu || ((hi >> 8) & 0xFu) == 0xEu) return false;
    std::unique_lock<std::mutex> lock(g_mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        extern std::atomic<uint64_t> g_tc3GsLockWaitNs;
        const uint64_t begin = nowNs();
        lock.lock();
        g_tc3GsLockWaitNs.fetch_add(nowNs() - begin, std::memory_order_relaxed);
    }
    append(kSubmit, data, sizeBytes);
    g_bytes.fetch_add(sizeBytes, std::memory_order_relaxed);
    if (g_current.size() >= kFlushBytes) flushLocked(lock);
    return true;
}

// The end of a VIF1 chain (worker thread): give the renderer what has been collected so far.
// TC3_GS_EARLY_SEND=1 (trial, docs/DESIGN-display-clock.md part 3): when the VIF1 worker has finished a frame's chain,
// the renderer is told to send what it has drawn to the graphics card at once. PCSX2 otherwise submits a frame's
// drawing at the present, so the card had only the 5.8 ms between the hand-over and the next refresh for all of
// it (PresentMon, 2026-11-16: frames over 5 ms of GPU time reached the screen a refresh late). Needs a bridge with
// rrv_pcsx2_gs_bridge_send_to_gpu; without it nothing changes.
void tc3GsPcsx2Flush() {
    if (g_mode.load(std::memory_order_relaxed) != 1 || (!g_earlyFlush && !g_earlySend)) return;
    std::unique_lock<std::mutex> lock(g_mutex);
    if (g_earlySend) { const uint32_t none = 0; append(kSendToGpu, &none, 0); }
    flushLocked(lock);
}

// TC3_EARLY_KICK=1 (tc3_overrides.cpp): the frame's display list was sent to VIF1 before the VSync wait, so it
// is drawn by the time the game's flip points the display at its buffer just after the VSync. The field of that
// VSync is then held until the flip (tc3GsPcsx2ReleaseField) and handed over only when the VIF1 worker has
// finished the chain, so the picture on screen is the frame just drawn, one VSync sooner than otherwise.
// A held field that no flip claims goes with the next VSync.
bool tc3Vif1RunWhenIdle(std::function<void()> work); // tc3_vif1_worker.cpp: false = the worker is idle, run it yourself
bool tc3Vif1RunInOrder(std::function<void()> work);  // tc3_vif1_worker.cpp: in its place among the chains; false = run it yourself

// [cz] 2026-11-26: a picture read-back (local to host) for the game's store-image entries (cz_overrides.cpp). Queued
// in its place among the drawing chains (tc3Vif1RunInOrder, 2026-11-27), so it reads the drawing up to the store-image
// entry and nothing drawn after it, then on the renderer thread: the GIF packet the game
// would have sent (BITBLTBUF, TRXPOS, TRXREG, TRXDIR = 1), then the read into guest RAM at `dst` (started there and
// collected a field later, 2026-11-27: workerMain's kReadLocal). The game never waits: it counts the pixels of the
// previous read-back anyway (FUN_0021D870 reads its buffer right after asking), so a result a frame or two later is
// what it gets. Returns false without the PCSX2 GS or the bridge's call.
bool tc3GsPcsx2ReadBack(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg, uint8_t* dst, uint32_t bytes) {
    if (g_mode.load(std::memory_order_relaxed) != 1 || !api.read_local_memory || !dst || !bytes) return false;
    const ReadPayload rp{bitbltbuf, trxpos, trxreg, dst, bytes, 0};
    auto work = [rp] {
        // GIF tag: NLOOP 4, EOP, PACKED, NREG 1, REGS A+D; then four A+D quadwords
        const uint64_t packet[10] = {4ull | (1ull << 15) | (1ull << 60), 0xEull, rp.bitbltbuf, 0x50, rp.trxpos, 0x51, rp.trxreg, 0x52, 1ull, 0x53};
        std::unique_lock<std::mutex> lock(g_mutex);
        append(kSubmit, packet, sizeof(packet));
        append(kReadLocal, &rp, sizeof(rp));
        flushLocked(lock);
    };
    if (!tc3Vif1RunInOrder(work)) work();   // [cz] 2026-11-27: was tc3Vif1RunWhenIdle, which ran it after later chains
    return true;
}
namespace {
bool g_holdField = false, g_fieldHeld = false; // game thread only
uint64_t g_heldTick = 0, g_heldCsr = 0;
void sendField(const GSRegisters& r, uint64_t tick, uint64_t csr);
void sendHeldField(const GSRegisters& r) {
    g_fieldHeld = false;
    const GSRegisters* regs = &r;
    const uint64_t tick = g_heldTick, csr = g_heldCsr;
    auto work = [regs, tick, csr] { sendField(*regs, tick, csr); };
    if (!tc3Vif1RunWhenIdle(work)) work();
}
}
void tc3GsPcsx2HoldNextField() { g_holdField = true; }
void tc3GsPcsx2ReleaseField(const GSRegisters& r) {
    if (g_fieldHeld && g_mode.load(std::memory_order_relaxed) == 1) sendHeldField(r);
}

void tc3GsPcsx2VSync(const GSRegisters& r, uint64_t tick) {
    // [tc3-recomp] 2026-11-26: the game's first field waits until the renderer is made and the pipeline list is built
    // (precompilePipelines), so the boot is neither run unseen nor shown in a rush afterwards. The game's clock goes on
    // from the end of the wait (TC3_CLOCK_NO_CATCHUP=1, the play settings; without it the game would catch up).
    static bool firstField = true;   // game thread only
    if (firstField) {
        firstField = false;
        const auto begin = Clock::now();
        {
            // In steps: fail() sets g_mode without the lock, so its wake-up could come between a check and the wait.
            std::unique_lock<std::mutex> lock(g_mutex);
            while (!g_toProducer.wait_for(lock, std::chrono::milliseconds(50), [] { return g_rendererReady.load() || g_mode.load() == 2 || g_stop; })) {}
        }
        std::fprintf(stderr, "[gs-pcsx2] the game's first field waited %.0f ms for the renderer\n",
                     std::chrono::duration<double, std::milli>(Clock::now() - begin).count());
        std::fflush(stderr);
    }
    const uint64_t csrNow = r.csr.load(std::memory_order_relaxed);
    if (g_fieldHeld) sendHeldField(r);
    if (g_holdField) { g_holdField = false; g_fieldHeld = true; g_heldTick = tick; g_heldCsr = csrNow; return; }
    sendField(r, tick, csrNow);
}

namespace {
void sendField(const GSRegisters& r, uint64_t tick, uint64_t csr) {
    VSyncPayload v{};
    const uint64_t regs[RRV_PCSX2_GS_BRIDGE_PRIV_REG_COUNT] = {
        r.pmode, r.smode1, r.smode2, r.srfsh, r.synch1, r.synch2, r.syncv, r.dispfb1, r.display1, r.dispfb2,
        r.display2, r.extbuf, r.extdata, r.extwrite, r.bgcolor, csr, r.imr, r.busdir, r.siglblid};
    std::memcpy(v.regs, regs, sizeof(regs));
    // DISPLAY1 and DISPLAY2 as PCSX2 wants them.
    // The runtime's sceGsSetDefDispEnv (Kernel/Stubs/GS.cpp) writes them in pixels: DX = dx, DY = dy, MAGH 0,
    // DW = w - 1. The console counts across in video clock units from an origin (NTSC: DX = 636 + n x, MAGH n - 1,
    // DW = n w - 1) and down from line 50. PCSX2 places and sizes the two circuits by those fields, so in pixels
    // a single full-width picture sat too high (a band below), and the attract demos' split screen (circuit 1 the
    // left 320 pixels of one buffer, circuit 2 the right 320 of another, dx 0 and 320) had both circuits on top
    // of each other, with player 2's half stretched over the window.
    // Every DISPLAY still in the runtime's form (MAGH 0) is converted here. n is 2, not the 4 of interlaced NTSC:
    // the bridge runs PCSX2 in a video mode whose horizontal divider is 2 (VideoModeDividers), and with 4 the
    // right half landed a whole screen to the right, outside the picture. DH stays: the bridge's full-frame mode
    // reads every line, so the console's doubled height for frame mode showed the picture twice.
    //   TC3_GS_PCSX2_ORIGIN=<dx>,<dy>  the origin (default 636,50)
    //   TC3_GS_PCSX2_HMUL=<n>          the horizontal factor (default 2)
    //   TC3_GS_PCSX2_HUNITS=0          the old behaviour: only the origin, and only where the game set no position
    //   TC3_GS_PCSX2_PMODE_AND=<hex>   diagnostic: masks PMODE (fffffffe = circuit 1 off, ffff80ff = ALP 0x80)
    //   TC3_DISP_LOG=1                 diagnostic: the display registers as sent, whenever they change
    static const struct Origin { uint64_t dx = 636, dy = 50; Origin() {
        if (const char* o = std::getenv("TC3_GS_PCSX2_ORIGIN")) { unsigned x = 0, y = 0; if (std::sscanf(o, "%u,%u", &x, &y) == 2) { dx = x & 0xFFF; dy = y & 0x7FF; } } } } origin;
    static const uint64_t pmodeAnd = [] { const char* e = std::getenv("TC3_GS_PCSX2_PMODE_AND"); return e ? std::strtoull(e, nullptr, 16) : ~0ull; }();
    static const bool hunits = [] { const char* e = std::getenv("TC3_GS_PCSX2_HUNITS"); return !(e && e[0] == '0'); }();
    static const uint64_t hmul = [] { const char* e = std::getenv("TC3_GS_PCSX2_HMUL"); const uint64_t n = e ? std::strtoull(e, nullptr, 10) : 2ull; return n >= 1 && n <= 16 ? n : 2ull; }();
    v.regs[0] &= pmodeAnd;
    for (int index : {8, 10}) { // DISPLAY1, DISPLAY2
        uint64_t& d = v.regs[index];
        if (d == 0) continue;
        const uint64_t dx = d & 0xFFF, dy = (d >> 12) & 0x7FF, magh = (d >> 23) & 0xF, dw = (d >> 32) & 0xFFF;
        if (hunits && magh == 0) {
            const uint64_t newDx = (origin.dx + dx * hmul) & 0xFFF, newDy = (origin.dy + dy) & 0x7FF, newDw = ((dw + 1) * hmul - 1) & 0xFFF;
            d = (d & ~(0xFFFull | (0x7FFull << 12) | (0xFull << 23) | (0xFFFull << 32))) | newDx | (newDy << 12) | ((hmul - 1) << 23) | (newDw << 32);
        } else if (!hunits && (d & 0x7FFFFFull) == 0)
            d |= origin.dx | (origin.dy << 12);
    }
    { static uint64_t shown[5] = {~0ull, ~0ull, ~0ull, ~0ull, ~0ull}; const uint64_t now[5] = {v.regs[0], v.regs[7] >> 32, v.regs[8], v.regs[9] >> 32, v.regs[10]};
      if (std::getenv("TC3_DISP_LOG") && std::memcmp(shown, now, sizeof(now)) != 0) { std::memcpy(shown, now, sizeof(now)); std::fprintf(stderr, "[tc3:disp] pmode %llx dispfb1 %llx display1 %llx dispfb2 %llx display2 %llx smode2 %llx\n", (unsigned long long)v.regs[0], (unsigned long long)v.regs[7], (unsigned long long)v.regs[8], (unsigned long long)v.regs[9], (unsigned long long)v.regs[10], (unsigned long long)v.regs[2]); } }
    v.tick = tick;
    v.parity = (csr >> 13) & 1u;
    v.sentNs = nowNs();
    v.dueNs = g_tc3TickDeadlineNs.load(std::memory_order_relaxed);
    v.beatNs = g_tc3BeatShiftTotalNs.load(std::memory_order_relaxed);
    std::unique_lock<std::mutex> lock(g_mutex);
    // The Quick Menu and the gun's crosshair (tc3_quick_menu.cpp, tc3_crosshair.cpp) go into the buffer this field
    // shows, after everything the game drew. While a movie plays (full-frame mode: DISPLAY height over 300) the
    // game flips between two buffers every field but uploads a new picture only every other field, so a buffer can
    // come round again still holding what we drew; drawing over it again darkened the dimmed movie and thickened
    // every translucent line on alternate fields (the user saw the movie "flickering like crazy" behind the menu).
    // So in that mode we draw into a buffer only if the game has written to it since we last did (g_gameWrote,
    // filled by noteGameWrites). Both functions still run every field: they read the keys and the mouse.
    { static std::vector<uint8_t> menu, crosshair; menu.clear(); crosshair.clear();
      const bool fullFrame = ((r.display2 >> 44) & 0x7FFu) + 1u > 300u;
      const uint32_t fbp = static_cast<uint32_t>(r.dispfb2 & 0x1FFu), pages = fullFrame ? 0x8Cu : 0x46u;
      bool wrote = false;
      for (uint32_t page = fbp; page < fbp + pages && page < 512u; ++page) wrote |= g_gameWrote[page].exchange(0, std::memory_order_relaxed) != 0;
      v.shown = fbp; v.fresh = wrote ? 1u : 0u; // for the recorder
      const bool haveMenu = tc3QuickMenuPacket(r.dispfb2, r.display2, menu), haveCrosshair = tc3CrosshairPacket(r.dispfb2, r.display2, crosshair);
      // The effects pass (tc3_effects.cpp) goes first, under the menu and the crosshair. Its scratch space is the
      // game's depth buffer: with the early kick the other frame buffer already holds the next frame when a field
      // is sent (the first trial drew its scratch copies there and they showed on screen), but the depth buffer is
      // finished with until the frame after that clears it.
      static std::vector<uint8_t> effects; effects.clear();
      if (!fullFrame && tc3BloomPacket(r.dispfb2, r.display2, g_gameZbp.load(std::memory_order_relaxed), effects)) append(kSubmit, effects.data(), static_cast<uint32_t>(effects.size()));
      if (wrote || !fullFrame) {
          if (haveMenu) append(kSubmit, menu.data(), static_cast<uint32_t>(menu.size()));
          if (haveCrosshair) append(kSubmit, crosshair.data(), static_cast<uint32_t>(crosshair.size()));
      } }
    append(kVSync, &v, sizeof(v));
    g_fieldsQueued.fetch_add(1, std::memory_order_relaxed);
    flushLocked(lock);
}
}

// TC3_GS_CHILD_WINDOW=1 (trial, 2026-11-16): the renderer draws into a child window of its own that covers the game
// window's client area, not into the game window itself. The game window is raylib's and carries an OpenGL pixel
// format; a Vulkan swap chain on such a window is shown by Windows as a composed copy ("Composed: Copy with GPU
// GDI" in PresentMon), and with the NVIDIA driver's "Prefer layered on DXGI Swapchain" the driver crashed making
// it. The child has no pixel format. It passes every mouse message through to the game window (HTTRANSPARENT), so
// input, the cursor and the foreground window stay as they were; it follows the game window's size from the
// window thread, and the renderer thread sees that size change as it saw the game window's.
namespace {
HWND g_gameWindow = nullptr;
LRESULT CALLBACK pictureWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCHITTEST) return HTTRANSPARENT;
    if (message == WM_ERASEBKGND) return 1;
    return DefWindowProcW(window, message, wParam, lParam);
}
}

// Called from the window thread's loop every pass; only the first call with a window does anything (and, with a
// child window, every sixteenth pass checks its size).
void tc3GsPcsx2SetWindow(void* window) {
    if (!window) return;
    if (g_window) {
        static unsigned pass = 0;
        if (g_gameWindow && (++pass & 15u) == 0u) {
            RECT outer{}, inner{};
            if (GetClientRect(g_gameWindow, &outer) && GetClientRect(g_window, &inner) && outer.right > 0 && outer.bottom > 0 &&
                (outer.right != inner.right || outer.bottom != inner.bottom))
                SetWindowPos(g_window, nullptr, 0, 0, outer.right, outer.bottom, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
        return;
    }
    HWND target = static_cast<HWND>(window);
    if (const char* v = std::getenv("TC3_GS_CHILD_WINDOW"); v && v[0] == '1') {
        WNDCLASSW cls{};
        cls.lpfnWndProc = pictureWindowProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"TC3Picture";
        RegisterClassW(&cls);
        RECT outer{};
        GetClientRect(target, &outer);
        if (HWND child = CreateWindowExW(WS_EX_NOPARENTNOTIFY, cls.lpszClassName, L"", WS_CHILD | WS_VISIBLE, 0, 0, outer.right, outer.bottom,
                                         target, nullptr, cls.hInstance, nullptr)) {
            g_gameWindow = target;
            target = child;
            std::fprintf(stderr, "[gs-pcsx2] drawing into a child window, %ldx%ld\n", outer.right, outer.bottom);
        } else
            std::fprintf(stderr, "[gs-pcsx2] child window not made (error %lu): drawing into the game window\n", GetLastError());
        std::fflush(stderr);
    }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_window = target;
    }
    g_toWorker.notify_all();
}

bool tc3GsPcsx2Failed() { return g_mode.load(std::memory_order_relaxed) == 2 && !g_dir.empty(); }

void tc3GsPcsx2Shutdown() {
    if (!g_worker.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_stop = true;
    }
    g_toWorker.notify_all();
    g_toProducer.notify_all();
    g_worker.join();
}

// The Quick Menu's resolution option (tc3_quick_menu.cpp): the renderer thread restarts itself at this scale.
void tc3GsPcsx2SetScale(int scale) { if (scale >= 1 && scale <= 8) g_scaleWanted.store(scale, std::memory_order_relaxed); }
int tc3GsPcsx2Scale() { return g_scaleNow.load(std::memory_order_relaxed); }
void tc3GsPcsx2SetSync(bool on) { g_syncWanted.store(on ? 1 : 0, std::memory_order_relaxed); }
void tc3GsPcsx2SetStretch(bool stretch) { g_stretchWanted.store(stretch ? 1 : 0, std::memory_order_relaxed); }
