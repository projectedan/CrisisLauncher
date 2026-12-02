// Scheduler cache regression: wake deadlines and external mutations while idle.
#include "emulator/core/iop_kernel.h"
#include "emulator/core/iop_memory.h"
#include <cstdio>
#include <stdexcept>
using namespace ps2x::iop::detail;
static void require(bool value) {if(!value)throw std::runtime_error("idle scheduler regression");}
int main() {
    IopMemory memory; IopKernel kernel(memory); IopCpuState cpu{};
    auto call=[&](uint16_t op,uint32_t a=0,uint32_t b=0){cpu.gpr[4]=a;cpu.gpr[5]=b;require(kernel.dispatchThreadImport(op,cpu,0));return cpu.gpr[2];};
    auto create=[&](uint32_t priority){memory.write32(0x2008,0x1000);memory.write32(0x200c,0x1000);memory.write32(0x2010,priority);return call(4,0x2000);};
    auto idle=[&](uint64_t cycle,uint64_t deadline,uint64_t expected){uint64_t wake=deadline;require(!kernel.beginNextReady(cycle,&wake));require(wake==expected);};
    idle(0,50,50); idle(1,100,100); // cached no-thread result must not retain caller's deadline
    const auto id=create(30);require(call(6,id)==0);
    auto* thread=kernel.beginNextReady(2);require(thread&&thread->id==id);
    kernel.delayCurrentUntil(100,thread->cpu);kernel.endTimeslice(*thread,0xffffffffu);
    for(uint64_t c=3;c<100;++c)idle(c,200,100);
    thread=kernel.beginNextReady(100);require(thread&&thread->id==id);
    kernel.sleepCurrent(thread->cpu);kernel.endTimeslice(*thread,0xffffffffu);
    idle(101,1000,1000);require(call(25,id)==0); // external WakeupThread invalidates infinity
    thread=kernel.beginNextReady(102);require(thread&&thread->id==id);
    kernel.delayCurrentUntil(500,thread->cpu);kernel.endTimeslice(*thread,0xffffffffu);
    idle(103,1000,500);require(call(18,id)==0); // external release of a delay
    thread=kernel.beginNextReady(104);require(thread&&thread->id==id);
    kernel.sleepCurrent(thread->cpu);kernel.endTimeslice(*thread,0xffffffffu);
    idle(105,1000,1000);const auto second=create(20);require(call(6,second)==0);
    thread=kernel.beginNextReady(106);require(thread&&thread->id==second);
    kernel.delayCurrentUntil(200,thread->cpu);kernel.endTimeslice(*thread,0xffffffffu);
    idle(107,1000,200);require(call(5,second)==0);idle(108,1000,1000);
    kernel.reset();idle(109,1000,1000);
    std::puts("IOP idle deadline/wakeup/create/delete/reset checks passed");
}
