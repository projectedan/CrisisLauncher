// Logs written by threads of their own (2026-11-20), so no game thread ever waits for the disk.
//
// stderr has a 64 KB buffer (each `<<` was its own WriteFile, about 25% of the game thread in the opening movie), and
// the display lock's report flushes it every 120 VSyncs on the game thread (tc3_gs_pcsx2.cpp). That flush wrote to
// the log file on the drive the port runs from: usually 0.2 ms, but one report in six took 2.1-2.4 ms, and the frame
// it fell in was late (Time Crisis 3, run "stall1", with a probe; here, run "tc2base": 8 of the attract demo's 9 late
// gameplay frames were the last of a 120-VSync block). Now stderr goes into a pipe (a copy in memory) and a thread writes the pipe to the file
// the launcher gave the game; the buffer and the flushes stay as they were. TC3_LOG_DIRECT=1: as before (A/B).
// Without a log file (no handle) nothing changes. At a normal exit the rest is written before the process ends.
//
// tc3OpenAsyncLog (2026-11-20, for the profiling sessions: run_pcsx2_gs.ps1 -Session): the same for a trace file
// (the frame trace TC3_VIF1_TRACE, the field trace TC3_GS_FIELD_TRACE), so a session that logs every frame does not
// itself cause the stalls it is there to find. At exit each such file is flushed into its pipe and the writer is
// given time to empty it; the FILE stays open (another thread may still write a last line), so nothing is closed
// under a writer. TC3_LOG_DIRECT=1: plain files.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace
{
    bool logDirect()
    {
        const char *direct = std::getenv("TC3_LOG_DIRECT");
        return direct && direct[0] == '1';
    }

    // A thread that copies everything from `readEnd` to `file` until the pipe's write end is closed. If the file
    // refuses a write it keeps emptying the pipe, so no writer ever waits. `busy` is 1 while it holds data it has
    // not written yet; `done` (if any) is set when it ends.
    void startWriter(HANDLE readEnd, HANDLE file, std::atomic<int> *busy, HANDLE done)
    {
        std::thread([readEnd, file, busy, done] {
            static thread_local char buffer[1u << 16];
            bool broken = false;
            for (;;)
            {
                DWORD got = 0;
                if (!ReadFile(readEnd, buffer, sizeof(buffer), &got, nullptr) || got == 0)
                    break;
                if (busy)
                    busy->store(1);
                for (DWORD at = 0, wrote = 0; at < got && !broken; at += wrote)
                    if (!WriteFile(file, buffer + at, got - at, &wrote, nullptr) || wrote == 0)
                        broken = true;
                if (busy)
                    busy->store(0);
            }
            CloseHandle(readEnd);
            CloseHandle(file);
            if (done)
                SetEvent(done);
        }).detach();
    }

    // ---- stderr
    HANDLE g_writerDone = nullptr;

    void finishLog()
    {
        std::fflush(stderr);
        _close(_fileno(stderr)); // the pipe's only write end: the writer reads what is left, then sees the end
        if (g_writerDone)
            WaitForSingleObject(g_writerDone, 2000);
    }

    struct LogWriter
    {
        LogWriter()
        {
            const HANDLE original = GetStdHandle(STD_ERROR_HANDLE);
            HANDLE file = nullptr; // the writer's own copy: redirecting stderr below closes the original handle
            if (original && original != INVALID_HANDLE_VALUE && !logDirect() &&
                DuplicateHandle(GetCurrentProcess(), original, GetCurrentProcess(), &file, 0, FALSE, DUPLICATE_SAME_ACCESS))
            {
                HANDLE readEnd = nullptr, writeEnd = nullptr;
                bool redirected = false;
                if (CreatePipe(&readEnd, &writeEnd, nullptr, 1u << 20))
                {
                    std::fflush(stderr);
                    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(writeEnd), _O_WRONLY | _O_TEXT);
                    if (fd >= 0 && _dup2(fd, _fileno(stderr)) == 0)
                    {
                        redirected = true;
                        _close(fd); // stderr's descriptor keeps its own copy of the write end
                        SetStdHandle(STD_ERROR_HANDLE, reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stderr))));
                        g_writerDone = CreateEventA(nullptr, TRUE, FALSE, nullptr);
                        startWriter(readEnd, file, nullptr, g_writerDone);
                        std::atexit(finishLog);
                    }
                    else
                    {
                        if (fd >= 0)
                            _close(fd);
                        else
                            CloseHandle(writeEnd);
                        CloseHandle(readEnd);
                    }
                }
                if (!redirected)
                    CloseHandle(file);
            }
            std::setvbuf(stderr, nullptr, _IOFBF, 1u << 16);
        }
    } g_logWriter;

    // ---- trace files (tc3OpenAsyncLog). Constant-initialised, so usable from other files' static initialisers.
    struct AsyncLog
    {
        std::FILE *file;
        HANDLE readEnd;
        std::atomic<int> busy;
    };
    AsyncLog g_asyncLogs[8];
    std::atomic<int> g_asyncCount{0};

    void finishAsyncLogs()
    {
        const int count = g_asyncCount.load();
        for (int i = 0; i < count; ++i)
            if (g_asyncLogs[i].file)
                std::fflush(g_asyncLogs[i].file);
        // Wait (2 s at most) until every pipe is empty and no writer holds unwritten data; checked twice in a row a
        // few ms apart, since a writer that has just taken data from its pipe sets `busy` a moment later.
        for (int quiet = 0, round = 0; quiet < 2 && round < 400; ++round)
        {
            bool idle = true;
            for (int i = 0; i < count; ++i)
            {
                DWORD available = 0;
                if (g_asyncLogs[i].readEnd && PeekNamedPipe(g_asyncLogs[i].readEnd, nullptr, 0, nullptr, &available, nullptr) &&
                    (available != 0 || g_asyncLogs[i].busy.load() != 0))
                    idle = false;
            }
            quiet = idle ? quiet + 1 : 0;
            Sleep(5);
        }
    }
}

