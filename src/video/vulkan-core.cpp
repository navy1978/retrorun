#include "vulkan-core.h"
#include "vulkan-dma-compositor-spirv.h"

#include "diagnostics/logger.h"
#include "config.h"
#include "globals.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <unistd.h>
#include <vector>

extern Logger logger;

namespace rr::vulkan {
namespace {
void require(VkResult result, const char* operation)
{
    if (result != VK_SUCCESS) {
        logger.log(Logger::ERR, "%s failed (Vulkan error %d)", operation, int(result));
        throw std::runtime_error(operation);
    }
}

struct DmaFrame {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkCommandBuffer command = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkDescriptorSet descriptors = VK_NULL_HANDLE;
    size_t capacity = 0;
    unsigned stride = 0;
    unsigned width = 0, height = 0;
};

struct Context {
    void* loader = nullptr;
    retro_hw_render_callback core{};
    const retro_hw_render_context_negotiation_interface_vulkan* negotiation = nullptr;
    retro_hw_render_interface_vulkan api{};
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer copy = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkBuffer staging = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    size_t capacity = 0;
    std::array<DmaFrame, 2> dmaFrames{};
    std::atomic<unsigned> dmaCount{0}, nextDma{0};
    VkSampler sampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout compositorSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout compositorLayout = VK_NULL_HANDLE;
    VkPipeline compositor = VK_NULL_HANDLE;
    VkDescriptorPool compositorPool = VK_NULL_HANDLE;
    bool compositorUsed = false;
    int pendingDma = -1;
    int displayedDma = -1;
    bool reset = false;
    bool negotiated = false;
    std::mutex queueMutex;
    std::mutex frameMutex;
    retro_vulkan_image image{};
    uint32_t sourceQueue = VK_QUEUE_FAMILY_IGNORED;
    std::vector<VkSemaphore> waits;
    std::vector<VkCommandBuffer> commands;
    VkSemaphore signal = VK_NULL_HANDLE;
    std::vector<uint32_t> pixels;
    unsigned width = 0, height = 0;

    template<typename Function>
    Function instance(const char* name)
    {
        return reinterpret_cast<Function>(api.get_instance_proc_addr(api.instance, name));
    }

    template<typename Function>
    Function device(const char* name)
    {
        return reinterpret_cast<Function>(api.get_device_proc_addr(api.device, name));
    }

