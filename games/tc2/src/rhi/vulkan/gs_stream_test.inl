// Bounded offline streaming transport. Capture packets stand in for future live frame producers.
// trySubmit never waits; the replay harness alone retries Busy and waits for final diagnostics.
struct StreamPacket {
    std::vector<GsTestPrimitive> primitives;
    std::vector<uint32_t> offsets,indices;
    std::vector<Parameters> passes;
    std::vector<std::pair<uint32_t,uint32_t>> textureRanges;
};
void runStream(Context& c,const std::array<VkBuffer,6>& buffers,const VkDeviceSize* capacities,
    VkDescriptorSet descriptor,const std::vector<VkCommandBuffer>& commands,
    const std::vector<GsTestPrimitive>& sourcePrimitives,const std::vector<uint32_t>& sourceOffsets,
    const std::vector<uint32_t>& sourceIndices,const std::vector<uint32_t>& textures,
    const std::vector<GsTestPixel>& initial,size_t readPixels,const std::vector<Parameters>& passes,
    const std::vector<uint32_t>& passEnds,uint32_t repetitions,GsStateResult& result) {
    constexpr VkDeviceSize uploadCapacity=32ull<<20;
    const uint32_t frameCount=uint32_t(passEnds.size()),slotCount=uint32_t(commands.size());
    if(textures.size()*4>capacities[3]) throw std::runtime_error("stream atlas capacity exceeded (no eviction yet)");
    std::vector<uint8_t> gpuOwned(textures.size(),0),resident(textures.size(),0);
    for(const auto& pass:passes) if(pass.textureOutputOffset!=UINT32_MAX) {
        const uint64_t end=uint64_t(pass.textureOutputOffset)+uint64_t(pass.width)*pass.height;
        if(end>textures.size()) throw std::runtime_error("stream texture output bounds");
        std::fill(gpuOwned.begin()+pass.textureOutputOffset,gpuOwned.begin()+end,1);
    }
    result.framePacketBuildMs.resize(frameCount);
    std::vector<StreamPacket> packets(frameCount);uint32_t firstPass=0;
    for(uint32_t f=0;f<frameCount;++f) {
        const auto buildStart=std::chrono::steady_clock::now();
        auto& packet=packets[f];std::vector<uint32_t> remap(sourcePrimitives.size(),UINT32_MAX);
        for(;firstPass<passEnds[f];++firstPass) {
            const auto& old=passes[firstPass];auto params=old;params.primitiveOffset=0;
            params.offsetBase=uint32_t(packet.offsets.size());params.indexBase=uint32_t(packet.indices.size());
            const uint32_t tiles=old.tilesX*((old.height+7)/8),count=sourceOffsets.at(old.offsetBase+tiles);
            if(sourceOffsets.at(old.offsetBase)!=0) throw std::runtime_error("stream offsets must start at zero");
            for(uint32_t t=0;t<=tiles;++t) packet.offsets.push_back(sourceOffsets.at(old.offsetBase+t));
            for(uint32_t i=0;i<count;++i) {
                const uint32_t source=old.primitiveOffset+sourceIndices.at(old.indexBase+i);
                auto& local=remap.at(source);
                if(local==UINT32_MAX) {
                    local=uint32_t(packet.primitives.size());const auto& primitive=sourcePrimitives.at(source);
                    packet.primitives.push_back(primitive);
                    if((primitive.state.flags&1)&&primitive.kind<2) {
                        const auto& s=primitive.state;const uint64_t size=uint64_t(s.textureWidth)*s.textureHeight;
                        if(uint64_t(s.textureOffset)+size>textures.size()) throw std::runtime_error("stream texture input bounds");
                        packet.textureRanges.emplace_back(s.textureOffset,uint32_t(size));
                    }
                }
                packet.indices.push_back(local);
            }
            packet.passes.push_back(params);
        }
        std::sort(packet.textureRanges.begin(),packet.textureRanges.end());
        packet.textureRanges.erase(std::unique(packet.textureRanges.begin(),packet.textureRanges.end()),packet.textureRanges.end());
        result.framePacketBuildMs[f]=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-buildStart).count();
    }
    struct Slot {VkBuffer upload{};VkDeviceMemory memory{};void* mapped=nullptr;VkFence fence{};bool active=false;};
    std::vector<Slot> slots(slotCount);
    for(auto& slot:slots) {
        c.buffer(uploadCapacity,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,slot.upload,slot.memory);
        c.computeBuffers.push_back(slot.upload);c.computeMemories.push_back(slot.memory);
        check(vkMapMemory(c.device,slot.memory,0,VK_WHOLE_SIZE,0,&slot.mapped),"map streaming slot");c.mappedMemories.push_back(slot.memory);
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};check(vkCreateFence(c.device,&fi,nullptr,&slot.fence),"stream slot fence");c.streamFences.push_back(slot.fence);
    }
    result.streaming=true;result.frameAtlasBytes.resize(frameCount);result.frameWorkBytes.resize(frameCount);result.frameSubmitMs.resize(frameCount);
    if(std::getenv("TC3_VK_STREAM_STRESS")) {
        if(repetitions*frameCount<=slotCount) throw std::runtime_error("stream gate test needs more submissions than slots");
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};type.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};semaphore.pNext=&type;
        check(vkCreateSemaphore(c.device,&semaphore,nullptr,&c.testGate),"stream diagnostic timeline gate");result.streamGateTest=true;
    }
    struct Upload {uint32_t binding;VkDeviceSize destination,size;const void* source;};
    enum class SubmitResult {Accepted,Busy,TooLarge};
    VkDeviceSize effectiveUploadCapacity=uploadCapacity;
    if(const char* limit=std::getenv("TC3_VK_STREAM_UPLOAD_LIMIT")) effectiveUploadCapacity=std::min<VkDeviceSize>(uploadCapacity,std::stoull(limit));
    uint32_t serial=0;bool gateReleased=false;
    auto trySubmit=[&](uint32_t frame)->SubmitResult {
        auto& slot=slots[serial%slotCount];
        if(slot.active) {const VkResult status=vkGetFenceStatus(c.device,slot.fence);if(status==VK_NOT_READY) return SubmitResult::Busy;check(status,"poll stream slot");}
        const auto& packet=packets[frame];std::vector<Upload> uploads;uploads.reserve(128);
        auto add=[&](uint32_t b,VkDeviceSize destination,VkDeviceSize bytes,const void* source) {if(bytes) uploads.push_back({b,destination,bytes,source});};
        const uint32_t white=0xffffffff;const GsTestPrimitive dummy{};
        add(0,0,std::max<size_t>(1,packet.primitives.size())*sizeof(GsTestPrimitive),packet.primitives.empty()?&dummy:packet.primitives.data());
        add(1,0,packet.offsets.size()*4,packet.offsets.data());
        add(2,0,std::max<size_t>(1,packet.indices.size())*4,packet.indices.empty()?&white:packet.indices.data());
        uint64_t atlasBytes=0;std::vector<std::pair<uint32_t,uint32_t>> newRanges;
        // Immutable atlas entries are uploaded on first use. Generated shadow entries are GPU-only.
        for(auto [begin,count]:packet.textureRanges) {
            const uint32_t end=begin+count;uint32_t at=begin;
            while(at<end) {
                while(at<end&&(resident[at]||gpuOwned[at])) ++at;
                const uint32_t first=at;while(at<end&&!resident[at]&&!gpuOwned[at]) ++at;
                if(at>first) {add(3,uint64_t(first)*4,uint64_t(at-first)*4,textures.data()+first);newRanges.emplace_back(first,at);atlasBytes+=uint64_t(at-first)*4;}
            }
        }
        if(!serial) add(4,0,initial.size()*sizeof(GsTestPixel),initial.data());
        VkDeviceSize total=0;for(const auto& upload:uploads) {
            if(upload.destination+upload.size>capacities[upload.binding]) return SubmitResult::TooLarge;
            total+=upload.size;
        }
        if(total>effectiveUploadCapacity) return SubmitResult::TooLarge;
        // No command/fence/mapping/residency mutation precedes the Busy/capacity checks.
        check(vkResetFences(c.device,1,&slot.fence),"reset retired stream fence");
        const VkCommandBuffer cb=commands[serial%slotCount];check(vkResetCommandBuffer(cb,0),"reset retired stream command buffer");
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(cb,&begin),"begin stream frame");
        if(!serial) {
            vkCmdResetQueryPool(cb,c.queries,0,repetitions*frameCount*2);
        }
        memoryBarrier(cb,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_2_COPY_BIT,
            VK_ACCESS_2_SHADER_STORAGE_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT|VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkDeviceSize cursor=0;
        for(const auto& upload:uploads) {
            std::memcpy(static_cast<uint8_t*>(slot.mapped)+cursor,upload.source,size_t(upload.size));
            VkBufferCopy copy{cursor,upload.destination,upload.size};vkCmdCopyBuffer(cb,slot.upload,buffers[upload.binding],1,&copy);cursor+=upload.size;
        }
        memoryBarrier(cb,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,c.pipelines[0]);vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,c.layout,0,1,&descriptor,0,nullptr);
        vkCmdWriteTimestamp2(cb,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,c.queries,serial*2);
        for(const auto& params:packet.passes) {
            vkCmdPushConstants(cb,c.layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(params),&params);vkCmdDispatch(cb,(params.width+7)/8,(params.height+7)/8,1);
            memoryBarrier(cb,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        }
        vkCmdWriteTimestamp2(cb,VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,c.queries,serial*2+1);
        if(serial+1==repetitions*frameCount) {
            memoryBarrier(cb,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_READ_BIT);
            VkBufferCopy copy{0,0,readPixels*sizeof(GsTestPixel)};vkCmdCopyBuffer(cb,buffers[5],c.readBuffer,1,&copy);
            memoryBarrier(cb,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_READ_BIT);
        }
        check(vkEndCommandBuffer(cb),"end stream frame");VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.commandBufferCount=1;submit.pCommandBuffers=&cb;
        const uint64_t waitValue=1;const VkPipelineStageFlags waitStage=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        if(!serial&&c.testGate) {timeline.waitSemaphoreValueCount=1;timeline.pWaitSemaphoreValues=&waitValue;submit.pNext=&timeline;
            submit.waitSemaphoreCount=1;submit.pWaitSemaphores=&c.testGate;submit.pWaitDstStageMask=&waitStage;}
        check(vkQueueSubmit(c.queue,1,&submit,slot.fence),"submit streaming frame");slot.active=true;
        for(auto [first,end]:newRanges) std::fill(resident.begin()+first,resident.begin()+end,1);
        result.streamAtlasBytes+=atlasBytes;result.frameAtlasBytes[frame]+=atlasBytes;
        result.frameWorkBytes[frame]=std::max<size_t>(1,packet.primitives.size())*sizeof(GsTestPrimitive)+packet.offsets.size()*4+std::max<size_t>(1,packet.indices.size())*4;
        ++serial;++result.streamAccepted;return SubmitResult::Accepted;
    };
    while(serial<repetitions*frameCount) {
        const uint32_t frame=serial%frameCount;const auto start=std::chrono::steady_clock::now();const auto status=trySubmit(frame);
        if(status==SubmitResult::TooLarge) throw std::runtime_error("stream frame exceeds fixed upload/work capacities; accepted="+std::to_string(result.streamAccepted));
        if(status==SubmitResult::Busy) {
            ++result.streamBusy;result.streamBusyMaxUs=std::max(result.streamBusyMaxUs,std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count());
            if(c.testGate&&!gateReleased) {VkSemaphoreSignalInfo release{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};release.semaphore=c.testGate;release.value=1;
                check(vkSignalSemaphore(c.device,&release),"release diagnostic stream gate");gateReleased=true;c.testGateReleased=true;}
            std::this_thread::yield(); // Offline harness only. Live caller must reschedule production.
        } else result.frameSubmitMs[frame]+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()/repetitions;
    }
    if(c.testGate&&!gateReleased) throw std::runtime_error("stream diagnostic failed to exercise Busy");
    // Offline final image/timestamp collection only; absent from trySubmit.
    const auto& finalSlot=slots[(serial-1)%slotCount];check(vkWaitForFences(c.device,1,&finalSlot.fence,VK_TRUE,30'000'000'000ull),"wait for offline streaming result");
}
