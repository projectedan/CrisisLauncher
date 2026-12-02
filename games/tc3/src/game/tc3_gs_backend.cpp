#include "../gs/gs_validation_backend.h"
#include "ps2_runtime.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_memory.h"
#include <cstdlib>
#include <cstdio>
void tc3InstallGsBackend(PS2Runtime& runtime) {
    const bool live=std::getenv("TC3_GS_VULKAN_LIVE")!=nullptr;
    if(!live&&!std::getenv("TC3_GS_VULKAN_SHADOW")) return;
    if(std::getenv("TC3_GS_CAPTURE")) {std::fprintf(stderr,"[tc3:vk-backend] capture requested; leaving capture backend in charge\n");return;}
    const char* shaders=std::getenv("TC3_GS_VK_SHADERS");
    if(!shaders) {std::fprintf(stderr,"[tc3:vk-backend] TC3_GS_VK_SHADERS required; software selected\n");return;}
    const auto read=[](const char* n,uint32_t fallback){const char* v=std::getenv(n);return v?uint32_t(std::strtoul(v,nullptr,10)):fallback;};
    auto stateProvider=[&runtime] {
        const auto& g=runtime.memory().gs();GSPresentationRequest r{};r.pmode=g.pmode;r.smode2=g.smode2;r.dispfb1=g.dispfb1;r.display1=g.display1;r.dispfb2=g.dispfb2;r.display2=g.display2;r.bgcolor=g.bgcolor;r.vsyncTick=g.vsyncTick.load(std::memory_order_acquire);return r;
    };
    runtime.gs().setRasterBackend(tc3::gs::CreateValidationBackend(shaders,live?0:read("TC3_GS_VK_COMPARE",3),live?0:read("TC3_GS_VK_FRAMES",0),live,std::move(stateProvider)));
}
