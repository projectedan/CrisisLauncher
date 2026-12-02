#include "gs_validation_backend.h"
#include "gs_packet_backend.h"
#include "runtime/gs/gs_cpu_backend.h"
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <atomic>
#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <stdexcept>
namespace tc3::gs {
#ifdef TC3_GS_REPLAY_TOOLS
std::atomic<uint64_t> gQueueTestBytes{0},gQueueTestHash{14695981039346656037ull};
#endif
namespace {
using namespace tc3::rhi;
class ValidationBackend final:public GSRasterBackend {
    struct ClutEvent {GSTex0Reg tex;GSTexClutReg clut;};
    struct ClearEvent {GSContext context;uint32_t color;};
    struct Job {std::vector<uint8_t> events,reference;GSPresentationRequest request{};uint64_t number=0;bool present=true;};
    static constexpr size_t maxBytes=32ull<<20,maxQueue=16,maxQueuedBytes=64ull<<20,recycleLimit=17;
    const bool backpressure_=[] {const char* p=std::getenv("TC3_GS_BACKPRESSURE");return p&&p[0]=='1';}();
    std::function<GSPresentationRequest()> stateProvider_;GSCpuBackend reference_;std::string shaders_;uint32_t compareFrames_,maximumFrames_;bool live_;std::atomic<void*> window_{nullptr};std::atomic<bool> failed_{false},workerDone_{false};std::atomic<uint64_t> presented_{0};
    mutable std::mutex eventsMutex_;std::mutex queueMutex_;std::condition_variable available_,spaceAvailable_;std::deque<Job> queue_;std::vector<std::vector<uint8_t>> recycled_;
    std::vector<uint8_t> events_,initial_;std::thread worker_;std::atomic<bool> enabled_{true},stop_{false};
    size_t queuedBytes_=0;std::chrono::steady_clock::time_point started_;
    uint64_t produced_=0;uint32_t frameDraws_=0,diagnostics_=0;
    void disable(const char* reason) {if(live_) failed_=true;if(enabled_.exchange(false)) std::fprintf(stderr,"[tc3:vk-backend] disabled: %s; %s\n",reason,live_?"live Vulkan stopped":"software remains active");available_.notify_all();spaceAvailable_.notify_all();}
    void record(uint8_t type,const void* bytes,uint32_t size) {
        if(!enabled_) return;
        // Stream bounded raw journals even if the host window cannot latch between draws.
        // Snapshot callback runs on the GS producer; intermediate jobs never present or wait for GPU.
        if(stateProvider_&&events_.size()>=(4ull<<20)&&(!live_||window_.load())) {
            const auto request=stateProvider_();const auto [w,h]=dimensions(request);
            if(w>=2&&h>=2) {Job job;job.request=request;job.present=false;job.number=produced_+1;job.events.swap(events_);
                std::unique_lock queueLock(queueMutex_);
                if(live_&&backpressure_&&(queue_.size()>=maxQueue||queuedBytes_+job.events.size()>maxQueuedBytes)) {
                    const auto began=std::chrono::steady_clock::now();
                    spaceAvailable_.wait(queueLock,[&]{return stop_||!enabled_||(queue_.size()<maxQueue&&queuedBytes_+job.events.size()<=maxQueuedBytes);});
                    if(stop_||!enabled_)return;
                    static uint64_t waits=0;if(++waits<=4||(waits&255)==0)std::fprintf(stderr,"[tc3:gs-backpressure] count=%llu waitMs=%.3f queuedJobs=%zu queuedMB=%.3f\n",(unsigned long long)waits,std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count(),queue_.size(),double(queuedBytes_)/1048576.0);
                }
                if(queue_.size()>=maxQueue||queuedBytes_+job.events.size()>maxQueuedBytes) {std::fprintf(stderr,"[tc3:gs-queue-full] journal jobs=%zu/%zu bytes=%zu incoming=%zu\n",queue_.size(),maxQueue,queuedBytes_,job.events.size());disable("bounded journal queue full");}
                else {queuedBytes_+=job.events.size();queue_.push_back(std::move(job));}
                if(!recycled_.empty()){events_.swap(recycled_.back());recycled_.pop_back();}else events_.reserve(64ull<<10);
                available_.notify_one();
            }
        }
        if(!enabled_) return;if(events_.size()+5ull+size>maxBytes) {disable("event frame capacity exceeded");return;}
        const size_t at=events_.size();events_.resize(at+5+size);events_[at]=type;std::memcpy(events_.data()+at+1,&size,4);if(size) std::memcpy(events_.data()+at+5,bytes,size);
    }
    template<class T>void record(uint8_t type,const T& value) {record(type,&value,sizeof(T));}
    template<class F>static void visit(const std::vector<uint8_t>& data,F&& callback) {
        size_t at=0;while(at<data.size()) {if(at+5>data.size()) throw std::runtime_error("short native GS event");uint32_t n;std::memcpy(&n,data.data()+at+1,4);const uint8_t type=data[at];at+=5;if(at+n>data.size()) throw std::runtime_error("short native GS payload");callback(type,data.data()+at,n);at+=n;}
    }
    template<class T>static T pod(const uint8_t* data,uint32_t size,uint32_t at=0) {if(uint64_t(at)+sizeof(T)>size) throw std::runtime_error("native GS payload layout");T value;std::memcpy(&value,data+at,sizeof(T));return value;}
    static std::pair<uint32_t,uint32_t> dimensions(const GSPresentationRequest& request) {
        const auto d=(request.pmode&1)?request.display1:request.display2;
        return {uint32_t(((d>>32)&4095)+1)/uint32_t(((d>>23)&15)+1),uint32_t(((d>>44)&2047)+1)};
    }
    static PacketProfile profileFor(const Job& job) {
        PacketProfile profile;const auto [w,h]=dimensions(job.request);profile.width=w;profile.height=h;
        const uint64_t dispfb=(job.request.pmode&1)?job.request.dispfb1:job.request.dispfb2;
        const uint32_t displayStride=uint32_t((dispfb>>9)&63)?uint32_t((dispfb>>9)&63):(w+63)/64;
        std::map<uint32_t,GSFrameReg> banks;std::map<std::pair<uint32_t,uint32_t>,GSZbufReg> depths;
        visit(job.events,[&](uint8_t type,const uint8_t* p,uint32_t n) {if(type==1) {const auto b=pod<GSPrimitiveBatch>(p,n);const auto& c=b.state.context;
            if(c.frame.fbp==210&&c.frame.fbw) profile.shadowStride=c.frame.fbw;else {banks.emplace(c.frame.fbp,c.frame);if(!c.zbuf.zmask||((c.test>>17)&3)>=2) depths.emplace(std::make_pair(c.zbuf.zbp,uint32_t(c.zbuf.psm)),c.zbuf);}}});
        // TC3 also renders a full field into pages441..510 later in the demo.
        // Retain it from epoch creation so existing GPU banks never need a destructive restart.
        for(uint32_t fbp:std::vector<uint32_t>{0u,h>224?140u:70u}) {GSFrameReg frame{};frame.fbp=fbp;frame.fbw=displayStride;banks.emplace(fbp,frame);}
        if(w==640&&h==224&&displayStride==10) {GSFrameReg frame{};frame.fbp=441;frame.fbw=10;banks.emplace(441,frame);}
        for(auto [fbp,f]:banks) {f.fbw=displayStride;profile.banks.push_back(f);}
        for(auto [key,z]:depths) profile.depths.push_back(z);
        for(auto [base,format]:{std::pair{140u,49u},std::pair{280u,49u},std::pair{160u,48u},std::pair{16u,49u}}) if(!depths.count({base,format})&&profile.depths.size()<4) {GSZbufReg z{};z.zbp=base;z.psm=uint8_t(format);profile.depths.push_back(z);}
        return profile;
    }
    static void apply(PacketBackend& source,uint8_t type,const uint8_t* p,uint32_t n) {
        switch(type) {
        case 1:source.Submit(pod<GSPrimitiveBatch>(p,n));break;
        case 2:{const auto pair=pod<ClutEvent>(p,n);source.LoadClut(pair.tex,pair.clut);break;}
        case 3:source.BeginTransfer(pod<GSTransferCommand>(p,n));break;
        case 4:source.UploadImage(p,n);break;
        case 5:source.Flush();break;case 6:source.TextureFlush();break;
        case 8:{const auto value=pod<ClearEvent>(p,n);source.ClearFramebuffer(value.context,value.color);break;}
        case 9:{const auto v=pod<std::array<uint32_t,6>>(p,n);source.WriteVram(v[0],v[1],v[2],v[3],v[4],v[5]);break;}
        case 10:source.Reset();break;
        case 11:{std::vector<uint8_t> bytes(pod<uint32_t>(p,n));source.ConsumeLocalToHostBytes(bytes.data(),uint32_t(bytes.size()));break;}
        default:throw std::runtime_error("unknown native GS event");}
    }
    void work() noexcept {
        try {
#ifdef TC3_GS_REPLAY_TOOLS
            // Game-free concurrency regression seam; absent from the game build.
            const bool testDrain=std::getenv("TC3_GS_TEST_DRAIN")!=nullptr;
            uint64_t testBytes=0,testHash=14695981039346656037ull;
            if(const char* delay=std::getenv("TC3_GS_TEST_DELAY_MS")) {
                std::unique_lock lock(queueMutex_);available_.wait_for(lock,std::chrono::milliseconds(std::strtoul(delay,nullptr,10)),[&]{return stop_.load();});
                if(stop_)return;
            }
            if(std::getenv("TC3_GS_TEST_FAIL"))throw std::runtime_error("synthetic worker failure");
#endif
            std::unique_ptr<PacketBackend> source;std::unique_ptr<GsRuntimeSession> session;PacketProfile profile;GsFramePacket packet;uint64_t completed=0;
            const char* traceEnv=std::getenv("TC3_GS_TRACE_AT");double traceAt=traceEnv?std::strtod(traceEnv,nullptr):0;uint32_t traceIndex=0;
            auto retire=[&] {std::array<GsRetiredFrame,3> values;const auto count=session->retire(values);for(uint32_t i=0;i<count;++i) completed=std::max(completed,values[i].serial);};
            const bool workProfile=std::getenv("TC3_GS_WORK_PROFILE")!=nullptr;
            uint32_t workCount=0;double prepareTotal=0,submitTotal=0;size_t eventTotal=0;
            for(;;) {
                Job job;{std::unique_lock lock(queueMutex_);available_.wait(lock,[&]{return stop_||!queue_.empty()||!enabled_;});if(stop_||!enabled_) break;job=std::move(queue_.front());queue_.pop_front();queuedBytes_-=job.events.size()+job.reference.size();}
                if(backpressure_)spaceAvailable_.notify_all();
#ifdef TC3_GS_REPLAY_TOOLS
                if(testDrain) {
                    for(uint8_t byte:job.events){testHash^=byte;testHash*=1099511628211ull;}
                    testBytes+=job.events.size();gQueueTestHash.store(testHash,std::memory_order_relaxed);gQueueTestBytes.store(testBytes,std::memory_order_release);
                    continue;
                }
#endif
                const auto workBegan=workProfile?std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
                if(traceAt>0&&traceIndex<12&&std::chrono::duration<double>(std::chrono::steady_clock::now()-started_).count()>=traceAt) {
                    const std::string path="../../logs/character_events_"+std::to_string(traceIndex)+".bin";std::ofstream trace(path,std::ios::binary);trace.write(reinterpret_cast<const char*>(job.events.data()),job.events.size());
                    std::fprintf(stderr,"[tc3:gs-trace] index=%u frame=%llu tick=%llu bytes=%zu hostSeconds=%.3f\n",traceIndex,static_cast<unsigned long long>(job.number),static_cast<unsigned long long>(job.request.vsyncTick),job.events.size(),std::chrono::duration<double>(std::chrono::steady_clock::now()-started_).count());
                    ++traceIndex;traceAt+=2;
                }
                const auto [w,h]=dimensions(job.request);
                if(!source) {profile=profileFor(job);source=std::make_unique<PacketBackend>(profile);source->Initialize(initial_.data(),uint32_t(initial_.size()));
                    auto config=source->RuntimeConfig(shaders_);if(std::getenv("TC3_GS_720P")) {config.renderWidth=1280;config.renderHeight=720;}if(live_) {const char* validation=std::getenv("TC3_GS_VK_VALIDATION");if(validation&&validation[0]=='0')config.validation=false;config.nativeWindow=window_.load();if(!config.nativeWindow) throw std::runtime_error("native window was not published");}session=std::make_unique<GsRuntimeSession>(std::move(config));std::fprintf(stderr,"[tc3:vk-backend] worker ready %ux%u banks=%zu device=%s startupMs=%.1f\n",w,h,profile.banks.size(),session->deviceName().c_str(),std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started_).count());}
                if(w!=profile.width||h!=profile.height) {
                    if(!live_) throw std::runtime_error("display mode changed; validation epoch restart required");
                    const auto epochBegan=std::chrono::steady_clock::now();
                    session.reset();profile=profileFor(job);source->Reconfigure(profile);auto config=source->RuntimeConfig(shaders_);if(std::getenv("TC3_GS_720P")) {config.renderWidth=1280;config.renderHeight=720;}const char* validation=std::getenv("TC3_GS_VK_VALIDATION");if(validation&&validation[0]=='0')config.validation=false;config.nativeWindow=window_.load();session=std::make_unique<GsRuntimeSession>(std::move(config));completed=0;
                    std::fprintf(stderr,"[tc3:vk-live] GS display mode now %ux%u setupMs=%.1f\n",w,h,std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-epochBegan).count());
                }
                uint32_t chunks=0;
                auto drainPartial=[&] {
                    source->Finish(packet);const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);GsAcceptedFrame receipt;
                    for(;;) {retire();const auto status=session->trySubmit(packet,source->Atlas(),job.number,receipt,false,0,0,false);
                        if(status==GsSubmitStatus::Accepted) break;
                        if(status!=GsSubmitStatus::Busy||stop_||std::chrono::steady_clock::now()>deadline) throw std::runtime_error("partial GS submission failed");std::this_thread::yield();}
                    packet.clear();++chunks;
                };
                std::map<uint32_t,uint32_t> counts;
                visit(job.events,[&](uint8_t type,const uint8_t* p,uint32_t n) {apply(*source,type,p,n);if(source->NeedsDrain()) drainPartial();if(type==1) ++counts[pod<GSPrimitiveBatch>(p,n).state.context.frame.fbp];});
                source->Present(job.request);source->Finish(packet);retire();
                if(chunks&&(job.number<=3||job.number%60==0)) std::fprintf(stderr,"[tc3:vk-chunks] frame=%llu partial=%u; final presentation only\n",static_cast<unsigned long long>(job.number),chunks);
                uint32_t target=profile.banks[0].fbp,bank=0;counts.erase(210);if(!counts.empty()) target=std::max_element(counts.begin(),counts.end(),[](auto a,auto b){return a.second<b.second;})->first;
                if(live_&&job.present) {
                    const uint64_t display=(job.request.pmode&1)?job.request.dispfb1:job.request.dispfb2;target=uint32_t(display&511);
                    if(job.request.hasPreferredSource&&job.request.preferredDestFbp==target) target=job.request.preferredSource.fbp;
                }
                bool foundBank=false;for(uint32_t i=0;i<profile.banks.size();++i) if(profile.banks[i].fbp==target) {bank=i;foundBank=true;}
                if(!foundBank) throw std::runtime_error("native display target outside framebuffer profile");
                const uint32_t presentationFlags=((job.request.smode2&1)&&!(job.request.smode2&2)?1u:0u)|((job.request.vsyncTick&1)?2u:0u);
                const auto prepared=workProfile?std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
                GsAcceptedFrame receipt;const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                for(;;) {const auto status=session->trySubmit(packet,source->Atlas(),job.number,receipt,!job.reference.empty(),bank,presentationFlags,job.present);
                    if(status==GsSubmitStatus::Accepted) break;
                    if(status==GsSubmitStatus::SurfaceChanged) {session->rebuildPresentation();continue;}
                    if(status!=GsSubmitStatus::Busy) throw std::runtime_error("native GS packet rejected by runtime session");
                    if(stop_) return;if(std::chrono::steady_clock::now()>deadline) throw std::runtime_error("native validator submission timeout");retire();std::this_thread::yield();}
                if(workProfile) {
                    const auto now=std::chrono::steady_clock::now();prepareTotal+=std::chrono::duration<double,std::milli>(prepared-workBegan).count();submitTotal+=std::chrono::duration<double,std::milli>(now-prepared).count();eventTotal+=job.events.size();
                    if(++workCount==60) {size_t jobs,bytes;{std::lock_guard lock(queueMutex_);jobs=queue_.size();bytes=queuedBytes_;}
                        std::fprintf(stderr,"[tc3:gs-work] mode=%ux%u prepareMs=%.3f submitMs=%.3f journalMB=%.3f queuedJobs=%zu queuedMB=%.3f validation=%u\n",w,h,prepareTotal/workCount,submitTotal/workCount,double(eventTotal)/workCount/1048576.0,jobs,double(bytes)/1048576.0,unsigned(session->validationErrors()));
                        workCount=0;prepareTotal=submitTotal=0;eventTotal=0;
                    }
                }
                packet.clear();
                if(live_&&job.present&&session->stats().presented) {presented_=session->stats().presented;
                    if(job.number<=3||job.number%60==0) std::fprintf(stderr,"[tc3:vk-live] presented frame=%llu source=%u %ux%u softwareSubmitCalls=0 validation=%u\n",static_cast<unsigned long long>(job.number),target,w,h,session->validationErrors());}
                if(!job.reference.empty()) {std::vector<GsTestPixel> gpu;
                    while(!session->readDiagnostic(receipt.serial,gpu)) {if(stop_) return;if(std::chrono::steady_clock::now()>deadline) throw std::runtime_error("native validator diagnostic timeout");retire();std::this_thread::yield();}
                    GSCpuBackend expected;expected.Initialize(job.reference.data(),uint32_t(job.reference.size()));uint32_t different=0,maxError=0,alpha=0;const auto& f=profile.banks[bank];
                    for(uint32_t y=0;y<h;++y) for(uint32_t x=0;x<w;++x) {const uint32_t cpu=expected.ReadVram(f.psm,f.fbp*32,f.fbw,x,y),value=gpu[size_t(y)*w+x][0];uint32_t worst=0;
                        for(uint32_t c=0;c<3;++c) worst=std::max(worst,uint32_t(std::abs(int((cpu>>(c*8))&255)-int((value>>(c*8))&255))));different+=(worst!=0);maxError=std::max(maxError,worst);alpha+=((cpu>>24)!=(value>>24));}
                    std::fprintf(stderr,"[tc3:vk-backend] compare frame=%llu target=%u draws=%u different=%u max=%u alpha=%u validation=%u\n",static_cast<unsigned long long>(job.number),target,counts[target],different,maxError,alpha,session->validationErrors());
                    if(maxError>2||alpha||session->validationErrors()) throw std::runtime_error("native GS comparison outside tolerance");
                }
                if(job.number<=3||job.number%60==0) std::fprintf(stderr,"[tc3:vk-backend] submitted frame=%llu serial=%llu atlasBytes=%llu\n",static_cast<unsigned long long>(job.number),static_cast<unsigned long long>(receipt.serial),static_cast<unsigned long long>(receipt.atlasBytes));
                {std::lock_guard lock(queueMutex_);job.events.clear();if(recycled_.size()<recycleLimit) recycled_.push_back(std::move(job.events));}
                if(job.present&&maximumFrames_&&job.number>=maximumFrames_) {std::fprintf(stderr,"[tc3:vk-backend] requested validation run completed: %llu frames\n",static_cast<unsigned long long>(job.number));enabled_=false;spaceAvailable_.notify_all();break;}
            }
        } catch(const std::exception& e) {disable(e.what());}
    }
