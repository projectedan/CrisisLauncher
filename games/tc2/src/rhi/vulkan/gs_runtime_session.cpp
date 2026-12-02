#include "../gs_runtime_session.h"
#if defined(_WIN32)
#define VK_USE_PLATFORM_WIN32_KHR
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <unordered_set>
namespace tc3::rhi {
namespace {
#include "gs_vulkan_context.inl"
#include "gs_native_present.inl"
}
struct GsRuntimeSession::Impl {
    static constexpr uint32_t slotCount=3;
    static constexpr uint64_t uploadCapacity=32ull<<20;
    Context c;GpuInfo gpu;GsRuntimeConfig config;GsRuntimeStats statistics;
    std::array<VkBuffer,6> buffers{};std::array<VkDeviceMemory,6> memories{};std::array<VkDeviceSize,6> sizes{};
    VkDescriptorSet descriptor{};
    struct Slot {VkBuffer upload{};VkDeviceMemory memory{};void* mapped=nullptr;VkFence fence{};VkCommandBuffer command{};bool active=false;uint64_t serial=0,tag=0;};
    std::array<Slot,slotCount> slots{};
    struct Upload {uint32_t binding;VkDeviceSize destination,size;const void* source;};
    std::vector<Upload> uploads;std::vector<uint64_t> newResidents;std::unordered_set<uint64_t> resident;uint64_t atlasEpoch=0;std::unique_ptr<NativePresenter> presenter;
    uint64_t completedSerial=0,diagnosticSerial=0;bool diagnosticPending=false;
    explicit Impl(GsRuntimeConfig input):config(std::move(input)) {
        const uint64_t mainPixels=uint64_t(config.width)*config.height;
        if(!config.renderWidth) config.renderWidth=config.width;
        if(!config.renderHeight) config.renderHeight=config.height;
        if(config.renderWidth>2048||config.renderHeight>2048) throw std::runtime_error("invalid raster resolution");
        const uint64_t renderedPixels=uint64_t(config.renderWidth)*config.renderHeight;
        if(!config.width||!config.height||config.width>2048||config.height>2048||!config.framebufferBanks||config.framebufferBanks>8||
           config.initialPixels.size()!=mainPixels*config.framebufferBanks+128*128||config.initialPixels.size()>=0x80000000ull)
            throw std::runtime_error("runtime session initial surface layout");
        gpu=initializeGpu(c,config.validation,config.diagnosticGate,config.forceFp32,config.nativeWindow);
        sizes={8ull<<20,1ull<<20,2ull<<20,64ull<<20,config.initialPixels.size()*sizeof(GsTestPixel),(renderedPixels*config.framebufferBanks+128*128)*sizeof(GsTestPixel)};
        if(std::max(sizes[4],sizes[5])>gpu.properties.limits.maxStorageBufferRange) throw std::runtime_error("runtime surface storage exceeds device limit");
        for(uint32_t i=0;i<6;++i) {
            c.buffer(sizes[i],VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|((i==4||i==5)?VK_BUFFER_USAGE_TRANSFER_SRC_BIT:0),buffers[i],memories[i],VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            c.computeBuffers.push_back(buffers[i]);c.computeMemories.push_back(memories[i]);
        }
        c.buffer(renderedPixels*sizeof(GsTestPixel),VK_BUFFER_USAGE_TRANSFER_DST_BIT,c.readBuffer,c.readMemory);
        descriptor=createComputePipeline(c,buffers,sizes.data(),config.shaderDirectory,gpu.fp64Depth);
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};pool.queueFamilyIndex=gpu.family;pool.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        check(vkCreateCommandPool(c.device,&pool,nullptr,&c.pool),"runtime command pool");
        std::array<VkCommandBuffer,slotCount> commands{};VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};ca.commandPool=c.pool;ca.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;ca.commandBufferCount=slotCount;
        check(vkAllocateCommandBuffers(c.device,&ca,commands.data()),"runtime commands");
        VkQueryPoolCreateInfo qp{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};qp.queryType=VK_QUERY_TYPE_TIMESTAMP;qp.queryCount=slotCount*2;
        check(vkCreateQueryPool(c.device,&qp,nullptr,&c.queries),"runtime timestamp slots");
        for(uint32_t i=0;i<slotCount;++i) {auto& slot=slots[i];slot.command=commands[i];
            c.buffer(uploadCapacity,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,slot.upload,slot.memory);c.computeBuffers.push_back(slot.upload);c.computeMemories.push_back(slot.memory);
            check(vkMapMemory(c.device,slot.memory,0,VK_WHOLE_SIZE,0,&slot.mapped),"map runtime upload");c.mappedMemories.push_back(slot.memory);
            VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};check(vkCreateFence(c.device,&fi,nullptr,&slot.fence),"runtime slot fence");c.streamFences.push_back(slot.fence);
        }
        if(config.diagnosticGate) {VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};type.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
            VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};ci.pNext=&type;check(vkCreateSemaphore(c.device,&ci,nullptr,&c.testGate),"runtime diagnostic gate");}
        uploads.reserve(128);newResidents.reserve(128);resident.reserve(256);
        if(c.surface) presenter=std::make_unique<NativePresenter>(c,gpu,buffers[5],config.shaderDirectory);
    }
    ~Impl() {if(presenter) {if(c.testGate&&!c.testGateReleased) {VkSemaphoreSignalInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};signal.semaphore=c.testGate;signal.value=1;vkSignalSemaphore(c.device,&signal);c.testGateReleased=true;}vkDeviceWaitIdle(c.device);presenter.reset();}}
    GsSubmitStatus submit(const GsFramePacket& packet,std::span<const uint32_t> atlas,uint64_t tag,GsAcceptedFrame& accepted,bool diagnostic,uint32_t outputBank,uint32_t presentationFlags,bool presentFrame) {
        const auto start=std::chrono::steady_clock::now();const uint32_t index=uint32_t(statistics.accepted%slotCount);auto& slot=slots[index];
        if(slot.active||(diagnostic&&diagnosticPending)) {++statistics.busy;return GsSubmitStatus::Busy;}
        if(outputBank>=config.framebufferBanks) return GsSubmitStatus::InvalidPacket;
        if(packet.passes.empty()||packet.offsets.empty()) return GsSubmitStatus::InvalidPacket;
        if(std::max<size_t>(packet.primitives.size(),1)*sizeof(GsTestPrimitive)>sizes[0]||packet.offsets.size()*4>sizes[1]||std::max<size_t>(packet.indices.size(),1)*4>sizes[2]) return GsSubmitStatus::TooLarge;
        for(const auto& pass:packet.passes) {
            if(!pass.width||!pass.height||pass.width>2048||pass.height>2048||pass.tilesX!=(pass.width+7)/8) return GsSubmitStatus::InvalidPacket;
            const uint64_t tiles=uint64_t(pass.tilesX)*((pass.height+7)/8),end=uint64_t(pass.offsetBase)+tiles;
            if(end>=packet.offsets.size()||packet.offsets[pass.offsetBase]!=0||uint64_t(pass.pixelOffset&0x7fffffff)+uint64_t(pass.width)*pass.height>config.initialPixels.size()) return GsSubmitStatus::InvalidPacket;
            uint32_t previous=0;for(uint64_t t=pass.offsetBase;t<=end;++t) {const uint32_t offset=packet.offsets[t];if(offset<previous||uint64_t(pass.indexBase)+offset>packet.indices.size()) return GsSubmitStatus::InvalidPacket;previous=offset;}
            const uint32_t count=packet.offsets[end];for(uint32_t i=0;i<count;++i) if(uint64_t(pass.primitiveOffset)+packet.indices[pass.indexBase+i]>=packet.primitives.size()) return GsSubmitStatus::InvalidPacket;
            if(pass.textureOutputOffset!=UINT32_MAX&&(uint64_t(pass.textureOutputOffset)+uint64_t(pass.width)*pass.height)*4>sizes[3]) return GsSubmitStatus::TooLarge;
        }
        for(const auto& p:packet.primitives) {
            if(p.kind>6||p.state.reserved[0]>=4) return GsSubmitStatus::InvalidPacket;
            if((p.kind==6||((p.state.flags&1)&&p.kind<2))&&(uint64_t(p.state.textureOffset)+uint64_t(p.state.textureWidth)*p.state.textureHeight)*4>sizes[3]) return GsSubmitStatus::TooLarge;
        }
        uploads.clear();newResidents.clear();uint64_t atlasBytes=0;
        const GsTestPrimitive dummy{};const uint32_t white=0xffffffff;
        auto add=[&](uint32_t b,uint64_t destination,uint64_t bytes,const void* source){if(bytes) uploads.push_back({b,destination,bytes,source});};
        add(0,0,std::max<size_t>(packet.primitives.size(),1)*sizeof(GsTestPrimitive),packet.primitives.empty()?&dummy:packet.primitives.data());
        add(1,0,packet.offsets.size()*4,packet.offsets.data());add(2,0,std::max<size_t>(packet.indices.size(),1)*4,packet.indices.empty()?&white:packet.indices.data());
        for(auto [offset,count]:packet.textureRanges) {
            if(!count||uint64_t(offset)+count>atlas.size()) return GsSubmitStatus::InvalidPacket;
            if((uint64_t(offset)+count)*4>sizes[3]) return GsSubmitStatus::TooLarge;
            const uint64_t key=(uint64_t(offset)<<32)|count;if(packet.atlasEpoch==atlasEpoch&&resident.contains(key)) continue;
            if(std::find(newResidents.begin(),newResidents.end(),key)!=newResidents.end()) continue;
            add(3,uint64_t(offset)*4,uint64_t(count)*4,atlas.data()+offset);newResidents.push_back(key);atlasBytes+=uint64_t(count)*4;
        }
        if(!statistics.accepted) add(4,0,sizes[4],config.initialPixels.data());
        uint64_t total=0;for(const auto& upload:uploads) {if(upload.destination+upload.size>sizes[upload.binding]) return GsSubmitStatus::TooLarge;total+=upload.size;}
        if(total>std::min<uint64_t>(uploadCapacity,config.acceptedUploadLimit)) return GsSubmitStatus::TooLarge;
        uint32_t image=0;bool presentImage=false;
        if(presenter&&presentFrame) {const auto acquired=presenter->acquire(index,image);
            if(acquired==NativePresenter::Acquire::Changed) return GsSubmitStatus::SurfaceChanged;
            if(acquired==NativePresenter::Acquire::Busy) {++statistics.busy;return GsSubmitStatus::Busy;}
            presentImage=acquired==NativePresenter::Acquire::Ready;
        } else if(!presenter&&c.surface&&presentFrame) return GsSubmitStatus::SurfaceChanged;
        // Slot ownership, command state, GPU bytes and residency remain unchanged on Busy/rejection.
        check(vkResetFences(c.device,1,&slot.fence),"reset retired runtime fence");check(vkResetCommandBuffer(slot.command,0),"reset retired runtime commands");
        const auto cb=slot.command;VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(cb,&begin),"begin runtime frame");vkCmdResetQueryPool(cb,c.queries,index*2,2);
        memoryBarrier(cb,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_SHADER_STORAGE_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT|VK_ACCESS_2_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT);
        uint64_t cursor=0;for(const auto& upload:uploads) {std::memcpy(static_cast<uint8_t*>(slot.mapped)+cursor,upload.source,size_t(upload.size));VkBufferCopy copy{cursor,upload.destination,upload.size};vkCmdCopyBuffer(cb,slot.upload,buffers[upload.binding],1,&copy);cursor+=upload.size;}
        if(!statistics.accepted&&config.renderWidth==config.width&&config.renderHeight==config.height) {memoryBarrier(cb,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_READ_BIT);
            VkBufferCopy seed{0,0,sizes[4]};vkCmdCopyBuffer(cb,buffers[4],buffers[5],1,&seed);}
        memoryBarrier(cb,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,c.pipelines[0]);vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,c.layout,0,1,&descriptor,0,nullptr);
        vkCmdWriteTimestamp2(cb,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,c.queries,index*2);
        const uint32_t nativeArea=config.width*config.height,renderArea=config.renderWidth*config.renderHeight;
        auto parametersFor=[&](const GsDispatch& pass) {
            Parameters p{};std::memcpy(&p,&pass,sizeof(pass));const uint32_t offset=pass.pixelOffset&0x7fffffff;
            const bool main=offset<nativeArea*config.framebufferBanks;
            p.renderWidth=main?config.renderWidth:pass.width;p.renderHeight=main?config.renderHeight:pass.height;
            p.renderOffset=main?(offset/nativeArea)*renderArea:renderArea*config.framebufferBanks;return p;
        };
        if(!statistics.accepted&&(config.renderWidth!=config.width||config.renderHeight!=config.height)) {
            for(uint32_t bank=0;bank<=config.framebufferBanks;++bank) {
                GsDispatch seed{};seed.width=bank<config.framebufferBanks?config.width:128;seed.height=bank<config.framebufferBanks?config.height:128;
                seed.pixelOffset=bank*nativeArea;auto p=parametersFor(seed);p.initializeOnly=1;
                vkCmdPushConstants(cb,c.layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(p),&p);vkCmdDispatch(cb,(p.renderWidth+7)/8,(p.renderHeight+7)/8,1);
            }
            memoryBarrier(cb,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        }
        for(const auto& pass:packet.passes) {auto p=parametersFor(pass);vkCmdPushConstants(cb,c.layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(p),&p);vkCmdDispatch(cb,(p.renderWidth+7)/8,(p.renderHeight+7)/8,1);
            memoryBarrier(cb,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);}
        vkCmdWriteTimestamp2(cb,VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,c.queries,index*2+1);
        if(presentImage) presenter->record(cb,index,image,config.renderWidth,config.renderHeight,outputBank,(config.renderWidth!=config.width||config.renderHeight!=config.height)?0:presentationFlags);
        if(diagnostic) {memoryBarrier(cb,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_READ_BIT);
            VkBufferCopy copy{uint64_t(outputBank)*config.renderWidth*config.renderHeight*sizeof(GsTestPixel),0,uint64_t(config.renderWidth)*config.renderHeight*sizeof(GsTestPixel)};vkCmdCopyBuffer(cb,buffers[5],c.readBuffer,1,&copy);
            memoryBarrier(cb,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_READ_BIT);}
        check(vkEndCommandBuffer(cb),"end runtime frame");VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.commandBufferCount=1;submit.pCommandBuffers=&slot.command;
        VkSemaphore waits[2]{};VkPipelineStageFlags stages[2]{};uint64_t values[2]{};uint32_t waitCount=0;
        const bool gate=!statistics.accepted&&config.diagnosticGate;
        if(gate) {waits[waitCount]=c.testGate;stages[waitCount]=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;values[waitCount++]=1;}
        VkSemaphore finished{};
        if(presentImage) {waits[waitCount]=presenter->acquireSemaphore(index);stages[waitCount]=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;values[waitCount++]=0;
            finished=presenter->finishedSemaphore(image);submit.signalSemaphoreCount=1;submit.pSignalSemaphores=&finished;}
        submit.waitSemaphoreCount=waitCount;submit.pWaitSemaphores=waits;submit.pWaitDstStageMask=stages;
        const uint64_t signalValue=0;VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        if(gate) {timeline.waitSemaphoreValueCount=waitCount;timeline.pWaitSemaphoreValues=values;timeline.signalSemaphoreValueCount=submit.signalSemaphoreCount;timeline.pSignalSemaphoreValues=&signalValue;submit.pNext=&timeline;}
        check(vkQueueSubmit(c.queue,1,&submit,slot.fence),"submit runtime frame");slot.active=true;slot.serial=++statistics.accepted;slot.tag=tag;
        if(packet.atlasEpoch!=atlasEpoch) {resident.clear();atlasEpoch=packet.atlasEpoch;}
        resident.insert(newResidents.begin(),newResidents.end());statistics.atlasBytes+=atlasBytes;
        if(diagnostic) {diagnosticPending=true;diagnosticSerial=slot.serial;}
        if(presentImage) {presenter->present(image);++statistics.presented;}
        accepted={slot.serial,tag,atlasBytes,std::max<size_t>(packet.primitives.size(),1)*sizeof(GsTestPrimitive)+packet.offsets.size()*4+std::max<size_t>(packet.indices.size(),1)*4,
            std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()};return GsSubmitStatus::Accepted;
    }
    uint32_t retire(std::span<GsRetiredFrame> completed) {
        uint32_t count=0;for(uint32_t i=0;i<slotCount&&count<completed.size();++i) {auto& slot=slots[i];if(!slot.active) continue;
            const auto status=vkGetFenceStatus(c.device,slot.fence);if(status==VK_NOT_READY) continue;check(status,"poll runtime fence");
            uint64_t stamps[2]{};check(vkGetQueryPoolResults(c.device,c.queries,i*2,2,sizeof(stamps),stamps,8,VK_QUERY_RESULT_64_BIT),"retire runtime timestamps");
            completed[count++]={slot.serial,slot.tag,double(stamps[1]-stamps[0])*gpu.properties.limits.timestampPeriod/1e6};slot.active=false;completedSerial=std::max(completedSerial,slot.serial);++statistics.retired;
        }return count;
    }
};
GsRuntimeSession::GsRuntimeSession(GsRuntimeConfig config):impl_(std::make_unique<Impl>(std::move(config))) {}
GsRuntimeSession::~GsRuntimeSession()=default;
GsSubmitStatus GsRuntimeSession::trySubmit(const GsFramePacket& p,std::span<const uint32_t> atlas,uint64_t tag,GsAcceptedFrame& accepted,bool diagnostic,uint32_t outputBank,uint32_t presentationFlags,bool presentFrame) {return impl_->submit(p,atlas,tag,accepted,diagnostic,outputBank,presentationFlags,presentFrame);}
uint32_t GsRuntimeSession::retire(std::span<GsRetiredFrame> completed) {return impl_->retire(completed);}
bool GsRuntimeSession::readDiagnostic(uint64_t serial,std::vector<GsTestPixel>& pixels) {
    auto& x=*impl_;if(!x.diagnosticPending||serial!=x.diagnosticSerial||x.completedSerial<serial) return false;
    void* mapped;check(vkMapMemory(x.c.device,x.c.readMemory,0,VK_WHOLE_SIZE,0,&mapped),"map diagnostic result");pixels.resize(size_t(x.config.renderWidth)*x.config.renderHeight);std::memcpy(pixels.data(),mapped,pixels.size()*sizeof(GsTestPixel));vkUnmapMemory(x.c.device,x.c.readMemory);x.diagnosticPending=false;return true;
}
void GsRuntimeSession::releaseDiagnosticGate() {auto& x=*impl_;if(!x.c.testGate||x.c.testGateReleased) return;VkSemaphoreSignalInfo release{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};release.semaphore=x.c.testGate;release.value=1;check(vkSignalSemaphore(x.c.device,&release),"release runtime gate");x.c.testGateReleased=true;}
const GsRuntimeStats& GsRuntimeSession::stats() const {return impl_->statistics;}
const std::string& GsRuntimeSession::deviceName() const {return impl_->gpu.device;}
bool GsRuntimeSession::fp64Depth() const {return impl_->gpu.fp64Depth;}
uint32_t GsRuntimeSession::validationErrors() const {return impl_->c.errors;}
}

namespace tc3::rhi {
void GsRuntimeSession::rebuildPresentation() {auto& x=*impl_;if(!x.c.surface) return;check(vkDeviceWaitIdle(x.c.device),"drain presentation resize");x.presenter.reset();x.presenter=std::make_unique<NativePresenter>(x.c,x.gpu,x.buffers[5],x.config.shaderDirectory);}
}