// A FILE for writing a trace file whose writes never reach the disk on the caller's thread (see the top of this
// file). nullptr if the file cannot be created. With TC3_LOG_DIRECT=1, or if the pipe cannot be made, a plain file.
// tc3OpenAsyncLogBinary (2026-11-26, Crisis Zone's camera trace): the same without text-mode newline translation.
static std::FILE *openAsyncLog(const char *path, bool binary)
{
    if (!path || !*path)
        return nullptr;
    const char *const mode = binary ? "wb" : "w";
    if (logDirect())
        return std::fopen(path, mode);
    const HANDLE file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return nullptr;
    const int slot = g_asyncCount.load();
    HANDLE readEnd = nullptr, writeEnd = nullptr;
    if (slot >= static_cast<int>(sizeof(g_asyncLogs) / sizeof(g_asyncLogs[0])) || !CreatePipe(&readEnd, &writeEnd, nullptr, 1u << 20))
    {
        CloseHandle(file);
        return std::fopen(path, mode);
    }
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(writeEnd), _O_WRONLY | (binary ? _O_BINARY : _O_TEXT));
    std::FILE *stream = fd >= 0 ? _fdopen(fd, mode) : nullptr;
    if (!stream)
    {
        if (fd >= 0)
            _close(fd);
        else
            CloseHandle(writeEnd);
        CloseHandle(readEnd);
        CloseHandle(file);
        return std::fopen(path, mode);
    }
    std::setvbuf(stream, nullptr, _IOFBF, 1u << 16);
    AsyncLog &log = g_asyncLogs[slot];
    log.file = stream;
    log.readEnd = readEnd;
    log.busy.store(0);
    startWriter(readEnd, file, &log.busy, nullptr);
    if (g_asyncCount.fetch_add(1) == 0)
        std::atexit(finishAsyncLogs);
    return stream;
}
std::FILE *tc3OpenAsyncLog(const char *path) { return openAsyncLog(path, false); }
std::FILE *tc3OpenAsyncLogBinary(const char *path) { return openAsyncLog(path, true); }
#else
#include <cstdio>
std::FILE *tc3OpenAsyncLog(const char *path) { return path && *path ? std::fopen(path, "w") : nullptr; }
std::FILE *tc3OpenAsyncLogBinary(const char *path) { return path && *path ? std::fopen(path, "wb") : nullptr; }
#endif
