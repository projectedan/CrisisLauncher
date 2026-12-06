// Each mouse as a device of its own, through Windows raw input (2026-12-03, GitHub issue 7: two light guns that both
// appear as mice could not both play, since the game read the one Windows pointer).
// A thread of its own makes a window that only receives messages and registers for raw mouse input with
// RIDEV_INPUTSINK, so reports arrive whichever window is in front (whoever uses them decides whether the game's is);
// nothing here is on the game's thread and nothing waits on a device. A WM_INPUT report names its device
// (RAWINPUTHEADER::hDevice) and carries either a movement or, with MOUSE_MOVE_ABSOLUTE, a position 0..65535 across
// the main screen (or, with MOUSE_VIRTUAL_DESKTOP, across all screens): light guns report positions.
// Keyboards too (2026-12-05, issue 7 again): a GUN4IR is one USB device with a mouse part (aim and trigger) and a
// keyboard part (Start, the pedal and other buttons, as keys), so a second gun's keys went to player 1 with every
// other key. Each keyboard's held keys are kept by device, and every device carries its container ID: Windows gives
// all parts of one physical device the same one, so a gun's keyboard is found by its mouse's. Built-in devices all
// share the computer's own container and count as none. Nothing records which keys were pressed, only counts.
// The log gets one line when a device is first heard from, and while any device is active one line every 10 s with
// each one's report count, so a player's log shows what their guns are to Windows.
// Under Wine and Proton every mouse reports as one device (Wine's server gives all mouse reports the handle 1:
// win32u/rawinput.c WINE_MOUSE_HANDLE, read 2026-12-03), so two mice cannot be told apart there this way.
#define NOMINMAX
#include <windows.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <initguid.h>
#include <devpkey.h>
#include "tc3_rawmouse.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "hid.lib")

namespace {
struct Keyboard {
    uint64_t id = 0, container = 0;
    uint64_t held[4] = {};          // a bit a Windows key code
    uint64_t events = 0;
};
std::mutex g_mutex;
std::vector<Tc3RawMouse> g_mice;
std::vector<Keyboard> g_keyboards;
std::atomic<bool> g_started{false};
const auto g_start = std::chrono::steady_clock::now();
double seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count(); }

