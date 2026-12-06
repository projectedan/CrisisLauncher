// VR (tc3_vr.h; started 2026-12-03). The game stays a flat picture: it is shown on a large virtual screen in the
// headset, and the hand's controller is to be the gun. How it is put together (the user agreed the route):
//   - The renderer keeps its own Vulkan device. With RRV_PCSX2_GS_SHARE_FRAME set it copies the picture's part of
//     every frame it shows, overlay included, into a Direct3D 11 texture shared by NT handle (the bridge's
//     tc3-pcsx2-share-frame.patch). This file makes that texture, on the graphics card the headset is on.
//   - A thread of its own runs the headset through OpenXR with Direct3D 11, at the headset's rate, whatever the
//     game's: each headset frame it copies the shared texture into a quad layer (a flat picture the headset's
//     compositor places in the room, so it stays sharp and steady as the head moves) and draws a gun in each tracked
//     hand into a second layer over it.
//   - OpenXR's loader (openxr_loader.dll, Khronos, Apache-2.0 or MIT) is loaded at run time from beside the exe or
//     from TC3_OPENXR_DIR, so a game without it, or a PC without a headset, runs as before. Its headers are in
//     third_party\openxr.
// So far (step 3): the screen, the guns, and the gun hand as the game's gun (tc3VrGun, read by tc3_guncon.cpp).
// Nothing guards the shared texture against being read while the renderer copies into it (no keyed mutex); the game
// still paces itself by the monitor.
//   TC3_VR=1                       the headset, when there is one
// The gun hand is the one that pulled its trigger last (the right to begin with). Its buttons are fixed (the user,
// 2026-12-03: no REBIND tab in VR):
//   trigger                        the gun's trigger          grip, A or X      the action button (cover, reload)
//   B or Y                         Start                      thumbstick        the gun's d-pad
//   thumbstick click, or the left controller's menu button    the Quick Menu
// (that is the default table: the Quick Menu's REBIND tab has the VR controller as a device since 2026-12-05.)
// The other hand, until the VR tab exists: thumbstick = the screen nearer / farther and smaller / larger, grip = the
// aim line on or off.
//   TC3_VR_SHARE_TEST=<seconds>    no headset: only the shared texture, saved that long after the start to the file
//   TC3_VR_SHARE_FILE=<file.bmp>   named here (default vr_share.bmp), to check the frame crosses over
// The proof this grew from, with no game in it: E:\Download\CrisisVR\proof.
#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include "../../third_party/openxr/include/openxr/openxr.h"
#include "../../third_party/openxr/include/openxr/openxr_platform.h"
#include "tc3_vr.h"
#include "tc3_settings.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace {
ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
ID3D11Texture2D* g_shared = nullptr;
int g_width = 0, g_height = 0;
HWND g_window = nullptr;                                        // the game's window, once a headset session is started

void say(const char* format, ...) {
    char line[512]; va_list args; va_start(args, format); std::vsnprintf(line, sizeof(line), format, args); va_end(args);
    std::fprintf(stderr, "[vr] %s\n", line); std::fflush(stderr);
}

// ---- the shared texture --------------------------------------------------------------------------------------------
// Made on g_device, cleared to black (so a picture that never arrives reads as black, not as noise), and named to
// the renderer.
bool makeShared(int width, int height) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = static_cast<UINT>(width); d.Height = static_cast<UINT>(height); d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    d.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
    const HRESULT made = g_device->CreateTexture2D(&d, nullptr, &g_shared);
    if (FAILED(made)) { say("the shared texture could not be made (0x%08lX)", static_cast<unsigned long>(made)); return false; }
    IDXGIResource1* resource = nullptr; HANDLE handle = nullptr;
    if (FAILED(g_shared->QueryInterface(__uuidof(IDXGIResource1), reinterpret_cast<void**>(&resource))) ||
        FAILED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &handle)) || !handle) {
        say("no handle for the shared texture"); g_shared->Release(); g_shared = nullptr; return false;
    }
    resource->Release();
    g_width = width; g_height = height;
    const float black[4] = {0, 0, 0, 1};
    ID3D11RenderTargetView* view = nullptr;
    if (SUCCEEDED(g_device->CreateRenderTargetView(g_shared, nullptr, &view))) { g_context->ClearRenderTargetView(view, black); view->Release(); g_context->Flush(); }
    char value[64]; std::snprintf(value, sizeof(value), "%llx:%d:%d", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(handle)), width, height);
    SetEnvironmentVariableA("RRV_PCSX2_GS_SHARE_FRAME", value); _putenv_s("RRV_PCSX2_GS_SHARE_FRAME", value);
    return true;
}
// The shared texture as it is now, read back and written as a bottom-up 32-bit BMP (the share test).
void save(const std::string& file) {
    D3D11_TEXTURE2D_DESC d{}; g_shared->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.MiscFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* copy = nullptr;
    if (FAILED(g_device->CreateTexture2D(&d, nullptr, &copy))) { say("share test: no staging texture"); return; }
    g_context->CopyResource(copy, g_shared);
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(g_context->Map(copy, 0, D3D11_MAP_READ, 0, &map))) { say("share test: the copy could not be read"); copy->Release(); return; }
    std::vector<unsigned char> rows(static_cast<size_t>(g_width) * g_height * 4);
    long long lit = 0, sum[3] = {};
    for (int y = 0; y < g_height; ++y) {
        const unsigned char* from = static_cast<const unsigned char*>(map.pData) + static_cast<size_t>(y) * map.RowPitch;
        unsigned char* to = rows.data() + static_cast<size_t>(g_height - 1 - y) * g_width * 4;
        for (int x = 0; x < g_width; ++x) {
            const unsigned char r = from[x * 4], g = from[x * 4 + 1], b = from[x * 4 + 2];
            to[x * 4] = b; to[x * 4 + 1] = g; to[x * 4 + 2] = r; to[x * 4 + 3] = 255;
            if (r > 8 || g > 8 || b > 8) ++lit;
            sum[0] += r; sum[1] += g; sum[2] += b;
        }
    }
    g_context->Unmap(copy, 0); copy->Release();
    BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{};
    fh.bfType = 0x4D42; fh.bfOffBits = sizeof(fh) + sizeof(ih); fh.bfSize = fh.bfOffBits + static_cast<DWORD>(rows.size());
    ih.biSize = sizeof(ih); ih.biWidth = g_width; ih.biHeight = g_height; ih.biPlanes = 1; ih.biBitCount = 32; ih.biCompression = BI_RGB;
    FILE* out = std::fopen(file.c_str(), "wb");
    if (!out) { say("share test: cannot write %s", file.c_str()); return; }
    std::fwrite(&fh, sizeof(fh), 1, out); std::fwrite(&ih, sizeof(ih), 1, out); std::fwrite(rows.data(), 1, rows.size(), out); std::fclose(out);
    const long long pixels = static_cast<long long>(g_width) * g_height;
    say("share test: saved %s, %d x %d, %.1f%% not black, mean colour %lld %lld %lld", file.c_str(), g_width, g_height, 100.0 * lit / pixels,
        sum[0] / pixels, sum[1] / pixels, sum[2] / pixels);
}

// ---- OpenXR, loaded at run time ------------------------------------------------------------------------------------
#define TC3_XR_FUNCTIONS(F) \
    F(xrGetInstanceProcAddr) F(xrEnumerateInstanceExtensionProperties) F(xrCreateInstance) F(xrDestroyInstance) F(xrGetInstanceProperties) F(xrGetSystem) F(xrGetSystemProperties) \
    F(xrCreateSession) F(xrDestroySession) F(xrCreateReferenceSpace) F(xrEnumerateSwapchainFormats) F(xrCreateSwapchain) \
    F(xrEnumerateSwapchainImages) F(xrAcquireSwapchainImage) F(xrWaitSwapchainImage) F(xrReleaseSwapchainImage) \
    F(xrEnumerateViewConfigurationViews) F(xrCreateActionSet) F(xrCreateAction) F(xrStringToPath) F(xrSuggestInteractionProfileBindings) \
    F(xrAttachSessionActionSets) F(xrCreateActionSpace) F(xrPollEvent) F(xrBeginSession) F(xrEndSession) F(xrWaitFrame) F(xrBeginFrame) \
    F(xrEndFrame) F(xrSyncActions) F(xrGetActionStateFloat) F(xrGetActionStateVector2f) F(xrGetActionStateBoolean) F(xrApplyHapticFeedback) \
    F(xrLocateSpace) F(xrLocateViews) F(xrResultToString)
struct Xr {
#define TC3_XR_FIELD(name) PFN_##name name = nullptr;
    TC3_XR_FUNCTIONS(TC3_XR_FIELD)
#undef TC3_XR_FIELD
} X;
XrInstance g_instance = XR_NULL_HANDLE;
XrSystemId g_system = XR_NULL_SYSTEM_ID;
// the gun hand as the game's gun, written by the headset's thread each headset frame
std::mutex g_gunMutex;
Tc3VrGun g_gun, g_gunOther;                                     // the gun hand, and the other hand
bool g_gunLive = false, g_gunTwo = false;                       // the headset shows the game; the other hand is the second gun
bool g_hold = false; float g_holdTop = 0, g_holdBottom = 0;     // the Quick Menu's held slider row (tc3VrHold)
std::atomic<int> g_rate{0};                                     // the headset's refresh rate
std::atomic<uint64_t> g_shownCount{0};                          // pictures the renderer has shown (tc3VrFrameShown)
std::atomic<int64_t> g_shownAt{0};                              // when the last one was, as a performance counter value
bool g_cylinder = false;                                        // the runtime has cylinder layers (a curved screen)

