// Stand-alone test: plays a PCSX2 .gs dump (as written by src/game/tc3_gs_dump.cpp) through rrv-pcsx2-gs-bridge.dll
// in its own window, with no game code involved. Tells bridge/renderer faults apart from faults on the game's side.
//   pcsx2_bridge_replay.exe <bridge folder> <file.gs> [d3d11|vulkan] [first vsync to pace from]
// Build: tools\build_bridge_replay.bat
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../third_party/pcsx2_gs_bridge/rrv_pcsx2_gs_bridge.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_CLOSE) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: pcsx2_bridge_replay <bridge folder> <file.gs> [d3d11|vulkan] [pace from vsync]\n"); return 2; }
    const std::string dllPath = std::string(argv[1]) + "\\rrv-pcsx2-gs-bridge.dll";
    const bool vulkan = argc > 3 && !std::strcmp(argv[3], "vulkan");
    const unsigned long long paceFrom = argc > 4 ? std::strtoull(argv[4], nullptr, 10) : 0;
    const unsigned long long stopAt = argc > 5 ? std::strtoull(argv[5], nullptr, 10) : 0;
    SetDllDirectoryA(argv[1]); // PCSX2 loads shaderc_shared.dll by name later; it sits beside the bridge, not this exe
    HMODULE dll = LoadLibraryExA(dllPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!dll) { std::fprintf(stderr, "cannot load %s (%lu)\n", dllPath.c_str(), GetLastError()); return 1; }
    auto create = reinterpret_cast<decltype(&rrv_pcsx2_gs_bridge_create)>(GetProcAddress(dll, "rrv_pcsx2_gs_bridge_create"));
    auto destroy = reinterpret_cast<decltype(&rrv_pcsx2_gs_bridge_destroy)>(GetProcAddress(dll, "rrv_pcsx2_gs_bridge_destroy"));
    auto submit = reinterpret_cast<decltype(&rrv_pcsx2_gs_bridge_submit)>(GetProcAddress(dll, "rrv_pcsx2_gs_bridge_submit"));
    auto vsync = reinterpret_cast<decltype(&rrv_pcsx2_gs_bridge_vsync)>(GetProcAddress(dll, "rrv_pcsx2_gs_bridge_vsync"));
    if (!create || !destroy || !submit || !vsync) { std::fprintf(stderr, "missing bridge exports\n"); return 1; }

    WNDCLASSW wc{}; wc.lpfnWndProc = wndProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"Tc3BridgeReplay";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&wc);
    RECT r{0, 0, 640, 448}; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND window = CreateWindowW(wc.lpszClassName, L"TC3 dump through PCSX2 GS bridge", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);

    RrvPcsx2GsBridgeConfig config{}; config.struct_size = sizeof(config);
    config.gs_render_mode = RRV_PCSX2_GS_RENDER_MODE_FIELD;
    config.presentation_mode = RRV_PCSX2_GS_PRESENTATION_DIRECT_GPU;
    config.renderer_kind = vulkan ? RRV_PCSX2_GS_RENDERER_VULKAN : RRV_PCSX2_GS_RENDERER_D3D11;
    config.surface.struct_size = sizeof(config.surface); config.surface.kind = RRV_PCSX2_GS_SURFACE_WIN32;
    config.surface.flags = RRV_PCSX2_GS_SURFACE_FLAG_CALLER_OWNS_HANDLES;
    config.surface.native_view = window; config.surface.native_layer = wc.hInstance;
    config.surface.width_pixels = 640; config.surface.height_pixels = 448; config.surface.backing_scale = 1.0f;
    RrvPcsx2GsBridgeCapabilities caps{}; caps.struct_size = sizeof(caps);
    char error[512] = "";
    RrvPcsx2GsBridge* bridge = create(&config, &caps, error, sizeof(error));
    if (!bridge) { std::fprintf(stderr, "create failed: %s\n", error); return 1; }
    std::fprintf(stderr, "renderer: %s\n", caps.renderer_name ? caps.renderer_name : "?");

    std::FILE* f = std::fopen(argv[2], "rb");
    if (!f) { std::fprintf(stderr, "cannot open %s\n", argv[2]); return 1; }
    std::setvbuf(f, nullptr, _IOFBF, 4u << 20);
    uint32_t head[2]; std::fread(head, 4, 2, f);
    std::vector<uint8_t> header(head[1]); std::fread(header.data(), 1, header.size(), f);
    uint32_t stateSize; std::memcpy(&stateSize, header.data() + 4, 4);
    _fseeki64(f, static_cast<long long>(stateSize) + 8192, SEEK_CUR);

    static const size_t offsets[19] = {0x00, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0xA0, 0xB0, 0xC0, 0xD0, 0xE0,
                                       0x1000, 0x1010, 0x1040, 0x1080};
    std::vector<uint8_t> regsBlock(8192, 0);
    std::vector<uint64_t> data; // uint64_t storage keeps packets 16-byte aligned (operator new: 16 on x64)
    unsigned long long vsyncs = 0, transfers = 0;
    auto next = std::chrono::steady_clock::now();
    auto mark = next; unsigned long long markVsyncs = 0;
    bool ok = true, quit = false;
    while (ok && !quit) {
        const int type = std::fgetc(f);
        if (type == EOF) break;
        if (type == 0) {
            std::fgetc(f); uint32_t size; std::fread(&size, 4, 1, f);
            data.resize((size + 15) / 8 + 2);
            if (std::fread(data.data(), 1, size, f) != size) break;
            ok = submit(bridge, 3, reinterpret_cast<const uint8_t*>(data.data()), size, error, sizeof(error)) != 0;
            ++transfers;
        } else if (type == 3) {
            if (std::fread(regsBlock.data(), 1, 8192, f) != 8192) break;
        } else if (type == 2) {
            uint32_t skip; std::fread(&skip, 4, 1, f);
        } else if (type == 1) {
            const int field = std::fgetc(f);
            RrvPcsx2GsPrivRegs regs;
            for (int i = 0; i < 19; ++i) std::memcpy(&regs[i], regsBlock.data() + offsets[i], 8);
            ok = vsync(bridge, regs, vsyncs, static_cast<uint32_t>(field & 1), error, sizeof(error)) != 0;
            ++vsyncs;
            if (stopAt && vsyncs >= stopAt) quit = true;
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { if (msg.message == WM_QUIT) quit = true; DispatchMessageW(&msg); }
            if (vsyncs >= paceFrom) {
                next += std::chrono::microseconds(16667);
                const auto now = std::chrono::steady_clock::now();
                if (next > now) std::this_thread::sleep_until(next); else next = now;
            } else next = std::chrono::steady_clock::now();
            const auto now = std::chrono::steady_clock::now();
            if (now - mark >= std::chrono::seconds(2)) {
                std::fprintf(stderr, "vsync %llu  %.1f/s  transfers %llu\n", vsyncs,
                             (vsyncs - markVsyncs) / std::chrono::duration<double>(now - mark).count(), transfers);
                mark = now; markVsyncs = vsyncs;
            }
        } else { std::fprintf(stderr, "unknown packet type %d\n", type); break; }
    }
    if (!ok) std::fprintf(stderr, "bridge call failed: %s\n", error);
    std::fprintf(stderr, "done: vsyncs=%llu transfers=%llu\n", vsyncs, transfers);
    destroy(bridge);
    return ok ? 0 : 1;
}
