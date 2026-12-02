#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace tc3::rhi {
// API-independent offscreen GS state experiment. One compute lane owns one output pixel,
// processing the tile's primitive list in captured order. No destination access races.
struct GsTestVertex { float position[4], stq[4], rgba[4]; };
struct GsTestState {
    uint32_t textureOffset=0, textureWidth=1, textureHeight=1, flags=0;
    uint32_t test=0, alpha=0, fixedAlpha=0, fba=0;
    uint32_t clampLow=0, clampHigh=0, fbmsk=0, zmask=0;
    uint32_t fog=0, zpsm=49, fpsm=0, colclamp=1;
    uint32_t reserved[8]{}; // [0] depth layer, [1] persistent framebuffer bank.
};
struct GsTestPrimitive {
    GsTestVertex vertices[3]{};
    GsTestState state;
    int32_t minX=0,maxX=0,minY=0,maxY=0;
    uint32_t kind=0,flatDepth=0; float inverseArea=0,winding=1; // 0 triangle, 1 sprite, 2 point, 3 offline upload pixel
};
static_assert(sizeof(GsTestPrimitive)==272);
using GsTestPixel=std::array<uint32_t,5>; // packed RGBA8, up to four guest depth surfaces
// Offline texture updates render into the atlas; optional retention applies only new shadow commands.
struct GsTexturePass {
    uint32_t width=0,height=0,atlasOffset=0;
    std::vector<GsTestPrimitive> primitives;
    std::vector<GsTestPixel> initial;
    bool retainSurface=false; // Incremental updates to the shared shadow surface.
};
struct GsFrameBoundary {uint32_t primitiveEnd=0,texturePassEnd=0;};
struct GsStateResult {
    std::string device;
    std::vector<GsTestPixel> pixels;
    double gpuMs=0,hostMs=0;
    std::vector<double> frameGpuMs,frameBuildMs;
    uint32_t validationErrors=0;
    uint64_t streamBusy=0,streamAccepted=0,streamAtlasBytes=0;
    std::vector<uint64_t> frameAtlasBytes,frameWorkBytes;
    std::vector<double> frameSubmitMs,framePacketBuildMs;
    double streamBusyMaxUs=0;
    bool streaming=false,streamGateTest=false;
    bool fp64Depth=false;
};
GsStateResult testGsStates(uint32_t width,uint32_t height,const std::vector<GsTestPrimitive>& primitives,
    const std::vector<uint32_t>& tileOffsets,const std::vector<uint32_t>& tileIndices,
    const std::vector<uint32_t>& textures,const std::vector<GsTestPixel>& initial,
    const std::string& shaderDirectory,uint32_t repetitions,
    const std::vector<GsTexturePass>& texturePasses={},
    const std::vector<GsFrameBoundary>& frames={},
    const std::vector<std::vector<GsTestPixel>>& extraSurfaces={});
}
