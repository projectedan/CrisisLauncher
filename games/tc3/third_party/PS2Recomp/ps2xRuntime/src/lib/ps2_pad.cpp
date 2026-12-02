#include "runtime/ps2_pad.h"
#include "ps2_host_backend.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

// [tc3-recomp] Scripted pad input for test runs, so tools never send keys to the desktop.
// TC3_PAD_SCRIPT="16.0:left;16.4:;17.0:cross;17.4:" holds buttons from each time (seconds since start) until the
// next entry; an empty button list releases. Buttons: up down left right cross circle square triangle start select
// l1 r1 l2 r2 (several joined with '+'). Unset = off.
uint16_t (*g_tc3DiagnosticButtons)()=nullptr;
namespace
{
    const auto g_tc3ProcessStart = std::chrono::steady_clock::now();

    struct Tc3PadStep
    {
        double t;
        uint16_t mask;
    };

    uint16_t tc3ButtonMask(const std::string &name)
    {
        static const struct { const char *n; uint16_t m; } kNames[] = {
            {"left", 0x0080u}, {"down", 0x0040u}, {"right", 0x0020u}, {"up", 0x0010u}, {"start", 0x0008u},
            {"select", 0x0001u}, {"square", 0x8000u}, {"cross", 0x4000u}, {"circle", 0x2000u},
            {"triangle", 0x1000u}, {"r1", 0x0800u}, {"l1", 0x0400u}, {"r2", 0x0200u}, {"l2", 0x0100u}};
        for (const auto &k : kNames)
            if (name == k.n)
                return k.m;
        return 0u;
    }

    const std::vector<Tc3PadStep> &tc3PadScript()
    {
        static const std::vector<Tc3PadStep> steps = []()
        {
            std::vector<Tc3PadStep> out;
            const char *env = std::getenv("TC3_PAD_SCRIPT");
            if (!env)
                return out;
            std::string s(env);
            size_t pos = 0;
            while (pos <= s.size())
            {
                size_t end = s.find(';', pos);
                if (end == std::string::npos)
                    end = s.size();
                const std::string item = s.substr(pos, end - pos);
                const size_t colon = item.find(':');
                if (colon != std::string::npos)
                {
                    Tc3PadStep step{std::atof(item.substr(0, colon).c_str()), 0u};
                    std::string names = item.substr(colon + 1);
                    size_t p = 0;
                    while (p < names.size())
                    {
                        size_t q = names.find('+', p);
                        if (q == std::string::npos)
                            q = names.size();
                        step.mask |= tc3ButtonMask(names.substr(p, q - p));
                        p = q + 1;
                    }
                    out.push_back(step);
                }
                pos = end + 1;
            }
            return out;
        }();
        return steps;
    }

    uint16_t tc3ScriptedButtons()
    {
        if(g_tc3DiagnosticButtons) return g_tc3DiagnosticButtons();
        const auto &steps = tc3PadScript();
        if (steps.empty())
            return 0u;
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_tc3ProcessStart).count();
        uint16_t mask = 0u;
        for (const auto &step : steps)
        {
            if (step.t > now)
                break;
            mask = step.mask;
        }
        return mask;
    }
}

namespace
{
    constexpr uint8_t kPadAnalogMarker = 0x73;
    constexpr uint8_t kPadStickCenter = 0x80;

    constexpr uint16_t PAD_LEFT = 0x0080u;
    constexpr uint16_t PAD_DOWN = 0x0040u;
    constexpr uint16_t PAD_RIGHT = 0x0020u;
    constexpr uint16_t PAD_UP = 0x0010u;
    constexpr uint16_t PAD_START = 0x0008u;
    constexpr uint16_t PAD_R3 = 0x0004u;
    constexpr uint16_t PAD_L3 = 0x0002u;
    constexpr uint16_t PAD_SELECT = 0x0001u;
    constexpr uint16_t PAD_SQUARE = 0x8000u;
    constexpr uint16_t PAD_CROSS = 0x4000u;
    constexpr uint16_t PAD_CIRCLE = 0x2000u;
    constexpr uint16_t PAD_TRIANGLE = 0x1000u;
    constexpr uint16_t PAD_R1 = 0x0800u;
    constexpr uint16_t PAD_L1 = 0x0400u;
    constexpr uint16_t PAD_R2 = 0x0200u;
    constexpr uint16_t PAD_L2 = 0x0100u;
}

