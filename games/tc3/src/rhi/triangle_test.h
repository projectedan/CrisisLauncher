#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Offscreen raster comparison only. Coordinates are pixels, Y down, reversed normalized depth.
// No graphics API types cross this boundary.
namespace tc3::rhi {
struct Vertex { float x, y, z; float s=0, t=0, q=1; float r=180,g=180,b=180,a=255; };
struct RasterState {
    uint32_t textureOffset=0, textureWidth=1, textureHeight=1, flags=0;
    uint32_t test=0x50000, clampLow=0, clampHigh=0, fba=0;
    uint32_t blend=0, fixedAlpha=0, padding0=0, padding1=0;
};
struct Draw { uint32_t first, count; int32_t x, y; uint32_t width, height; RasterState state{}; };
struct TestResult {
    std::string device;
    std::vector<uint8_t> rgba;
    std::vector<float> depth;
    double gpuMs = 0, hostMs = 0;
    uint32_t validationErrors = 0;
};
TestResult testTriangles(uint32_t width, uint32_t height, const std::vector<Vertex>& vertices,
                         const std::vector<Draw>& draws, const std::string& shaderDirectory,
                         uint32_t repetitions, bool validation, const std::vector<uint32_t>& texels = {});
}
