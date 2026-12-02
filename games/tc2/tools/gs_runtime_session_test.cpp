#include "../src/rhi/gs_runtime_session.h"
#include <array>
#include <set>
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <thread>
using namespace tc3::rhi;
void require(bool value,const char* message) {if(!value) throw std::runtime_error(message);}
GsRuntimeConfig config(const char* shaders) {GsRuntimeConfig c;c.width=16;c.height=16;c.framebufferBanks=2;c.shaderDirectory=shaders;c.initialPixels.resize(2*16*16+128*128);return c;}
GsTestPrimitive point(uint32_t bank,uint32_t x,uint32_t y,uint32_t color) {
    GsTestPrimitive p;p.kind=2;p.minX=p.maxX=int(x);p.minY=p.maxY=int(y);p.state.reserved[1]=bank;p.state.test=0x30000;p.state.zmask=1;
    for(uint32_t channel=0;channel<4;++channel) p.vertices[0].rgba[channel]=float((color>>(channel*8))&255);return p;
}
GsTestPrimitive textured(uint32_t x,uint32_t y,uint32_t offset) {
    auto p=point(0,x,y,0x80808080);p.kind=1;p.state.flags=1|4|256|1024;p.state.textureWidth=p.state.textureHeight=1;p.state.textureOffset=offset;
    p.vertices[0].position[0]=float(x);p.vertices[0].position[1]=float(y);
    p.vertices[1].position[0]=float(x+1);p.vertices[1].position[1]=float(y+1);p.vertices[1].stq[0]=16;p.vertices[1].stq[1]=16;return p;
}
int main(int argc,char** argv) try {
    if(argc!=2) throw std::runtime_error("gs_runtime_session_test shader-directory");
    constexpr uint32_t frames=120;auto cfg=config(argv[1]);cfg.diagnosticGate=true;
    {
        GsRuntimeSession session(std::move(cfg));GsFrameBuilder builder(16,16,2);GsFramePacket packet;
        std::vector<GsTestPixel> diagnostic(1);diagnostic[0][0]=0x12345678;
        require(!session.readDiagnostic(9999,diagnostic)&&diagnostic.size()==1&&diagnostic[0][0]==0x12345678,"early diagnostic changed output");
        std::array<uint32_t,256> expected{};std::vector<uint32_t> atlas(frames);std::array<bool,frames> seen{};uint32_t accepted=0,retired=0;bool pending=false,released=false;uint64_t last=0;size_t warmCapacity=0;std::set<const GsTestPrimitive*> warmStorage;
        while(accepted<frames) {
            std::array<GsRetiredFrame,1> done;const auto count=session.retire(done);
            for(uint32_t i=0;i<count;++i) {const auto& item=done[i];require(item.serial>=1&&item.serial<=frames,"retirement serial bounds");
                require(!seen[item.serial-1]&&item.tag==1000+item.serial-1,"duplicate retirement or wrong tag");seen[item.serial-1]=true;++retired;}
            const uint32_t x=accepted%16,y=(accepted/16)%16,color=0x80000000u|((accepted*17)&0xffffff);
            if(!pending) {atlas[accepted]=color;builder.appendMain(textured(x,y,accepted));if(accepted%3==0) builder.appendMain(point(1,0,0,color^0xff));builder.finish(packet);pending=true;
                if(accepted<=3) {warmCapacity=std::max(warmCapacity,packet.primitives.capacity());warmStorage.insert(packet.primitives.data());}
                else require(packet.primitives.capacity()<=warmCapacity&&warmStorage.contains(packet.primitives.data()),"CPU packet storage not reused after warm-up");}
            GsAcceptedFrame receipt;receipt.serial=0xabcdef;
            const auto status=session.trySubmit(packet,atlas,1000+accepted,receipt,accepted+1==frames);
            if(status==GsSubmitStatus::Busy) {require(receipt.serial==0xabcdef&&!packet.primitives.empty(),"Busy changed caller ownership");
                if(!released) {session.releaseDiagnosticGate();released=true;}std::this_thread::yield();continue;}
            require(status==GsSubmitStatus::Accepted&&receipt.tag==1000+accepted&&receipt.serial==accepted+1,"submit receipt wrong");
            expected[y*16+x]=color;last=receipt.serial;
            // Source bytes may be changed immediately after Accepted; GPU uses its fenced staging copy.
            for(auto& p:packet.primitives) {p.minY=p.maxY=15;for(auto& v:p.vertices) for(float& c:v.rgba) c=255;}atlas[accepted]=0xdeadbeef;
            packet.clear();pending=false;++accepted;
        }
        while(retired<frames) {std::array<GsRetiredFrame,1> done;const auto n=session.retire(done);for(uint32_t i=0;i<n;++i) {require(!seen[done[i].serial-1]&&done[i].tag==1000+done[i].serial-1,"final retirement wrong");seen[done[i].serial-1]=true;++retired;}std::this_thread::yield();}
        require(session.readDiagnostic(last,diagnostic)&&diagnostic.size()==256,"final diagnostic unavailable");
        for(size_t i=0;i<expected.size();++i) require(diagnostic[i][0]==expected[i],"source reuse or framebuffer persistence mismatch");
        require(!session.readDiagnostic(last,diagnostic),"diagnostic ticket reused");require(released&&session.stats().busy>0,"forced Busy not exercised");
        require(session.stats().accepted==frames&&session.stats().retired==frames&&session.stats().atlasBytes==frames*4&&session.validationErrors()==0,"runtime stats or validation errors");
        std::cout<<"lifecycleFrames="<<frames<<" retired="<<retired<<" sourcePoisonAfterAccepted=pass texturePoisonAfterAccepted=pass CPUCapacityReuse=pass forcedBusy=pass validationErrors=0\n";
    }
    {
        auto small=config(argv[1]);small.acceptedUploadLimit=64;GsRuntimeSession session(std::move(small));GsFrameBuilder builder(16,16,2);GsFramePacket packet;
        builder.appendMain(point(0,0,0,0x80112233));builder.finish(packet);GsAcceptedFrame receipt;receipt.serial=77;
        require(session.trySubmit(packet,{},1,receipt)==GsSubmitStatus::TooLarge&&receipt.serial==77&&session.stats().accepted==0,"capacity rejection submitted data");
        const uint32_t offset=packet.offsets[0];packet.offsets[0]=999;
        require(session.trySubmit(packet,{},1,receipt)==GsSubmitStatus::InvalidPacket&&receipt.serial==77&&session.stats().accepted==0,"malformed packet not rejected atomically");packet.offsets[0]=offset;
        require(session.validationErrors()==0,"capacity test validation error");std::cout<<"independentSession=pass capacityRejectBeforeSubmit=pass invalidPacketReject=pass validationErrors=0\n";
    }
    {
        GsRuntimeSession session(config(argv[1]));GsFrameBuilder builder(16,16,2);GsFramePacket packet;
        builder.appendMain(point(0,0,0,0x80112233));builder.appendMain(point(1,0,0,0x80445566));builder.finish(packet);GsAcceptedFrame receipt;
        require(session.trySubmit(packet,{},1,receipt,true,1)==GsSubmitStatus::Accepted,"bank diagnostic submission rejected");
        std::array<GsRetiredFrame,3> done;while(!session.retire(done)) std::this_thread::yield();std::vector<GsTestPixel> pixels;
        require(session.readDiagnostic(receipt.serial,pixels)&&pixels[0][0]==0x80445566,"wrong diagnostic framebuffer bank");
        receipt.serial=99;require(session.trySubmit(packet,{},2,receipt,true,2)==GsSubmitStatus::InvalidPacket&&receipt.serial==99&&session.stats().accepted==1,"invalid diagnostic bank not rejected");
        require(session.validationErrors()==0,"diagnostic bank validation errors");std::cout<<"diagnosticBankSelection=pass invalidDiagnosticBankReject=pass validationErrors=0\n";
    }
    {
        GsRuntimeSession session(config(argv[1]));GsFrameBuilder builder(16,16,2);GsFramePacket packet;
        for(uint64_t epoch=0;epoch<6;++epoch) {
            const uint32_t color=0x80112233+uint32_t(epoch);auto p=textured(0,0,0);
            builder.appendMain(p);builder.finish(packet);packet.atlasEpoch=epoch;std::vector<uint32_t> atlas{color};GsAcceptedFrame receipt;
            require(session.trySubmit(packet,atlas,epoch,receipt,true)==GsSubmitStatus::Accepted&&receipt.atlasBytes==4,"reused atlas offset not uploaded");
            std::array<GsRetiredFrame,3> done;while(!session.retire(done)) std::this_thread::yield();std::vector<GsTestPixel> pixels;
            require(session.readDiagnostic(receipt.serial,pixels)&&pixels[0][0]==color,"stale texture after atlas epoch change");packet.clear();
        }
        require(session.validationErrors()==0,"atlas epoch validation errors");std::cout<<"atlasOffsetReuseAcrossEpochs=pass validationErrors=0\n";
    }
    {
        GsRuntimeSession session(config(argv[1]));GsFrameBuilder builder(16,16,2);GsFramePacket packet;std::vector<uint32_t> atlas(128*128);
        for(uint32_t frame=0;frame<40;++frame) {
            if(frame==0) builder.appendShadow(point(0,17,19,0x80776655));
            for(uint32_t i=0;i<1000;++i) builder.appendShadow(point(0,2,3,0x80000000u+frame));
            if(frame==39) {
                builder.snapshotShadow(0);
                auto sample=textured(0,0,0);sample.state.textureWidth=128;sample.state.textureHeight=128;sample.vertices[0].stq[0]=32;sample.vertices[0].stq[1]=48;sample.vertices[1].stq[0]=48;sample.vertices[1].stq[1]=64;builder.appendMain(sample);
                sample.minX=sample.maxX=1;sample.vertices[0].position[0]=1;sample.vertices[1].position[0]=2;sample.vertices[0].stq[0]=272;sample.vertices[0].stq[1]=304;sample.vertices[1].stq[0]=288;sample.vertices[1].stq[1]=320;builder.appendMain(sample);
            }
            builder.finish(packet);require(packet.primitives.size()>=1000&&packet.primitives.size()<=1003,"shadow commands carried across frame boundary");
            GsAcceptedFrame receipt;require(session.trySubmit(packet,atlas,frame,receipt,frame==39)==GsSubmitStatus::Accepted,"shadow persistence submit failed");
            std::array<GsRetiredFrame,3> done;while(!session.retire(done)) std::this_thread::yield();
            if(frame==39) {std::vector<GsTestPixel> pixels;require(session.readDiagnostic(receipt.serial,pixels)&&pixels[0][0]==0x80000027&&pixels[1][0]==0x80776655,"unsampled shadow state not retained across frames");}
            packet.clear();
        }
        require(session.validationErrors()==0,"unsampled shadow validation errors");std::cout<<"unsampledShadow40Frames=pass boundedFrameCommands=pass retainedShadowPixels=pass validationErrors=0\n";
    }
    {
        GsRuntimeSession session(config(argv[1]));GsFrameBuilder builder(16,16,2);GsFramePacket packet;std::vector<uint32_t> atlas(2*128*128);
        for(uint32_t frame=0;frame<2;++frame) {
            if(frame==0) builder.appendShadow(point(0,2,3,0x80112233));
            const uint32_t offset=frame*128*128;builder.snapshotShadow(offset);
            auto sample=textured(0,0,offset);sample.state.textureWidth=128;sample.state.textureHeight=128;sample.vertices[0].stq[0]=32;sample.vertices[0].stq[1]=48;sample.vertices[1].stq[0]=48;sample.vertices[1].stq[1]=64;builder.appendMain(sample);
            if(frame==0) builder.appendShadow(point(0,2,3,0x80445566));
            builder.finish(packet);GsAcceptedFrame receipt;require(session.trySubmit(packet,atlas,frame,receipt,true)==GsSubmitStatus::Accepted,"shadow snapshot order submit failed");
            std::array<GsRetiredFrame,3> done;while(!session.retire(done)) std::this_thread::yield();std::vector<GsTestPixel> pixels;
            require(session.readDiagnostic(receipt.serial,pixels)&&pixels[0][0]==(frame==0?0x80112233u:0x80445566u),"trailing shadow flush changed earlier snapshot or lost later state");packet.clear();
        }
        require(session.validationErrors()==0,"shadow snapshot order validation errors");std::cout<<"shadowSnapshotBeforeTrailingUpdate=pass nextFrameRetainsTrailingUpdate=pass validationErrors=0\n";
    }
    {
        GsFrameBuilder bounded(16,16,2);bool rejected=false;uint32_t accepted=0;
        try {for(uint32_t i=0;i<40000;++i) {bounded.appendMain(point(0,0,0,0x80112233));++accepted;}}
        catch(const std::length_error&) {rejected=true;}
        require(rejected&&accepted*sizeof(GsTestPrimitive)<=8ull<<20,"builder primitive budget not enforced");
        std::cout<<"directBuilderBudget=pass\n";
    }
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
