#pragma once

// [cz-recomp] 2026-11-26: the game code DLL's view of ps2xRuntime/include/ps2_stubs.h: the same stub list
// (ps2_call_list.h, shared), each one imported from the runtime's executable (ps2_host_api.h).

#include <cstdint>
#include "ps2_call_list.h"
#include "ps2_host_api.h"

struct R5900Context;
class PS2Runtime;

namespace ps2_stubs
{
#define PS2_DECLARE_STUB(name) PS2_HOST_API void name(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    PS2_STUB_LIST(PS2_DECLARE_STUB)
#undef PS2_DECLARE_STUB
    PS2_HOST_API void TODO(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    PS2_HOST_API void TODO_NAMED(const char *name, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
}
