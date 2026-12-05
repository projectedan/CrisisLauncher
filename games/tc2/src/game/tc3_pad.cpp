// Game controllers. Two ways in, both read on a thread of their own so that the game never waits on a device:
//   SDL 3 (SDL3.dll, which ships beside the PCSX2 renderer the port uses, so nothing extra is carried): every kind
//   of pad, and the gyroscope of those that have one (Switch Pro, DualShock 4, DualSense). Loaded at run time; its
//   functions are declared here as in SDL 3.4's SDL_gamepad.h, SDL_init.h, SDL_hints.h and SDL_sensor.h.
//   XInput (part of Windows): the fallback when SDL3.dll is missing or shows no pad. Xbox-style pads only, no gyro.
//   XInputGetState on an empty slot is slow, so empty slots are only tried once a second.
// The first connected controller is used. The gyroscope's turning is added up here, at the rate the pad is read
// (every 4 ms), into two angles; turning slower than 0.02 rad/s is taken for the sensor's drift and left out.
//   TC3_PAD_TEST=<t>:<lx>:<ly>:<buttons hex>[:<yaw rad/s>:<pitch rad/s>],...
//                         test: a scripted controller instead; each entry holds from <t> seconds after the first
//                         read (sticks -1..1, up positive; with the two rates it has a gyroscope)
//   TC3_PAD_SDL=0         do not use SDL
#define NOMINMAX
#include <windows.h>
#include <xinput.h>
#include "tc3_pad.h"
#include "tc3_settings.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
struct Step { double t; float lx, ly; unsigned buttons; float yaw, pitch; bool gyro; };
std::vector<Step> g_script;
std::once_flag g_started;
std::mutex g_mutex;
Tc3Pad g_pad;                                                // the latest reading
bool g_have = false;

// Diagnostic (2026-11-24, Time Crisis II, the user: the gyro aim at times goes "swimmy", "as if the gyro is inferring
// its aim from fewer samples"): with TC3_AIM_TRACE=1 every pass of the reader keeps a record here (the last 8 s),
// and tc3_guncon.cpp's F7 writes the last 5 s beside its aim file (tc3PadWriteGyroHistory).
struct GyroSample { double t; float dtMs; bool sensed, repeated; float rate[3]; };
std::mutex g_historyMutex;
std::vector<GyroSample> g_history(4096);
size_t g_historyNext = 0;
const Clock::time_point g_traceStart = Clock::now();

