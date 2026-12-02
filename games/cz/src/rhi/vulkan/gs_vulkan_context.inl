void check(VkResult r, const char* operation) {
    if (r != VK_SUCCESS) throw std::runtime_error(std::string(operation) + ": " + std::to_string(r));
}
struct Context {
    VkInstance instance{}; VkDebugUtilsMessengerEXT messenger{};
    VkPhysicalDevice physical{}; VkDevice device{}; VkQueue queue{};VkSurfaceKHR surface{};void* nativeWindow=nullptr;
    VkCommandPool pool{}; std::array<VkPipeline,32> pipelines{}; VkPipelineLayout layout{};
    VkShaderModule vs{}, ps{}; VkImage color{}, depth{}; VkImageView colorView{}, depthView{};
    VkDeviceMemory colorMemory{}, depthMemory{}, vertexMemory{}, readMemory{};
    VkBuffer textureBuffer{}; VkDeviceMemory textureMemory{};
    VkDescriptorSetLayout descriptorLayout{}; VkDescriptorPool descriptorPool{};
    VkBuffer vertexBuffer{}, readBuffer{}; VkQueryPool queries{}; VkFence fence{};
    std::vector<VkBuffer> computeBuffers; std::vector<VkDeviceMemory> computeMemories;
    std::vector<VkFence> streamFences;
    std::vector<VkDeviceMemory> mappedMemories;
    VkSemaphore testGate{};bool testGateReleased=false;
    uint32_t errors = 0;
    ~Context() {
        if (device) {
            if(testGate&&!testGateReleased) {VkSemaphoreSignalInfo release{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};release.semaphore=testGate;release.value=1;vkSignalSemaphore(device,&release);}
            vkDeviceWaitIdle(device);
            for(auto memory:mappedMemories) vkUnmapMemory(device,memory);
            for(auto fence:streamFences) vkDestroyFence(device,fence,nullptr);
            vkDestroySemaphore(device,testGate,nullptr);
            for(auto b:computeBuffers) vkDestroyBuffer(device,b,nullptr);
            for(auto m:computeMemories) vkFreeMemory(device,m,nullptr);
            vkDestroyFence(device, fence, nullptr); vkDestroyQueryPool(device, queries, nullptr);
            vkDestroyDescriptorPool(device,descriptorPool,nullptr); vkDestroyDescriptorSetLayout(device,descriptorLayout,nullptr);
            vkDestroyBuffer(device,textureBuffer,nullptr); vkFreeMemory(device,textureMemory,nullptr);
            for(auto pipeline:pipelines) vkDestroyPipeline(device,pipeline,nullptr); vkDestroyPipelineLayout(device, layout, nullptr);
            vkDestroyShaderModule(device, vs, nullptr); vkDestroyShaderModule(device, ps, nullptr);
            vkDestroyImageView(device, colorView, nullptr); vkDestroyImageView(device, depthView, nullptr);
            vkDestroyImage(device, color, nullptr); vkDestroyImage(device, depth, nullptr);
            vkDestroyBuffer(device, vertexBuffer, nullptr); vkDestroyBuffer(device, readBuffer, nullptr);
            vkFreeMemory(device, colorMemory, nullptr); vkFreeMemory(device, depthMemory, nullptr);
            vkFreeMemory(device, vertexMemory, nullptr); vkFreeMemory(device, readMemory, nullptr);
            vkDestroyCommandPool(device, pool, nullptr); vkDestroyDevice(device, nullptr);
        }
        if(surface) vkDestroySurfaceKHR(instance,surface,nullptr);
        if (messenger) {
            auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
            if (destroy) destroy(instance, messenger, nullptr);
        }
        if (instance) vkDestroyInstance(instance, nullptr);
    }
    uint32_t memoryType(uint32_t bits, VkMemoryPropertyFlags flags) {
        VkPhysicalDeviceMemoryProperties p; vkGetPhysicalDeviceMemoryProperties(physical, &p);
        for (uint32_t i=0; i<p.memoryTypeCount; ++i)
            if ((bits & (1u<<i)) && (p.memoryTypes[i].propertyFlags & flags) == flags) return i;
        throw std::runtime_error("no compatible memory type");
    }
    void buffer(VkDeviceSize size, VkBufferUsageFlags use, VkBuffer& b, VkDeviceMemory& m, VkMemoryPropertyFlags properties=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) {
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; ci.size=size; ci.usage=use; ci.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
        check(vkCreateBuffer(device,&ci,nullptr,&b),"create buffer");
        VkMemoryRequirements req; vkGetBufferMemoryRequirements(device,b,&req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize=req.size;
        ai.memoryTypeIndex=memoryType(req.memoryTypeBits,properties);
        check(vkAllocateMemory(device,&ai,nullptr,&m),"allocate buffer"); check(vkBindBufferMemory(device,b,m,0),"bind buffer");
    }
    void image(uint32_t w,uint32_t h,VkFormat format,VkImageUsageFlags use,VkImageAspectFlags aspect,
               VkImage& image,VkDeviceMemory& memory,VkImageView& view) {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ci.imageType=VK_IMAGE_TYPE_2D; ci.format=format;
        ci.extent={w,h,1}; ci.mipLevels=1; ci.arrayLayers=1; ci.samples=VK_SAMPLE_COUNT_1_BIT; ci.tiling=VK_IMAGE_TILING_OPTIMAL;
        ci.usage=use; ci.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
        check(vkCreateImage(device,&ci,nullptr,&image),"create image");
        VkMemoryRequirements req; vkGetImageMemoryRequirements(device,image,&req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize=req.size;
        ai.memoryTypeIndex=memoryType(req.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        check(vkAllocateMemory(device,&ai,nullptr,&memory),"allocate image"); check(vkBindImageMemory(device,image,memory,0),"bind image");
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image=image; vi.viewType=VK_IMAGE_VIEW_TYPE_2D;
        vi.format=format; vi.subresourceRange={aspect,0,1,0,1}; check(vkCreateImageView(device,&vi,nullptr,&view),"image view");
    }
    VkShaderModule shader(const std::string& path) {
        std::ifstream f(path,std::ios::binary|std::ios::ate); if(!f) throw std::runtime_error("missing shader: "+path);
        const auto size=f.tellg(); if(size<=0 || size%4) throw std::runtime_error("bad shader size");
        std::vector<uint32_t> code(static_cast<size_t>(size)/4); f.seekg(0); f.read(reinterpret_cast<char*>(code.data()),size);
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; ci.codeSize=code.size()*4; ci.pCode=code.data();
        VkShaderModule m; check(vkCreateShaderModule(device,&ci,nullptr,&m),"shader module"); return m;
    }
};
VKAPI_ATTR VkBool32 VKAPI_CALL message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,VkDebugUtilsMessageTypeFlagsEXT,
                                      const VkDebugUtilsMessengerCallbackDataEXT* data,void* user) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ++static_cast<Context*>(user)->errors;
    std::fprintf(stderr,"[validation] %s\n",data->pMessage); return VK_FALSE;
}

void memoryBarrier(VkCommandBuffer cb,VkPipelineStageFlags2 src,VkAccessFlags2 sa,VkPipelineStageFlags2 dst,VkAccessFlags2 da) {
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2}; b.srcStageMask=src;b.srcAccessMask=sa;b.dstStageMask=dst;b.dstAccessMask=da;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; di.memoryBarrierCount=1;di.pMemoryBarriers=&b;vkCmdPipelineBarrier2(cb,&di);
}
struct Parameters {uint32_t width,height,tilesX,pixelOffset,primitiveOffset,offsetBase,indexBase,textureOutputOffset; uint32_t renderWidth=0,renderHeight=0,renderOffset=0,initializeOnly=0;};
struct GpuInfo {std::string device;bool fp64Depth=false;uint32_t family=0;VkPhysicalDeviceProperties properties{};};
GpuInfo initializeGpu(Context& c,bool validation,bool gate,bool forceFp32,void* nativeWindow=nullptr) {
    GpuInfo info;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO}; app.pApplicationName="TC3 full GS state comparison"; app.apiVersion=VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo=&app;
    const char* layer="VK_LAYER_KHRONOS_validation"; std::vector<const char*> extensions;
    if(validation) {extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);extensions.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);}
    if(nativeWindow) {
#if defined(_WIN32)
        extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);extensions.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