// The virtual screen: its width, height and distance in metres and its curve (0 flat; 1, 2: part of a cylinder
// about an upright axis behind the player, its middle `distance` in front of them).
struct Geo {
    float width = 4.0f, height = 3.0f, distance = 4.2f; int curve = 0;
    // slight: the axis 2.2 distances behind the screen's middle; strong: 1.1 (the player near its middle); and never
    // so tight that the screen wraps more than 3 radians round
    float radius() const { return std::fmax(distance * (curve == 2 ? 1.1f : 2.2f), width / 3.0f); }
};

bool loadXr() {
    char exe[MAX_PATH]; GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string beside = exe; beside = beside.substr(0, beside.find_last_of("\\/") + 1) + "openxr_loader.dll";
    HMODULE dll = LoadLibraryA(beside.c_str());
    if (!dll) if (const char* dir = std::getenv("TC3_OPENXR_DIR"); dir && *dir) dll = LoadLibraryA((std::string(dir) + "\\openxr_loader.dll").c_str());
    if (!dll) { say("openxr_loader.dll is not beside the game (nor in TC3_OPENXR_DIR): no headset"); return false; }
#define TC3_XR_GET(name) X.name = reinterpret_cast<PFN_##name>(GetProcAddress(dll, #name)); if (!X.name) { say("the OpenXR loader lacks %s", #name); return false; }
    TC3_XR_FUNCTIONS(TC3_XR_GET)
#undef TC3_XR_GET
    return true;
}
bool ok(XrResult r, const char* what) {
    if (XR_SUCCEEDED(r)) return true;
    char name[XR_MAX_RESULT_STRING_SIZE] = "?";
    if (g_instance) X.xrResultToString(g_instance, r, name);
    say("FAILED: %s (%s, %d)", what, name, static_cast<int>(r));
    return false;
}
XrPath path(const char* s) { XrPath p = XR_NULL_PATH; X.xrStringToPath(g_instance, s, &p); return p; }