// The physical device a raw input device is part of: its container ID, folded to a number (0: not known, or the
// computer's own container, which every built-in device shares). Asks the device manager, so never under g_mutex.
// text gets the ID for the log.
uint64_t containerOf(HANDLE device, char* text, size_t size) {
    std::snprintf(text, size, "unknown");
    if (!device) return 0;
    wchar_t path[512] = {};
    UINT n = 511;
    if (GetRawInputDeviceInfoW(device, RIDI_DEVICENAME, path, &n) == static_cast<UINT>(-1)) return 0;
    if (path[0] == L'\\' && path[1] == L'?' && path[2] == L'?' && path[3] == L'\\') path[1] = L'\\';   // "\??\" names the same as "\\?\"
    wchar_t instance[512] = {};
    ULONG bytes = sizeof(instance);
    DEVPROPTYPE type = 0;
    if (CM_Get_Device_Interface_PropertyW(path, &DEVPKEY_Device_InstanceId, &type, reinterpret_cast<PBYTE>(instance), &bytes, 0) != CR_SUCCESS) return 0;
    DEVINST node = 0;
    if (CM_Locate_DevNodeW(&node, instance, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return 0;
    GUID id{};
    bytes = sizeof(id);
    if (CM_Get_DevNode_PropertyW(node, &DEVPKEY_Device_ContainerId, &type, reinterpret_cast<PBYTE>(&id), &bytes, 0) != CR_SUCCESS || type != DEVPROP_TYPE_GUID) return 0;
    static const GUID computer = {0x00000000, 0x0000, 0x0000, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}};
    if (IsEqualGUID(id, computer)) { std::snprintf(text, size, "built in"); return 0; }
    std::snprintf(text, size, "%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X", id.Data1, id.Data2, id.Data3, id.Data4[0], id.Data4[1], id.Data4[2],
                  id.Data4[3], id.Data4[4], id.Data4[5], id.Data4[6], id.Data4[7]);
    uint64_t tail = 0;
    std::memcpy(&tail, id.Data4, sizeof(tail));
    const uint64_t folded = ((static_cast<uint64_t>(id.Data1) << 32) | (static_cast<uint64_t>(id.Data2) << 16) | id.Data3) ^ tail;
    return folded ? folded : 1;
}
void nameOf(HANDLE device, char* name, size_t size) {
    UINT n = static_cast<UINT>(size - 1);
    if (!device || GetRawInputDeviceInfoA(device, RIDI_DEVICENAME, name, &n) == static_cast<UINT>(-1))
        std::snprintf(name, size, "%s", device ? "(no name)" : "(no device: injected input)");
}

// A mouse's own name (the product string it gives Windows) and its key: which physical device it is, from its path
// (2026-12-06, GitHub issue 7: the Quick Menu names each gun, and the seats are saved by device, not by the order in
// which they were first heard from). Opens the device without reading from it; never under g_mutex.
// A name as the Quick Menu shows it: upper case, plain ASCII, single spaces, at most 30 letters.
void tidy(const wchar_t* from, char* product, size_t size) {
    size_t used = 0; bool space = false;
    for (const wchar_t* w = from; *w && used + 1 < size && used < 30; ++w) {
        wchar_t c = *w;
        if (c >= L'a' && c <= L'z') c = static_cast<wchar_t>(c - 32);
        if (c == L' ' || c == L'\t' || c == L'_') { space = used > 0; continue; }
        if (c < 32 || c > 126) continue;                          // the menu's letters are plain ASCII
        if (space && used + 2 < size) product[used++] = ' ';
        space = false;
        product[used++] = static_cast<char>(c);
    }
    product[used] = 0;
}
// Windows's own stand-in names, which say nothing about the device
bool generic(const char* name) {
    return !name[0] || std::strstr(name, "HID") || !std::strcmp(name, "USB INPUT DEVICE") || !std::strcmp(name, "USB COMPOSITE DEVICE") ||
           std::strstr(name, "MOUSE DEVICE") || std::strstr(name, "COMPLIANT");
}
void describe(HANDLE device, const char* path, char* product, size_t size, uint32_t& key) {
    uint32_t h = 2166136261u;
    for (const char* p = path; *p; ++p) { const char c = *p >= 'A' && *p <= 'Z' ? static_cast<char>(*p + 32) : *p; h ^= static_cast<unsigned char>(c); h *= 16777619u; }
    key = h % 99999989u + 1u;                                    // (kept in the settings file, which holds numbers below 10^8)
    product[0] = 0;
    wchar_t wpath[512] = {};
    UINT n = 511;
    if (device && GetRawInputDeviceInfoW(device, RIDI_DEVICENAME, wpath, &n) != static_cast<UINT>(-1)) {
        if (wpath[0] == L'\\' && wpath[1] == L'?' && wpath[2] == L'?' && wpath[3] == L'\\') wpath[1] = L'\\';
        // the name the USB device reports for itself, from the mouse part up to its parents (the first that is not
        // one of Windows's stand-ins)
        wchar_t instance[512] = {};
        ULONG bytes = sizeof(instance);
        DEVPROPTYPE type = 0;
        DEVINST node = 0;
        if (CM_Get_Device_Interface_PropertyW(wpath, &DEVPKEY_Device_InstanceId, &type, reinterpret_cast<PBYTE>(instance), &bytes, 0) == CR_SUCCESS &&
            CM_Locate_DevNodeW(&node, instance, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) {
            for (int up = 0; up < 4 && generic(product); ++up) {
                wchar_t told[128] = {};
                bytes = sizeof(told) - sizeof(wchar_t);
                if (CM_Get_DevNode_PropertyW(node, &DEVPKEY_Device_BusReportedDeviceDesc, &type, reinterpret_cast<PBYTE>(told), &bytes, 0) == CR_SUCCESS && type == DEVPROP_TYPE_STRING)
                    tidy(told, product, size);
                if (generic(product)) product[0] = 0;
                DEVINST parent = 0;
                if (CM_Get_Parent(&parent, node, 0) != CR_SUCCESS) break;
                node = parent;
            }
        }
        // else the HID product string
        if (!product[0]) {
            const HANDLE file = CreateFileW(wpath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                wchar_t name[128] = {};
                if (HidD_GetProductString(file, name, sizeof(name) - sizeof(wchar_t))) { tidy(name, product, size); if (generic(product)) product[0] = 0; }
                CloseHandle(file);
            }
        }
    }
    if (!product[0]) {                                           // no name of its own: its maker's and product's numbers
        const char* v = std::strstr(path, "VID_"); if (!v) v = std::strstr(path, "vid_");
        const char* pid = std::strstr(path, "PID_"); if (!pid) pid = std::strstr(path, "pid_");
        if (v && pid) std::snprintf(product, size, "MOUSE %.4s %.4s", v + 4, pid + 4);
        else std::snprintf(product, size, "%s", device ? "MOUSE" : "INJECTED INPUT");
        for (char* c = product; *c; ++c) if (*c >= 'a' && *c <= 'z') *c = static_cast<char>(*c - 32);
    }
}

void reportMouse(const RAWINPUT& in) {
    const RAWMOUSE& m = in.data.mouse;
    const uint64_t id = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(in.header.hDevice));
    bool known = false;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        for (const Tc3RawMouse& one : g_mice) if (one.id == id) known = true;
    }
    char where[64] = {}, path[160] = {}, product[48] = {};
    uint32_t key = 0;
    const uint64_t container = known ? 0 : containerOf(in.header.hDevice, where, sizeof(where));
    if (!known) { nameOf(in.header.hDevice, path, sizeof(path)); describe(in.header.hDevice, path, product, sizeof(product), key); }
    char line[400] = {};
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        Tc3RawMouse* mouse = nullptr;
        for (Tc3RawMouse& one : g_mice) if (one.id == id) mouse = &one;
        if (!mouse) {
            if (g_mice.size() >= 16) return;
            g_mice.push_back(Tc3RawMouse{});
            mouse = &g_mice.back();
            mouse->id = id;
            mouse->container = container;
            std::memcpy(mouse->name, path, sizeof(mouse->name));
            std::memcpy(mouse->product, product, sizeof(mouse->product)); mouse->key = key;
            mouse->absolute = (m.usFlags & MOUSE_MOVE_ABSOLUTE) != 0;
            std::snprintf(line, sizeof(line), "[rawmouse] device %zu heard from: %s, %s (key %u), %s, device %s\n", g_mice.size(), mouse->product, mouse->absolute ? "reports positions (a light gun or tablet)" : "reports movements",
                          mouse->key, mouse->name, where);
        }
        if (m.usFlags & MOUSE_MOVE_ABSOLUTE) {
            mouse->absolute = true; mouse->desktop = (m.usFlags & MOUSE_VIRTUAL_DESKTOP) != 0;
            if (m.lLastX || m.lLastY) { mouse->x = m.lLastX / 65535.0; mouse->y = m.lLastY / 65535.0; }   // (a report with only buttons has 0, 0)
        } else { mouse->dx += m.lLastX; mouse->dy += m.lLastY; }
        static const struct { USHORT down, up; uint32_t bit; } kButtons[5] = {
            {RI_MOUSE_BUTTON_1_DOWN, RI_MOUSE_BUTTON_1_UP, 1}, {RI_MOUSE_BUTTON_2_DOWN, RI_MOUSE_BUTTON_2_UP, 2}, {RI_MOUSE_BUTTON_3_DOWN, RI_MOUSE_BUTTON_3_UP, 4},
            {RI_MOUSE_BUTTON_4_DOWN, RI_MOUSE_BUTTON_4_UP, 8}, {RI_MOUSE_BUTTON_5_DOWN, RI_MOUSE_BUTTON_5_UP, 16}};
        for (const auto& b : kButtons) {
            if (m.usButtonFlags & b.down) mouse->buttons |= b.bit;
            if (m.usButtonFlags & b.up) mouse->buttons &= ~b.bit;
        }
        ++mouse->events;
        mouse->lastSeconds = seconds();
    }
    if (line[0]) { std::fputs(line, stderr); std::fflush(stderr); }
}