// ---- SDL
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
    bool (*GamepadHasSensor)(void*, int) = nullptr;
    bool (*SetGamepadSensorEnabled)(void*, int, bool) = nullptr;
    bool (*GetGamepadSensorData)(void*, int, float*, int) = nullptr;
    const char* (*GetGamepadName)(void*) = nullptr;
} sdl;
constexpr int kSensorGyro = 2;                               // SDL_SENSOR_GYRO
bool loadSdl() {
    if (const char* v = std::getenv("TC3_PAD_SDL"); v && v[0] == '0') return false;
    HMODULE dll = nullptr;
    if (const char* dir = std::getenv("TC3_GS_PCSX2")) dll = LoadLibraryExA((std::string(dir) + "\\SDL3.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!dll) dll = LoadLibraryA("SDL3.dll");
    if (!dll) return false;
    bool ok = true;
#define TC3_SDL(field, name) sdl.field = reinterpret_cast<decltype(sdl.field)>(GetProcAddress(dll, name)); ok = ok && sdl.field != nullptr;
    TC3_SDL(Init, "SDL_Init") TC3_SDL(SetHint, "SDL_SetHint") TC3_SDL(GetGamepads, "SDL_GetGamepads") TC3_SDL(free, "SDL_free")
    TC3_SDL(OpenGamepad, "SDL_OpenGamepad") TC3_SDL(CloseGamepad, "SDL_CloseGamepad") TC3_SDL(GamepadConnected, "SDL_GamepadConnected")
    TC3_SDL(UpdateGamepads, "SDL_UpdateGamepads") TC3_SDL(GetGamepadAxis, "SDL_GetGamepadAxis") TC3_SDL(GetGamepadButton, "SDL_GetGamepadButton")
    TC3_SDL(GamepadHasSensor, "SDL_GamepadHasSensor") TC3_SDL(SetGamepadSensorEnabled, "SDL_SetGamepadSensorEnabled")
    TC3_SDL(GetGamepadSensorData, "SDL_GetGamepadSensorData") TC3_SDL(GetGamepadName, "SDL_GetGamepadName")
#undef TC3_SDL
    return ok;
}

// ---- XInput
using GetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
GetState g_xinput = nullptr;
float axis(int value) { return std::clamp(static_cast<float>(value) / 32767.0f, -1.0f, 1.0f); }
bool readXInput(int& slot, Clock::time_point& looked, Tc3Pad& pad) {
    if (!g_xinput) return false;
    XINPUT_STATE state{};
    if (slot < 0) {
        const auto now = Clock::now();
        if (now - looked < std::chrono::seconds(1)) return false;
        looked = now;
        for (DWORD i = 0; i < 4 && slot < 0; ++i) if (g_xinput(i, &state) == ERROR_SUCCESS) slot = static_cast<int>(i);
        if (slot < 0) return false;
        std::fprintf(stderr, "[pad] controller connected (XInput slot %d)\n", slot); std::fflush(stderr);
    } else if (g_xinput(static_cast<DWORD>(slot), &state) != ERROR_SUCCESS) {
        slot = -1;
        std::fprintf(stderr, "[pad] controller gone\n"); std::fflush(stderr);
        return false;
    }
    pad = Tc3Pad{};
    pad.lx = axis(state.Gamepad.sThumbLX); pad.ly = axis(state.Gamepad.sThumbLY);
    pad.rx = axis(state.Gamepad.sThumbRX); pad.ry = axis(state.Gamepad.sThumbRY);
    pad.buttons = static_cast<uint16_t>(state.Gamepad.wButtons & ~(kPadLT | kPadRT));
    if (state.Gamepad.bLeftTrigger > 76) pad.buttons |= kPadLT;
    if (state.Gamepad.bRightTrigger > 76) pad.buttons |= kPadRT;
    return true;
}

// GYRO HOLD (GitHub issue 5, a DualShock held upright in one hand like a spray can): which of the controller's own
// turning rates aim. SDL's axes for a controller: x to its right, y out of its face (up, held flat), z towards the
// player; `aboutX`, `aboutY`, `aboutZ` are rad/s about them by the right-hand rule. Held flat, about x is pitch
// (nose up) and about y is yaw (to the left).
//   Upright in the right hand, its right end points up: x is the world's up, so a turn to the left is about x.
//   Its face then looks somewhere between the player's left (rolled over from flat) and the player (the issue's
//   picture), by an angle t: the world's side-to-side axis is -cos(t) y + sin(t) z. Nose up is taken as -y + z,
//   which is right for every t between the two (1 to 1.4 times the turn), at the price of a twist about the line
//   of aim leaking in as up or down away from 45 degrees.
//   Upright in the left hand, its left end up: the mirror of that (-x, and y - z).
// Worked out on paper; the directions are to be checked with a controller in the hand.
void heldRates(float aboutX, float aboutY, float aboutZ, float& yawRate, float& pitchRate) {
    const int hold = tc3Settings().padGyroHold.load(std::memory_order_relaxed);
    if (hold == 1) { yawRate = aboutX; pitchRate = -aboutY + aboutZ; }
    else if (hold == 2) { yawRate = -aboutX; pitchRate = aboutY - aboutZ; }
    else { yawRate = aboutY; pitchRate = aboutX; }
}
void reader() {
    const bool haveSdl = loadSdl() && (sdl.SetHint("SDL_JOYSTICK_THREAD", "1"), sdl.Init(0x00002000u));   // SDL_INIT_GAMEPAD
    std::fprintf(stderr, "[pad] %s\n", haveSdl ? "SDL 3 for controllers" : "SDL 3 not available: XInput only, no gyro"); std::fflush(stderr);
    for (const char* name : {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"}) {
        if (HMODULE dll = LoadLibraryA(name)) { g_xinput = reinterpret_cast<GetState>(GetProcAddress(dll, "XInputGetState")); if (g_xinput) break; }
    }
    void* opened = nullptr;
    bool gyro = false;
    double yaw = 0, pitch = 0;
    auto looked = Clock::time_point{}, xLooked = Clock::time_point{}, before = Clock::now();
    int slot = -1;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
        const auto now = Clock::now();
        const double dt = std::fmin(std::chrono::duration<double>(now - before).count(), 0.05);
        before = now;
        Tc3Pad pad{};
        bool have = false;
        if (haveSdl) {
            sdl.UpdateGamepads();
            if (opened && !sdl.GamepadConnected(opened)) {
                sdl.CloseGamepad(opened); opened = nullptr;
                std::fprintf(stderr, "[pad] controller gone\n"); std::fflush(stderr);
            }
            if (!opened && now - looked >= std::chrono::seconds(1)) {
                looked = now;
                int count = 0;
                if (uint32_t* ids = sdl.GetGamepads(&count)) {
                    if (count > 0) opened = sdl.OpenGamepad(ids[0]);
                    sdl.free(ids);
                }
                if (opened) {
                    gyro = sdl.GamepadHasSensor(opened, kSensorGyro) && sdl.SetGamepadSensorEnabled(opened, kSensorGyro, true);
                    yaw = pitch = 0;
                    const char* name = sdl.GetGamepadName(opened);
                    std::fprintf(stderr, "[pad] controller connected: %s%s\n", name ? name : "?", gyro ? ", with a gyroscope" : ""); std::fflush(stderr);
                }
            }
            if (opened) {
                have = true;
                pad.lx = axis(sdl.GetGamepadAxis(opened, 0)); pad.ly = -axis(sdl.GetGamepadAxis(opened, 1));   // SDL's sticks are down positive
                pad.rx = axis(sdl.GetGamepadAxis(opened, 2)); pad.ry = -axis(sdl.GetGamepadAxis(opened, 3));
                static const struct { int button; uint16_t bit; } kMap[] = {{0, kPadA}, {1, kPadB}, {2, kPadX}, {3, kPadY}, {4, kPadBack}, {6, kPadStart},
                    {7, kPadL3}, {8, kPadR3}, {9, kPadLB}, {10, kPadRB}, {11, kPadUp}, {12, kPadDown}, {13, kPadLeft}, {14, kPadRight}};
                for (const auto& m : kMap) if (sdl.GetGamepadButton(opened, m.button)) pad.buttons |= m.bit;
                if (sdl.GetGamepadAxis(opened, 4) > 9830) pad.buttons |= kPadLT;
                if (sdl.GetGamepadAxis(opened, 5) > 9830) pad.buttons |= kPadRT;
                float rate[3] = {};
                const bool sensed = gyro && sdl.GetGamepadSensorData(opened, kSensorGyro, rate, 3);
                if (sensed) {    // rad/s about x (pitch), y (yaw), z (roll)
                    float yawRate = 0, pitchRate = 0;
                    heldRates(rate[0], rate[1], rate[2], yawRate, pitchRate);
                    if (std::fabs(yawRate) > 0.02f) yaw += yawRate * dt;
                    if (std::fabs(pitchRate) > 0.02f) pitch += pitchRate * dt;
                }
                // Diagnostic (TC3_AIM_TRACE=1, with tc3_guncon.cpp's aim trace): once a second, how many gyroscope
                // readings came, how many were all zero (a sensor that stopped), the largest turn rate, and whether a
                // reading repeated the one before (data not refreshed).
                static const bool trace = [] { const char* e = std::getenv("TC3_AIM_TRACE"); return e && e[0] == '1'; }();
                if (trace && gyro) {
                    static auto second = now;
                    static int reads = 0, failed = 0, zero = 0, same = 0, passes = 0;
                    static float largest = 0, last[3] = {};
                    static double longestGap = 0;   // [tc2-recomp] the reader's own pace: passes a second, longest gap
                    static auto lastPass = now;     // the real gap (dt above is capped at 50 ms)
                    const double gapMs = std::chrono::duration<double, std::milli>(now - lastPass).count();
                    lastPass = now;
                    ++passes;
                    longestGap = std::max(longestGap, gapMs);
                    bool repeated = false;
                    if (sensed) {
                        ++reads;
                        if (rate[0] == 0.0f && rate[1] == 0.0f && rate[2] == 0.0f) ++zero;
                        else if (rate[0] == last[0] && rate[1] == last[1] && rate[2] == last[2]) { ++same; repeated = true; }
                        largest = std::max(largest, std::max(std::fabs(rate[0]), std::fabs(rate[1])));
                        last[0] = rate[0]; last[1] = rate[1]; last[2] = rate[2];
                    } else ++failed;
                    {
                        std::lock_guard<std::mutex> lock(g_historyMutex);
                        g_history[g_historyNext++ % g_history.size()] = GyroSample{
                            std::chrono::duration<double>(now - g_traceStart).count(), static_cast<float>(gapMs), sensed, repeated,
                            {rate[0], rate[1], rate[2]}};
                    }
                    if (now - second >= std::chrono::seconds(1)) {
                        std::fprintf(stderr, "[pad-trace] gyro: %d readings, %d failed, %d all zero, %d repeated, fastest %.1f deg/s; "
                                             "reader %d passes, longest gap %.1f ms\n",
                                     reads, failed, zero, same, largest * 57.2958f, passes, longestGap);
                        second = now; reads = failed = zero = same = passes = 0; largest = 0; longestGap = 0;
                    }
                }
                pad.gyro = gyro; pad.yaw = yaw; pad.pitch = pitch;
            }
        }
        if (!have) have = readXInput(slot, xLooked, pad);
        std::lock_guard<std::mutex> lock(g_mutex);
        g_pad = pad; g_have = have;
    }
}
void start() {
    if (const char* v = std::getenv("TC3_PAD_TEST")) {
        for (;;) {
            Step s{}; int used = 0;
            const int got = std::sscanf(v, "%lf:%f:%f:%x%n:%f:%f%n", &s.t, &s.lx, &s.ly, &s.buttons, &used, &s.yaw, &s.pitch, &used);
            if (got < 4) break;
            s.gyro = got == 6;
            g_script.push_back(s); v += used;
            if (*v == ',' || *v == '|') ++v; else break;
        }
        if (!g_script.empty()) { std::fprintf(stderr, "[pad] scripted controller, %zu steps\n", g_script.size()); return; }
    }
    std::thread(reader).detach();
}
}

bool tc3PadScripted() { std::call_once(g_started, start); return !g_script.empty(); }

void tc3PadWriteGyroHistory(const char* file, double seconds) {
    std::vector<GyroSample> last;
    {
        std::lock_guard<std::mutex> lock(g_historyMutex);
        const size_t have = std::min(g_historyNext, g_history.size());
        if (have == 0) return;
        const double newest = g_history[(g_historyNext - 1) % g_history.size()].t;
        for (size_t i = g_historyNext - have; i < g_historyNext; ++i) {
            const GyroSample& s = g_history[i % g_history.size()];
            if (newest - s.t <= seconds) last.push_back(s);
        }
    }
    std::FILE* f = std::fopen(file, "w");
    if (!f) return;
    std::fprintf(f, "# every pass of the controller reader in the %.0f s before F7: t (s since start), gap since the pass before (ms), "
                    "read ok, same reading as the pass before, gyro rate x y z (deg/s; x pitch, y yaw)\n", seconds);
    for (const GyroSample& s : last)
        std::fprintf(f, "%10.4f %6.2f %d %d %+9.3f %+9.3f %+9.3f\n", s.t, s.dtMs, s.sensed ? 1 : 0, s.repeated ? 1 : 0,
                     s.rate[0] * 57.2958f, s.rate[1] * 57.2958f, s.rate[2] * 57.2958f);
    std::fclose(f);
}

bool tc3PadRead(Tc3Pad& pad) {
    std::call_once(g_started, start);
    if (!g_script.empty()) {
        static const auto t0 = Clock::now();
        const double t = std::chrono::duration<double>(Clock::now() - t0).count();
        pad = Tc3Pad{};
        for (size_t i = 0; i < g_script.size(); ++i) {
            const Step& s = g_script[i];
            if (t < s.t) break;
            pad.lx = s.lx; pad.ly = s.ly; pad.buttons = static_cast<uint16_t>(s.buttons);
            const double until = i + 1 < g_script.size() ? std::fmin(t, g_script[i + 1].t) : t;
            // the script's two rates are the controller's own (about its y, about its x): GYRO HOLD turns them too
            float yawRate = 0, pitchRate = 0;
            heldRates(s.pitch, s.yaw, 0.0f, yawRate, pitchRate);
            pad.gyro = pad.gyro || s.gyro; pad.yaw += yawRate * (until - s.t); pad.pitch += pitchRate * (until - s.t);
        }
        return true;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    pad = g_pad;
    return g_have;
}