// ---- the guns: a few boxes in the controller's aim space (-z forward, +y up, metres), drawn for each eye ------------
struct Vec { float x, y, z; };
Vec turn(const XrQuaternionf& q, Vec v) {                      // v turned by the quaternion
    const Vec u{q.x, q.y, q.z};
    const Vec c1{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
    const Vec c2{u.y * c1.z - u.z * c1.y, u.z * c1.x - u.x * c1.z, u.x * c1.y - u.y * c1.x};
    return Vec{v.x + 2.0f * (q.w * c1.x + c2.x), v.y + 2.0f * (q.w * c1.y + c2.y), v.z + 2.0f * (q.w * c1.z + c2.z)};
}
struct Mat { float m[16]; };                                   // row-major, for column vectors
Mat mul(const Mat& a, const Mat& b) {
    Mat r{};
    for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) for (int k = 0; k < 4; ++k) r.m[i * 4 + j] += a.m[i * 4 + k] * b.m[k * 4 + j];
    return r;
}
Mat fromPose(const XrPosef& pose) {
    const Vec x = turn(pose.orientation, Vec{1, 0, 0}), y = turn(pose.orientation, Vec{0, 1, 0}), z = turn(pose.orientation, Vec{0, 0, 1});
    return Mat{{x.x, y.x, z.x, pose.position.x, x.y, y.y, z.y, pose.position.y, x.z, y.z, z.z, pose.position.z, 0, 0, 0, 1}};
}
Mat inverseRigid(const Mat& a) {
    Mat r{};
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) r.m[i * 4 + j] = a.m[j * 4 + i];
    for (int i = 0; i < 3; ++i) r.m[i * 4 + 3] = -(r.m[i * 4] * a.m[3] + r.m[i * 4 + 1] * a.m[7] + r.m[i * 4 + 2] * a.m[11]);
    r.m[15] = 1;
    return r;
}
Mat projection(const XrFovf& fov, float nearZ, float farZ) {    // right-handed view, Direct3D depth 0..1
    const float l = std::tan(fov.angleLeft), r = std::tan(fov.angleRight), u = std::tan(fov.angleUp), d = std::tan(fov.angleDown);
    return Mat{{2 / (r - l), 0, (r + l) / (r - l), 0, 0, 2 / (u - d), (u + d) / (u - d), 0, 0, 0, farZ / (nearZ - farZ), nearZ * farZ / (nearZ - farZ), 0, 0, -1, 0}};
}
Mat boxAt(Vec centre, Vec size, float pitchDegrees) {           // a unit cube scaled, tipped about x, then moved
    const float a = pitchDegrees * 3.14159265f / 180.0f, c = std::cos(a), s = std::sin(a);
    return Mat{{size.x, 0, 0, centre.x, 0, c * size.y, -s * size.z, centre.y, 0, s * size.y, c * size.z, centre.z, 0, 0, 0, 1}};
}
const char* const kShader = R"(
cbuffer C : register(b0) { row_major float4x4 mvp; row_major float4x4 world; float4 colour; float4 eye; };
struct V { float4 p : SV_Position; float3 n : NORMAL; float3 w : TEXCOORD0; };
V vs(float3 pos : POSITION, float3 nrm : NORMAL) {
    V o; o.p = mul(mvp, float4(pos, 1)); o.n = mul((float3x3)world, nrm); o.w = mul(world, float4(pos, 1)).xyz; return o;
}
// colour.a 0: the colour as it is (the aim line). 1: an object in a dark room in front of a bright screen: a key light
// from above and behind the player's right shoulder, a weaker fill from the left, light from above stronger than from
// below, a sheen (the gun is moulded plastic), and a cool edge where a surface turns away from the eye.
float4 ps(V i) : SV_Target {
    if (colour.a < 0.5) return float4(colour.rgb, 1);
    float3 n = normalize(i.n), v = normalize(eye.xyz - i.w);
    if (dot(n, v) < 0) n = -n;                                   // both sides are drawn
    const float3 key = normalize(float3(0.35, 0.80, 0.50)), fill = normalize(float3(-0.65, 0.25, 0.30));
    float around = lerp(0.07, 0.20, 0.5 + 0.5 * n.y);
    float3 c = colour.rgb * (around + 0.66 * saturate(dot(n, key)) + 0.18 * saturate(dot(n, fill)));
    float sheen = pow(saturate(dot(n, normalize(key + v))), 42.0) * 0.50 + pow(saturate(dot(n, normalize(fill + v))), 24.0) * 0.10;
    float edge = pow(1.0 - saturate(dot(n, v)), 3.0);
    c += sheen + edge * float3(0.08, 0.11, 0.16);
    return float4(c, 1);
}
)";
// Where a hand's aim ray (from `pose`, along its -z) meets the screen: u, v across and down the picture and the
// distance t along the ray. False when it misses.
bool hit(const Geo& g, const XrPosef& pose, float& u, float& v, float& t) {
    const Vec f = turn(pose.orientation, Vec{0, 0, -1});
    const XrVector3f& p = pose.position;
    float x = 0, y = 0;
    if (g.curve == 0) {
        if (f.z > -1e-4f) return false;
        t = (-g.distance - p.z) / f.z;
        if (t <= 0.0f) return false;
        x = p.x + f.x * t; y = p.y + f.y * t;
        u = x / g.width + 0.5f;
    } else {
        // the cylinder's axis is upright through (0, cz); the player is inside it, so the far crossing is the screen
        const float r = g.radius(), cz = -g.distance + r, ox = p.x, oz = p.z - cz;
        const float a = f.x * f.x + f.z * f.z, b = 2.0f * (ox * f.x + oz * f.z), c = ox * ox + oz * oz - r * r;
        const float disc = b * b - 4.0f * a * c;
        if (a < 1e-8f || disc < 0.0f) return false;
        t = (-b + std::sqrt(disc)) / (2.0f * a);
        if (t <= 0.0f) return false;
        const float hx = ox + f.x * t, hz = oz + f.z * t;
        u = std::atan2(hx, -hz) / (g.width / r) + 0.5f;
        y = p.y + f.y * t;
    }
    v = 0.5f - y / g.height;
    return u >= 0.0f && u <= 1.0f && v >= 0.0f && v <= 1.0f;
}
struct Constants { Mat mvp, world; float colour[4]; float eye[4]; };
// RECENTER VIEW: the screen's place in the room (the LOCAL space), set from the head when asked; the start's own
// LOCAL origin until then. Screens are drawn at it, and a hand's aim is measured against the screen in its frame.
std::atomic<bool> g_recenterAsked{false};
std::atomic<bool> g_steamVr{false};                              // the OpenXR runtime is SteamVR's (the screen is then drawn in the scene)
XrQuaternionf qmul(const XrQuaternionf& a, const XrQuaternionf& b) {
    return XrQuaternionf{a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                         a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
XrQuaternionf conj(const XrQuaternionf& q) { return XrQuaternionf{-q.x, -q.y, -q.z, q.w}; }
XrPosef compose(const XrPosef& a, const XrPosef& b) {            // b, given in a's frame, in a's own space
    const Vec p = turn(a.orientation, Vec{b.position.x, b.position.y, b.position.z});
    XrPosef r; r.orientation = qmul(a.orientation, b.orientation);
    r.position = {a.position.x + p.x, a.position.y + p.y, a.position.z + p.z};
    return r;
}
XrPosef relative(const XrPosef& a, const XrPosef& b) {           // b, given in a's space, in a's frame
    const XrQuaternionf back = conj(a.orientation);
    const Vec p = turn(back, Vec{b.position.x - a.position.x, b.position.y - a.position.y, b.position.z - a.position.z});
    XrPosef r; r.orientation = qmul(back, b.orientation); r.position = {p.x, p.y, p.z};
    return r;
}
// The screen drawn into the eyes' pictures with the guns, instead of as a layer of its own that the headset's
// software puts in front of or behind them (TC3_VR_SCREEN_IN_SCENE=1, 2026-12-06: under SteamVR the guns showed
// behind the screen). A vertex: position in the screen's frame, then u and v.
const char* const kScreenShader = R"(
cbuffer C : register(b0) { row_major float4x4 mvp; };
Texture2D picture : register(t0); SamplerState s : register(s0);
struct V { float4 p : SV_Position; float2 uv : TEXCOORD0; };
V vs(float3 pos : POSITION, float2 uv : TEXCOORD0) { V o; o.p = mul(mvp, float4(pos, 1)); o.uv = uv; return o; }
float4 ps(V i) : SV_Target { return float4(picture.Sample(s, i.uv).rgb, 1); }
)";
struct Eye { XrSwapchain chain = XR_NULL_HANDLE; std::vector<ID3D11RenderTargetView*> targets; ID3D11DepthStencilView* depth = nullptr; int w = 0, h = 0; };

// ---- the headset's thread ------------------------------------------------------------------------------------------
void headset() {
    XrGraphicsBindingD3D11KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR}; binding.device = g_device;
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO}; sci.next = &binding; sci.systemId = g_system;
    XrSession session = XR_NULL_HANDLE;
    if (!ok(X.xrCreateSession(g_instance, &sci, &session), "session")) return;
    XrReferenceSpaceCreateInfo rci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL; rci.poseInReferenceSpace.orientation.w = 1.0f;
    XrSpace local = XR_NULL_HANDLE;
    if (!ok(X.xrCreateReferenceSpace(session, &rci, &local), "reference space")) return;
    rci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;      // the head, for RECENTER VIEW
    XrSpace head = XR_NULL_HANDLE;
    if (!ok(X.xrCreateReferenceSpace(session, &rci, &head), "the head's space")) return;
    XrPosef screenAt{}; screenAt.orientation.w = 1.0f;          // the screen's place in LOCAL (RECENTER VIEW)

    // the screen: a swapchain of the shared texture's size (the same bytes, read as sRGB, as a monitor would)
    uint32_t formatCount = 0; X.xrEnumerateSwapchainFormats(session, 0, &formatCount, nullptr);
    std::vector<int64_t> formats(formatCount); X.xrEnumerateSwapchainFormats(session, formatCount, &formatCount, formats.data());
    if (std::find(formats.begin(), formats.end(), static_cast<int64_t>(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)) == formats.end()) { say("FAILED: the headset offers no 8-bit sRGB picture format"); return; }
    const int64_t format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    XrSwapchainCreateInfo wci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    wci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    wci.format = format; wci.sampleCount = 1; wci.width = g_width; wci.height = g_height; wci.faceCount = 1; wci.arraySize = 1; wci.mipCount = 1;
    XrSwapchain screen = XR_NULL_HANDLE;
    if (!ok(X.xrCreateSwapchain(session, &wci, &screen), "the screen's picture")) return;
    uint32_t imageCount = 0; X.xrEnumerateSwapchainImages(screen, 0, &imageCount, nullptr);
    std::vector<XrSwapchainImageD3D11KHR> images(imageCount, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
    X.xrEnumerateSwapchainImages(screen, imageCount, &imageCount, reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data()));
    // SMOOTH MOTION (DISPLAY in VR): the game's two newest pictures, kept here, mixed into the screen's image by a
    // small pass. They are read and written as sRGB, so the mix is of light, not of screen values.
    std::vector<ID3D11RenderTargetView*> screenTargets;
    ID3D11Texture2D* kept[2] = {};                               // 0 the newest, 1 the one before
    ID3D11ShaderResourceView* keptViews[2] = {};
    ID3D11VertexShader* mixVs = nullptr; ID3D11PixelShader* mixPs = nullptr; ID3D11Buffer* mixBuffer = nullptr;
    {
        for (const auto& image : images) {
            D3D11_RENDER_TARGET_VIEW_DESC rd{}; rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB; rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            ID3D11RenderTargetView* view = nullptr;
            g_device->CreateRenderTargetView(image.texture, &rd, &view);
            screenTargets.push_back(view);
        }
        bool made = true;
        for (const auto* view : screenTargets) made = made && view != nullptr;
        for (int i = 0; i < 2 && made; ++i) {
            D3D11_TEXTURE2D_DESC td{}; td.Width = g_width; td.Height = g_height; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
            td.SampleDesc.Count = 1; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SHADER_RESOURCE_VIEW_DESC sd{}; sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB; sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1;
            made = SUCCEEDED(g_device->CreateTexture2D(&td, nullptr, &kept[i])) && SUCCEEDED(g_device->CreateShaderResourceView(kept[i], &sd, &keptViews[i]));
        }
        static const char* const kMix = R"(
Texture2D newest : register(t0); Texture2D before : register(t1); SamplerState s : register(s0);
cbuffer M : register(b0) { float4 mix; };
struct B { float4 p : SV_Position; float2 uv : TEXCOORD0; };
B vs(uint id : SV_VertexID) { B o; o.uv = float2((id << 1) & 2, id & 2); o.p = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }
float4 ps(B i) : SV_Target { return float4(lerp(before.Sample(s, i.uv).rgb, newest.Sample(s, i.uv).rgb, mix.x), 1); }
)";
        ID3DBlob *v = nullptr, *p = nullptr, *e = nullptr;
        made = made && SUCCEEDED(D3DCompile(kMix, std::strlen(kMix), "mix", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &v, &e)) &&
               SUCCEEDED(D3DCompile(kMix, std::strlen(kMix), "mix", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &p, &e)) &&
               SUCCEEDED(g_device->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &mixVs)) &&
               SUCCEEDED(g_device->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &mixPs));
        D3D11_BUFFER_DESC md{}; md.ByteWidth = 16; md.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        made = made && SUCCEEDED(g_device->CreateBuffer(&md, nullptr, &mixBuffer));
        if (!made) { mixPs = nullptr; say("SMOOTH MOTION is not available (its set-up failed): the picture is shown as it is"); }
    }
    uint64_t keptCount = 0; bool keptTwo = false;

    // the guns' layer: a picture for each eye, and what draws boxes into it
    XrViewConfigurationView eyeViews[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    uint32_t eyeCount = 0;
    if (!ok(X.xrEnumerateViewConfigurationViews(g_instance, g_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &eyeCount, eyeViews), "the eyes' pictures") || eyeCount != 2) return;
    Eye eyes[2];
    for (int e = 0; e < 2; ++e) {
        Eye& eye = eyes[e];
        eye.w = static_cast<int>(eyeViews[e].recommendedImageRectWidth); eye.h = static_cast<int>(eyeViews[e].recommendedImageRectHeight);
        XrSwapchainCreateInfo eci = wci; eci.width = eye.w; eci.height = eye.h;
        if (!ok(X.xrCreateSwapchain(session, &eci, &eye.chain), "an eye's picture")) return;
        uint32_t n = 0; X.xrEnumerateSwapchainImages(eye.chain, 0, &n, nullptr);
        std::vector<XrSwapchainImageD3D11KHR> list(n, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
        X.xrEnumerateSwapchainImages(eye.chain, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(list.data()));
        for (const auto& image : list) {
            D3D11_RENDER_TARGET_VIEW_DESC rd{}; rd.Format = static_cast<DXGI_FORMAT>(format); rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            ID3D11RenderTargetView* view = nullptr;
            if (FAILED(g_device->CreateRenderTargetView(image.texture, &rd, &view))) { say("FAILED: an eye's render target"); return; }
            eye.targets.push_back(view);
        }
        D3D11_TEXTURE2D_DESC dd{}; dd.Width = eye.w; dd.Height = eye.h; dd.MipLevels = 1; dd.ArraySize = 1; dd.Format = DXGI_FORMAT_D32_FLOAT;
        dd.SampleDesc.Count = 1; dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        ID3D11Texture2D* depthTexture = nullptr;
        if (FAILED(g_device->CreateTexture2D(&dd, nullptr, &depthTexture)) || FAILED(g_device->CreateDepthStencilView(depthTexture, nullptr, &eye.depth))) { say("FAILED: an eye's depth"); return; }
    }
    ID3DBlob *vsCode = nullptr, *psCode = nullptr, *errors = nullptr;
    if (FAILED(D3DCompile(kShader, std::strlen(kShader), "gun", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsCode, &errors)) ||
        FAILED(D3DCompile(kShader, std::strlen(kShader), "gun", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psCode, &errors))) {
        say("FAILED: the gun's shader: %s", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?"); return;
    }
    ID3D11VertexShader* vertexShader = nullptr; ID3D11PixelShader* pixelShader = nullptr; ID3D11InputLayout* layout = nullptr;
    g_device->CreateVertexShader(vsCode->GetBufferPointer(), vsCode->GetBufferSize(), nullptr, &vertexShader);
    g_device->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &pixelShader);
    const D3D11_INPUT_ELEMENT_DESC elements[] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                                 {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    g_device->CreateInputLayout(elements, 2, vsCode->GetBufferPointer(), vsCode->GetBufferSize(), &layout);
    std::vector<float> cube;                                     // 36 corners: position, then the face's direction
    for (int axis = 0; axis < 3; ++axis) for (int side = -1; side <= 1; side += 2) {
        const int a = (axis + 1) % 3, b = (axis + 2) % 3;
        const float corners[6][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
        for (const auto& c : corners) {
            float p[3] = {}, n[3] = {};
            p[axis] = 0.5f * side; p[a] = c[0]; p[b] = c[1]; n[axis] = static_cast<float>(side);
            cube.insert(cube.end(), {p[0], p[1], p[2], n[0], n[1], n[2]});
        }
    }
    D3D11_BUFFER_DESC vd{}; vd.ByteWidth = static_cast<UINT>(cube.size() * sizeof(float)); vd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vdata{}; vdata.pSysMem = cube.data();
    ID3D11Buffer *vertices = nullptr, *constants = nullptr;
    g_device->CreateBuffer(&vd, &vdata, &vertices);
    D3D11_BUFFER_DESC cd{}; cd.ByteWidth = sizeof(Constants); cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    g_device->CreateBuffer(&cd, nullptr, &constants);
    D3D11_RASTERIZER_DESC rs{}; rs.FillMode = D3D11_FILL_SOLID; rs.CullMode = D3D11_CULL_NONE; rs.DepthClipEnable = TRUE;
    ID3D11RasterizerState* raster = nullptr; g_device->CreateRasterizerState(&rs, &raster);
    if (!vertexShader || !pixelShader || !layout || !vertices || !constants || !raster) { say("FAILED: the gun's drawing set-up"); return; }
    // the screen in the eyes' pictures (TC3_VR_SCREEN_IN_SCENE=1): a copy of the screen's image to read, a shader, and
    // room for three parts of up to 48 slices each
    // (under SteamVR always: there the screen's own layer covered the guns; the user tried this way there, "Both work")
    const bool inSceneWanted = g_steamVr.load() || [] { const char* e = std::getenv("TC3_VR_SCREEN_IN_SCENE"); return e && e[0] == '1'; }();
    ID3D11Texture2D* sceneTexture = nullptr; ID3D11ShaderResourceView* sceneView = nullptr; ID3D11Buffer* sceneVertices = nullptr;
    ID3D11VertexShader* sceneVs = nullptr; ID3D11PixelShader* scenePs = nullptr; ID3D11InputLayout* sceneLayout = nullptr; ID3D11SamplerState* sceneSampler = nullptr;
    constexpr int kSlices = 48, kSceneVertices = 3 * kSlices * 6;
    bool inScene = false;
    if (inSceneWanted) {
        D3D11_TEXTURE2D_DESC td{}; td.Width = g_width; td.Height = g_height; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
        td.SampleDesc.Count = 1; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{}; sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB; sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1;
        D3D11_BUFFER_DESC bd{}; bd.ByteWidth = kSceneVertices * 20; bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        D3D11_SAMPLER_DESC smp{}; smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; smp.MaxLOD = D3D11_FLOAT32_MAX;
        ID3DBlob *v = nullptr, *p = nullptr, *e = nullptr;
        const D3D11_INPUT_ELEMENT_DESC sceneElements[] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                                          {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0}};
        inScene = SUCCEEDED(g_device->CreateTexture2D(&td, nullptr, &sceneTexture)) && SUCCEEDED(g_device->CreateShaderResourceView(sceneTexture, &sd, &sceneView)) &&
                  SUCCEEDED(g_device->CreateBuffer(&bd, nullptr, &sceneVertices)) && SUCCEEDED(g_device->CreateSamplerState(&smp, &sceneSampler)) &&
                  SUCCEEDED(D3DCompile(kScreenShader, std::strlen(kScreenShader), "screen", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &v, &e)) &&
                  SUCCEEDED(D3DCompile(kScreenShader, std::strlen(kScreenShader), "screen", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &p, &e)) &&
                  SUCCEEDED(g_device->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &sceneVs)) &&
                  SUCCEEDED(g_device->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &scenePs)) &&
                  SUCCEEDED(g_device->CreateInputLayout(sceneElements, 2, v->GetBufferPointer(), v->GetBufferSize(), &sceneLayout));
        say(inScene ? "the screen is drawn into the eyes' pictures with the guns (TC3_VR_SCREEN_IN_SCENE)" : "FAILED: the screen in the eyes' pictures: it stays a layer of its own");
    }
    struct ScenePart { Geo g; float f0 = 0, f1 = 1; };
    // The arcade gun (GUN MODEL: ARCADE): "Namco Arcade Gun" by Martoscar, CC BY 4.0 (see the folder's CREDITS.txt),
    // as the mesh file E:\Download\CrisisVR\tools\glb_to_mesh.py makes from it: "TC3G", the counts, each part's first
    // index and count (the soft surfaces, the hard surfaces, the screws, the lens), then position and normal for each
    // vertex in the hand's aim space, then the indices. Without the file ARCADE draws the boxes.
    ID3D11Buffer *gunVertices = nullptr, *gunIndices = nullptr;
    struct GunPart { uint32_t first, count; } gunParts[4] = {};
    {
        const char* named = std::getenv("TC3_MENU_ASSETS");
        const std::string file = std::string(named && *named ? named : "..\\..\\third_party\\quickmenu_assets") + "\\vr\\gun_arcade.mesh";
        if (FILE* f = std::fopen(file.c_str(), "rb")) {
            char magic[4] = {}; uint32_t counts[3] = {};
            if (std::fread(magic, 1, 4, f) == 4 && !std::memcmp(magic, "TC3G", 4) && std::fread(counts, 4, 3, f) == 3 && counts[2] == 4 &&
                counts[0] > 0 && counts[0] < 2000000 && counts[1] > 0 && counts[1] < 6000000 && std::fread(gunParts, sizeof(GunPart), 4, f) == 4) {
                std::vector<float> vs(static_cast<size_t>(counts[0]) * 6); std::vector<uint32_t> is(counts[1]);
                bool sound = std::fread(vs.data(), sizeof(float), vs.size(), f) == vs.size() && std::fread(is.data(), 4, is.size(), f) == is.size();
                for (const uint32_t i : is) sound = sound && i < counts[0];
                for (const GunPart& p : gunParts) sound = sound && p.first <= counts[1] && p.count <= counts[1] - p.first;
                if (sound) {
                    D3D11_BUFFER_DESC bd{}; bd.ByteWidth = static_cast<UINT>(vs.size() * sizeof(float)); bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
                    D3D11_SUBRESOURCE_DATA data{}; data.pSysMem = vs.data();
                    g_device->CreateBuffer(&bd, &data, &gunVertices);
                    bd.ByteWidth = static_cast<UINT>(is.size() * 4); bd.BindFlags = D3D11_BIND_INDEX_BUFFER; data.pSysMem = is.data();
                    g_device->CreateBuffer(&bd, &data, &gunIndices);
                }
            }
            std::fclose(f);
        }
        if (gunVertices && gunIndices) say("the arcade gun is loaded (%u triangles)", (gunParts[0].count + gunParts[1].count + gunParts[2].count + gunParts[3].count) / 3);
        else { gunVertices = nullptr; say("no arcade gun (%s): no gun is drawn in the hand", file.c_str()); }
    }

    // the controllers (Touch): the aim pose of each hand, the thumbstick, the grip
    XrActionSetCreateInfo asi{XR_TYPE_ACTION_SET_CREATE_INFO}; std::strcpy(asi.actionSetName, "gun"); std::strcpy(asi.localizedActionSetName, "Gun");
    XrActionSet set = XR_NULL_HANDLE;
    if (!ok(X.xrCreateActionSet(g_instance, &asi, &set), "action set")) return;
    XrPath hands[2] = {path("/user/hand/left"), path("/user/hand/right")};
    const auto action = [&](const char* name, const char* shown, XrActionType type) {
        XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO}; ai.actionType = type;
        std::strcpy(ai.actionName, name); std::strcpy(ai.localizedActionName, shown);
        ai.countSubactionPaths = 2; ai.subactionPaths = hands;
        XrAction a = XR_NULL_HANDLE; ok(X.xrCreateAction(set, &ai, &a), name); return a;
    };
    const XrAction aim = action("aim", "Aim", XR_ACTION_TYPE_POSE_INPUT), stick = action("stick", "Thumbstick", XR_ACTION_TYPE_VECTOR2F_INPUT);
    const XrAction grip = action("grip", "Grip", XR_ACTION_TYPE_FLOAT_INPUT), trigger = action("trigger", "Trigger", XR_ACTION_TYPE_FLOAT_INPUT);
    const XrAction low = action("low", "A or X", XR_ACTION_TYPE_BOOLEAN_INPUT), high = action("high", "B or Y", XR_ACTION_TYPE_BOOLEAN_INPUT);
    const XrAction click = action("click", "Thumbstick click", XR_ACTION_TYPE_BOOLEAN_INPUT), menu = action("menu", "Menu", XR_ACTION_TYPE_BOOLEAN_INPUT);
    const XrAction buzz = action("buzz", "Buzz", XR_ACTION_TYPE_VIBRATION_OUTPUT);
    const XrActionSuggestedBinding bindings[] = {
        {aim, path("/user/hand/left/input/aim/pose")}, {aim, path("/user/hand/right/input/aim/pose")},
        {stick, path("/user/hand/left/input/thumbstick")}, {stick, path("/user/hand/right/input/thumbstick")},
        {grip, path("/user/hand/left/input/squeeze/value")}, {grip, path("/user/hand/right/input/squeeze/value")},
        {trigger, path("/user/hand/left/input/trigger/value")}, {trigger, path("/user/hand/right/input/trigger/value")},
        {low, path("/user/hand/left/input/x/click")}, {low, path("/user/hand/right/input/a/click")},
        {high, path("/user/hand/left/input/y/click")}, {high, path("/user/hand/right/input/b/click")},
        {click, path("/user/hand/left/input/thumbstick/click")}, {click, path("/user/hand/right/input/thumbstick/click")},
        {menu, path("/user/hand/left/input/menu/click")},
        {buzz, path("/user/hand/left/output/haptic")}, {buzz, path("/user/hand/right/output/haptic")}};
    XrInteractionProfileSuggestedBinding suggest{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    suggest.interactionProfile = path("/interaction_profiles/oculus/touch_controller");
    suggest.countSuggestedBindings = static_cast<uint32_t>(std::size(bindings)); suggest.suggestedBindings = bindings;
    if (!ok(X.xrSuggestInteractionProfileBindings(g_instance, &suggest), "Touch controller bindings")) return;
    XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO}; attach.countActionSets = 1; attach.actionSets = &set;
    if (!ok(X.xrAttachSessionActionSets(session, &attach), "attach actions")) return;
    XrSpace aimSpace[2] = {};
    for (int h = 0; h < 2; ++h) {
        XrActionSpaceCreateInfo si{XR_TYPE_ACTION_SPACE_CREATE_INFO}; si.action = aim; si.subactionPath = hands[h]; si.poseInActionSpace.orientation.w = 1.0f;
        ok(X.xrCreateActionSpace(session, &si, &aimSpace[h]), "aim space");
    }
    say("headset ready: screen %d x %d, eyes %d x %d", g_width, g_height, eyes[0].w, eyes[0].h);

    bool running = false, done = false, triggerBefore[2] = {}, heldBefore = false;
    Geo frozen;                                                  // the screen as it was when a slider row was taken hold of
    long long frames = 0, lastFrames = 0; int reports = 0;
    auto lastSay = std::chrono::steady_clock::now();
    while (!done) {
        XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
        while (X.xrPollEvent(g_instance, &event) == XR_SUCCESS) {
            if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                const auto* changed = reinterpret_cast<const XrEventDataSessionStateChanged*>(&event);
                say("session state %d", static_cast<int>(changed->state));
                if (changed->state == XR_SESSION_STATE_READY) {
                    XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO}; begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    running = ok(X.xrBeginSession(session, &begin), "begin session");
                } else if (changed->state == XR_SESSION_STATE_STOPPING) { X.xrEndSession(session); running = false; }
                else if (changed->state == XR_SESSION_STATE_EXITING) {
                    // closed from inside the headset: the game closes too (the user, 2026-12-05: it went on running on
                    // the desktop), the same way as its window's own close button
                    done = true;
                    if (g_window) { say("closed in the headset: closing the game"); PostMessageA(g_window, WM_CLOSE, 0, 0); }
                } else if (changed->state == XR_SESSION_STATE_LOSS_PENDING) done = true;
            } else if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) done = true;
            event = XrEventDataBuffer{XR_TYPE_EVENT_DATA_BUFFER};
        }
        if (!running) {
            { std::lock_guard<std::mutex> lock(g_gunMutex); g_gunLive = false; }
            std::this_thread::sleep_for(std::chrono::milliseconds(50)); continue;
        }

        XrFrameState frame{XR_TYPE_FRAME_STATE};
        if (!ok(X.xrWaitFrame(session, nullptr, &frame), "wait frame")) break;
        X.xrBeginFrame(session, nullptr);
        ++frames;

        XrActiveActionSet active{set, XR_NULL_PATH};
        XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO}; sync.countActiveActionSets = 1; sync.activeActionSets = &active;
        X.xrSyncActions(session, &sync);
        // the screen as the settings have it now (the Quick Menu's VR tab), and each hand's part: the gun hand is the
        // one chosen there, the other is the second gun when DOUBLE GUN is on and idle otherwise
        Tc3Settings& settings = tc3Settings();
        Geo live;
        live.width = std::clamp(settings.vrSize.load(std::memory_order_relaxed), 200, 1600) / 100.0f;
        live.distance = std::clamp(settings.vrDistance.load(std::memory_order_relaxed), 150, 1600) / 100.0f;
        live.height = settings.aspect.load(std::memory_order_relaxed) == 1 ? live.width * 9.0f / 16.0f : live.width * static_cast<float>(g_height) / static_cast<float>(g_width);
        live.curve = g_cylinder ? std::clamp(settings.vrCurve.load(std::memory_order_relaxed), 0, 2) : 0;
        const int gunHand = settings.vrGunHand.load(std::memory_order_relaxed) == 0 ? 0 : 1;
        const bool doubleGun = settings.vrDoubleGun.load(std::memory_order_relaxed) == 1;
        // a held slider row (tc3VrHold): the screen as it was when the row was taken hold of
        bool held; float holdTop, holdBottom;
        { std::lock_guard<std::mutex> lock(g_gunMutex); held = g_hold; holdTop = g_holdTop; holdBottom = g_holdBottom; }
        if (held && !heldBefore) frozen = live;
        heldBefore = held;
        const Geo& aimed = held ? frozen : live;

        unsigned buttons[2] = {};
        for (int h = 0; h < 2; ++h) {
            XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO}; get.subactionPath = hands[h];
            const auto value = [&](XrAction a) { get.action = a; XrActionStateFloat f{XR_TYPE_ACTION_STATE_FLOAT}; X.xrGetActionStateFloat(session, &get, &f); return f.isActive ? f.currentState : 0.0f; };
            const auto pressed = [&](XrAction a) { get.action = a; XrActionStateBoolean b{XR_TYPE_ACTION_STATE_BOOLEAN}; X.xrGetActionStateBoolean(session, &get, &b); return b.isActive && b.currentState; };
            // (the trigger lets go below where it took hold, so a finger resting at the edge does not chatter)
            const bool pulled = value(trigger) > (triggerBefore[h] ? 0.35f : 0.55f);
            if (pulled && !triggerBefore[h] && (h == gunHand || doubleGun)) {       // a short buzz in a gun hand that fires
                XrHapticVibration vibration{XR_TYPE_HAPTIC_VIBRATION}; vibration.amplitude = 0.7f; vibration.duration = 30000000; vibration.frequency = XR_FREQUENCY_UNSPECIFIED;
                XrHapticActionInfo hi{XR_TYPE_HAPTIC_ACTION_INFO}; hi.action = buzz; hi.subactionPath = hands[h];
                X.xrApplyHapticFeedback(session, &hi, reinterpret_cast<const XrHapticBaseHeader*>(&vibration));
            }
            triggerBefore[h] = pulled;
            if (pulled) buttons[h] |= kTc3VrTrigger;
            if (value(grip) > 0.7f) buttons[h] |= kTc3VrGrip;
            if (pressed(low)) buttons[h] |= kTc3VrLow;
            if (pressed(high)) buttons[h] |= kTc3VrHigh;
            if (pressed(click)) buttons[h] |= kTc3VrClick;
            get.action = stick; XrActionStateVector2f push{XR_TYPE_ACTION_STATE_VECTOR2F};
            X.xrGetActionStateVector2f(session, &get, &push);
            if (push.isActive) {
                if (push.currentState.y > 0.6f) buttons[h] |= kTc3VrUp;
                if (push.currentState.y < -0.6f) buttons[h] |= kTc3VrDown;
                if (push.currentState.x < -0.6f) buttons[h] |= kTc3VrLeft;
                if (push.currentState.x > 0.6f) buttons[h] |= kTc3VrRight;
            }
        }
        {
            XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO}; get.action = menu;
            XrActionStateBoolean b{XR_TYPE_ACTION_STATE_BOOLEAN}; X.xrGetActionStateBoolean(session, &get, &b);
            if (b.isActive && b.currentState) buttons[gunHand] |= kTc3VrMenuButton;
        }
        // RECENTER VIEW: asked for by the Quick Menu, or the thumbstick held in for a second (its press opened the
        // Quick Menu, which is closed again). The screen goes to straight ahead of the head, level, at its height.
        {
            static auto clickSince = std::chrono::steady_clock::time_point{};
            static bool clickHeld = false, clickUsed = false;
            const bool click = ((buttons[0] | buttons[1]) & kTc3VrClick) != 0;
            const auto clockNow = std::chrono::steady_clock::now();
            if (click && !clickHeld) { clickSince = clockNow; clickUsed = false; }
            clickHeld = click;
            if (click && !clickUsed && clockNow - clickSince >= std::chrono::seconds(1)) { clickUsed = true; g_recenterAsked = true; tc3QuickMenuClose(); }
        }
        if (g_recenterAsked.exchange(false)) {
            XrSpaceLocation h{XR_TYPE_SPACE_LOCATION};
            if (XR_SUCCEEDED(X.xrLocateSpace(head, local, frame.predictedDisplayTime, &h)) &&
                (h.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) && (h.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
                const Vec f = turn(h.pose.orientation, Vec{0, 0, -1});
                const float yaw = std::atan2(-f.x, -f.z);         // a turn about the upright axis that faces -z along f
                screenAt.orientation = XrQuaternionf{0.0f, std::sin(yaw * 0.5f), 0.0f, std::cos(yaw * 0.5f)};
                screenAt.position = h.pose.position;
                say("recentred: the screen faces %.0f degrees, its middle at %.2f m height", yaw * 57.29578f, h.pose.position.y);
            } else say("recenter asked for, but the headset's place is not known now");
        }
        // where each hand's gun points: its aim pose, tipped by GUN ANGLE, against the screen
        const float tip = (std::clamp(settings.vrGunTilt.load(std::memory_order_relaxed), 0, 90) - 60) * 3.14159265f / 180.0f;
        XrPosef handPose[2]; bool handTracked[2] = {}; float reach[2] = {12.0f, 12.0f};      // reach: how far each aim line runs
        Tc3VrGun guns2[2];
        for (int h = 0; h < 2; ++h) {
            XrSpaceLocation at{XR_TYPE_SPACE_LOCATION};
            handTracked[h] = XR_SUCCEEDED(X.xrLocateSpace(aimSpace[h], local, frame.predictedDisplayTime, &at)) &&
                             (at.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) && (at.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT);
            // tipped about the hand's own side-to-side axis (a turn of `tip` about x, applied in the hand's frame)
            const XrQuaternionf q = at.pose.orientation, r{std::sin(tip * 0.5f), 0, 0, std::cos(tip * 0.5f)};
            at.pose.orientation = XrQuaternionf{q.w * r.x + q.x * r.w + q.y * r.z - q.z * r.y, q.w * r.y - q.x * r.z + q.y * r.w + q.z * r.x,
                                                q.w * r.z + q.x * r.y - q.y * r.x + q.z * r.w, q.w * r.w - q.x * r.x - q.y * r.y - q.z * r.z};
            handPose[h] = at.pose;
            guns2[h].buttons = buttons[h];
            if (!handTracked[h]) continue;
            float u = 0, v = 0, t = 0;
            if (hit(aimed, relative(screenAt, at.pose), u, v, t)) { reach[h] = t; guns2[h].on = true; guns2[h].u = u; guns2[h].v = v; }
        }
        {
            std::lock_guard<std::mutex> lock(g_gunMutex);
            g_gun = guns2[gunHand]; g_gunOther = guns2[1 - gunHand];
            g_gunLive = frame.shouldRender != XR_FALSE;          // the headset is worn: its controllers are the guns
            g_gunTwo = g_gunLive && doubleGun;
        }
        const Tc3VrGun& gunNow = guns2[gunHand];
        g_rate.store(static_cast<int>(std::lround(1e9 / static_cast<double>(frame.predictedDisplayPeriod))), std::memory_order_relaxed);

        // The screen: one flat or curved layer, or while a slider row is held three: the picture above and below the
        // row on the screen as it is now, and the row itself on the screen as it was when taken hold of.
        XrCompositionLayerQuad quads[3] = {{XR_TYPE_COMPOSITION_LAYER_QUAD}, {XR_TYPE_COMPOSITION_LAYER_QUAD}, {XR_TYPE_COMPOSITION_LAYER_QUAD}};
        XrCompositionLayerCylinderKHR bends[3] = {{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR}, {XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR}, {XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR}};
        XrCompositionLayerProjection guns{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        XrCompositionLayerProjectionView gunViews[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}, {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
        const XrCompositionLayerBaseHeader* layers[4] = {};
        uint32_t layerCount = 0;
        int parts = 0;
        ScenePart sceneParts[3];
        // one part of the picture, from v0 to v1 of its height, on the screen `g`
        const auto part = [&](const Geo& g, float v0, float v1) {
            const int y0 = std::clamp(static_cast<int>(std::lround(v0 * g_height)), 0, g_height), y1 = std::clamp(static_cast<int>(std::lround(v1 * g_height)), 0, g_height);
            if (y1 - y0 < 2 || parts >= 3) return;
            const float f0 = static_cast<float>(y0) / g_height, f1 = static_cast<float>(y1) / g_height;
            if (inScene) { sceneParts[parts++] = ScenePart{g, f0, f1}; return; }
            const float high = g.height * (f1 - f0), y = g.height * (0.5f - (f0 + f1) * 0.5f);
            XrSwapchainSubImage image{}; image.swapchain = screen; image.imageRect.offset = {0, y0}; image.imageRect.extent = {g_width, y1 - y0};
            if (g.curve == 0) {
                XrCompositionLayerQuad& q = quads[parts];
                q.space = local; q.eyeVisibility = XR_EYE_VISIBILITY_BOTH; q.subImage = image;
                XrPosef at{}; at.orientation.w = 1.0f; at.position = {0.0f, y, -g.distance};
                q.pose = compose(screenAt, at);
                q.size = {g.width, high};
                layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&q);
            } else {
                XrCompositionLayerCylinderKHR& c = bends[parts];
                const float radius = g.radius();
                c.space = local; c.eyeVisibility = XR_EYE_VISIBILITY_BOTH; c.subImage = image;
                XrPosef at{}; at.orientation.w = 1.0f; at.position = {0.0f, y, -g.distance + radius};
                c.pose = compose(screenAt, at);
                c.radius = radius; c.centralAngle = g.width / radius; c.aspectRatio = g.width / high;
                layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&c);
            }
            ++parts;
        };
        if (frame.shouldRender) {
            uint32_t index = 0;
            XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO}; wait.timeout = XR_INFINITE_DURATION;
            if (XR_SUCCEEDED(X.xrAcquireSwapchainImage(screen, nullptr, &index)) && XR_SUCCEEDED(X.xrWaitSwapchainImage(screen, &wait))) {
                // the game's newest frame as it is; or with SMOOTH MOTION, where the headset's rate is not a multiple
                // of the game's 60, a mix of its two newest by how far the time is from one to the next
                const int rateNow = g_rate.load(std::memory_order_relaxed);
                if (mixPs && settings.vrSmooth.load(std::memory_order_relaxed) == 1 && rateNow > 0 && rateNow % 60 != 0) {
                    const uint64_t count = g_shownCount.load(std::memory_order_relaxed);
                    if (count != keptCount) {
                        if (keptCount != 0) { g_context->CopyResource(kept[1], kept[0]); keptTwo = true; }
                        g_context->CopyResource(kept[0], g_shared);
                        keptCount = count;
                    }
                    LARGE_INTEGER now, frequency; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&frequency);
                    const double since = static_cast<double>(now.QuadPart - g_shownAt.load(std::memory_order_relaxed)) / static_cast<double>(frequency.QuadPart);
                    const float mix[4] = {keptTwo ? static_cast<float>(std::clamp(since * 59.94, 0.0, 1.0)) : 1.0f, 0, 0, 0};
                    g_context->UpdateSubresource(mixBuffer, 0, nullptr, mix, 0, 0);
                    g_context->OMSetRenderTargets(1, &screenTargets[index], nullptr);
                    const D3D11_VIEWPORT whole{0, 0, static_cast<float>(g_width), static_cast<float>(g_height), 0, 1};
                    g_context->RSSetViewports(1, &whole); g_context->RSSetState(raster);
                    g_context->IASetInputLayout(nullptr); g_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    g_context->VSSetShader(mixVs, nullptr, 0); g_context->PSSetShader(mixPs, nullptr, 0);
                    g_context->PSSetShaderResources(0, 2, keptViews); g_context->PSSetConstantBuffers(0, 1, &mixBuffer);
                    g_context->Draw(3, 0);
                    ID3D11ShaderResourceView* nothing[2] = {}; g_context->PSSetShaderResources(0, 2, nothing);
                    ID3D11RenderTargetView* none = nullptr; g_context->OMSetRenderTargets(1, &none, nullptr);
                } else {
                    keptCount = 0; keptTwo = false;
                    g_context->CopyResource(images[index].texture, g_shared);
                }
                if (inScene) g_context->CopyResource(sceneTexture, images[index].texture);
                XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                X.xrReleaseSwapchainImage(screen, &release);
                if (held && holdBottom > holdTop) { part(live, 0.0f, holdTop); part(live, holdBottom, 1.0f); part(frozen, holdTop, holdBottom); }
                else part(live, 0.0f, 1.0f);
            }
            XrViewLocateInfo vli{XR_TYPE_VIEW_LOCATE_INFO}; vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            vli.displayTime = frame.predictedDisplayTime; vli.space = local;
            XrViewState viewState{XR_TYPE_VIEW_STATE}; XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}}; uint32_t viewCount = 0;
            int sceneCount = 0;                                  // the screen's corners, in its own frame, for both eyes
            if (inScene && parts > 0) {
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (SUCCEEDED(g_context->Map(sceneVertices, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                    float* out = static_cast<float*>(mapped.pData);
                    const auto put = [&](float x, float y, float z, float u, float v) { *out++ = x; *out++ = y; *out++ = z; *out++ = u; *out++ = v; ++sceneCount; };
                    for (int k = 0; k < parts; ++k) {
                        const ScenePart& sp = sceneParts[k];
                        const float top = sp.g.height * (0.5f - sp.f0), bottom = sp.g.height * (0.5f - sp.f1);
                        const int slices = sp.g.curve == 0 ? 1 : kSlices;
                        const float r = sp.g.curve == 0 ? 0.0f : sp.g.radius(), cz = -sp.g.distance + r, angle = sp.g.curve == 0 ? 0.0f : sp.g.width / r;
                        const auto at = [&](int i, float& x, float& z) {
                            const float s = static_cast<float>(i) / slices;
                            if (sp.g.curve == 0) { x = (s - 0.5f) * sp.g.width; z = -sp.g.distance; }
                            else { const float a = (s - 0.5f) * angle; x = r * std::sin(a); z = cz - r * std::cos(a); }
                        };
                        for (int i = 0; i < slices; ++i) {
                            float xa, za, xb, zb; at(i, xa, za); at(i + 1, xb, zb);
                            const float ua = static_cast<float>(i) / slices, ub = static_cast<float>(i + 1) / slices;
                            put(xa, top, za, ua, sp.f0); put(xa, bottom, za, ua, sp.f1); put(xb, top, zb, ub, sp.f0);
                            put(xb, top, zb, ub, sp.f0); put(xa, bottom, za, ua, sp.f1); put(xb, bottom, zb, ub, sp.f1);
                        }
                    }
                    g_context->Unmap(sceneVertices, 0);
                }
            }
            bool drawn = XR_SUCCEEDED(X.xrLocateViews(session, &vli, &viewState, 2, &viewCount, views)) && viewCount == 2 &&
                         (viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) && (viewState.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT);
            for (int e = 0; e < 2 && drawn; ++e) {
                Eye& eye = eyes[e];
                uint32_t at = 0;
                if (XR_FAILED(X.xrAcquireSwapchainImage(eye.chain, nullptr, &at)) || XR_FAILED(X.xrWaitSwapchainImage(eye.chain, &wait))) { drawn = false; break; }
                const float clear[4] = {0, 0, 0, 0};
                g_context->ClearRenderTargetView(eye.targets[at], clear);
                g_context->ClearDepthStencilView(eye.depth, D3D11_CLEAR_DEPTH, 1.0f, 0);
                g_context->OMSetRenderTargets(1, &eye.targets[at], eye.depth);
                const D3D11_VIEWPORT port{0, 0, static_cast<float>(eye.w), static_cast<float>(eye.h), 0, 1};
                g_context->RSSetViewports(1, &port); g_context->RSSetState(raster);
                if (sceneCount > 0) {
                    const Mat sceneMvp = mul(mul(projection(views[e].fov, 0.03f, 60.0f), inverseRigid(fromPose(views[e].pose))), fromPose(screenAt));
                    Constants c{}; c.mvp = sceneMvp;
                    g_context->UpdateSubresource(constants, 0, nullptr, &c, 0, 0);
                    const UINT sceneStride = 20, sceneOffset = 0;
                    g_context->IASetInputLayout(sceneLayout); g_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    g_context->IASetVertexBuffers(0, 1, &sceneVertices, &sceneStride, &sceneOffset);
                    g_context->VSSetShader(sceneVs, nullptr, 0); g_context->PSSetShader(scenePs, nullptr, 0);
                    g_context->VSSetConstantBuffers(0, 1, &constants);
                    g_context->PSSetShaderResources(0, 1, &sceneView); g_context->PSSetSamplers(0, 1, &sceneSampler);
                    g_context->Draw(static_cast<UINT>(sceneCount), 0);
                    ID3D11ShaderResourceView* nothing = nullptr; g_context->PSSetShaderResources(0, 1, &nothing);
                }
                g_context->IASetInputLayout(layout); g_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                const UINT stride = 24, offset = 0;
                g_context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
                g_context->VSSetShader(vertexShader, nullptr, 0); g_context->PSSetShader(pixelShader, nullptr, 0);
                g_context->VSSetConstantBuffers(0, 1, &constants); g_context->PSSetConstantBuffers(0, 1, &constants);
                const Mat viewProjection = mul(projection(views[e].fov, 0.03f, 60.0f), inverseRigid(fromPose(views[e].pose)));
                const auto box = [&](const Mat& hand, Vec centre, Vec size, float pitch, const float* colour) {
                    Constants c{}; c.world = mul(hand, boxAt(centre, size, pitch)); c.mvp = mul(viewProjection, c.world);
                    c.colour[0] = colour[0]; c.colour[1] = colour[1]; c.colour[2] = colour[2]; c.colour[3] = 0;   // as it is: not lit
                    g_context->UpdateSubresource(constants, 0, nullptr, &c, 0, 0);
                    g_context->Draw(36, 0);
                };
                for (int h = 0; h < 2; ++h) {
                    if (!handTracked[h]) continue;
                    const Mat hand = fromPose(handPose[h]);
                    if (h != gunHand && !doubleGun) continue;    // the other hand holds nothing unless it is the second gun
                    // the arcade gun: blue in the gun hand, pink as the second gun (the arcade's pair). The orange
                    // GunCon of boxes this began with, and the choice of model, were retired on 2026-12-05 (the user).
                    if (gunVertices) {
                        // (colours are given as light, not as screen values: the target is sRGB)
                        static const float kBlue[3] = {0.04f, 0.43f, 1.0f}, kPink[3] = {1.0f, 0.17f, 0.45f}, kScrew[3] = {0.45f, 0.45f, 0.42f}, kLens[3] = {0.22f, 0.02f, 0.02f};
                        const float* body = h == gunHand ? kBlue : kPink;
                        const float soft[3] = {body[0] * 0.72f, body[1] * 0.72f, body[2] * 0.72f};
                        const float* colours[4] = {soft, body, kScrew, kLens};
                        g_context->IASetVertexBuffers(0, 1, &gunVertices, &stride, &offset);
                        g_context->IASetIndexBuffer(gunIndices, DXGI_FORMAT_R32_UINT, 0);
                        for (int p = 0; p < 4; ++p) {
                            Constants c{}; c.world = hand; c.mvp = mul(viewProjection, hand);
                            c.colour[0] = colours[p][0]; c.colour[1] = colours[p][1]; c.colour[2] = colours[p][2]; c.colour[3] = 1;
                            c.eye[0] = views[e].pose.position.x; c.eye[1] = views[e].pose.position.y; c.eye[2] = views[e].pose.position.z;
                            g_context->UpdateSubresource(constants, 0, nullptr, &c, 0, 0);
                            g_context->DrawIndexed(gunParts[p].count, gunParts[p].first, 0);
                        }
                        g_context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);     // the box's again (the aim line)
                    }
                    // the aim line, from the muzzle to the screen (or 12 m): only while the Quick Menu is open, for
                    // pointing at it; in play the crosshair does that
                    if (tc3QuickMenuOpen() && reach[h] > 0.2f) {
                        const float red[3] = {0.90f, 0.10f, 0.12f}, length = reach[h] - 0.15f;
                        box(hand, Vec{0, 0, -0.15f - length * 0.5f}, Vec{0.003f, 0.003f, length}, 0, red);
                    }
                }
                ID3D11RenderTargetView* none = nullptr; g_context->OMSetRenderTargets(1, &none, nullptr);
                XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                X.xrReleaseSwapchainImage(eye.chain, &release);
                gunViews[e].pose = views[e].pose; gunViews[e].fov = views[e].fov;
                gunViews[e].subImage.swapchain = eye.chain; gunViews[e].subImage.imageRect.extent = {eye.w, eye.h};
            }
            if (drawn) {
                guns.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT; guns.space = local; guns.viewCount = 2; guns.views = gunViews;
                layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&guns);
            }
        }
        XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
        end.displayTime = frame.predictedDisplayTime; end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        end.layerCount = layerCount; end.layers = layers;
        X.xrEndFrame(session, &end);

        // every second for the first ten, then every ten: the headset's rate and what is tracked
        const auto now = std::chrono::steady_clock::now();
        const double span = std::chrono::duration<double>(now - lastSay).count();
        if (span >= (reports < 10 ? 1.0 : 10.0)) {
            say("headset %.1f a second (it says %.1f), %s, hands %s%s, gun %s %s u %.3f v %.3f buttons %03x, screen %.1f m wide, %.1f m away, curve %d%s", (frames - lastFrames) / span,
                1e9 / static_cast<double>(frame.predictedDisplayPeriod), frame.shouldRender ? "shown" : "not shown (headset off?)",
                handTracked[0] ? "L" : "-", handTracked[1] ? "R" : "-", gunHand ? "right" : "left", gunNow.on ? "on screen" : "off screen", gunNow.u, gunNow.v,
                gunNow.buttons, live.width, live.distance, live.curve, held ? ", a slider held" : "");
            lastSay = now; lastFrames = frames; ++reports;
        }
    }
    { std::lock_guard<std::mutex> lock(g_gunMutex); g_gunLive = false; }
    say("the headset's session ended: the game goes on in its window");
}

