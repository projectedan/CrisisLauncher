// Private swapchain owner. All calls occur on the renderer worker, not the window/input thread.
class NativePresenter {
    Context& c_;const GpuInfo& gpu_;VkBuffer source_;
    VkSwapchainKHR chain_{};VkExtent2D extent_{};VkFormat format_{};bool changed_=false;
    std::vector<VkImage> images_;std::vector<bool> initialized_;
    std::vector<VkSemaphore> finished_;std::array<VkSemaphore,3> acquire_{};
    std::array<VkBuffer,3> output_{};std::array<VkDeviceMemory,3> memory_{};
    VkDescriptorSetLayout descriptorLayout_{};VkDescriptorPool descriptorPool_{};std::array<VkDescriptorSet,3> descriptors_{};
    VkPipelineLayout layout_{};VkPipeline pipeline_{};VkShaderModule shader_{};
    VkExtent2D desiredExtent() const {
#if defined(_WIN32)
        if(IsIconic(static_cast<HWND>(c_.nativeWindow))) return {};
#endif
        VkSurfaceCapabilitiesKHR caps;check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c_.physical,c_.surface,&caps),"native surface capabilities");
        if(caps.currentExtent.width!=UINT32_MAX) return caps.currentExtent;
#if defined(_WIN32)
        RECT rect{};GetClientRect(static_cast<HWND>(c_.nativeWindow),&rect);
        return {std::clamp(uint32_t(std::max<LONG>(0,rect.right-rect.left)),caps.minImageExtent.width,caps.maxImageExtent.width),std::clamp(uint32_t(std::max<LONG>(0,rect.bottom-rect.top)),caps.minImageExtent.height,caps.maxImageExtent.height)};
#else
        return caps.minImageExtent;
#endif
    }
    void cleanup() {
        vkDestroyPipeline(c_.device,pipeline_,nullptr);vkDestroyPipelineLayout(c_.device,layout_,nullptr);vkDestroyShaderModule(c_.device,shader_,nullptr);
        vkDestroyDescriptorPool(c_.device,descriptorPool_,nullptr);vkDestroyDescriptorSetLayout(c_.device,descriptorLayout_,nullptr);
        for(uint32_t i=0;i<3;++i) {vkDestroyBuffer(c_.device,output_[i],nullptr);vkFreeMemory(c_.device,memory_[i],nullptr);vkDestroySemaphore(c_.device,acquire_[i],nullptr);}
        for(auto semaphore:finished_) vkDestroySemaphore(c_.device,semaphore,nullptr);vkDestroySwapchainKHR(c_.device,chain_,nullptr);
    }
