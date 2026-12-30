// Test whether a Vulkan device can write a Rockchip DRM dumb buffer via DMA-BUF.
#include <vulkan/vulkan.h>
#include <xf86drm.h>
#include <drm_mode.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {
void require(bool ok, const char* message)
{
    if (!ok) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}
#define CHECK(call) require((call) == VK_SUCCESS, #call)
}

int main()
{
    const int drm = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    require(drm >= 0, "Opening DRM card failed");
    drm_mode_create_dumb image{};
    image.width = 480;
    image.height = 272;
    image.bpp = 32;
    require(drmIoctl(drm, DRM_IOCTL_MODE_CREATE_DUMB, &image) == 0, "Creating DRM buffer failed");

    int dma = -1;
    require(drmPrimeHandleToFD(drm, image.handle, DRM_RDWR | DRM_CLOEXEC, &dma) == 0,
            "Exporting DRM DMA-BUF failed");
    auto* loader = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    require(loader, "Opening Vulkan loader failed");
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr"));
    require(gipa, "Resolving Vulkan loader failed");
    VkInstance instance{};
#define INSTANCE(name) reinterpret_cast<PFN_##name>(gipa(instance, #name))
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo instanceInfo{};
    instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instanceInfo.pApplicationInfo = &app;
    CHECK(INSTANCE(vkCreateInstance)(&instanceInfo, nullptr, &instance));
    VkPhysicalDevice gpu{};
    uint32_t count = 1;
    auto enumerate = INSTANCE(vkEnumeratePhysicalDevices);
    const auto enumeration = enumerate(instance, &count, &gpu);
    require((enumeration == VK_SUCCESS || enumeration == VK_INCOMPLETE) && count, "No Vulkan GPU");
    VkPhysicalDeviceProperties props{};
    INSTANCE(vkGetPhysicalDeviceProperties)(gpu, &props);
    std::printf("GPU: %s\n", props.deviceName);
    VkPhysicalDeviceExternalBufferInfo externalInfo{};
    externalInfo.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO;
    externalInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    externalInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    VkExternalBufferProperties externalProperties{};
    externalProperties.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES;
    INSTANCE(vkGetPhysicalDeviceExternalBufferProperties)(gpu, &externalInfo, &externalProperties);
    require(externalProperties.externalMemoryProperties.externalMemoryFeatures &
                VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT,
            "GPU does not advertise DMA-BUF buffer import");
    require(!(externalProperties.externalMemoryProperties.externalMemoryFeatures &
                VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT),
            "GPU requires dedicated allocation for DMA-BUF buffers");

    uint32_t familyCount = 0;
    auto queueProperties = INSTANCE(vkGetPhysicalDeviceQueueFamilyProperties);
    queueProperties(gpu, &familyCount, nullptr);
    require(familyCount && familyCount <= 64, "Invalid queue count");
    VkQueueFamilyProperties families[64]{};
    queueProperties(gpu, &familyCount, families);
    uint32_t family = 0;
    while (family < familyCount && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
    require(family < familyCount, "No Vulkan graphics queue");
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{};
    queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueInfo.queueFamilyIndex = family;
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &priority;
    const char* extensions[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
                                 VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME};
    VkDeviceCreateInfo deviceInfo{};
    deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    deviceInfo.queueCreateInfoCount = 1;
    deviceInfo.pQueueCreateInfos = &queueInfo;
    deviceInfo.enabledExtensionCount = 2;
    deviceInfo.ppEnabledExtensionNames = extensions;
    VkDevice device{};
    CHECK(INSTANCE(vkCreateDevice)(gpu, &deviceInfo, nullptr, &device));
    const auto gdpa = INSTANCE(vkGetDeviceProcAddr);
#define DEVICE(name) reinterpret_cast<PFN_##name>(gdpa(device, #name))
    VkQueue queue{};
    DEVICE(vkGetDeviceQueue)(device, family, 0, &queue);
    VkExternalMemoryBufferCreateInfo externalBuffer{};
    externalBuffer.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
    externalBuffer.handleTypes = externalInfo.handleType;
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.pNext = &externalBuffer;
    bufferInfo.size = image.size;
    bufferInfo.usage = externalInfo.usage;
    VkBuffer buffer{};
    CHECK(DEVICE(vkCreateBuffer)(device, &bufferInfo, nullptr, &buffer));
    VkMemoryRequirements requirements{};
    DEVICE(vkGetBufferMemoryRequirements)(device, buffer, &requirements);
    require(requirements.size <= image.size, "DRM allocation smaller than Vulkan requirements");
    const auto fdProperties = DEVICE(vkGetMemoryFdPropertiesKHR);
    require(fdProperties, "VkGetMemoryFdPropertiesKHR unavailable");
    VkMemoryFdPropertiesKHR fdInfo{};
    fdInfo.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR;
    CHECK(fdProperties(device, externalInfo.handleType, dma, &fdInfo));
    const uint32_t types = fdInfo.memoryTypeBits & requirements.memoryTypeBits;
    require(types != 0, "DRM buffer has no compatible Vulkan memory type");
    VkImportMemoryFdInfoKHR import{};
    import.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
    import.handleType = externalInfo.handleType;
    import.fd = dma;
    VkMemoryAllocateInfo memoryInfo{};
    memoryInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    memoryInfo.pNext = &import;
    memoryInfo.allocationSize = image.size;
    memoryInfo.memoryTypeIndex = __builtin_ctz(types);
    VkDeviceMemory memory{};
    CHECK(DEVICE(vkAllocateMemory)(device, &memoryInfo, nullptr, &memory));
    CHECK(DEVICE(vkBindBufferMemory)(device, buffer, memory, 0));

    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.queueFamilyIndex = family;
    VkCommandPool pool{};
    CHECK(DEVICE(vkCreateCommandPool)(device, &poolInfo, nullptr, &pool));
    VkCommandBufferAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocation.commandPool = pool;
    allocation.commandBufferCount = 1;
    VkCommandBuffer cmd{};
    CHECK(DEVICE(vkAllocateCommandBuffers)(device, &allocation, &cmd));
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    CHECK(DEVICE(vkBeginCommandBuffer)(cmd, &begin));
    constexpr uint32_t test = 0xff2288aa;
    DEVICE(vkCmdFillBuffer)(cmd, buffer, 0, VK_WHOLE_SIZE, test);
    CHECK(DEVICE(vkEndCommandBuffer)(cmd));
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    CHECK(DEVICE(vkQueueSubmit)(queue, 1, &submit, VK_NULL_HANDLE));
    CHECK(DEVICE(vkQueueWaitIdle)(queue));

    drm_mode_map_dumb mapping{};
    mapping.handle = image.handle;
    require(drmIoctl(drm, DRM_IOCTL_MODE_MAP_DUMB, &mapping) == 0, "Mapping DRM buffer failed");
    void* mapped = mmap(nullptr, image.size, PROT_READ, MAP_SHARED, drm, mapping.offset);
    require(mapped != MAP_FAILED, "Reading DRM buffer failed");
    const auto* words = static_cast<const uint32_t*>(mapped);
    for (size_t i = 0; i < image.size / sizeof(*words); ++i)
        require(words[i] == test, "DRM buffer did not receive the Vulkan data");
    munmap(mapped, image.size);
    DEVICE(vkDestroyCommandPool)(device, pool, nullptr);
    DEVICE(vkDestroyBuffer)(device, buffer, nullptr);
    DEVICE(vkFreeMemory)(device, memory, nullptr);
    DEVICE(vkDestroyDevice)(device, nullptr);
    INSTANCE(vkDestroyInstance)(instance, nullptr);
    drm_mode_destroy_dumb destroy{};
    destroy.handle = image.handle;
    drmIoctl(drm, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
    close(drm);
    std::printf("DMA-BUF GPU write verified (%u-byte pitch)\n", image.pitch);
}
