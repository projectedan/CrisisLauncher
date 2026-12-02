#pragma once
// [tc2-recomp] A sleep that ends at a precise moment or when signalled (src/lib/Kernel/tc2_hires_wait.cpp).
#include <chrono>

struct Tc2HiResWait;
// nullptr: not available here (the caller waits as before)
Tc2HiResWait *tc2HiResWaitCreate();
// ends a sleep now in progress, or the next one to start (auto-reset)
void tc2HiResWaitSignal(Tc2HiResWait *wait);
// sleeps until `until` or a signal; true = woken by the signal
bool tc2HiResWaitUntil(Tc2HiResWait *wait, std::chrono::steady_clock::time_point until);