// The runtime, the headset and the graphics card it is on; the Direct3D 11 device on that card. False: no headset.
bool findHeadset() {
    if (!loadXr()) return false;
    XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
    std::strcpy(ici.applicationInfo.applicationName, "Crisis Launcher game");
    ici.applicationInfo.applicationVersion = 1;
    ici.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    // a curved screen is a cylinder layer, where the runtime has them (the VR tab's CURVE; flat without)
    uint32_t offered = 0; X.xrEnumerateInstanceExtensionProperties(nullptr, 0, &offered, nullptr);
    std::vector<XrExtensionProperties> list(offered, {XR_TYPE_EXTENSION_PROPERTIES});
    X.xrEnumerateInstanceExtensionProperties(nullptr, offered, &offered, list.data());
    for (const auto& e : list) if (!std::strcmp(e.extensionName, XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME)) g_cylinder = true;
    const char* extensions[2] = {XR_KHR_D3D11_ENABLE_EXTENSION_NAME, XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME};
    ici.enabledExtensionCount = g_cylinder ? 2 : 1; ici.enabledExtensionNames = extensions;
    if (!ok(X.xrCreateInstance(&ici, &g_instance), "no OpenXR runtime answered (is the headset's software running?)")) return false;
    XrInstanceProperties props{XR_TYPE_INSTANCE_PROPERTIES};
    X.xrGetInstanceProperties(g_instance, &props);
    XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO}; sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (!ok(X.xrGetSystem(g_instance, &sgi, &g_system), "no headset found (plugged in and switched on?)")) return false;
    XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
    X.xrGetSystemProperties(g_instance, g_system, &sp);
    XrGraphicsRequirementsD3D11KHR need{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
    PFN_xrGetD3D11GraphicsRequirementsKHR getRequirements = nullptr;      // an extension's function: asked for by name
    if (!ok(X.xrGetInstanceProcAddr(g_instance, "xrGetD3D11GraphicsRequirementsKHR", reinterpret_cast<PFN_xrVoidFunction*>(&getRequirements)), "Direct3D 11 support in the runtime") || !getRequirements) return false;
    if (!ok(getRequirements(g_instance, g_system, &need), "graphics requirements")) return false;
    IDXGIFactory1* factory = nullptr; IDXGIAdapter1* adapter = nullptr; DXGI_ADAPTER_DESC1 description{};
    CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory));
    for (UINT i = 0; factory && factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        adapter->GetDesc1(&description);
        if (!std::memcmp(&description.AdapterLuid, &need.adapterLuid, sizeof(LUID))) break;
        adapter->Release(); adapter = nullptr;
    }
    if (!adapter) { say("FAILED: the headset's graphics card was not found"); return false; }
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    if (FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &g_device, nullptr, &g_context)) &&
        FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, levels + 1, 1, D3D11_SDK_VERSION, &g_device, nullptr, &g_context))) { say("FAILED: Direct3D 11 on the headset's graphics card"); return false; }
    char card[160] = ""; WideCharToMultiByte(CP_UTF8, 0, description.Description, -1, card, sizeof(card), nullptr, nullptr);
    say("runtime %s, headset %s, graphics card %s", props.runtimeName, sp.systemName, card);
    g_steamVr = std::strstr(props.runtimeName, "SteamVR") != nullptr;
    // the renderer must draw on the same card for the texture to be shared: it chooses by name (the bridge's
    // RRV_PCSX2_GS_ADAPTER; left alone if the launcher already set one)
    if (!std::getenv("RRV_PCSX2_GS_ADAPTER")) { SetEnvironmentVariableA("RRV_PCSX2_GS_ADAPTER", card); _putenv_s("RRV_PCSX2_GS_ADAPTER", card); }
    return true;
}
}  // namespace

