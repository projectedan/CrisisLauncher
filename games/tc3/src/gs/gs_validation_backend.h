#pragma once
#include "runtime/gs/gs_backend.h"
#include <memory>
#include <functional>
#include <string>
namespace tc3::gs {
// Software remains authoritative for game readback and presentation while native Vulkan calls are checked.
std::unique_ptr<GSRasterBackend> CreateValidationBackend(std::string shaderDirectory,uint32_t compareFrames,uint32_t maximumFrames,bool live=false,std::function<GSPresentationRequest()> stateProvider={});
}