bool PSPadBackend::readState(int port, int slot, uint8_t *data, size_t size)
{
    if (!data || size < 32)
        return false;

    std::memset(data, 0, 32);
    data[0] = 0x01;
    data[1] = kPadAnalogMarker;
    data[2] = 0xFF;
    data[3] = 0xFF;
    data[4] = data[5] = data[6] = data[7] = kPadStickCenter;

    // [cz-recomp] 2026-11-21: the player's controller (host pad, keyboard, TC3_PAD_SCRIPT) is the first port only;
    // the others read as a controller nobody touches. Every port got the same buttons, so a game reading both ports
    // saw each press from two players at once: Crisis Zone's memory card dialog then moved, confirmed or backed out
    // seemingly at random from one scripted press.
    if (port != 0 || slot != 0)
        return true;

    if(g_tc3DiagnosticButtons) {
        const uint16_t buttons=uint16_t(~g_tc3DiagnosticButtons());
        data[2]=uint8_t(buttons);data[3]=uint8_t(buttons>>8);return true;
    }
    // [cz-recomp] 2026-11-25: with the pretend GunCon the player's controller, keyboard and mouse are the gun, so this
    // port reads as a controller nobody touches (TC3_PAD_SCRIPT still applies, for test runs).
    // raylib read the Switch Pro Controller as buttons that flicker every frame with nobody touching it, and Crisis
    // Zone takes any button held on a pad beside a gun as its pedal (FUN_00133D10): with the "hold to take cover"
    // option (its option 0xA2) the player was stuck in cover at the start of a stage.
    // 2026-11-27 (the user): the pretend GunCon is the default; TC3_GUNCON=0 (launch word pad) gives the game's own
    // controller support instead.
    static const bool gunMode = [] { const char *v = std::getenv("TC3_GUNCON"); return !(v && v[0] == '0'); }();
    uint16_t btns = 0xFFFFu;
    constexpr int kGamepad = 0;
    const bool useGamepad = !gunMode && IsGamepadAvailable(kGamepad);
    auto clearBit = [&btns](uint16_t mask)
    { btns &= ~mask; };

    if (useGamepad)
    {
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_LEFT_FACE_UP))
            clearBit(PAD_UP);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_LEFT_FACE_DOWN))
            clearBit(PAD_DOWN);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_LEFT_FACE_LEFT))
            clearBit(PAD_LEFT);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_LEFT_FACE_RIGHT))
            clearBit(PAD_RIGHT);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_RIGHT_FACE_DOWN))
            clearBit(PAD_CROSS);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT))
            clearBit(PAD_CIRCLE);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_RIGHT_FACE_LEFT))
            clearBit(PAD_SQUARE);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_RIGHT_FACE_UP))
            clearBit(PAD_TRIANGLE);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_LEFT_TRIGGER_1))
            clearBit(PAD_L1);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_RIGHT_TRIGGER_1))
            clearBit(PAD_R1);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_LEFT_TRIGGER_2))
            clearBit(PAD_L2);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_RIGHT_TRIGGER_2))
            clearBit(PAD_R2);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_MIDDLE_RIGHT))
            clearBit(PAD_START);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_MIDDLE_LEFT))
            clearBit(PAD_SELECT);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_LEFT_THUMB))
            clearBit(PAD_L3);
        if (IsGamepadButtonDown(kGamepad, GAMEPAD_BUTTON_RIGHT_THUMB))
            clearBit(PAD_R3);

        float lx = GetGamepadAxisMovement(kGamepad, GAMEPAD_AXIS_LEFT_X);
        float ly = GetGamepadAxisMovement(kGamepad, GAMEPAD_AXIS_LEFT_Y);
        float rx = GetGamepadAxisMovement(kGamepad, GAMEPAD_AXIS_RIGHT_X);
        float ry = GetGamepadAxisMovement(kGamepad, GAMEPAD_AXIS_RIGHT_Y);
        data[6] = static_cast<uint8_t>(128 + lx * 127);
        data[7] = static_cast<uint8_t>(128 + ly * 127);
        data[4] = static_cast<uint8_t>(128 + rx * 127);
        data[5] = static_cast<uint8_t>(128 + ry * 127);
    }
    else if (!gunMode)
    {
        if (IsKeyDown(KEY_UP) || IsKeyDown(KEY_W))
            clearBit(PAD_UP);
        if (IsKeyDown(KEY_DOWN) || IsKeyDown(KEY_S))
            clearBit(PAD_DOWN);
        if (IsKeyDown(KEY_LEFT) || IsKeyDown(KEY_A))
            clearBit(PAD_LEFT);
        if (IsKeyDown(KEY_RIGHT) || IsKeyDown(KEY_D))
            clearBit(PAD_RIGHT);
        if (IsKeyDown(KEY_X) || IsKeyDown(KEY_SPACE))
            clearBit(PAD_CROSS);
        if (IsKeyDown(KEY_C) || IsKeyDown(KEY_ESCAPE))
            clearBit(PAD_CIRCLE);
        if (IsKeyDown(KEY_Z) || IsKeyDown(KEY_KP_0))
            clearBit(PAD_SQUARE);
        if (IsKeyDown(KEY_V) || IsKeyDown(KEY_KP_1))
            clearBit(PAD_TRIANGLE);
        if (IsKeyDown(KEY_Q))
            clearBit(PAD_L1);
        if (IsKeyDown(KEY_E))
            clearBit(PAD_R1);
        if (IsKeyDown(KEY_LEFT_SHIFT))
            clearBit(PAD_L2);
        if (IsKeyDown(KEY_RIGHT_SHIFT))
            clearBit(PAD_R2);
        if (IsKeyDown(KEY_ENTER))
            clearBit(PAD_START);
        if (IsKeyDown(KEY_TAB))
            clearBit(PAD_SELECT);
    }

    btns &= static_cast<uint16_t>(~tc3ScriptedButtons()); // [tc3-recomp] scripted test input (TC3_PAD_SCRIPT)

    data[2] = static_cast<uint8_t>(btns & 0xFF);
    data[3] = static_cast<uint8_t>(btns >> 8);
    {
        // [tc2-recomp] what the game was last given, for the camera trace (src/game/tc3_vif1_worker.cpp)
        extern std::atomic<uint64_t> g_tc3LastPadState;
        g_tc3LastPadState.store(static_cast<uint64_t>(btns) | (static_cast<uint64_t>(data[4]) << 16) | (static_cast<uint64_t>(data[5]) << 24) |
                                (static_cast<uint64_t>(data[6]) << 32) | (static_cast<uint64_t>(data[7]) << 40), std::memory_order_relaxed);
    }
    return true;
}