#else
        throw std::runtime_error("native presentation currently requires Win32");
#endif
    }
    VkDebugUtilsMessengerCreateInfoEXT debug{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    debug.messageSeverity=VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    debug.messageType=VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    debug.pfnUserCallback=message; debug.pUserData=&c;
    const VkValidationFeatureEnableEXT syncValidation=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
    VkValidationFeaturesEXT validationFeatures{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};validationFeatures.pNext=&debug;
    validationFeatures.enabledValidationFeatureCount=1;validationFeatures.pEnabledValidationFeatures=&syncValidation;
    ici.enabledExtensionCount=uint32_t(extensions.size());ici.ppEnabledExtensionNames=extensions.data();
    if(validation) { ici.enabledLayerCount=1; ici.ppEnabledLayerNames=&layer; ici.pNext=&validationFeatures; }
    check(vkCreateInstance(&ici,nullptr,&c.instance),"create instance");
    if(validation) {
        auto create=reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(c.instance,"vkCreateDebugUtilsMessengerEXT"));
        if(!create) throw std::runtime_error("missing debug extension"); check(create(c.instance,&debug,nullptr,&c.messenger),"debug messenger");
    }
    c.nativeWindow=nativeWindow;
#if defined(_WIN32)
    if(nativeWindow) {VkWin32SurfaceCreateInfoKHR surface{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};surface.hinstance=GetModuleHandleW(nullptr);surface.hwnd=static_cast<HWND>(nativeWindow);
        check(vkCreateWin32SurfaceKHR(c.instance,&surface,nullptr,&c.surface),"create native Vulkan window surface");}
