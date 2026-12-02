#ifndef PS2_SYSCALLS_H
#define PS2_SYSCALLS_H

// [cz-recomp] 2026-11-26: the game code DLL's view of ps2xRuntime/include/ps2_syscalls.h: the same syscall list
// (ps2_call_list.h, shared), each one imported from the runtime's executable (ps2_host_api.h), plus the other
// functions of that namespace the recompiler can name.

#include <cstdint>
#include "ps2_runtime.h"
#include "ps2_call_list.h"
#include "ps2_host_api.h"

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
    PS2_HOST_API void TODO(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t encodedSyscallId);
}

#endif // PS2_SYSCALLS_H