    void releaseStaging();
    void allocate(size_t bytes);
    void attachDma(DmaFrame& target, const DmaTarget& info);
    void detachDma();
    void createCompositor();
    void releaseCompositor();
    void compose(DmaFrame& output, VkImageLayout layout, unsigned width, unsigned height);
    void submit(bool read, DmaFrame* dma, bool sampleTexture, unsigned width, unsigned height);
};

Context context;

#define VK_INSTANCE(name) context.instance<PFN_##name>(#name)
#define VK_DEVICE(name) device<PFN_##name>(#name)
#define VK_CONTEXT_DEVICE(name) context.device<PFN_##name>(#name)
#define VK_CHECK(call) require((call), #call)

void Context::releaseStaging()
{
    if (mapped) VK_DEVICE(vkUnmapMemory)(api.device, memory);
    if (staging) VK_DEVICE(vkDestroyBuffer)(api.device, staging, nullptr);
    if (memory) VK_DEVICE(vkFreeMemory)(api.device, memory, nullptr);
    mapped = nullptr;
    staging = VK_NULL_HANDLE;
    memory = VK_NULL_HANDLE;
    capacity = 0;
}

void Context::allocate(size_t bytes)
{
    if (bytes <= capacity) return;
    releaseStaging();
    VkBufferCreateInfo buffer{};
    buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer.size = bytes;
    buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VK_CHECK(VK_DEVICE(vkCreateBuffer)(api.device, &buffer, nullptr, &staging));

    VkMemoryRequirements requirements{};
    VK_DEVICE(vkGetBufferMemoryRequirements)(api.device, staging, &requirements);
    VkPhysicalDeviceMemoryProperties properties{};
    VK_INSTANCE(vkGetPhysicalDeviceMemoryProperties)(api.gpu, &properties);
    constexpr VkMemoryPropertyFlags flags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t index = 0;
    for (; index < properties.memoryTypeCount; ++index)
        if ((requirements.memoryTypeBits & (1u << index)) &&
            (properties.memoryTypes[index].propertyFlags & flags) == flags)
            break;
    if (index == properties.memoryTypeCount)
        throw std::runtime_error("Vulkan host-coherent staging memory unavailable");

    VkMemoryAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = index;
    VK_CHECK(VK_DEVICE(vkAllocateMemory)(api.device, &allocation, nullptr, &memory));
    VK_CHECK(VK_DEVICE(vkBindBufferMemory)(api.device, staging, memory, 0));
    VK_CHECK(VK_DEVICE(vkMapMemory)(api.device, memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    capacity = bytes;
}

void Context::detachDma()
{
    for (auto& target : dmaFrames) {
        if (target.command) VK_DEVICE(vkFreeCommandBuffers)(api.device, pool, 1, &target.command);
        if (target.fence) VK_DEVICE(vkDestroyFence)(api.device, target.fence, nullptr);
        if (target.buffer) VK_DEVICE(vkDestroyBuffer)(api.device, target.buffer, nullptr);
        if (target.memory) VK_DEVICE(vkFreeMemory)(api.device, target.memory, nullptr);
        target = {};
    }
    dmaCount = 0;
    nextDma = 0;
    pendingDma = displayedDma = -1;
}

void Context::createCompositor()
{
    VkSamplerCreateInfo samplerInfo{};
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = samplerInfo.minFilter = VK_FILTER_NEAREST;
    samplerInfo.addressModeU = samplerInfo.addressModeV =
        samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VK_CHECK(VK_DEVICE(vkCreateSampler)(api.device, &samplerInfo, nullptr, &sampler));

    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo setInfo{};
    setInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    setInfo.bindingCount = 2;
    setInfo.pBindings = bindings;
    VK_CHECK(VK_DEVICE(vkCreateDescriptorSetLayout)(api.device, &setInfo, nullptr, &compositorSetLayout));

    const VkPushConstantRange parameters{VK_SHADER_STAGE_COMPUTE_BIT, 0, 4 * sizeof(uint32_t)};
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &compositorSetLayout;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &parameters;
    VK_CHECK(VK_DEVICE(vkCreatePipelineLayout)(api.device, &layoutInfo, nullptr, &compositorLayout));

    VkShaderModuleCreateInfo shader{};
    shader.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    shader.codeSize = sizeof(dmaCompositorShader);
    shader.pCode = dmaCompositorShader;
    VkShaderModule module = VK_NULL_HANDLE;
    VK_CHECK(VK_DEVICE(vkCreateShaderModule)(api.device, &shader, nullptr, &module));

    VkComputePipelineCreateInfo pipeline{};
    pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline.stage.module = module;
    pipeline.stage.pName = "main";
    pipeline.layout = compositorLayout;
    const auto result = VK_DEVICE(vkCreateComputePipelines)(api.device, VK_NULL_HANDLE, 1,
                                                            &pipeline, nullptr, &compositor);
    VK_DEVICE(vkDestroyShaderModule)(api.device, module, nullptr);
    require(result, "Create Vulkan texture compositor");

    constexpr uint32_t slots = 2;
    const VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, slots},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, slots},
    };
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = slots;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = sizes;
    VK_CHECK(VK_DEVICE(vkCreateDescriptorPool)(api.device, &poolInfo, nullptr, &compositorPool));
}

void Context::releaseCompositor()
{
    if (compositorPool) VK_DEVICE(vkDestroyDescriptorPool)(api.device, compositorPool, nullptr);
    if (compositor) VK_DEVICE(vkDestroyPipeline)(api.device, compositor, nullptr);
    if (compositorLayout) VK_DEVICE(vkDestroyPipelineLayout)(api.device, compositorLayout, nullptr);
    if (compositorSetLayout)
        VK_DEVICE(vkDestroyDescriptorSetLayout)(api.device, compositorSetLayout, nullptr);
    if (sampler) VK_DEVICE(vkDestroySampler)(api.device, sampler, nullptr);
    compositorPool = VK_NULL_HANDLE;
    compositor = VK_NULL_HANDLE;
    compositorLayout = VK_NULL_HANDLE;
    compositorSetLayout = VK_NULL_HANDLE;
    sampler = VK_NULL_HANDLE;
    compositorUsed = false;
}

void Context::compose(DmaFrame& output, VkImageLayout layout, unsigned width, unsigned height)
{
    const VkDescriptorImageInfo texture{sampler, image.image_view, layout};
    const VkDescriptorBufferInfo buffer{output.buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet writes[2]{};
    for (unsigned binding = 0; binding < 2; ++binding) {
        writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[binding].dstSet = output.descriptors;
        writes[binding].dstBinding = binding;
        writes[binding].descriptorCount = 1;
    }
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].pImageInfo = &texture;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[1].pBufferInfo = &buffer;
    VK_DEVICE(vkUpdateDescriptorSets)(api.device, 2, writes, 0, nullptr);

    const uint32_t parameters[] = {width, height,
        static_cast<uint32_t>(output.stride / sizeof(uint32_t)), core.bottom_left_origin ? 1u : 0u};
    VK_DEVICE(vkCmdBindPipeline)(output.command, VK_PIPELINE_BIND_POINT_COMPUTE, compositor);
    VK_DEVICE(vkCmdBindDescriptorSets)(output.command, VK_PIPELINE_BIND_POINT_COMPUTE,
                                      compositorLayout, 0, 1, &output.descriptors, 0, nullptr);
    VK_DEVICE(vkCmdPushConstants)(output.command, compositorLayout, VK_SHADER_STAGE_COMPUTE_BIT,
                                  0, sizeof(parameters), parameters);
    VK_DEVICE(vkCmdDispatch)(output.command, (width + 7) / 8, (height + 7) / 8, 1);
    if (!compositorUsed) {
        logger.log(Logger::INF, "Vulkan texture compositor active (DMA-BUF)");
        compositorUsed = true;
    }
}

void Context::attachDma(DmaFrame& target, const DmaTarget& requested)
{
    const int fd = requested.fd;
    const auto bytes = requested.allocation;
    const auto stride = requested.stride;
    const auto fdProperties = VK_DEVICE(vkGetMemoryFdPropertiesKHR);
    if (fd < 0 || !bytes || !stride || stride % sizeof(uint32_t) || !fdProperties)
        throw std::runtime_error("Vulkan DMA-BUF import unavailable");

    constexpr auto type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    VkExternalMemoryBufferCreateInfo external{};
    external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
    external.handleTypes = type;
    VkBufferCreateInfo buffer{};
    buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer.pNext = &external;
    buffer.size = bytes;
    buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (compositor) buffer.usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VK_CHECK(VK_DEVICE(vkCreateBuffer)(api.device, &buffer, nullptr, &target.buffer));
    VkMemoryRequirements requirements{};
    VK_DEVICE(vkGetBufferMemoryRequirements)(api.device, target.buffer, &requirements);
    VkMemoryFdPropertiesKHR info{};
    info.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR;
    VK_CHECK(fdProperties(api.device, type, fd, &info));
    const auto types = requirements.memoryTypeBits & info.memoryTypeBits;
    if (!types || requirements.size > bytes)
        throw std::runtime_error("DRM DMA-BUF does not meet Vulkan allocation requirements");

    VkImportMemoryFdInfoKHR import{};
    import.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
    import.handleType = type;
    import.fd = dup(fd);
    if (import.fd < 0) throw std::runtime_error("Duplicate DRM DMA-BUF fd failed");
    VkMemoryAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.pNext = &import;
    allocation.allocationSize = bytes;
    allocation.memoryTypeIndex = __builtin_ctz(types);
    const auto result = VK_DEVICE(vkAllocateMemory)(api.device, &allocation, nullptr, &target.memory);
    if (result != VK_SUCCESS) close(import.fd);
    require(result, "Import Vulkan DMA-BUF");
    VK_CHECK(VK_DEVICE(vkBindBufferMemory)(api.device, target.buffer, target.memory, 0));
    VkCommandBufferAllocateInfo cmd{};
    cmd.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cmd.commandPool = pool;
    cmd.commandBufferCount = 1;
    cmd.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    VK_CHECK(VK_DEVICE(vkAllocateCommandBuffers)(api.device, &cmd, &target.command));
    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VK_CHECK(VK_DEVICE(vkCreateFence)(api.device, &fenceInfo, nullptr, &target.fence));
    if (compositor) {
        VkDescriptorSetAllocateInfo set{};
        set.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        set.descriptorPool = compositorPool;
        set.descriptorSetCount = 1;
        set.pSetLayouts = &compositorSetLayout;
        VK_CHECK(VK_DEVICE(vkAllocateDescriptorSets)(api.device, &set, &target.descriptors));
    }
    target.capacity = bytes;
    target.stride = stride;
}

void Context::submit(bool read, DmaFrame* dma, bool sampleTexture,
                     unsigned frameWidth, unsigned frameHeight)
{
    const auto command = dma ? dma->command : copy;
    const auto completion = dma ? dma->fence : fence;
    if (read) {
        const auto format = image.create_info.format;
        if (format != VK_FORMAT_B8G8R8A8_UNORM && format != VK_FORMAT_B8G8R8A8_SRGB &&
            format != VK_FORMAT_R8G8B8A8_UNORM && format != VK_FORMAT_R8G8B8A8_SRGB)
            throw std::runtime_error("Unsupported Vulkan frame format");
        if (sourceQueue != VK_QUEUE_FAMILY_IGNORED && sourceQueue != api.queue_index)
            throw std::runtime_error("Vulkan frame belongs to a different queue family");
        if (!dma) allocate(size_t(frameWidth) * frameHeight * sizeof(uint32_t));
        const auto output = dma ? dma->buffer : staging;
        VK_CHECK(VK_DEVICE(vkResetCommandBuffer)(command, 0));
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VK_CHECK(VK_DEVICE(vkBeginCommandBuffer)(command, &begin));

        const auto range = image.create_info.subresourceRange;
        const auto layout = image.image_layout == VK_IMAGE_LAYOUT_GENERAL
            ? VK_IMAGE_LAYOUT_GENERAL
            : (sampleTexture ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                             : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        const auto workStage = sampleTexture ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                                             : VK_PIPELINE_STAGE_TRANSFER_BIT;
        const auto writeAccess = sampleTexture ? VK_ACCESS_SHADER_WRITE_BIT
                                               : VK_ACCESS_TRANSFER_WRITE_BIT;
        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.oldLayout = image.image_layout;
        barrier.newLayout = layout;
        barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        barrier.dstAccessMask = sampleTexture ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_READ_BIT;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image.create_info.image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, range.baseMipLevel, 1, range.baseArrayLayer, 1};
        const auto pipelineBarrier = VK_DEVICE(vkCmdPipelineBarrier);
        VkBufferMemoryBarrier acquire{};
        acquire.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        acquire.dstAccessMask = writeAccess;
        acquire.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
        acquire.dstQueueFamilyIndex = api.queue_index;
        acquire.buffer = output;
        acquire.size = VK_WHOLE_SIZE;
        pipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, workStage,
                        0, 0, nullptr, dma ? 1 : 0, &acquire, 1, &barrier);

        if (sampleTexture) {
            compose(*dma, layout, frameWidth, frameHeight);
        } else {
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, range.baseMipLevel, range.baseArrayLayer, 1};
            if (dma) region.bufferRowLength = dma->stride / sizeof(uint32_t);
            region.imageExtent = {frameWidth, frameHeight, 1};
            VK_DEVICE(vkCmdCopyImageToBuffer)(command, barrier.image, layout, output, 1, &region);
        }

