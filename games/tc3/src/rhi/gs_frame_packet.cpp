#include "gs_frame_packet.h"
#include <algorithm>
#include <stdexcept>
namespace tc3::rhi {
void GsFramePacket::clear() {primitives.clear();offsets.clear();indices.clear();passes.clear();textureRanges.clear();}
GsFrameBuilder::GsFrameBuilder(uint32_t w,uint32_t h,uint32_t banks):width_(w),height_(h),banks_(banks),bankSeen_(banks,false) {
    if(!w||!h||w>2048||h>2048||!banks||banks>8||uint64_t(w)*h*banks>=0x80000000ull) throw std::runtime_error("invalid frame builder dimensions");
    packet_.primitives.reserve(16384);packet_.indices.reserve(131072);packet_.offsets.reserve(16384);
}
void GsFrameBuilder::appendMain(const GsTestPrimitive& p) {
    const uint32_t bank=p.state.reserved[1];if(bank>=banks_) throw std::runtime_error("frame builder bank");
    if(p.minX<0||p.minY<0||p.maxX>=int(width_)||p.maxY>=int(height_)||p.minX>p.maxX||p.minY>p.maxY) throw std::runtime_error("frame builder main bounds");
    if(!runCount_||runs_[runCount_-1].bank!=bank) {
        if(runCount_==runs_.size()) runs_.emplace_back();auto& run=runs_[runCount_++];run.bank=bank;run.indices.clear();
    }
    if(packet_.primitives.size()>=maxPrimitives) throw std::length_error("frame primitive budget exceeded");
    runs_[runCount_-1].indices.push_back(uint32_t(packet_.primitives.size()));packet_.primitives.push_back(p);
    if(p.kind==6||((p.state.flags&1)&&p.kind<2&&!generated_.contains(p.state.textureOffset)))
        packet_.textureRanges.emplace_back(p.state.textureOffset,p.state.textureWidth*p.state.textureHeight);
}
void GsFrameBuilder::appendShadow(const GsTestPrimitive& p) {
    if(p.minX<0||p.minY<0||p.maxX>=128||p.maxY>=128||p.minX>p.maxX||p.minY>p.maxY) throw std::runtime_error("frame builder shadow bounds");
    if(pendingShadow_.size()>=maxPrimitives) throw std::length_error("pending shadow budget exceeded");
    pendingShadow_.push_back(p);
    if(p.kind==6) packet_.textureRanges.emplace_back(p.state.textureOffset,p.state.textureWidth*p.state.textureHeight);
}
void GsFrameBuilder::emit(uint32_t w,uint32_t h,uint32_t pixelOffset,uint32_t atlasOffset,std::span<const uint32_t> input) {
    const uint32_t tx=(w+7)/8,ty=(h+7)/8,tiles=tx*ty;
    if(packet_.offsets.size()+tiles+1>maxOffsets) throw std::length_error("frame tile-offset budget exceeded");
    counts_.assign(tiles,0);
    auto visit=[&](const GsTestPrimitive& p,auto&& callback) {
        for(uint32_t y=uint32_t(p.minY)/8;y<=uint32_t(p.maxY)/8;++y)
            for(uint32_t x=uint32_t(p.minX)/8;x<=uint32_t(p.maxX)/8;++x) callback(y*tx+x);
    };
    for(uint32_t id:input) visit(packet_.primitives[id],[&](uint32_t tile){++counts_[tile];});
    GsDispatch pass{w,h,tx,pixelOffset,0,uint32_t(packet_.offsets.size()),uint32_t(packet_.indices.size()),atlasOffset};
    uint64_t total=0;for(uint32_t n:counts_) total+=n;
    if(packet_.indices.size()+total>maxIndices) throw std::length_error("frame tile-index budget exceeded");
    uint32_t count=0;for(uint32_t n:counts_) {packet_.offsets.push_back(count);count+=n;}packet_.offsets.push_back(count);
    packet_.indices.resize(packet_.indices.size()+count);cursor_.assign(packet_.offsets.begin()+pass.offsetBase,packet_.offsets.end()-1);
    for(uint32_t id:input) visit(packet_.primitives[id],[&](uint32_t tile){packet_.indices[pass.indexBase+cursor_[tile]++]=id;});
    packet_.passes.push_back(pass);
}
void GsFrameBuilder::snapshotShadow(uint32_t atlasOffset) {
    if(packet_.primitives.size()+pendingShadow_.size()>maxPrimitives) throw std::length_error("frame shadow primitive budget exceeded: main="+std::to_string(packet_.primitives.size())+" pendingShadow="+std::to_string(pendingShadow_.size())+" limit="+std::to_string(maxPrimitives));
    const uint32_t first=uint32_t(packet_.primitives.size());
    packet_.primitives.insert(packet_.primitives.end(),pendingShadow_.begin(),pendingShadow_.end());pendingShadow_.clear();
    std::vector<uint32_t> ids(packet_.primitives.size()-first);for(uint32_t i=0;i<ids.size();++i) ids[i]=first+i;
    emit(128,128,banks_*width_*height_|(shadowSeen_?0x80000000u:0),atlasOffset,ids);
    shadowSeen_=true;if(atlasOffset!=UINT32_MAX) generated_.insert(atlasOffset);
}
void GsFrameBuilder::finish(GsFramePacket& out) {
    if(!out.primitives.empty()||!out.passes.empty()||!out.offsets.empty()||!out.indices.empty()||!out.textureRanges.empty()) throw std::runtime_error("output packet must be accepted/cleared before reuse");
    // Retain shadow pixels on GPU, not an ever-growing CPU command history. Main draws
    // sample immutable atlas snapshots, so trailing unsampled updates can flush here.
    if(!pendingShadow_.empty()) snapshotShadow(UINT32_MAX);
    if(!runCount_) {emit(width_,height_,bankSeen_[0]?0x80000000u:0,UINT32_MAX,{});bankSeen_[0]=true;}
    for(size_t i=0;i<runCount_;++i) {auto& run=runs_[i];
        emit(width_,height_,run.bank*width_*height_|(bankSeen_[run.bank]?0x80000000u:0),UINT32_MAX,run.indices);bankSeen_[run.bank]=true;
    }
    std::sort(packet_.textureRanges.begin(),packet_.textureRanges.end());
    packet_.textureRanges.erase(std::unique(packet_.textureRanges.begin(),packet_.textureRanges.end()),packet_.textureRanges.end());
    std::swap(out,packet_);runCount_=0;
    // Accepted output packets can be recycled by the caller. Fresh offline outputs get cold reserve only.
    if(packet_.primitives.capacity()<16384) packet_.primitives.reserve(16384);
    if(packet_.indices.capacity()<131072) packet_.indices.reserve(131072);
    if(packet_.offsets.capacity()<16384) packet_.offsets.reserve(16384);
}
}
