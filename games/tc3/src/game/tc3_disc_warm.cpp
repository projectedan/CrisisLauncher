// The disc's files read once into Windows' file cache, in the background, from the moment the game opens them
// (2026-11-28).
// The IOP's disc reads run on the game thread and read the host file directly (ps2xIOP iop_cdvd.cpp ->
// PS2IopHostAdapter::readHostFile: a seek and an fread). A part of the file Windows has not cached is fetched from
// the drive there and then, and the game thread waits for it: in play that showed as single frames of 20 ms with the
// thread blocked for 14 of them (a profiling session's samples all inside the read), nine of them in one 23-minute
// session, at scene changes. Here every large file the game opens is read through once by a thread of its own, at
// Windows' background priority (which also puts its disc requests behind everyone else's, the game's own reads
// included) and thrown away: what stays is the file in the system's cache, which Windows gives up again whenever
// memory is wanted elsewhere. After that a read on the game thread is a copy from memory.
//   TC3_DISC_WARM=0   off
// One line on stderr when a file is done: its size and how long it took.
#if defined(_WIN32)
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

// ps2_iop_host.cpp: called when a host file has been opened for the IOP
extern void (*g_tc3HostFileOpened)(const wchar_t *path, uint64_t size);

namespace
{
    constexpr uint64_t kSmallest = 32ull << 20; // files under 32 MB are not worth a thread (the IOP modules, the executable)
    std::atomic<bool> g_quit{false};

    void warm(std::wstring path, uint64_t size)
    {
        // background mode: lowest processor priority and very low priority for this thread's disc requests
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
        const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                        OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return;
        const auto begin = std::chrono::steady_clock::now();
        std::vector<uint8_t> buffer(1u << 20);
        uint64_t total = 0;
        for (DWORD got = 0; !g_quit.load(std::memory_order_relaxed) && ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr) && got != 0;)
            total += got;
        CloseHandle(file);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        const size_t slash = path.find_last_of(L"\\/");
        std::fprintf(stderr, "[tc3:disc-warm] %ls: %.0f of %.0f MB read into the file cache in %.1f s (%.0f MB/s)\n",
                     path.c_str() + (slash == std::wstring::npos ? 0 : slash + 1), total / 1048576.0, size / 1048576.0, seconds,
                     seconds > 0 ? total / 1048576.0 / seconds : 0.0);
    }

    void opened(const wchar_t *path, uint64_t size)
    {
        static const bool on = [] { const char *v = std::getenv("TC3_DISC_WARM"); return !(v && v[0] == '0'); }();
        if (!on || !path || size < kSmallest)
            return;
        static std::mutex mutex;
        static std::set<std::wstring> seen;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!seen.insert(path).second)
                return; // already warmed, or being warmed
        }
        std::thread(warm, std::wstring(path), size).detach();
    }

    struct Register
    {
        Register() { g_tc3HostFileOpened = &opened; }
        ~Register() { g_quit = true; }
    } g_register;
}
#endif