        std::swap(barrier.oldLayout, barrier.newLayout);
        barrier.srcAccessMask = barrier.dstAccessMask;
        barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        VkBufferMemoryBarrier host{};
        host.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        host.srcAccessMask = writeAccess;
        host.dstAccessMask = dma ? 0 : VK_ACCESS_HOST_READ_BIT;
        host.srcQueueFamilyIndex = dma ? api.queue_index : VK_QUEUE_FAMILY_IGNORED;
        host.dstQueueFamilyIndex = dma ? VK_QUEUE_FAMILY_EXTERNAL : VK_QUEUE_FAMILY_IGNORED;
        host.buffer = output;
        host.size = VK_WHOLE_SIZE;
        pipelineBarrier(command, workStage,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                        0, 0, nullptr, 1, &host, 1, &barrier);
        VK_CHECK(VK_DEVICE(vkEndCommandBuffer)(command));
    }

    if (!commands.empty() || !read) waits.clear();
    if (read) commands.push_back(command);
    if (commands.empty() && !signal) return;

    std::vector<VkPipelineStageFlags> stages(waits.size(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.waitSemaphoreCount = static_cast<uint32_t>(waits.size());
    submit.pWaitSemaphores = waits.data();
    submit.pWaitDstStageMask = stages.data();
    submit.commandBufferCount = static_cast<uint32_t>(commands.size());
    submit.pCommandBuffers = commands.data();
    submit.signalSemaphoreCount = signal ? 1 : 0;
    submit.pSignalSemaphores = &signal;

    VK_CHECK(VK_DEVICE(vkResetFences)(api.device, 1, &completion));
    {
        std::lock_guard lock(queueMutex);
        VK_CHECK(VK_DEVICE(vkQueueSubmit)(api.queue, 1, &submit, completion));
    }
    if (!dma) VK_CHECK(VK_DEVICE(vkWaitForFences)(api.device, 1, &completion, VK_TRUE, UINT64_MAX));
}

bool defaultDevice(retro_vulkan_context& result)
{
    uint32_t count = 0;
    const auto enumerate = VK_INSTANCE(vkEnumeratePhysicalDevices);
    if (enumerate(context.api.instance, &count, nullptr) != VK_SUCCESS || !count) return false;
    std::vector<VkPhysicalDevice> devices(count);
    if (enumerate(context.api.instance, &count, devices.data()) != VK_SUCCESS) return false;
    const auto properties = VK_INSTANCE(vkGetPhysicalDeviceQueueFamilyProperties);
    for (auto gpu : devices) {
        uint32_t queues = 0;
        properties(gpu, &queues, nullptr);
        std::vector<VkQueueFamilyProperties> families(queues);
        properties(gpu, &queues, families.data());
        for (uint32_t family = 0; family < queues; ++family) {
            constexpr auto flags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            if (!families[family].queueCount || (families[family].queueFlags & flags) != flags)
                continue;
            const float priority = 1.0f;
            VkDeviceQueueCreateInfo queue{};
            queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
            queue.queueFamilyIndex = family;
            queue.queueCount = 1;
            queue.pQueuePriorities = &priority;
            VkDeviceCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
            info.queueCreateInfoCount = 1;
            info.pQueueCreateInfos = &queue;
            if (VK_INSTANCE(vkCreateDevice)(gpu, &info, nullptr, &result.device) != VK_SUCCESS)
                continue;
            result.gpu = gpu;
            result.queue_family_index = family;
            const auto getQueue = reinterpret_cast<PFN_vkGetDeviceQueue>(
                context.api.get_device_proc_addr(result.device, "vkGetDeviceQueue"));
            getQueue(result.device, family, 0, &result.queue);
            return true;
        }
    }
    return false;
}
}