namespace {
// TC3_VR_GUN_TEST=<u>:<v>:<buttons, hex>[:<buttons, hex>] (test, no headset): a gun hand that points there, holds the
// first buttons from 15 to 15.5 s after it is first asked for, and the second ones from 18 s on
bool testGun(Tc3VrGun& gun) {
    static const struct Test { bool on = false; double u = 0, v = 0; unsigned buttons = 0, later = 0; std::chrono::steady_clock::time_point from; } test = [] {
        Test t; const char* e = std::getenv("TC3_VR_GUN_TEST");
        t.on = e && std::sscanf(e, "%lf:%lf:%x:%x", &t.u, &t.v, &t.buttons, &t.later) >= 3; t.from = std::chrono::steady_clock::now();
        return t;
    }();
    if (!test.on) return false;
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - test.from).count();
    gun.on = true; gun.u = test.u; gun.v = test.v; gun.buttons = s >= 15.0 && s < 15.5 ? test.buttons : s >= 18.0 ? test.later : 0;
    return true;
}
}
void tc3VrRecenter() { g_recenterAsked = true; }
bool tc3VrActive() {
    Tc3VrGun gun;
    if (testGun(gun)) return true;
    std::lock_guard<std::mutex> lock(g_gunMutex);
    return g_gunLive;
}
bool tc3VrGun2(Tc3VrGun& gun) {
    std::lock_guard<std::mutex> lock(g_gunMutex);
    gun = g_gunOther;
    return g_gunTwo;
}
int tc3VrRate() { return g_rate.load(std::memory_order_relaxed); }
void tc3VrHold(bool held, double top, double bottom) {
    std::lock_guard<std::mutex> lock(g_gunMutex);
    g_hold = held; g_holdTop = static_cast<float>(top); g_holdBottom = static_cast<float>(bottom);
}