void setKey(Keyboard& keyboard, int vk, bool down) {
    if (vk <= 0 || vk > 255) return;
    const uint64_t bit = 1ull << (vk & 63);
    if (down) keyboard.held[vk >> 6] |= bit; else keyboard.held[vk >> 6] &= ~bit;
}
bool keyHeld(const Keyboard& keyboard, int vk) { return vk > 0 && vk <= 255 && ((keyboard.held[vk >> 6] >> (vk & 63)) & 1) != 0; }

void reportKeyboard(const RAWINPUT& in) {
    const RAWKEYBOARD& k = in.data.keyboard;
    if (k.VKey == 0 || k.VKey >= 255) return;                  // 255: one half of a two-part key, the other half follows
    const uint64_t id = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(in.header.hDevice));
    bool known = false;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        for (const Keyboard& one : g_keyboards) if (one.id == id) known = true;
    }
    char where[64] = {}, name[160] = {};
    uint64_t container = 0;
    if (!known) { container = containerOf(in.header.hDevice, where, sizeof(where)); nameOf(in.header.hDevice, name, sizeof(name)); }
    char line[400] = {};
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        Keyboard* keyboard = nullptr;
        for (Keyboard& one : g_keyboards) if (one.id == id) keyboard = &one;
        if (!keyboard) {
            if (g_keyboards.size() >= 16) return;
            g_keyboards.push_back(Keyboard{});
            keyboard = &g_keyboards.back();
            keyboard->id = id;
            keyboard->container = container;
            int with = 0;
            for (size_t i = 0; i < g_mice.size(); ++i) if (container && g_mice[i].container == container) with = static_cast<int>(i) + 1;
            std::snprintf(line, sizeof(line), "[rawkeys] keyboard %zu heard from: %s, device %s%s\n", g_keyboards.size(), name, where,
                          with ? (std::string(", part of the same device as mouse device ") + std::to_string(with)).c_str() : "");
        }
        const bool down = (k.Flags & RI_KEY_BREAK) == 0;
        setKey(*keyboard, k.VKey, down);
        // the bindings use the plain Shift, Ctrl and Alt; the left and right ones are kept as well
        if (k.VKey == VK_SHIFT) setKey(*keyboard, k.MakeCode == 0x36 ? VK_RSHIFT : VK_LSHIFT, down);
        else if (k.VKey == VK_CONTROL) setKey(*keyboard, (k.Flags & RI_KEY_E0) ? VK_RCONTROL : VK_LCONTROL, down);
        else if (k.VKey == VK_MENU) setKey(*keyboard, (k.Flags & RI_KEY_E0) ? VK_RMENU : VK_LMENU, down);
        ++keyboard->events;
    }
    if (line[0]) { std::fputs(line, stderr); std::fflush(stderr); }
}