bool active()
{
    return context.core.context_type == RETRO_HW_CONTEXT_VULKAN;
}

bool configuredForFlycast()
{
    return (isFlycast() || isFlycast2021()) &&
           configValue("retrorun_video_renderer", "opengl") == "vulkan";
}

bool requested()
{
    const auto* value = std::getenv("RR_ENABLE_VULKAN");
    return active() || (value ? std::strcmp(value, "1") == 0 : configuredForFlycast());
}

unsigned dmaMode()
{
    if (const auto* mode = std::getenv("RR_VULKAN_DMABUF")) {
        if (std::strcmp(mode, "1") == 0) return 1;
        if (std::strcmp(mode, "2") == 0) return 2;
        return 0;
    }
    return configuredForFlycast() ? 2 : 0;
}

bool available()
{
    if (!context.loader) {
        context.loader = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!context.loader) return false;
        context.api.get_instance_proc_addr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            dlsym(context.loader, "vkGetInstanceProcAddr"));
    }
    return context.api.get_instance_proc_addr != nullptr;
}

bool environment(unsigned command, void* data)
{
    if (!data) return false;
    switch (command) {
    case RETRO_ENVIRONMENT_SET_HW_RENDER: {
        auto& hw = *static_cast<retro_hw_render_callback*>(data);
        if (!available() || !hw.context_reset) return false;
        hw.get_current_framebuffer = nullptr;
        hw.get_proc_address = nullptr;
        context.core = hw;
        return true;
    }
    case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT: {
        auto& info = *static_cast<retro_hw_render_context_negotiation_interface*>(data);
        info.interface_version = info.interface_type ==
            RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN && available() ? 1 : 0;
        return true;
    }
    case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE: {
        const auto* info = static_cast<const retro_hw_render_context_negotiation_interface*>(data);
        if (info->interface_type != RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN ||
            !info->interface_version || context.api.instance)
            return false;
        context.negotiation = static_cast<const retro_hw_render_context_negotiation_interface_vulkan*>(data);
        return true;
    }
    case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
        if (!context.reset) return false;
        *static_cast<const retro_hw_render_interface**>(data) =
            reinterpret_cast<const retro_hw_render_interface*>(&context.api);
        return true;
    default:
        return false;
    }
}

