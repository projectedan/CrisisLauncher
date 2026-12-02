#include "../src/gs/gs_validation_backend.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <stdexcept>
#include <thread>
#include <vector>
namespace tc3::gs {extern std::atomic<uint64_t> gQueueTestBytes,gQueueTestHash;}
using namespace std::chrono_literals;
static void require(bool ok){if(!ok)throw std::runtime_error("GS queue regression");}
int main() {
    _putenv_s("TC3_GS_BACKPRESSURE","1");_putenv_s("TC3_GS_QUEUE_BURST","0");_putenv_s("TC3_GS_TEST_DRAIN","1");
    std::vector<uint8_t> vram(4u<<20),first(4u<<20,0xa5),second(4u<<20,0x5a);
    GSPresentationRequest r{};r.pmode=1;r.display1=(63ull<<32)|(63ull<<44);
    for(unsigned test=0;test<3;++test) {
        _putenv_s("TC3_GS_TEST_DELAY_MS",test==1?"1000":"150");_putenv_s("TC3_GS_TEST_FAIL",test==2?"1":"");
        tc3::gs::gQueueTestBytes=0;tc3::gs::gQueueTestHash=14695981039346656037ull;
        auto backend=tc3::gs::CreateValidationBackend("",0,0,true,[r]{return r;});
        backend->Initialize(vram.data(),uint32_t(vram.size()));backend->SetNativeWindow(reinterpret_cast<void*>(1));
        for(unsigned i=0;i<16;++i)backend->Present(r); // Saturate the real production queue.
        auto producer=std::async(std::launch::async,[&]{backend->UploadImage(first.data(),uint32_t(first.size()));backend->UploadImage(second.data(),uint32_t(second.size()));});
        require(producer.wait_for(20ms)==std::future_status::timeout);
        double maximumUiMs=0;
        for(unsigned i=0;i<20;++i) {
            auto began=std::chrono::steady_clock::now();backend->Present(r);
            maximumUiMs=std::max(maximumUiMs,std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count());
            std::this_thread::sleep_for(1ms);
        }
        require(maximumUiMs<20); // Present must not wait for the blocked producer.
        if(test==1) {auto began=std::chrono::steady_clock::now();backend->ShutdownNativePresentation();require(std::chrono::steady_clock::now()-began<300ms);}
        require(producer.wait_for(2s)==std::future_status::ready);producer.get();
        if(test==0) {
            backend->Present(r);const uint64_t expected=first.size()+second.size()+10;
            for(unsigned i=0;tc3::gs::gQueueTestBytes.load(std::memory_order_acquire)<expected&&i<2000;++i){backend->Present(r);std::this_thread::sleep_for(1ms);}
            require(tc3::gs::gQueueTestBytes==expected);uint64_t hash=14695981039346656037ull;
            auto add=[&](uint8_t v){hash^=v;hash*=1099511628211ull;};
            for(const auto* bytes:{&first,&second}){add(4);uint32_t n=uint32_t(bytes->size());for(unsigned i=0;i<4;++i)add(uint8_t(n>>(8*i)));for(auto v:*bytes)add(v);}
            require(tc3::gs::gQueueTestHash==hash);require(!backend->NativePresentationFailed());
        } else if(test==2)require(backend->NativePresentationFailed());
        backend->ShutdownNativePresentation();
        std::printf("GS queue test%u passed: FIFO bytes, UI max %.3fms, wakeup%s\n",test,maximumUiMs,test==1?" on shutdown":test==2?" on failure":" on space");
    }
}
