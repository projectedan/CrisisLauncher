#ifndef PS2_SYSCALLS_H
#define PS2_SYSCALLS_H

#include "ps2_runtime.h"
#include "ps2_call_list.h"
#include "ps2_host_api.h" // [cz-recomp] exported to the game code DLL (PS2X_SPLIT_GAME)
#include <mutex>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

std::string translatePs2Path(const char *ps2Path);

namespace ps2_syscalls
{
#define PS2_DECLARE_SYSCALL(name) PS2_HOST_API void name(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    PS2_SYSCALL_LIST(PS2_DECLARE_SYSCALL)
#undef PS2_DECLARE_SYSCALL

    PS2_HOST_API void iDeleteSema(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    PS2_HOST_API void EnableIntcHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    PS2_HOST_API void DisableIntcHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    PS2_HOST_API void EnableDmacHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    PS2_HOST_API void DisableDmacHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);

    bool dispatchNumericSyscall(uint32_t syscallNumber, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    void dispatchDmacHandlersForCause(uint8_t *rdram, PS2Runtime *runtime, uint32_t cause);
    void initializeGuestKernelState(uint8_t *rdram, PS2Runtime *runtime);
    PS2_HOST_API void TODO(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t encodedSyscallId);
    uint64_t GetCurrentVSyncTick(PS2Runtime *runtime);
    void WaitVSyncTick(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, int fixedResult = -1);
}

#endif // PS2_SYSCALLS_H