void start(const DmaTarget* targets, unsigned count)
{
    if (context.core.context_type != RETRO_HW_CONTEXT_VULKAN) return;
    auto& api = context.api;
    VkApplicationInfo application{};
    application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    application.pApplicationName = "RetroRun";
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &application;
    const auto* negotiation = context.negotiation;
    if (negotiation && negotiation->get_application_info) {
        if (const auto* external = negotiation->get_application_info())
            application = *external;
    }
    uint32_t loaderVersion = VK_API_VERSION_1_0;
    if (const auto enumerateVersion = VK_INSTANCE(vkEnumerateInstanceVersion))
        VK_CHECK(enumerateVersion(&loaderVersion));
    application.apiVersion = std::max(application.apiVersion, loaderVersion);
    VK_CHECK(VK_INSTANCE(vkCreateInstance)(&info, nullptr, &api.instance));
    api.get_device_proc_addr = VK_INSTANCE(vkGetDeviceProcAddr);
    retro_vulkan_context device{};
    if (negotiation && negotiation->create_device) {
        VkPhysicalDeviceFeatures features{};
        const char* extensions[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
                                    VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME};
        const char* noLayers[] = {nullptr};
        context.negotiated = negotiation->create_device(&device, api.instance, VK_NULL_HANDLE,
            VK_NULL_HANDLE, api.get_instance_proc_addr, extensions, count ? 2 : 0,
            noLayers, 0, &features);
    }
    if (!context.negotiated && !defaultDevice(device))
        throw std::runtime_error("No usable Vulkan graphics device");
    api.gpu = device.gpu;
    api.device = device.device;
    api.queue = device.queue;
    api.queue_index = device.queue_family_index;
    if (!api.gpu || !api.device || !api.queue)
        throw std::runtime_error("Incomplete Vulkan context from core");

    VkPhysicalDeviceProperties properties{};
    VK_INSTANCE(vkGetPhysicalDeviceProperties)(api.gpu, &properties);
    VkCommandPoolCreateInfo pool{};
    pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool.queueFamilyIndex = api.queue_index;
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VK_CHECK(VK_CONTEXT_DEVICE(vkCreateCommandPool)(api.device, &pool, nullptr, &context.pool));
    VkCommandBufferAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocation.commandPool = context.pool;
    allocation.commandBufferCount = 1;
    allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    VK_CHECK(VK_CONTEXT_DEVICE(vkAllocateCommandBuffers)(api.device, &allocation, &context.copy));
    VkFenceCreateInfo fence{};
    fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VK_CHECK(VK_CONTEXT_DEVICE(vkCreateFence)(api.device, &fence, nullptr, &context.fence));

    if (count) {
        const auto attach = [&] {
            for (unsigned i = 0; i < count; ++i)
                context.attachDma(context.dmaFrames.at(i), targets[i]);
            context.dmaCount = count;
        };
        const auto* compose = std::getenv("RR_VULKAN_COMPOSITOR");
        if (compose ? std::strcmp(compose, "1") == 0 : configuredForFlycast()) {
            try {
                uint32_t queueCount = 0;
                const auto properties = VK_INSTANCE(vkGetPhysicalDeviceQueueFamilyProperties);
                properties(api.gpu, &queueCount, nullptr);
                std::vector<VkQueueFamilyProperties> queues(queueCount);
                properties(api.gpu, &queueCount, queues.data());
                if (!(queues.at(api.queue_index).queueFlags & VK_QUEUE_COMPUTE_BIT))
                    throw std::runtime_error("Vulkan core queue cannot run compute");
                context.createCompositor();
                attach();
            } catch (const std::exception& error) {
                context.detachDma();
                context.releaseCompositor();
                logger.log(Logger::WARN, "Vulkan texture compositor unavailable: %s", error.what());
            }
        }
        if (!dmaActive()) {
            try {
                attach();
            } catch (const std::exception& error) {
                context.detachDma();
                logger.log(Logger::WARN, "Vulkan DMA-BUF unavailable: %s", error.what());
            }
        }
    }
    logger.log(Logger::INF, "Vulkan device: %s (%s, %u DMA buffers)", properties.deviceName,
               dmaActive() ? "DRM DMA-BUF" : "synchronous readback", context.dmaCount.load());

    api.interface_type = RETRO_HW_RENDER_INTERFACE_VULKAN;
    api.interface_version = RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION;
    api.handle = &context;
    api.set_image = [](void* handle, const retro_vulkan_image* image, uint32_t count,
                       const VkSemaphore* waits, uint32_t family) {
        auto& state = *static_cast<Context*>(handle);
        std::lock_guard lock(state.frameMutex);
        state.image = image ? *image : retro_vulkan_image{};
        state.sourceQueue = family;
        state.waits.clear();
        if (count) state.waits.assign(waits, waits + count);
    };
    api.get_sync_index = [](void*) { return context.nextDma.load(); };
    api.get_sync_index_mask = [](void*) { return context.dmaCount == 2 ? 3u : 1u; };
    // The slot published for the next core frame has already been retired.
    api.wait_sync_index = [](void*) {};
    api.set_command_buffers = [](void* handle, uint32_t count, const VkCommandBuffer* commands) {
        auto& state = *static_cast<Context*>(handle);
        std::lock_guard lock(state.frameMutex);
        state.commands.clear();
        if (count) state.commands.assign(commands, commands + count);
    };
    api.lock_queue = [](void* handle) { static_cast<Context*>(handle)->queueMutex.lock(); };
    api.unlock_queue = [](void* handle) { static_cast<Context*>(handle)->queueMutex.unlock(); };
    api.set_signal_semaphore = [](void* handle, VkSemaphore semaphore) {
        auto& state = *static_cast<Context*>(handle);
        std::lock_guard lock(state.frameMutex);
        state.signal = semaphore;
    };
    context.reset = true;
    context.core.context_reset();
}