// A device unplugged: nothing of it stays held.
void removed(HANDLE device) {
    const uint64_t id = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(device));
    std::lock_guard<std::mutex> lock(g_mutex);
    for (Keyboard& one : g_keyboards) if (one.id == id) std::memset(one.held, 0, sizeof(one.held));
    for (Tc3RawMouse& one : g_mice) if (one.id == id) one.buttons = 0;
}

// Every 10 s while anything came in: each device's reports in that time, and where it is.
void summary() {
    static double last = 0;
    static uint64_t before[16] = {}, keysBefore[16] = {};
    const double now = seconds();
    if (now - last < 10.0) return;
    last = now;
    char text[1200] = {}; size_t used = 0; bool any = false;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        for (size_t i = 0; i < g_mice.size(); ++i) {
            const Tc3RawMouse& m = g_mice[i];
            const uint64_t got = m.events - before[i];
            before[i] = m.events;
            if (got) any = true;
            int n;
            if (m.absolute) n = std::snprintf(text + used, sizeof(text) - used, "  %zu: %llu reports, at %.3f %.3f of the %s, buttons %x;", i + 1, static_cast<unsigned long long>(got), m.x, m.y, m.desktop ? "desktop" : "screen", m.buttons);
            else n = std::snprintf(text + used, sizeof(text) - used, "  %zu: %llu reports, moved %lld %lld in all, buttons %x;", i + 1, static_cast<unsigned long long>(got), static_cast<long long>(m.dx), static_cast<long long>(m.dy), m.buttons);
            if (n > 0) used = std::min(sizeof(text) - 1, used + static_cast<size_t>(n));
        }
        for (size_t i = 0; i < g_keyboards.size(); ++i) {
            const uint64_t got = g_keyboards[i].events - keysBefore[i];
            keysBefore[i] = g_keyboards[i].events;
            if (!got) continue;
            any = true;
            const int n = std::snprintf(text + used, sizeof(text) - used, "  keyboard %zu: %llu reports;", i + 1, static_cast<unsigned long long>(got));
            if (n > 0) used = std::min(sizeof(text) - 1, used + static_cast<size_t>(n));
        }
    }
    if (any) { std::fprintf(stderr, "[rawmouse] 10 s:%s\n", text); std::fflush(stderr); }
}

LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_INPUT) {
        alignas(8) BYTE buffer[256];
        UINT size = sizeof(buffer);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, buffer, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1) && size >= sizeof(RAWINPUTHEADER)) {
            const RAWINPUT& in = *reinterpret_cast<const RAWINPUT*>(buffer);
            if (in.header.dwType == RIM_TYPEMOUSE) reportMouse(in);
            else if (in.header.dwType == RIM_TYPEKEYBOARD) reportKeyboard(in);
        }
        summary();
    } else if (message == WM_INPUT_DEVICE_CHANGE && wparam == GIDC_REMOVAL) removed(reinterpret_cast<HANDLE>(lparam));
    return DefWindowProcW(window, message, wparam, lparam);
}

void run() {
    WNDCLASSEXW cls{}; cls.cbSize = sizeof(cls); cls.lpfnWndProc = proc; cls.hInstance = GetModuleHandleW(nullptr); cls.lpszClassName = L"Tc3RawMouse";
    RegisterClassExW(&cls);
    const HWND window = CreateWindowExW(0, cls.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, cls.hInstance, nullptr);
    RAWINPUTDEVICE device{};
    device.usUsagePage = 1; device.usUsage = 2;                  // generic desktop, mouse
    device.dwFlags = RIDEV_INPUTSINK | RIDEV_DEVNOTIFY; device.hwndTarget = window;
    if (!window || !RegisterRawInputDevices(&device, 1, sizeof(device))) {
        std::fprintf(stderr, "[rawmouse] not available here (error %lu): the mice stay one pointer\n", GetLastError()); std::fflush(stderr);
        return;
    }
    RAWINPUTDEVICE keys = device;
    keys.usUsage = 6;                                            // generic desktop, keyboard (the game's own key messages are unchanged)
    if (RegisterRawInputDevices(&keys, 1, sizeof(keys))) std::fprintf(stderr, "[rawmouse] listening for each mouse and each keyboard by itself\n");
    else std::fprintf(stderr, "[rawmouse] listening for each mouse by itself (keyboards not available, error %lu: keys stay with player 1)\n", GetLastError());
    std::fflush(stderr);
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) { TranslateMessage(&message); DispatchMessageW(&message); }
}
}

void tc3RawMouseStart() {
    if (g_started.exchange(true)) return;
    std::thread(run).detach();
}
int tc3RawMice(Tc3RawMouse* out, int max) {
    std::lock_guard<std::mutex> lock(g_mutex);
    int n = 0;
    for (const Tc3RawMouse& m : g_mice) { if (n >= max) break; out[n++] = m; }
    return n;
}
bool tc3RawKeyFrom(uint64_t container, int vk) {
    if (!container) return false;
    std::lock_guard<std::mutex> lock(g_mutex);
    for (const Keyboard& one : g_keyboards) if (one.container == container && keyHeld(one, vk)) return true;
    return false;
}
bool tc3RawKeyOnlyFrom(uint64_t container, int vk) {
    if (!container) return false;
    std::lock_guard<std::mutex> lock(g_mutex);
    bool mine = false;
    for (const Keyboard& one : g_keyboards)
        if (keyHeld(one, vk)) { if (one.container == container) mine = true; else return false; }
    return mine;
}
