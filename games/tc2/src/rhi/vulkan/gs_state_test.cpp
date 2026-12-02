// Portable ordered per-pixel GS state test. GPU compute evaluates each tile in draw order.
#include "../gs_state_test.h"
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
#include <thread>
namespace tc3::rhi {
namespace {
#include "gs_vulkan_context.inl"
#include "gs_stream_test.inl"
}
GsStateResult testGsStates(uint32_t width,uint32_t height,const std::vector<GsTestPrimitive>& primitives,
    const std::vector<uint32_t>& tileOffsets,const std::vector<uint32_t>& tileIndices,
    const std::vector<uint32_t>& textures,const std::vector<GsTestPixel>& initial,
    const std::string& shaderDirectory,uint32_t repetitions,const std::vector<GsTexturePass>& texturePasses,const std::vector<GsFrameBoundary>& frames,const std::vector<std::vector<GsTestPixel>>& extraSurfaces) {
    if(!width||!height||initial.size()!=size_t(width)*height||!repetitions||repetitions>256)
        throw std::runtime_error("invalid GS workload");
    const bool streaming=std::getenv("TC3_VK_STREAMING")!=nullptr;
    if(streaming&&frames.empty()) throw std::runtime_error("streaming requires persistent frame boundaries");
    auto allPrimitives=primitives;auto allOffsets=tileOffsets;auto allIndices=tileIndices;auto allInitial=initial;
    std::vector<uint32_t> bankOffsets{0};
    for(const auto& surface:extraSurfaces) {if(surface.size()!=initial.size()) throw std::runtime_error("surface size mismatch");bankOffsets.push_back(uint32_t(allInitial.size()));allInitial.insert(allInitial.end(),surface.begin(),surface.end());}
    std::vector<bool> bankSeen(bankOffsets.size(),false);
    std::vector<Parameters> passes;std::vector<uint32_t> passEnds;uint32_t shadowOffset=UINT32_MAX;
    auto bin=[&](uint32_t w,uint32_t h,const std::vector<GsTestPrimitive>& input,uint32_t first,uint32_t end) {
        const uint32_t tx=(w+7)/8,ty=(h+7)/8;
        std::vector<std::vector<uint32_t>> bins(size_t(tx)*ty);
        for(uint32_t i=first;i<end;++i) {const auto& p=input[i];
            if(p.minX<0||p.minY<0||p.maxX>=int(w)||p.maxY>=int(h)) throw std::runtime_error("persistent primitive bounds");
            for(uint32_t y=uint32_t(p.minY)/8;y<=uint32_t(p.maxY)/8;++y)
                for(uint32_t x=uint32_t(p.minX)/8;x<=uint32_t(p.maxX)/8;++x) bins[size_t(y)*tx+x].push_back(i);
        }
        uint32_t offset=0;for(const auto& list:bins) {allOffsets.push_back(offset);allIndices.insert(allIndices.end(),list.begin(),list.end());offset+=uint32_t(list.size());}allOffsets.push_back(offset);
    };
    auto appendTexture=[&](const GsTexturePass& pass) {
        if(!pass.width||!pass.height||pass.initial.size()!=size_t(pass.width)*pass.height||
           uint64_t(pass.atlasOffset)+pass.initial.size()>textures.size()) throw std::runtime_error("invalid texture pass");
        uint32_t offset=uint32_t(allInitial.size());bool retain=false;
        if(pass.retainSurface&&shadowOffset!=UINT32_MAX) {offset=shadowOffset;retain=true;}
        else {allInitial.insert(allInitial.end(),pass.initial.begin(),pass.initial.end());if(pass.retainSurface) shadowOffset=offset;}
        Parameters params{pass.width,pass.height,(pass.width+7)/8,offset|(retain?0x80000000u:0),uint32_t(allPrimitives.size()),uint32_t(allOffsets.size()),uint32_t(allIndices.size()),pass.atlasOffset};
        bin(pass.width,pass.height,pass.primitives,0,uint32_t(pass.primitives.size()));
        allPrimitives.insert(allPrimitives.end(),pass.primitives.begin(),pass.primitives.end());passes.push_back(params);
    };
    std::vector<double> frameBuildMs;
    if(frames.empty()) {
        for(const auto& pass:texturePasses) appendTexture(pass);
        passes.push_back({width,height,(width+7)/8,0,0,0,0,UINT32_MAX});passEnds.push_back(uint32_t(passes.size()));
    } else {
        uint32_t first=0,firstTexture=0;
        for(uint32_t f=0;f<frames.size();++f) {
            const auto buildStart=std::chrono::steady_clock::now();
            const auto& frame=frames[f];
            if(frame.primitiveEnd<first||frame.primitiveEnd>primitives.size()||frame.texturePassEnd<firstTexture||frame.texturePassEnd>texturePasses.size()) throw std::runtime_error("bad frame boundary");
            for(;firstTexture<frame.texturePassEnd;++firstTexture) appendTexture(texturePasses[firstTexture]);
            uint32_t run=first;
            do {
                const uint32_t bank=run<frame.primitiveEnd?primitives[run].state.reserved[1]:0;
                if(bank>=bankOffsets.size()) throw std::runtime_error("unknown framebuffer bank");
                uint32_t end=run;while(end<frame.primitiveEnd&&primitives[end].state.reserved[1]==bank) ++end;
                Parameters params{width,height,(width+7)/8,bankOffsets[bank]|(bankSeen[bank]?0x80000000u:0),0,uint32_t(allOffsets.size()),uint32_t(allIndices.size()),UINT32_MAX};
                bin(width,height,primitives,run,end);passes.push_back(params);bankSeen[bank]=true;run=end;
            } while(run<frame.primitiveEnd);
            passEnds.push_back(uint32_t(passes.size()));first=frame.primitiveEnd;
            frameBuildMs.push_back(std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-buildStart).count());
        }
        if(first!=primitives.size()||firstTexture!=texturePasses.size()) throw std::runtime_error("incomplete frame sequence");
    }
    const uint32_t frameCount=uint32_t(passEnds.size());
    Context c; GsStateResult result;result.frameBuildMs=frameBuildMs; const bool validation=true;
    const auto gpu=initializeGpu(c,validation,streaming&&std::getenv("TC3_VK_STREAM_STRESS"),std::getenv("TC3_VK_FORCE_FP32"));
    result.device=gpu.device;result.fp64Depth=gpu.fp64Depth;const auto properties=gpu.properties;const auto family=gpu.family;
    const uint32_t white=0xffffffff; const GsTestPrimitive dummyPrimitive{};
    const void* pointers[]={allPrimitives.empty()?&dummyPrimitive:allPrimitives.data(),allOffsets.data(),allIndices.empty()?&white:allIndices.data(),textures.empty()?&white:textures.data(),allInitial.data()};
    VkDeviceSize sizes[]={std::max<size_t>(allPrimitives.size(),1)*sizeof(GsTestPrimitive),allOffsets.size()*4,std::max<size_t>(allIndices.size(),1)*4,std::max<size_t>(textures.size(),1)*4,allInitial.size()*sizeof(GsTestPixel),allInitial.size()*sizeof(GsTestPixel)};
    if(streaming) {sizes[0]=8ull<<20;sizes[1]=1ull<<20;sizes[2]=2ull<<20;sizes[3]=64ull<<20;}
    std::array<VkBuffer,6> buffers{}; std::array<VkDeviceMemory,6> memories{};
    VkDeviceSize stagingBytes=0; for(int i=0;i<5;++i) stagingBytes+=sizes[i];
    for(int i=0;i<6;++i) {
        c.buffer(sizes[i],VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|(i==5?VK_BUFFER_USAGE_TRANSFER_SRC_BIT:VK_BUFFER_USAGE_TRANSFER_DST_BIT),buffers[i],memories[i],VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        c.computeBuffers.push_back(buffers[i]);c.computeMemories.push_back(memories[i]);
    }
    if(!streaming) c.buffer(stagingBytes,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,c.vertexBuffer,c.vertexMemory);
    c.buffer(initial.size()*sizeof(GsTestPixel),VK_BUFFER_USAGE_TRANSFER_DST_BIT,c.readBuffer,c.readMemory);
    void* mapped;VkDeviceSize cursor=0;
    if(!streaming) {check(vkMapMemory(c.device,c.vertexMemory,0,VK_WHOLE_SIZE,0,&mapped),"map GS upload");
    cursor=0;for(int i=0;i<5;++i) {std::memcpy(static_cast<uint8_t*>(mapped)+cursor,pointers[i],sizes[i]);cursor+=sizes[i];}
    vkUnmapMemory(c.device,c.vertexMemory);}
    const auto descriptor=createComputePipeline(c,buffers,sizes,shaderDirectory,result.fp64Depth);
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};pool.queueFamilyIndex=family;pool.flags=streaming?VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT:0;check(vkCreateCommandPool(c.device,&pool,nullptr,&c.pool),"GS command pool");
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};ca.commandPool=c.pool;ca.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;ca.commandBufferCount=streaming?3:repetitions*frameCount;std::vector<VkCommandBuffer> commands(ca.commandBufferCount);check(vkAllocateCommandBuffers(c.device,&ca,commands.data()),"GS commands");
    VkQueryPoolCreateInfo qp{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};qp.queryType=VK_QUERY_TYPE_TIMESTAMP;qp.queryCount=repetitions*frameCount*2;check(vkCreateQueryPool(c.device,&qp,nullptr,&c.queries),"GS timestamps");
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};check(vkCreateFence(c.device,&fi,nullptr,&c.fence),"GS fence");
    const auto start=std::chrono::steady_clock::now();
    if(streaming) {
        runStream(c,buffers,sizes,descriptor,commands,allPrimitives,allOffsets,allIndices,textures,allInitial,initial.size(),passes,passEnds,repetitions,result);
    } else {
    std::vector<VkSubmitInfo> submissions(commands.size());
    for(uint32_t i=0;i<repetitions;++i) {
        uint32_t firstPass=0;
        for(uint32_t f=0;f<frameCount;++f) {
            const uint32_t command=i*frameCount+f;const VkCommandBuffer cb=commands[command];
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            check(vkBeginCommandBuffer(cb,&begin),"begin GS frame");
            if(!command) {
                vkCmdResetQueryPool(cb,c.queries,0,repetitions*frameCount*2);
                cursor=0;for(int b=0;b<5;++b) {VkBufferCopy copy{cursor,0,sizes[b]};vkCmdCopyBuffer(cb,c.vertexBuffer,buffers[b],1,&copy);cursor+=sizes[b];}
                memoryBarrier(cb,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
            } else {
                memoryBarrier(cb,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
            }
            vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,c.pipelines[0]);vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,c.layout,0,1,&descriptor,0,nullptr);
            const uint32_t stamp=command*2;
            vkCmdWriteTimestamp2(cb,VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,c.queries,stamp);
            for(;firstPass<passEnds[f];++firstPass) {const auto& params=passes[firstPass];
                vkCmdPushConstants(cb,c.layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(params),&params);
                vkCmdDispatch(cb,(params.width+7)/8,(params.height+7)/8,1);
                memoryBarrier(cb,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
            }
            vkCmdWriteTimestamp2(cb,VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,c.queries,stamp+1);
            if(command+1==commands.size()) {
                memoryBarrier(cb,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_READ_BIT);
                VkBufferCopy copy{0,0,initial.size()*sizeof(GsTestPixel)};vkCmdCopyBuffer(cb,buffers[5],c.readBuffer,1,&copy);
                memoryBarrier(cb,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_READ_BIT);
            }
            check(vkEndCommandBuffer(cb),"end GS frame");
            submissions[command]={VK_STRUCTURE_TYPE_SUBMIT_INFO};submissions[command].commandBufferCount=1;submissions[command].pCommandBuffers=&commands[command];
        }
    }
    // Separate ordered frame submissions retain GPU buffers; only the final offline diagnostic waits.
    check(vkQueueSubmit(c.queue,uint32_t(submissions.size()),submissions.data(),c.fence),"submit GS frames");
    check(vkWaitForFences(c.device,1,&c.fence,VK_TRUE,30'000'000'000ull),"wait for offline GS sequence");
    }
    result.hostMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()/repetitions;
    std::vector<uint64_t> stamps(repetitions*frameCount*2);check(vkGetQueryPoolResults(c.device,c.queries,0,repetitions*frameCount*2,stamps.size()*8,stamps.data(),8,VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT),"GS timestamp results");
    result.frameGpuMs.resize(frameCount);
    for(uint32_t i=0;i<repetitions;++i) for(uint32_t f=0;f<frameCount;++f) {
        const uint32_t stamp=(i*frameCount+f)*2;const double ms=double(stamps[stamp+1]-stamps[stamp])*properties.limits.timestampPeriod/1e6/repetitions;
        result.gpuMs+=ms;result.frameGpuMs[f]+=ms;
    }
    result.pixels.resize(initial.size());check(vkMapMemory(c.device,c.readMemory,0,VK_WHOLE_SIZE,0,&mapped),"read GS result");std::memcpy(result.pixels.data(),mapped,initial.size()*sizeof(GsTestPixel));vkUnmapMemory(c.device,c.readMemory);
    result.validationErrors=c.errors;return result;
}
}