void stop()
{
    auto& api = context.api;
    if (api.device) {
        std::lock_guard lock(context.queueMutex);
        VK_CONTEXT_DEVICE(vkDeviceWaitIdle)(api.device);
    }
    if (context.reset && context.core.context_destroy) context.core.context_destroy();
    context.reset = false;
}

void release()
{
    auto& api = context.api;
    if (api.device) {
        VK_CONTEXT_DEVICE(vkDeviceWaitIdle)(api.device);
        context.detachDma();
        context.releaseCompositor();
        context.releaseStaging();
        if (context.fence) VK_CONTEXT_DEVICE(vkDestroyFence)(api.device, context.fence, nullptr);
        if (context.pool) VK_CONTEXT_DEVICE(vkDestroyCommandPool)(api.device, context.pool, nullptr);
        if (context.negotiated && context.negotiation->destroy_device)
            context.negotiation->destroy_device();
        VK_CONTEXT_DEVICE(vkDestroyDevice)(api.device, nullptr);
    }
    if (api.instance) VK_INSTANCE(vkDestroyInstance)(api.instance, nullptr);
    if (context.loader) dlclose(context.loader);
    context.loader = nullptr;
    api = {};
}

bool dmaActive() { return context.dmaCount != 0; }
int dmaFrameIndex() { return context.displayedDma; }

