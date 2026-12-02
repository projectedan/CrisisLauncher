// Opt-in diagnostic pad automation, driven by actual TC3 state rather than host startup time.
#include "ps2_runtime.h"
#include "runtime/ps2_memory.h"
#include <chrono>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <cmath>
extern uint16_t (*g_tc3DiagnosticButtons)();
extern std::atomic<uint64_t> g_tc3MoviePictures;
namespace {
uint8_t* ram=nullptr;
uint16_t buttons() {
    using Clock=std::chrono::steady_clock;const auto now=Clock::now();
    uint32_t state=0;std::memcpy(&state,ram+0x43AC6C,4);
    static bool card=false,skip=false;static Clock::time_point cardAt,skipAt;
    if(state==0x1a) {
        if(!card) {card=true;cardAt=now;std::fprintf(stderr,"[bench-pad] memory-card prompt\n");}
        const double t=std::chrono::duration<double>(now-cardAt).count();
        const double phase=std::fmod(t,4.0);
        if(phase<1.0) return 0x80;
        if(phase>=2.0&&phase<3.0) return 0x4000;
        return 0;
    }
    static const bool fullMovie=std::getenv("TC3_BENCH_FULL_MOVIE")!=nullptr;
    if(!fullMovie&&!skip&&state==4&&g_tc3MoviePictures.load(std::memory_order_relaxed)>=225) {
        skip=true;skipAt=now;std::fprintf(stderr,"[bench-pad] skip movie pictures=%llu\n",static_cast<unsigned long long>(g_tc3MoviePictures.load()));
    }
    if(skip&&std::chrono::duration<double>(now-skipAt).count()<0.15) return 8;
    // TC3_BENCH_SKIP_DEMO=<seconds>: press Start once more that long after the movie skip, during the first demo.
    // The game goes back to the title and its next demo is the second sequence (the market square), minutes sooner.
    // Counted in pad reads (60 to the second), not clock time, so every run skips on the same game frame and two
    // runs can be compared byte for byte.
    static const double demoSkip=[]{const char* v=std::getenv("TC3_BENCH_SKIP_DEMO");return v?std::atof(v):0.0;}();
    // TC3_BENCH_SKIP_DEMO2=<seconds>: a second Start press that long after the movie skip (during the second demo),
    // so the third demo (the night sniper sequence) is the next to play.
    static const double demoSkip2=[]{const char* v=std::getenv("TC3_BENCH_SKIP_DEMO2");return v?std::atof(v):0.0;}();
    if(skip&&demoSkip>0.0) {
        static uint64_t reads=0;
        const uint64_t at=static_cast<uint64_t>(demoSkip*60.0);
        const uint64_t at2=static_cast<uint64_t>(demoSkip2*60.0);
        ++reads;
        if(reads>=at&&reads<at+9) return 8;
        if(demoSkip2>0.0&&reads>=at2&&reads<at2+9) return 8;
        // TC3_BENCH_SKIP_DEMO3=<seconds>: and a third (the story movie that follows the second press)
        static const double demoSkip3=[]{const char* v=std::getenv("TC3_BENCH_SKIP_DEMO3");return v?std::atof(v):0.0;}();
        const uint64_t at3=static_cast<uint64_t>(demoSkip3*60.0);
        if(demoSkip3>0.0&&reads>=at3&&reads<at3+9) return 8;
    }
    // TC3_BENCH_PRESS=<first read>:<period>:<count>: Down and Up in turn, 4 pad reads each, starting that many pad
    // reads after the movie skip, to time how long the picture takes to answer (tools/press_latency.py). Each
    // press is logged with the wall clock in ms.
    static const struct Press { uint64_t first=0,period=0,count=0; Press(){ if(const char* v=std::getenv("TC3_BENCH_PRESS")) { unsigned long long a=0,b=0,c=0; if(std::sscanf(v,"%llu:%llu:%llu",&a,&b,&c)==3) {first=a;period=b;count=c;} } } } press;
    if(skip&&press.count) {
        // <first read> at or above 100000 is a time instead: that many ms after the first pad read of the run
        static uint64_t reads=0;static const auto firstRead=now;
        ++reads;
        static uint64_t firstAt=press.first;
        if(press.first>=100000&&firstAt==press.first&&std::chrono::duration<double,std::milli>(now-firstRead).count()>=double(press.first-100000)) firstAt=reads;
        if(press.first>=100000&&firstAt==press.first) return 0;
        if(reads>=firstAt) {
            const uint64_t n=(reads-firstAt)/press.period,into=(reads-firstAt)%press.period;
            if(n<press.count&&into<4) {
                if(into==0) {
                    const long long wall=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                    std::fprintf(stderr,"[bench-pad] press %llu %s at %lld ms\n",static_cast<unsigned long long>(n),(n&1)?"up":"down",wall);
                }
                return (n&1)?0x10:0x40;
            }
        }
    }
    return 0;
}
}
void tc3InstallBenchInput(PS2Runtime& runtime) {
    if(std::getenv("TC3_BENCH_DEMO")) {ram=runtime.memory().getRDRAM();g_tc3DiagnosticButtons=&buttons;}
}
