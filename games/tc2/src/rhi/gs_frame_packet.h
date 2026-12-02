#pragma once
#include "gs_state_test.h"
#include <span>
#include <unordered_set>

namespace tc3::rhi {
struct GsDispatch {
    uint32_t width=0,height=0,tilesX=0,pixelOffset=0;
    uint32_t primitiveOffset=0,offsetBase=0,indexBase=0,textureOutputOffset=UINT32_MAX;
};
static_assert(sizeof(GsDispatch)==32);
// Frame-local indices from construction onward; no aggregate-to-packet remapping.
struct GsFramePacket {
    uint64_t atlasEpoch=0; // Offset reuse requires a new epoch; committed only on Accepted.
    std::vector<GsTestPrimitive> primitives;
    std::vector<uint32_t> offsets,indices;
    std::vector<GsDispatch> passes;
    std::vector<std::pair<uint32_t,uint32_t>> textureRanges;
    void clear(); // Call only after Accepted; retains CPU vector capacities.
};
class GsFrameBuilder {
public:
    GsFrameBuilder(uint32_t width,uint32_t height,uint32_t framebufferBanks);
    void appendMain(const GsTestPrimitive& primitive);
    void appendShadow(const GsTestPrimitive& primitive);
    void snapshotShadow(uint32_t atlasOffset);
    void resetAtlasTracking() { generated_.clear(); } // Between packets only; retain shadow pixels/updates.
    // out must be empty (clear it after Accepted). Swaps reusable CPU storage.
    void finish(GsFramePacket& out);
    bool nearCapacity() const { return packet_.primitives.size()+pendingShadow_.size()>=12000; }
private:
    static constexpr size_t maxPrimitives=(8ull<<20)/sizeof(GsTestPrimitive),maxOffsets=(1ull<<20)/4,maxIndices=(2ull<<20)/4;
    struct Run {uint32_t bank=0;std::vector<uint32_t> indices;};
    uint32_t width_,height_,banks_;bool shadowSeen_=false;
    std::vector<bool> bankSeen_;
    GsFramePacket packet_;
    std::vector<GsTestPrimitive> pendingShadow_;
    std::vector<Run> runs_;size_t runCount_=0;
    std::vector<uint32_t> counts_,cursor_;
    std::unordered_set<uint32_t> generated_;
    void emit(uint32_t width,uint32_t height,uint32_t pixelOffset,uint32_t atlasOffset,std::span<const uint32_t> indices);
};
}