public:
    enum class Acquire {Ready,Busy,Changed,Skipped};
    NativePresenter(Context& c,const GpuInfo& gpu,VkBuffer source,const std::string& shaders):c_(c),gpu_(gpu),source_(source) {
      try {
        extent_=desiredExtent();if(!extent_.width||!extent_.height) throw std::runtime_error("native window is minimized during presentation setup");
        VkSurfaceCapabilitiesKHR caps;check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c.physical,c.surface,&caps),"swapchain capabilities");
        if(!(caps.supportedUsageFlags&VK_IMAGE_USAGE_TRANSFER_DST_BIT)) throw std::runtime_error("swapchain lacks transfer destination support");
        uint32_t n=0;check(vkGetPhysicalDeviceSurfaceFormatsKHR(c.physical,c.surface,&n,nullptr),"surface format count");std::vector<VkSurfaceFormatKHR> formats(n);check(vkGetPhysicalDeviceSurfaceFormatsKHR(c.physical,c.surface,&n,formats.data()),"surface formats");
        if(formats.empty()) throw std::runtime_error("no native surface format");auto selected=formats.front();
        for(const auto& f:formats) if(f.format==VK_FORMAT_B8G8R8A8_UNORM) {selected=f;break;}
        if(selected.format==VK_FORMAT_UNDEFINED) selected.format=VK_FORMAT_B8G8R8A8_UNORM;
        if(selected.format!=VK_FORMAT_B8G8R8A8_UNORM&&selected.format!=VK_FORMAT_R8G8B8A8_UNORM&&selected.format!=VK_FORMAT_B8G8R8A8_SRGB&&selected.format!=VK_FORMAT_R8G8B8A8_SRGB) throw std::runtime_error("native swapchain format unsupported");format_=selected.format;
        check(vkGetPhysicalDeviceSurfacePresentModesKHR(c.physical,c.surface,&n,nullptr),"present mode count");std::vector<VkPresentModeKHR> modes(n);check(vkGetPhysicalDeviceSurfacePresentModesKHR(c.physical,c.surface,&n,modes.data()),"present modes");
        const auto mode=std::find(modes.begin(),modes.end(),VK_PRESENT_MODE_MAILBOX_KHR)!=modes.end()?VK_PRESENT_MODE_MAILBOX_KHR:VK_PRESENT_MODE_FIFO_KHR;
        uint32_t count=std::max(3u,caps.minImageCount);if(caps.maxImageCount) count=std::min(count,caps.maxImageCount);
        VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};ci.surface=c.surface;ci.minImageCount=count;ci.imageFormat=selected.format;ci.imageColorSpace=selected.colorSpace;ci.imageExtent=extent_;ci.imageArrayLayers=1;ci.imageUsage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|(caps.supportedUsageFlags&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);ci.imageSharingMode=VK_SHARING_MODE_EXCLUSIVE;ci.preTransform=caps.currentTransform;ci.compositeAlpha=(caps.supportedCompositeAlpha&VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)?VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR:VkCompositeAlphaFlagBitsKHR(caps.supportedCompositeAlpha&(~caps.supportedCompositeAlpha+1));ci.presentMode=mode;ci.clipped=VK_TRUE;
        check(vkCreateSwapchainKHR(c.device,&ci,nullptr,&chain_),"create native swapchain");check(vkGetSwapchainImagesKHR(c.device,chain_,&n,nullptr),"swapchain image count");images_.resize(n);check(vkGetSwapchainImagesKHR(c.device,chain_,&n,images_.data()),"swapchain images");initialized_.resize(n,false);
        VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};for(uint32_t i=0;i<n;++i) {VkSemaphore s;check(vkCreateSemaphore(c.device,&semaphore,nullptr,&s),"native image completion semaphore");finished_.push_back(s);}
        const VkDeviceSize bytes=uint64_t(extent_.width)*extent_.height*4;if(bytes>gpu.properties.limits.maxStorageBufferRange) throw std::runtime_error("native presentation storage exceeds device limit");
        for(uint32_t i=0;i<3;++i) {check(vkCreateSemaphore(c.device,&semaphore,nullptr,&acquire_[i]),"native slot acquire semaphore");c.buffer(bytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT,output_[i],memory_[i],VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);}
        std::array<VkDescriptorSetLayoutBinding,2> bindings{};for(uint32_t i=0;i<2;++i) bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
        VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};dl.bindingCount=2;dl.pBindings=bindings.data();check(vkCreateDescriptorSetLayout(c.device,&dl,nullptr,&descriptorLayout_),"native presentation descriptor layout");
        VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,6};VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};dp.maxSets=3;dp.poolSizeCount=1;dp.pPoolSizes=&ps;check(vkCreateDescriptorPool(c.device,&dp,nullptr,&descriptorPool_),"native descriptor pool");
        std::array<VkDescriptorSetLayout,3> layouts{descriptorLayout_,descriptorLayout_,descriptorLayout_};VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};da.descriptorPool=descriptorPool_;da.descriptorSetCount=3;da.pSetLayouts=layouts.data();check(vkAllocateDescriptorSets(c.device,&da,descriptors_.data()),"native descriptor sets");
        for(uint32_t i=0;i<3;++i) {VkDescriptorBufferInfo b[2]={{source,0,VK_WHOLE_SIZE},{output_[i],0,bytes}};VkWriteDescriptorSet writes[2]{};for(uint32_t j=0;j<2;++j) {writes[j]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};writes[j].dstSet=descriptors_[i];writes[j].dstBinding=j;writes[j].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;writes[j].descriptorCount=1;writes[j].pBufferInfo=&b[j];}vkUpdateDescriptorSets(c.device,2,writes,0,nullptr);}
        VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT,0,32};VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};li.setLayoutCount=1;li.pSetLayouts=&descriptorLayout_;li.pushConstantRangeCount=1;li.pPushConstantRanges=&push;check(vkCreatePipelineLayout(c.device,&li,nullptr,&layout_),"native presentation pipeline layout");
        shader_=c.shader(shaders+"/gs_present.spv");VkComputePipelineCreateInfo pi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};pi.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};pi.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;pi.stage.module=shader_;pi.stage.pName="presentMain";pi.layout=layout_;check(vkCreateComputePipelines(c.device,VK_NULL_HANDLE,1,&pi,nullptr,&pipeline_),"native presentation pipeline");
        std::fprintf(stderr,"[tc3:vk-present] swapchain %ux%u images=%u mode=%d; GPU-only presentation\n",extent_.width,extent_.height,n,int(mode));
      } catch(...) {cleanup();throw;}
    }
    ~NativePresenter(){cleanup();} // Owner drains once on resize/shutdown, never per frame.
    Acquire acquire(uint32_t slot,uint32_t& image) {
        const auto extent=desiredExtent();if(!extent.width||!extent.height) return Acquire::Skipped;
        if(changed_||extent.width!=extent_.width||extent.height!=extent_.height) return Acquire::Changed;
        const auto result=vkAcquireNextImageKHR(c_.device,chain_,0,acquire_[slot],VK_NULL_HANDLE,&image);
        if(result==VK_NOT_READY||result==VK_TIMEOUT) return Acquire::Busy;
        if(result==VK_ERROR_OUT_OF_DATE_KHR) return Acquire::Changed;
        if(result==VK_SUBOPTIMAL_KHR) changed_=true;else check(result,"acquire native image");return Acquire::Ready;
    }
    VkSemaphore acquireSemaphore(uint32_t slot)const{return acquire_[slot];}
    VkSemaphore finishedSemaphore(uint32_t image)const{return finished_[image];}
    void record(VkCommandBuffer cb,uint32_t slot,uint32_t image,uint32_t width,uint32_t height,uint32_t bank,uint32_t flags) {
        memoryBarrier(cb,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT|VK_ACCESS_2_TRANSFER_READ_BIT,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline_);vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,layout_,0,1,&descriptors_[slot],0,nullptr);
        const uint32_t p[]={width,height,bank*width*height,extent_.width,extent_.height,(format_==VK_FORMAT_B8G8R8A8_UNORM||format_==VK_FORMAT_B8G8R8A8_SRGB)?1u:0u,flags&1,(flags>>1)&1};vkCmdPushConstants(cb,layout_,VK_SHADER_STAGE_COMPUTE_BIT,0,32,p);vkCmdDispatch(cb,(extent_.width+7)/8,(extent_.height+7)/8,1);
        memoryBarrier(cb,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_READ_BIT);
        VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};barrier.srcStageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;barrier.dstStageMask=VK_PIPELINE_STAGE_2_COPY_BIT;barrier.dstAccessMask=VK_ACCESS_2_TRANSFER_WRITE_BIT;barrier.oldLayout=initialized_[image]?VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:VK_IMAGE_LAYOUT_UNDEFINED;barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;barrier.image=images_[image];barrier.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};dependency.imageMemoryBarrierCount=1;dependency.pImageMemoryBarriers=&barrier;vkCmdPipelineBarrier2(cb,&dependency);
        VkBufferImageCopy copy{};copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};copy.imageExtent={extent_.width,extent_.height,1};vkCmdCopyBufferToImage(cb,output_[slot],images_[image],VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
        barrier.srcStageMask=VK_PIPELINE_STAGE_2_COPY_BIT;barrier.srcAccessMask=VK_ACCESS_2_TRANSFER_WRITE_BIT;barrier.dstStageMask=VK_PIPELINE_STAGE_2_NONE;barrier.dstAccessMask=0;barrier.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;barrier.newLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;vkCmdPipelineBarrier2(cb,&dependency);initialized_[image]=true;
    }
    void present(uint32_t image) {VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};info.waitSemaphoreCount=1;info.pWaitSemaphores=&finished_[image];info.swapchainCount=1;info.pSwapchains=&chain_;info.pImageIndices=&image;const auto result=vkQueuePresentKHR(c_.queue,&info);if(result==VK_ERROR_OUT_OF_DATE_KHR||result==VK_SUBOPTIMAL_KHR) changed_=true;else check(result,"present native Vulkan frame");}
};