bool tc3VrGun(Tc3VrGun& gun) {
    if (testGun(gun)) return true;
    std::lock_guard<std::mutex> lock(g_gunMutex);
    gun = g_gun;
    return g_gunLive;
}

void* tc3VrWindow() { return g_window; }
void tc3VrFrameShown() {
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    g_shownAt.store(now.QuadPart, std::memory_order_relaxed);
    g_shownCount.fetch_add(1, std::memory_order_relaxed);
}

void tc3VrBeforeRenderer(void* window, int width, int height) {
    if (g_shared || width <= 0 || height <= 0) return;
    const char* vr = std::getenv("TC3_VR");
    if (vr && vr[0] == '1') {
        // Asked on a thread of its own with a time limit: a headset's software that is running but not answering
        // never returns from the first call (seen with Meta's on 2026-12-05: the game hung before its first
        // picture). After the limit the game goes on in its window; the thread is left to itself.
        struct Probe { std::mutex mutex; std::condition_variable changed; bool done = false, found = false; };
        const auto probe = std::make_shared<Probe>();
        std::thread([probe] {
            const bool found = findHeadset();
            { std::lock_guard<std::mutex> lock(probe->mutex); probe->found = found; probe->done = true; }
            probe->changed.notify_all();
        }).detach();
        bool answered = false, found = false;
        {
            std::unique_lock<std::mutex> lock(probe->mutex);
            answered = probe->changed.wait_for(lock, std::chrono::seconds(6), [&] { return probe->done; });
            found = answered && probe->found;
        }
        if (!answered) { say("the headset's software did not answer in 6 s: the game runs in its window (start that software, then the game again)"); return; }
        if (!found) { say("no headset: the game runs in its window as usual"); return; }
        // The picture's size: as tall as the screen the window is on, 4:3 (at least 1080 lines, at most 2160): the
        // most the window can show once it fills that screen, whatever size it starts at. (It was the window's size
        // at this moment, and a sharper picture later was scaled down into it: 1226 x 920 from a launcher install.)
        int high = std::max(height, 1080);
        MONITORINFO monitor{}; monitor.cbSize = sizeof(monitor);
        if (GetMonitorInfoW(MonitorFromWindow(static_cast<HWND>(window), MONITOR_DEFAULTTONEAREST), &monitor))
            high = std::clamp(static_cast<int>(monitor.rcMonitor.bottom - monitor.rcMonitor.top), 1080, 2160);
        if (!makeShared(high * 4 / 3, high)) return;
        g_window = static_cast<HWND>(window);
        std::thread(headset).detach();
        return;
    }
    const char* test = std::getenv("TC3_VR_SHARE_TEST");
    if (!test || !*test) return;
    const double after = std::atof(test);
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &g_device, nullptr, &g_context)) &&
        FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels + 1, 1, D3D11_SDK_VERSION, &g_device, nullptr, &g_context))) { say("share test: no Direct3D 11 device"); return; }
    if (!makeShared(width, height)) return;
    say("share test: a %d x %d picture is shared with the renderer; saved after %.0f s", width, height, after);
    const char* named = std::getenv("TC3_VR_SHARE_FILE");
    const std::string file = named && *named ? named : "vr_share.bmp";
    std::thread([after, file] {
        std::this_thread::sleep_for(std::chrono::duration<double>(after));
        save(file);
    }).detach();
}