public:
    ValidationBackend(std::string shaders,uint32_t compare,uint32_t maximum,bool live,std::function<GSPresentationRequest()> stateProvider):stateProvider_(std::move(stateProvider)),shaders_(std::move(shaders)),compareFrames_(live?0:compare),maximumFrames_(live?0:maximum),live_(live) {events_.reserve(64ull<<10);}
    ~ValidationBackend() override {ShutdownNativePresentation();}
    bool NativePresentationRequested() const override {return live_;}
    bool NativePresentationActive() const override {return live_&&presented_.load()>0;}
    bool NativePresentationFailed() const override {return live_&&failed_;}
    void SetNativeWindow(void* value) override {if(window_.exchange(value)!=value) available_.notify_all();}
    void ShutdownNativePresentation() override {stop_=true;available_.notify_all();spaceAvailable_.notify_all();if(worker_.joinable()) {
        while(!workerDone_) {
#if defined(_WIN32)
            MSG message;while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)) {TranslateMessage(&message);DispatchMessageW(&message);}
#endif
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }worker_.join();}}

    void Initialize(uint8_t* data,uint32_t bytes) override {std::lock_guard lock(eventsMutex_);reference_.Initialize(data,bytes);initial_.assign(data,data+bytes);started_=std::chrono::steady_clock::now();worker_=std::thread([this]{work();workerDone_=true;});std::fprintf(stderr,"[tc3:vk-backend] selected: %s\n",live_?"LIVE Vulkan presentation; software rasterization disabled":"software presentation, independent Vulkan worker");}
    void Reset() override {std::lock_guard lock(eventsMutex_);reference_.Reset();record(10,nullptr,0);}
    void Submit(const GSPrimitiveBatch& b) override {std::lock_guard lock(eventsMutex_);if(!live_) reference_.Submit(b);record(1,b);++frameDraws_;}
    void LoadClut(const GSTex0Reg& t,const GSTexClutReg& c) override {std::lock_guard lock(eventsMutex_);reference_.LoadClut(t,c);record(2,ClutEvent{t,c});}
    void BeginTransfer(const GSTransferCommand& t) override {std::lock_guard lock(eventsMutex_);reference_.BeginTransfer(t);record(3,t);}
    void UploadImage(const uint8_t* p,uint32_t n) override {std::lock_guard lock(eventsMutex_);reference_.UploadImage(p,n);record(4,p,n);}
    void Flush() override {std::lock_guard lock(eventsMutex_);reference_.Flush();record(5,nullptr,0);}
    void TextureFlush() override {std::lock_guard lock(eventsMutex_);reference_.TextureFlush();record(6,nullptr,0);}
    void Sync(GSSyncReason r) override {reference_.Sync(r);}
    PresentationFrame Present(const GSPresentationRequest& r) override {
        // Journal/snapshot boundary is short. Never hold it during software presentation conversion.
        if(enabled_) {
            std::unique_lock lock(eventsMutex_,std::defer_lock);
            if(live_&&backpressure_) {if(!lock.try_lock())return PresentationFrame{};}else lock.lock();
            const auto [w,h]=dimensions(r);
            if(enabled_&&(r.pmode&3)&&w>=2&&h>=2) {
                // Defer the UI snapshot while full. Keep every recorded event in order;
                // the graphics producer applies backpressure when its journal next streams.
                if(live_&&backpressure_) {std::lock_guard queueLock(queueMutex_);if(queue_.size()>=maxQueue||queuedBytes_+events_.size()>maxQueuedBytes)return PresentationFrame{};}
                Job job;job.request=r;job.number=++produced_;job.events.swap(events_);
                if(frameDraws_&&diagnostics_<compareFrames_) {reference_.SnapshotVram(job.reference);++diagnostics_;}frameDraws_=0;
                {std::lock_guard queueLock(queueMutex_);
                    if(queue_.size()>=maxQueue||queuedBytes_+job.events.size()+job.reference.size()>maxQueuedBytes) {const auto empty=std::count_if(queue_.begin(),queue_.end(),[](const Job& x){return x.events.empty()&&x.reference.empty();});std::fprintf(stderr,"[tc3:gs-queue-full] present jobs=%zu/%zu bytes=%zu incoming=%zu empty=%zu\n",queue_.size(),maxQueue,queuedBytes_,job.events.size()+job.reference.size(),size_t(empty));disable("bounded validation queue full");}
                    else {queuedBytes_+=job.events.size()+job.reference.size();queue_.push_back(std::move(job));}
                    if(!recycled_.empty()) {events_.swap(recycled_.back());recycled_.pop_back();}else events_.reserve(64ull<<10);
                }
                available_.notify_one();
            }
        }
        return live_?PresentationFrame{}:reference_.Present(r);
    }
    bool ClearFramebuffer(const GSContext& c,uint32_t v) override {std::lock_guard lock(eventsMutex_);const bool ok=reference_.ClearFramebuffer(c,v);if(ok) {record(8,ClearEvent{c,v});++frameDraws_;}return ok;}
    uint32_t ConsumeLocalToHostBytes(uint8_t* p,uint32_t n) override {std::lock_guard lock(eventsMutex_);const auto count=reference_.ConsumeLocalToHostBytes(p,n);record(11,n);return count;}
    uint32_t ReadVram(uint32_t p,uint32_t b,uint32_t w,uint32_t x,uint32_t y) const override {return reference_.ReadVram(p,b,w,x,y);}
    void WriteVram(uint32_t p,uint32_t b,uint32_t w,uint32_t x,uint32_t y,uint32_t v) override {std::lock_guard lock(eventsMutex_);reference_.WriteVram(p,b,w,x,y,v);record(9,std::array<uint32_t,6>{p,b,w,x,y,v});}
    void SnapshotVram(std::vector<uint8_t>& p) const override {reference_.SnapshotVram(p);}GSTransferSnapshot GetTransferSnapshot() const override {return reference_.GetTransferSnapshot();}
};
}
std::unique_ptr<GSRasterBackend> CreateValidationBackend(std::string shaders,uint32_t compare,uint32_t maximum,bool live,std::function<GSPresentationRequest()> stateProvider) {return std::make_unique<ValidationBackend>(std::move(shaders),compare,maximum,live,std::move(stateProvider));}
}