#endif
    uint32_t count=0; check(vkEnumeratePhysicalDevices(c.instance,&count,nullptr),"device count");
    std::vector<VkPhysicalDevice> devices(count); check(vkEnumeratePhysicalDevices(c.instance,&count,devices.data()),"devices");
    uint32_t family=~0u;
    for(auto device:devices) {
        VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(device,&p); if(p.apiVersion<VK_API_VERSION_1_3) continue;
        uint32_t n; vkGetPhysicalDeviceQueueFamilyProperties(device,&n,nullptr); std::vector<VkQueueFamilyProperties> q(n);
        vkGetPhysicalDeviceQueueFamilyProperties(device,&n,q.data());
        for(uint32_t i=0;i<n;++i) if((q[i].queueFlags&VK_QUEUE_COMPUTE_BIT)&&q[i].timestampValidBits) {
            if(c.surface) {VkBool32 present=VK_FALSE;check(vkGetPhysicalDeviceSurfaceSupportKHR(device,i,c.surface,&present),"native present queue support");if(!present) continue;}
            c.physical=device; family=i; info.device=p.deviceName; break;
        }
        if(c.physical) break;
    }
    if(!c.physical) throw std::runtime_error("no Vulkan 1.3 graphics device with timestamps");
    VkPhysicalDeviceProperties properties; vkGetPhysicalDeviceProperties(c.physical,&properties);
    VkPhysicalDeviceVulkan13Features support{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features support12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};support.pNext=&support12;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2}; features.pNext=&support; vkGetPhysicalDeviceFeatures2(c.physical,&features);
    if(!support.synchronization2) throw std::runtime_error("device lacks required features");
    VkPhysicalDeviceVulkan13Features enable{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES}; enable.synchronization2=VK_TRUE;
    VkPhysicalDeviceVulkan12Features enable12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    if(gate) {if(!support12.timelineSemaphore) throw std::runtime_error("diagnostic gate requires timeline semaphore support");enable12.timelineSemaphore=VK_TRUE;enable.pNext=&enable12;}
    float priority=1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueFamilyIndex=family; qi.queueCount=1; qi.pQueuePriorities=&priority;
    VkPhysicalDeviceFeatures coreFeatures{}; coreFeatures.shaderFloat64=forceFp32?VK_FALSE:features.features.shaderFloat64; info.fp64Depth=coreFeatures.shaderFloat64!=0;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; dci.pEnabledFeatures=&coreFeatures; dci.pNext=&enable; dci.queueCreateInfoCount=1; dci.pQueueCreateInfos=&qi;
    const char* swapchainExtension=VK_KHR_SWAPCHAIN_EXTENSION_NAME;if(c.surface) {dci.enabledExtensionCount=1;dci.ppEnabledExtensionNames=&swapchainExtension;}
    check(vkCreateDevice(c.physical,&dci,nullptr,&c.device),"create device"); vkGetDeviceQueue(c.device,family,0,&c.queue);

    info.family=family;info.properties=properties;return info;
}
VkDescriptorSet createComputePipeline(Context& c,const std::array<VkBuffer,6>& buffers,const VkDeviceSize* sizes,const std::string& shaderDirectory,bool fp64Depth) {
    std::array<VkDescriptorSetLayoutBinding,6> bindings{};
    for(uint32_t i=0;i<6;++i) bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};sl.bindingCount=6;sl.pBindings=bindings.data();
    check(vkCreateDescriptorSetLayout(c.device,&sl,nullptr,&c.descriptorLayout),"GS descriptor layout");
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,6}; VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};dp.maxSets=1;dp.poolSizeCount=1;dp.pPoolSizes=&ps;
    check(vkCreateDescriptorPool(c.device,&dp,nullptr,&c.descriptorPool),"GS descriptor pool");
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};da.descriptorPool=c.descriptorPool;da.descriptorSetCount=1;da.pSetLayouts=&c.descriptorLayout;
    VkDescriptorSet descriptor;check(vkAllocateDescriptorSets(c.device,&da,&descriptor),"GS descriptors");
    std::array<VkDescriptorBufferInfo,6> bi{};std::array<VkWriteDescriptorSet,6> writes{};
    for(uint32_t i=0;i<6;++i) {bi[i]={buffers[i],0,sizes[i]};writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};writes[i].dstSet=descriptor;writes[i].dstBinding=i;writes[i].descriptorCount=1;writes[i].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;writes[i].pBufferInfo=&bi[i];}
    vkUpdateDescriptorSets(c.device,6,writes.data(),0,nullptr);
    VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(Parameters)};VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};li.setLayoutCount=1;li.pSetLayouts=&c.descriptorLayout;li.pushConstantRangeCount=1;li.pPushConstantRanges=&push;
    check(vkCreatePipelineLayout(c.device,&li,nullptr,&c.layout),"GS compute layout");
    c.vs=c.shader(shaderDirectory+(fp64Depth?"/gs_state_fp64.spv":"/gs_state_fp32.spv"));
    VkComputePipelineCreateInfo pi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};pi.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};pi.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;pi.stage.module=c.vs;pi.stage.pName="csMain";pi.layout=c.layout;
    check(vkCreateComputePipelines(c.device,VK_NULL_HANDLE,1,&pi,nullptr,&c.pipelines[0]),"GS compute pipeline");
    return descriptor;
}
