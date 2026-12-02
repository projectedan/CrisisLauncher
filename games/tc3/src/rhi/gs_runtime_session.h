#pragma once
#include "gs_frame_packet.h"
#include <memory>
#include <span>
namespace tc3::rhi {
struct GsRuntimeConfig {
    uint32_t width=0,height=0,framebufferBanks=0;
    uint32_t renderWidth=0,renderHeight=0; // Optional actual raster resolution; GS addresses stay native.
    std::string shaderDirectory;
    void* nativeWindow=nullptr; // Optional HWND on Windows; null keeps the offscreen API.
    // Packed main banks, followed by one 128x128 shadow surface. GPU seeds once.
    std::vector<GsTestPixel> initialPixels;
    bool validation=true,forceFp32=false,diagnosticGate=false;
    uint64_t acceptedUploadLimit=32ull<<20; // May reduce, never enlarge, the fixed staging budget.
};
enum class GsSubmitStatus {Accepted,Busy,TooLarge,InvalidPacket,SurfaceChanged};
struct GsAcceptedFrame {uint64_t serial=0,tag=0,atlasBytes=0,workBytes=0;double cpuSubmitMs=0;};
struct GsRetiredFrame {uint64_t serial=0,tag=0;double gpuMs=0;};
struct GsRuntimeStats {uint64_t accepted=0,retired=0,busy=0,atlasBytes=0,presented=0;};
// Single-producer session. GPU ownership lasts across calls. Destruction drains the device at shutdown.
class GsRuntimeSession {
public:
    explicit GsRuntimeSession(GsRuntimeConfig config);
    ~GsRuntimeSession();
    GsRuntimeSession(const GsRuntimeSession&)=delete;
    GsRuntimeSession& operator=(const GsRuntimeSession&)=delete;
    // Call retire regularly. Busy retains caller ownership; no waiting/retry loop lives in this API.
    GsSubmitStatus trySubmit(const GsFramePacket& packet,std::span<const uint32_t> atlas,uint64_t tag,
        GsAcceptedFrame& accepted,bool diagnosticReadback=false,uint32_t outputBank=0,uint32_t presentationFlags=0,bool presentFrame=true);
    uint32_t retire(std::span<GsRetiredFrame> completed); // Nonblocking; query results never use WAIT.
    bool readDiagnostic(uint64_t serial,std::vector<GsTestPixel>& pixels); // Nonblocking, opt-in only.
    void releaseDiagnosticGate();
    void rebuildPresentation(); // Cold resize path; may drain GPU work. Render worker only.
    const GsRuntimeStats& stats() const;
    const std::string& deviceName() const;
    bool fp64Depth() const;
    uint32_t validationErrors() const;
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
}
