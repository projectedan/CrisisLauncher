// Offline driver of the same public session API intended for the runtime.
// Retry/yield and final diagnostic collection belong here, never inside the session.
tc3::rhi::GsStateResult testRuntimeSession(tc3::rhi::GsRuntimeConfig config,
    const std::vector<tc3::rhi::GsFramePacket>& packets,const std::vector<uint32_t>& atlas,uint32_t repetitions) {
    using namespace tc3::rhi;
    if(packets.empty()||!repetitions||repetitions>256) throw std::runtime_error("invalid runtime replay sequence");
    const bool gate=config.diagnosticGate;if(gate&&packets.size()*repetitions<=3) throw std::runtime_error("gate test requires more than three submissions");
    GsRuntimeSession session(std::move(config));GsStateResult result;result.streaming=true;result.streamGateTest=gate;
    result.device=session.deviceName();result.fp64Depth=session.fp64Depth();const uint32_t frameCount=uint32_t(packets.size());
    result.frameGpuMs.resize(frameCount);result.frameSubmitMs.resize(frameCount);result.frameAtlasBytes.resize(frameCount);result.frameWorkBytes.resize(frameCount);result.framePacketBuildMs.resize(frameCount,0);
    auto retire=[&] {std::array<GsRetiredFrame,3> completed;const uint32_t count=session.retire(completed);
        for(uint32_t i=0;i<count;++i) {const auto& item=completed[i];result.frameGpuMs.at(item.tag)+=item.gpuMs/repetitions;result.gpuMs+=item.gpuMs/repetitions;}};
    const auto start=std::chrono::steady_clock::now();uint64_t last=0;bool released=false;
    for(uint32_t next=0;next<frameCount*repetitions;) {
        retire();const uint32_t frame=next%frameCount;GsAcceptedFrame receipt;
        const auto call=std::chrono::steady_clock::now();const auto status=session.trySubmit(packets[frame],atlas,frame,receipt,next+1==frameCount*repetitions);
        if(status==GsSubmitStatus::TooLarge) throw std::runtime_error("stream frame exceeds fixed upload/work capacities; accepted="+std::to_string(session.stats().accepted));
        if(status==GsSubmitStatus::InvalidPacket) throw std::runtime_error("runtime rejected invalid packet");
        if(status==GsSubmitStatus::Busy) {
            result.streamBusyMaxUs=std::max(result.streamBusyMaxUs,std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-call).count());
            if(gate&&!released) {session.releaseDiagnosticGate();released=true;}
            std::this_thread::yield();continue;
        }
        last=receipt.serial;result.frameAtlasBytes[frame]+=receipt.atlasBytes;result.frameWorkBytes[frame]=receipt.workBytes;result.frameSubmitMs[frame]+=receipt.cpuSubmitMs/repetitions;++next;
    }
    if(gate&&!released) throw std::runtime_error("runtime gate did not exercise Busy");
    while(session.stats().retired<session.stats().accepted) {retire();std::this_thread::yield();}
    if(!session.readDiagnostic(last,result.pixels)) throw std::runtime_error("retired runtime diagnostic not available");
    result.hostMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()/repetitions;
    result.streamAccepted=session.stats().accepted;result.streamBusy=session.stats().busy;result.streamAtlasBytes=session.stats().atlasBytes;result.validationErrors=session.validationErrors();return result;
}