void detachDmaTarget()
{
    std::lock_guard lock(context.queueMutex);
    VK_CHECK(VK_CONTEXT_DEVICE(vkDeviceWaitIdle)(context.api.device));
    context.detachDma();
}

const void* frame(const void* data, unsigned& width, unsigned& height, size_t& pitch, bool allowDma)
{
    if (!context.reset || (data && data != RETRO_HW_FRAME_BUFFER_VALID)) return data;
    std::lock_guard lock(context.frameMutex);
    const bool read = data == RETRO_HW_FRAME_BUFFER_VALID && context.image.create_info.image;
    if (read && (!width || !height || width > 4096 || height > 4096))
        throw std::runtime_error("Invalid Vulkan frame dimensions");
    const auto format = context.image.create_info.format;
    const bool bgra = format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB;
    const auto index = context.nextDma.load();
    auto& candidate = context.dmaFrames[index];
    const bool sampleTexture = context.compositor && context.image.image_view &&
        (format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_R8G8B8A8_UNORM);
    const bool dma = read && allowDma && dmaActive() &&
        (sampleTexture || (bgra && !context.core.bottom_left_origin)) &&
        width <= candidate.stride / sizeof(uint32_t) &&
        size_t(candidate.stride) * height <= candidate.capacity;
    context.submit(read, dma ? &candidate : nullptr, dma && sampleTexture, width, height);
    if (dma) {
        candidate.width = width;
        candidate.height = height;
        const int ready = context.pendingDma >= 0 ? context.pendingDma : static_cast<int>(index);
        const auto& output = context.dmaFrames[ready];
        VK_CHECK(VK_CONTEXT_DEVICE(vkWaitForFences)(context.api.device, 1, &output.fence, VK_TRUE, UINT64_MAX));
        context.displayedDma = ready;
        context.pendingDma = context.dmaCount == 2 ? static_cast<int>(index) : -1;
        context.nextDma = context.dmaCount == 2 ? 1u - index : 0u;
    } else if (read) {
        context.displayedDma = context.pendingDma = -1;
        context.width = width;
        context.height = height;
        context.pixels.resize(size_t(width) * height);
        const auto* source = static_cast<const uint32_t*>(context.mapped);
        const bool rgba = context.image.create_info.format == VK_FORMAT_R8G8B8A8_UNORM ||
                          context.image.create_info.format == VK_FORMAT_R8G8B8A8_SRGB;
        for (unsigned y = 0; y < height; ++y) {
            const unsigned row = context.core.bottom_left_origin ? height - 1 - y : y;
            const auto* from = source + size_t(row) * width;
            auto* to = context.pixels.data() + size_t(y) * width;
            if (rgba)
                std::transform(from, from + width, to, [](uint32_t pixel) {
                    return (pixel & 0x0000ff00u) | ((pixel & 0x000000ffu) << 16) |
                           ((pixel & 0x00ff0000u) >> 16);
                });
            else
                std::copy_n(from, width, to);
        }
    }
    context.image = {};
    context.commands.clear();
    context.waits.clear();
    context.signal = VK_NULL_HANDLE;
    if (context.displayedDma >= 0) {
        const auto& output = context.dmaFrames[context.displayedDma];
        width = output.width;
        height = output.height;
        pitch = output.stride;
        return RETRO_HW_FRAME_BUFFER_VALID;
    }
    if (context.pixels.empty()) return nullptr;
    width = context.width;
    height = context.height;
    pitch = size_t(width) * sizeof(uint32_t);
    return context.pixels.data();
}
}
