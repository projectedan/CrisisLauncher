#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <xinput.h>
#include "pad.h"
#include <chrono>
#include <cstdint>

namespace {
using Clock = std::chrono::steady_clock;
// SDL 3, loaded at run time; declared as in SDL 3.4's SDL_gamepad.h, SDL_init.h and SDL_hints.h.
struct Sdl {
    bool (*Init)(uint32_t) = nullptr;
    bool (*SetHint)(const char*, const char*) = nullptr;
    uint32_t* (*GetGamepads)(int*) = nullptr;
    void (*free)(void*) = nullptr;
    void* (*OpenGamepad)(uint32_t) = nullptr;
    void (*CloseGamepad)(void*) = nullptr;
    bool (*GamepadConnected)(void*) = nullptr;
    void (*UpdateGamepads)() = nullptr;
    int16_t (*GetGamepadAxis)(void*, int) = nullptr;
    bool (*GetGamepadButton)(void*, int) = nullptr;
    const char* (*GetGamepadName)(void*) = nullptr;
} sdl;
bool loadSdl() {
    wchar_t path[MAX_PATH]; GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring dir(path); dir.erase(dir.find_last_of(L'\\') + 1);
    HMODULE dll = LoadLibraryExW((dir + L"SDL3.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!dll) return false;
    bool ok = true;
#define PAD_SDL(field, name) sdl.field = reinterpret_cast<decltype(sdl.field)>(GetProcAddress(dll, name)); ok = ok && sdl.field != nullptr;
    PAD_SDL(Init, "SDL_Init") PAD_SDL(SetHint, "SDL_SetHint") PAD_SDL(GetGamepads, "SDL_GetGamepads") PAD_SDL(free, "SDL_free")
    PAD_SDL(OpenGamepad, "SDL_OpenGamepad") PAD_SDL(CloseGamepad, "SDL_CloseGamepad") PAD_SDL(GamepadConnected, "SDL_GamepadConnected")
    PAD_SDL(UpdateGamepads, "SDL_UpdateGamepads") PAD_SDL(GetGamepadAxis, "SDL_GetGamepadAxis") PAD_SDL(GetGamepadButton, "SDL_GetGamepadButton")
    PAD_SDL(GetGamepadName, "SDL_GetGamepadName")
#undef PAD_SDL
    return ok && (sdl.SetHint("SDL_JOYSTICK_THREAD", "1"), sdl.Init(0x00002000u));   // SDL_INIT_GAMEPAD
}
using GetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
GetState loadXInput() {
    for (const char* name : {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"})
        if (HMODULE dll = LoadLibraryA(name))
            if (auto f = reinterpret_cast<GetState>(GetProcAddress(dll, "XInputGetState"))) return f;
    return nullptr;
}
unsigned stick(int x, int y) {      // SDL's and XInput's range, up positive
    unsigned b = 0;
    if (y > 16000) b |= kPadUp; if (y < -16000) b |= kPadDown;
    if (x < -16000) b |= kPadLeft; if (x > 16000) b |= kPadRight;
    return b;
}
}

unsigned padHeld(std::string* name) {
    static const bool haveSdl = loadSdl();
    static const GetState xinput = loadXInput();
    static void* opened = nullptr;
    static auto looked = Clock::time_point{}, xLooked = Clock::time_point{};
    static int slot = -1;
    const auto now = Clock::now();
    if (name) name->clear();
    if (haveSdl) {
        sdl.UpdateGamepads();
        if (opened && !sdl.GamepadConnected(opened)) { sdl.CloseGamepad(opened); opened = nullptr; }
        if (!opened && now - looked >= std::chrono::seconds(1)) {
            looked = now;
            int count = 0;
            if (uint32_t* ids = sdl.GetGamepads(&count)) {
                if (count > 0) opened = sdl.OpenGamepad(ids[0]);
                sdl.free(ids);
            }
        }
        if (opened) {
            // SDL_GamepadButton: south 0, east 1, start 6, left shoulder 9, right shoulder 10, d-pad up 11, down 12,
            // left 13, right 14. SDL's stick axis grows downwards.
            static const struct { int sdl; unsigned bit; } map[] = {{0, kPadA}, {1, kPadB}, {6, kPadStart}, {9, kPadLB}, {10, kPadRB},
                                                                    {11, kPadUp}, {12, kPadDown}, {13, kPadLeft}, {14, kPadRight}};
            unsigned b = stick(sdl.GetGamepadAxis(opened, 0), -sdl.GetGamepadAxis(opened, 1));
            for (const auto& m : map) if (sdl.GetGamepadButton(opened, m.sdl)) b |= m.bit;
            if (name) { const char* n = sdl.GetGamepadName(opened); *name = std::string(n ? n : "controller") + " (SDL)"; }
            return b;
        }
    }
    if (!xinput) return 0;
    XINPUT_STATE state{};
    if (slot < 0) {                                          // an empty slot is slow to ask: once a second
        if (now - xLooked < std::chrono::seconds(1)) return 0;
        xLooked = now;
        for (DWORD i = 0; i < 4 && slot < 0; ++i) if (xinput(i, &state) == ERROR_SUCCESS) slot = static_cast<int>(i);
        if (slot < 0) return 0;
    } else if (xinput(static_cast<DWORD>(slot), &state) != ERROR_SUCCESS) { slot = -1; return 0; }
    const WORD w = state.Gamepad.wButtons;
    unsigned b = stick(state.Gamepad.sThumbLX, state.Gamepad.sThumbLY);
    if (w & XINPUT_GAMEPAD_DPAD_UP) b |= kPadUp; if (w & XINPUT_GAMEPAD_DPAD_DOWN) b |= kPadDown;
    if (w & XINPUT_GAMEPAD_DPAD_LEFT) b |= kPadLeft; if (w & XINPUT_GAMEPAD_DPAD_RIGHT) b |= kPadRight;
    if (w & XINPUT_GAMEPAD_A) b |= kPadA; if (w & XINPUT_GAMEPAD_B) b |= kPadB;
    if (w & XINPUT_GAMEPAD_LEFT_SHOULDER) b |= kPadLB; if (w & XINPUT_GAMEPAD_RIGHT_SHOULDER) b |= kPadRB;
    if (w & XINPUT_GAMEPAD_START) b |= kPadStart;
    if (name) *name = "Xbox-style controller (XInput)";
    return b;
}
