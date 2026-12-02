// [tc2-recomp] 2026-11-18: a sleep that ends at a precise moment or when signalled, for EeScheduler::waitForEvent's
// precise wait (TC3_PRECISE_WAIT). That wait slept on a condition variable until 2 ms before the deadline (its wakes
// were 1-2 ms late) and spun the rest: about 1.5 ms of a core every frame (9% of the game's thread, 2026-11-18
// profile). On Windows this uses a high-resolution waitable timer (Windows 10 1803 and later) and an event that
// EeScheduler sets wherever it notifies its condition variable, so an event still ends the sleep at once.
// Kept apart from EeScheduler.cpp so <windows.h> stays out of it (its min / max macros).
// nullptr from tc2HiResWaitCreate (no such timer, other systems, TC2_HIRES_WAIT=0): the wait works as before.
#include "runtime/tc2_hires_wait.h"

#include <cstdlib>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

struct Tc2HiResWait
{
    HANDLE timer = nullptr;
    HANDLE signal = nullptr;
};

Tc2HiResWait *tc2HiResWaitCreate()
{
    if (const char *v = std::getenv("TC2_HIRES_WAIT"); v && v[0] == '0')
        return nullptr;
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer)
        return nullptr;
    HANDLE signal = CreateEventW(nullptr, FALSE, FALSE, nullptr); // auto-reset
    if (!signal)
    {
        CloseHandle(timer);
        return nullptr;
    }
    return new Tc2HiResWait{timer, signal};
}

void tc2HiResWaitSignal(Tc2HiResWait *wait)
{
    if (wait)
        SetEvent(wait->signal);
}

bool tc2HiResWaitUntil(Tc2HiResWait *wait, std::chrono::steady_clock::time_point until)
{
    const auto left = until - std::chrono::steady_clock::now();
    if (left <= std::chrono::steady_clock::duration::zero())
        return false;
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(std::chrono::duration_cast<std::chrono::nanoseconds>(left).count() / 100);
    if (due.QuadPart >= 0)
        due.QuadPart = -1; // relative, in 100 ns
    if (!SetWaitableTimer(wait->timer, &due, 0, nullptr, nullptr, FALSE))
        return false;
    HANDLE handles[2] = {wait->signal, wait->timer};
    const DWORD woke = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
    if (woke == WAIT_OBJECT_0)
    {
        CancelWaitableTimer(wait->timer);
        return true;
    }
    return false;
}

#else

Tc2HiResWait *tc2HiResWaitCreate() { return nullptr; }
void tc2HiResWaitSignal(Tc2HiResWait *) {}
bool tc2HiResWaitUntil(Tc2HiResWait *, std::chrono::steady_clock::time_point) { return false; }

#endif
