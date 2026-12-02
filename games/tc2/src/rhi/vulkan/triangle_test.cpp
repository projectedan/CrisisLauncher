// Offscreen triangle/depth test. This is not the game's GS backend.
#include "../triangle_test.h"
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <set>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace tc3::rhi {
namespace {
void check(VkResult r, const char* operation) {
    if (r != VK_SUCCESS) throw std::runtime_error(std::string(operation) + ": " + std::to_string(r));
}
struct Context {
    VkInstance instance{}; VkDebugUtilsMessengerEXT messenger{};
    VkPhysicalDevice physical{}; VkDevice device{}; VkQueue queue{};
    VkCommandPool pool{}; std::array<VkPipeline,32> pipelines{}; VkPipelineLayout layout{};
    VkShaderModule vs{}, ps{}; VkImage color{}, depth{}; VkImageView colorView{}, depthView{};
    VkDeviceMemory colorMemory{}, depthMemory{}, vertexMemory{}, readMemory{};
    VkBuffer textureBuffer{}; VkDeviceMemory textureMemory{};
    VkDescriptorSetLayout descriptorLayout{}; VkDescriptorPool descriptorPool{};
    VkBuffer vertexBuffer{}, readBuffer{}; VkQueryPool queries{}; VkFence fence{};
    uint32_t errors = 0;
    ~Context() {
        if (device) {
            vkDeviceWaitIdle(device);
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
    void buffer(VkDeviceSize size, VkBufferUsageFlags use, VkBuffer& b, VkDeviceMemory& m) {
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; ci.size=size; ci.usage=use; ci.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
        check(vkCreateBuffer(device,&ci,nullptr,&b),"create buffer");
        VkMemoryRequirements req; vkGetBufferMemoryRequirements(device,b,&req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize=req.size;
        ai.memoryTypeIndex=memoryType(req.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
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
void barrier(VkCommandBuffer cb,VkImage image,VkImageAspectFlags aspect,VkImageLayout oldLayout,VkImageLayout newLayout,
             VkPipelineStageFlags2 source,VkAccessFlags2 sourceAccess,VkPipelineStageFlags2 dest,VkAccessFlags2 destAccess) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2}; b.srcStageMask=source; b.srcAccessMask=sourceAccess;
    b.dstStageMask=dest; b.dstAccessMask=destAccess; b.oldLayout=oldLayout; b.newLayout=newLayout;
    b.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED; b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    b.image=image; b.subresourceRange={aspect,0,1,0,1};
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; di.imageMemoryBarrierCount=1; di.pImageMemoryBarriers=&b; vkCmdPipelineBarrier2(cb,&di);
}
}

TestResult testTriangles(uint32_t width,uint32_t height,const std::vector<Vertex>& vertices,const std::vector<Draw>& draws,
                         const std::string& shaderDirectory,uint32_t repetitions,bool validation,const std::vector<uint32_t>& texels) {
    if(vertices.empty()||draws.empty()||!width||!height||!repetitions) throw std::runtime_error("empty raster test");
    Context c; TestResult result;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO}; app.pApplicationName="TC3 offscreen comparison"; app.apiVersion=VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo=&app;
    const char* layer="VK_LAYER_KHRONOS_validation"; const char* extension=VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    VkDebugUtilsMessengerCreateInfoEXT debug{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    debug.messageSeverity=VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    debug.messageType=VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    debug.pfnUserCallback=message; debug.pUserData=&c;
    if(validation) { ici.enabledLayerCount=1; ici.ppEnabledLayerNames=&layer; ici.enabledExtensionCount=1; ici.ppEnabledExtensionNames=&extension; ici.pNext=&debug; }
    check(vkCreateInstance(&ici,nullptr,&c.instance),"create instance");
    if(validation) {
        auto create=reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(c.instance,"vkCreateDebugUtilsMessengerEXT"));
        if(!create) throw std::runtime_error("missing debug extension"); check(create(c.instance,&debug,nullptr,&c.messenger),"debug messenger");
    }
    uint32_t count=0; check(vkEnumeratePhysicalDevices(c.instance,&count,nullptr),"device count");
    std::vector<VkPhysicalDevice> devices(count); check(vkEnumeratePhysicalDevices(c.instance,&count,devices.data()),"devices");
    uint32_t family=~0u;
    for(auto device:devices) {
        VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(device,&p); if(p.apiVersion<VK_API_VERSION_1_3) continue;
        uint32_t n; vkGetPhysicalDeviceQueueFamilyProperties(device,&n,nullptr); std::vector<VkQueueFamilyProperties> q(n);
        vkGetPhysicalDeviceQueueFamilyProperties(device,&n,q.data());
        for(uint32_t i=0;i<n;++i) if((q[i].queueFlags&VK_QUEUE_GRAPHICS_BIT)&&q[i].timestampValidBits) {
            c.physical=device; family=i; result.device=p.deviceName; break;
        }
        if(c.physical) break;
    }
    if(!c.physical) throw std::runtime_error("no Vulkan 1.3 graphics device with timestamps");
    VkPhysicalDeviceProperties properties; vkGetPhysicalDeviceProperties(c.physical,&properties);
    VkPhysicalDeviceVulkan13Features support{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2}; features.pNext=&support; vkGetPhysicalDeviceFeatures2(c.physical,&features);
    if(!support.dynamicRendering||!support.synchronization2||!support.shaderDemoteToHelperInvocation||!features.features.dualSrcBlend) throw std::runtime_error("device lacks required features");
    VkPhysicalDeviceVulkan13Features enable{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES}; enable.dynamicRendering=VK_TRUE; enable.synchronization2=VK_TRUE; enable.shaderDemoteToHelperInvocation=VK_TRUE;
    float priority=1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueFamilyIndex=family; qi.queueCount=1; qi.pQueuePriorities=&priority;
    VkPhysicalDeviceFeatures coreFeatures{}; coreFeatures.dualSrcBlend=VK_TRUE;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; dci.pEnabledFeatures=&coreFeatures; dci.pNext=&enable; dci.queueCreateInfoCount=1; dci.pQueueCreateInfos=&qi;
    check(vkCreateDevice(c.physical,&dci,nullptr,&c.device),"create device"); vkGetDeviceQueue(c.device,family,0,&c.queue);
    c.buffer(vertices.size()*sizeof(Vertex),VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,c.vertexBuffer,c.vertexMemory);
    void* mapped; check(vkMapMemory(c.device,c.vertexMemory,0,VK_WHOLE_SIZE,0,&mapped),"map vertices");
    std::memcpy(mapped,vertices.data(),vertices.size()*sizeof(Vertex)); vkUnmapMemory(c.device,c.vertexMemory);
    const uint32_t fallback=0xffffffff;
    c.buffer(std::max<size_t>(texels.size(),1)*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,c.textureBuffer,c.textureMemory);
    check(vkMapMemory(c.device,c.textureMemory,0,VK_WHOLE_SIZE,0,&mapped),"map textures");
    std::memcpy(mapped,texels.empty()?&fallback:texels.data(),std::max<size_t>(texels.size(),1)*4); vkUnmapMemory(c.device,c.textureMemory);
    VkDescriptorSetLayoutBinding sb{0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; sl.bindingCount=1; sl.pBindings=&sb;
    check(vkCreateDescriptorSetLayout(c.device,&sl,nullptr,&c.descriptorLayout),"descriptor layout");
    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; dp.maxSets=1; dp.poolSizeCount=1; dp.pPoolSizes=&poolSize;
    check(vkCreateDescriptorPool(c.device,&dp,nullptr,&c.descriptorPool),"descriptor pool");
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; da.descriptorPool=c.descriptorPool; da.descriptorSetCount=1; da.pSetLayouts=&c.descriptorLayout;
    VkDescriptorSet descriptor; check(vkAllocateDescriptorSets(c.device,&da,&descriptor),"descriptor set");
    VkDescriptorBufferInfo bi{c.textureBuffer,0,VK_WHOLE_SIZE}; VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet=descriptor; write.dstBinding=0; write.descriptorCount=1; write.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; write.pBufferInfo=&bi;
    vkUpdateDescriptorSets(c.device,1,&write,0,nullptr);
    c.buffer(uint64_t(width)*height*8,VK_BUFFER_USAGE_TRANSFER_DST_BIT,c.readBuffer,c.readMemory);
    c.image(width,height,VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,VK_IMAGE_ASPECT_COLOR_BIT,c.color,c.colorMemory,c.colorView);
    c.image(width,height,VK_FORMAT_D32_SFLOAT,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,VK_IMAGE_ASPECT_DEPTH_BIT,c.depth,c.depthMemory,c.depthView);
    c.vs=c.shader(shaderDirectory+"/triangle_vs.spv"); c.ps=c.shader(shaderDirectory+"/triangle_ps.spv");
    VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(RasterState)};
    VkPipelineLayoutCreateInfo lci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; lci.setLayoutCount=1; lci.pSetLayouts=&c.descriptorLayout; lci.pushConstantRangeCount=1; lci.pPushConstantRanges=&push; check(vkCreatePipelineLayout(c.device,&lci,nullptr,&c.layout),"pipeline layout");
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0]={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}; stages[0].stage=VK_SHADER_STAGE_VERTEX_BIT; stages[0].module=c.vs; stages[0].pName="vsMain";
    stages[1]={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}; stages[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module=c.ps; stages[1].pName="psMain";
    VkVertexInputBindingDescription binding{0,sizeof(Vertex),VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attributes[]={{0,0,VK_FORMAT_R32G32B32_SFLOAT,0},{1,0,VK_FORMAT_R32G32B32_SFLOAT,12},{2,0,VK_FORMAT_R32G32B32A32_SFLOAT,24}};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO}; vi.vertexBindingDescriptionCount=1; vi.pVertexBindingDescriptions=&binding; vi.vertexAttributeDescriptionCount=3; vi.pVertexAttributeDescriptions=attributes;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO}; ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO}; viewport.viewportCount=1; viewport.scissorCount=1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO}; raster.polygonMode=VK_POLYGON_MODE_FILL; raster.cullMode=VK_CULL_MODE_NONE; raster.frontFace=VK_FRONT_FACE_COUNTER_CLOCKWISE; raster.lineWidth=1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO}; ds.depthTestEnable=VK_TRUE; ds.depthWriteEnable=VK_TRUE; ds.depthCompareOp=VK_COMPARE_OP_GREATER_OR_EQUAL; ds.maxDepthBounds=1;
    VkPipelineColorBlendAttachmentState blend{}; blend.colorWriteMask=15;
    VkPipelineColorBlendStateCreateInfo bs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO}; bs.attachmentCount=1; bs.pAttachments=&blend;
    VkDynamicState dyn[]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO}; dynamic.dynamicStateCount=2; dynamic.pDynamicStates=dyn;
    VkFormat format=VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO}; rendering.colorAttachmentCount=1; rendering.pColorAttachmentFormats=&format; rendering.depthAttachmentFormat=VK_FORMAT_D32_SFLOAT;
    VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO}; pci.pNext=&rendering; pci.stageCount=2; pci.pStages=stages; pci.pVertexInputState=&vi; pci.pInputAssemblyState=&ia; pci.pViewportState=&viewport; pci.pRasterizationState=&raster; pci.pMultisampleState=&ms; pci.pDepthStencilState=&ds; pci.pColorBlendState=&bs; pci.pDynamicState=&dynamic; pci.layout=c.layout;
    const auto pipelineKey=[](const RasterState& state) {
        return (state.blend?1u:0u)|(((state.test>>17)&3u)<<1)|((state.flags&64)?8u:0u)|((state.flags&128)?16u:0u);
    };
    std::set<uint32_t> keys; for(const auto& d:draws) keys.insert(pipelineKey(d.state));
    const VkCompareOp comparisons[]={VK_COMPARE_OP_NEVER,VK_COMPARE_OP_ALWAYS,VK_COMPARE_OP_GREATER_OR_EQUAL,VK_COMPARE_OP_GREATER};
    for(auto key:keys) {
        blend.blendEnable=(key&1)?VK_TRUE:VK_FALSE; blend.srcColorBlendFactor=VK_BLEND_FACTOR_SRC1_ALPHA; blend.dstColorBlendFactor=VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
        blend.colorBlendOp=VK_BLEND_OP_ADD; blend.srcAlphaBlendFactor=VK_BLEND_FACTOR_ONE; blend.dstAlphaBlendFactor=VK_BLEND_FACTOR_ZERO; blend.alphaBlendOp=VK_BLEND_OP_ADD;
        blend.colorWriteMask=(key&16)?7u:15u;
        ds.depthWriteEnable=(key&8)?VK_FALSE:VK_TRUE; ds.depthCompareOp=comparisons[(key>>1)&3];
        check(vkCreateGraphicsPipelines(c.device,VK_NULL_HANDLE,1,&pci,nullptr,&c.pipelines[key]),"graphics pipeline variant");
    }
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pool.queueFamilyIndex=family; check(vkCreateCommandPool(c.device,&pool,nullptr,&c.pool),"command pool");
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ca.commandPool=c.pool; ca.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY; ca.commandBufferCount=1;
    VkCommandBuffer cb; check(vkAllocateCommandBuffers(c.device,&ca,&cb),"command buffer");
    VkQueryPoolCreateInfo qc{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; qc.queryType=VK_QUERY_TYPE_TIMESTAMP; qc.queryCount=2*repetitions;
    check(vkCreateQueryPool(c.device,&qc,nullptr,&c.queries),"query pool");
    VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; check(vkCreateFence(c.device,&fc,nullptr,&c.fence),"fence");
    const auto start=std::chrono::steady_clock::now();
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; check(vkBeginCommandBuffer(cb,&begin),"begin commands");
    vkCmdResetQueryPool(cb,c.queries,0,2*repetitions);
    barrier(cb,c.color,VK_IMAGE_ASPECT_COLOR_BIT,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_PIPELINE_STAGE_2_NONE,0,VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    barrier(cb,c.depth,VK_IMAGE_ASPECT_DEPTH_BIT,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,VK_PIPELINE_STAGE_2_NONE,0,VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    for(uint32_t r=0;r<repetitions;++r) {
        if(r) {
            barrier(cb,c.color,VK_IMAGE_ASPECT_COLOR_BIT,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            barrier(cb,c.depth,VK_IMAGE_ASPECT_DEPTH_BIT,VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        }
        vkCmdWriteTimestamp2(cb,VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,c.queries,2*r);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}; color.imageView=c.colorView; color.imageLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; color.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR; color.storeOp=VK_ATTACHMENT_STORE_OP_STORE; color.clearValue.color={{0,0,0,1}};
        VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}; depth.imageView=c.depthView; depth.imageLayout=VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL; depth.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR; depth.storeOp=VK_ATTACHMENT_STORE_OP_STORE; depth.clearValue.depthStencil={0,0};
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO}; ri.renderArea.extent={width,height}; ri.layerCount=1; ri.colorAttachmentCount=1; ri.pColorAttachments=&color; ri.pDepthAttachment=&depth;
        vkCmdBeginRendering(cb,&ri);
        VkDeviceSize offset=0; vkCmdBindVertexBuffers(cb,0,1,&c.vertexBuffer,&offset);
        VkViewport vp{0,0,float(width),float(height),0,1}; vkCmdSetViewport(cb,0,1,&vp);
        vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,c.layout,0,1,&descriptor,0,nullptr);
        uint32_t boundBlend=~0u;
        for(const auto& d:draws) { const auto key=pipelineKey(d.state); if(key!=boundBlend) { vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,c.pipelines[key]); boundBlend=key; } vkCmdPushConstants(cb,c.layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(RasterState),&d.state); VkRect2D sc{{d.x,d.y},{d.width,d.height}}; vkCmdSetScissor(cb,0,1,&sc); vkCmdDraw(cb,d.count,1,d.first,0); }
        vkCmdEndRendering(cb); vkCmdWriteTimestamp2(cb,VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,c.queries,2*r+1);
    }
    barrier(cb,c.color,VK_IMAGE_ASPECT_COLOR_BIT,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_READ_BIT);
    VkBufferImageCopy copy{}; copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1}; copy.imageExtent={width,height,1}; vkCmdCopyImageToBuffer(cb,c.color,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,c.readBuffer,1,&copy);
    barrier(cb,c.depth,VK_IMAGE_ASPECT_DEPTH_BIT,VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_READ_BIT);
    copy.bufferOffset=uint64_t(width)*height*4; copy.imageSubresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
    vkCmdCopyImageToBuffer(cb,c.depth,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,c.readBuffer,1,&copy);
    VkMemoryBarrier2 host{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2}; host.srcStageMask=VK_PIPELINE_STAGE_2_COPY_BIT; host.srcAccessMask=VK_ACCESS_2_TRANSFER_WRITE_BIT; host.dstStageMask=VK_PIPELINE_STAGE_2_HOST_BIT; host.dstAccessMask=VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo hdi{VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; hdi.memoryBarrierCount=1; hdi.pMemoryBarriers=&host; vkCmdPipelineBarrier2(cb,&hdi);
    check(vkEndCommandBuffer(cb),"end commands");
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO}; submit.commandBufferCount=1; submit.pCommandBuffers=&cb; check(vkQueueSubmit(c.queue,1,&submit,c.fence),"submit");
    // Offline benchmark: one wait after all repetitions, never a wait per primitive.
    check(vkWaitForFences(c.device,1,&c.fence,VK_TRUE,30'000'000'000ull),"wait for test");
    result.hostMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()/repetitions;
    std::vector<uint64_t> stamps(2*repetitions); check(vkGetQueryPoolResults(c.device,c.queries,0,2*repetitions,stamps.size()*8,stamps.data(),8,VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT),"timestamps");
    double total=0; for(uint32_t r=0;r<repetitions;++r) total+=double(stamps[2*r+1]-stamps[2*r])*properties.limits.timestampPeriod/1e6;
    result.gpuMs=total/repetitions;
    result.rgba.resize(size_t(width)*height*4); check(vkMapMemory(c.device,c.readMemory,0,VK_WHOLE_SIZE,0,&mapped),"read pixels");
    std::memcpy(result.rgba.data(),mapped,result.rgba.size());
    result.depth.resize(size_t(width)*height); std::memcpy(result.depth.data(),static_cast<uint8_t*>(mapped)+result.rgba.size(),result.depth.size()*4);
    vkUnmapMemory(c.device,c.readMemory);
    result.validationErrors=c.errors; return result;
}
}
