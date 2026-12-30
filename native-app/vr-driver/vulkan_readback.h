#pragma once
#include <vulkan/vulkan.h>
#include <vector>
#include <stdexcept>
#include <cstring>
#include <algorithm>
#include <unistd.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <linux/dma-buf.h>
#include <linux/sync_file.h>
#include <memory>
#include <map>
#include <chrono>
#include <cstdio>
#include <string>

inline void vkcheck(VkResult r, const char *action) {
    if (r != VK_SUCCESS)
        throw std::runtime_error(std::string(action) + ": " + std::to_string(r));
}
class VulkanReadback {
  public:
    struct Image {
        VkImage image{};
        VkDeviceMemory memory{};
        uint32_t w{}, h{};
        VkFormat format{};
        int syncfd = -1;
    };
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};
    uint32_t family{};
    VkCommandPool pool{};
    VkCommandBuffer command{};
    VkFence fence{};
    VkBuffer buffer{};
    VkDeviceMemory bufferMemory{};
    void *mapped{};
    VkImage target{};
    VkDeviceMemory targetMemory{};
    uint32_t width{}, height{};
    bool targetSrgb{};
    std::map<uint64_t, Image> images;
    double lastGpuMs = 0, lastCopyMs = 0;
    uint32_t readbackMemoryFlags = 0, readbackMemoryType = 0;
    VulkanReadback() {
        try {
            VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
            app.pApplicationName = "VD Linux VR bridge";
            app.apiVersion = VK_API_VERSION_1_1;
            VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
            ci.pApplicationInfo = &app;
            // No validation/debug layers, including inherited implicit validation requests.
            ci.enabledLayerCount = 0;
            vkcheck(vkCreateInstance(&ci, nullptr, &instance), "vkCreateInstance");
            uint32_t count = 0;
            vkcheck(vkEnumeratePhysicalDevices(instance, &count, nullptr), "enumerate GPUs");
            if (!count)
                throw std::runtime_error("No Vulkan GPU");
            std::vector<VkPhysicalDevice> gpus(count);
            vkEnumeratePhysicalDevices(instance, &count, gpus.data());
            for (auto gpu : gpus) {
                VkPhysicalDeviceProperties p;
                vkGetPhysicalDeviceProperties(gpu, &p);
                if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
                    physical = gpu;
                    break;
                }
            }
            if (!physical)
                physical = gpus.front();
            vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
            std::vector<VkQueueFamilyProperties> qp(count);
            vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, qp.data());
            bool found = false;
            for (uint32_t i = 0; i < count; i++)
                if (qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
                    family = i;
                    found = true;
                    break;
                }
            if (!found)
                throw std::runtime_error("No Vulkan graphics queue");
            float priority = 1;
            VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
            qci.queueFamilyIndex = family;
            qci.queueCount = 1;
            qci.pQueuePriorities = &priority;
            const char *ext[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME};
            VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
            dci.queueCreateInfoCount = 1;
            dci.pQueueCreateInfos = &qci;
            dci.enabledExtensionCount = 1;
            dci.ppEnabledExtensionNames = ext;
            vkcheck(vkCreateDevice(physical, &dci, nullptr, &device), "vkCreateDevice");
            vkGetDeviceQueue(device, family, 0, &queue);
            VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            pci.queueFamilyIndex = family;
            pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            vkcheck(vkCreateCommandPool(device, &pci, nullptr, &pool), "create command pool");
            VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            ai.commandPool = pool;
            ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            ai.commandBufferCount = 1;
            vkcheck(vkAllocateCommandBuffers(device, &ai, &command), "allocate command buffer");
            VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            vkcheck(vkCreateFence(device, &fi, nullptr, &fence), "create fence");
        } catch (...) {
            cleanup();
            throw;
        }
    }
    ~VulkanReadback() { cleanup(); }
    VulkanReadback(const VulkanReadback &) = delete;
    uint32_t memoryType(uint32_t bits, VkMemoryPropertyFlags flags) {
        VkPhysicalDeviceMemoryProperties p;
        vkGetPhysicalDeviceMemoryProperties(physical, &p);
        for (uint32_t i = 0; i < p.memoryTypeCount; i++)
            if ((bits & (1u << i)) && (p.memoryTypes[i].propertyFlags & flags) == flags)
                return i;
        throw std::runtime_error("No matching GPU memory type");
    }
    uint32_t readbackMemory(uint32_t bits) {
        VkPhysicalDeviceMemoryProperties properties;
        vkGetPhysicalDeviceMemoryProperties(physical, &properties);
        int best = -1, score = -1;
        for (uint32_t i = 0; i < properties.memoryTypeCount; i++) {
            auto flags = properties.memoryTypes[i].propertyFlags;
            if (!(bits & (1u << i)) || !(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
                continue;
            // CPU reads from uncached/write-combined mappings take >100ms
            // per stereo frame on NVIDIA. Prefer CPU-cached system memory.
            int candidate = (flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? 2 : 0) +
                            (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT ? 1 : 0);
            if (candidate > score) {
                score = candidate;
                best = int(i);
            }
        }
        if (best < 0)
            throw std::runtime_error("No host-visible readback memory");
        return uint32_t(best);
    }
    void allocateImage(VkImage &image, VkDeviceMemory &memory, VkImageCreateInfo &ci, int importFd = -1,
                       bool exportMemory = false) {
        VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
        external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
        if (importFd >= 0 || exportMemory) {
            ci.pNext = &external;
        }
        vkcheck(vkCreateImage(device, &ci, nullptr, &image), "create image");
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(device, image, &req);
        VkImportMemoryFdInfoKHR import{VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR};
        import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
        import.fd = importFd;
        VkExportMemoryAllocateInfo exportInfo{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
        exportInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.image = image;
        dedicated.pNext = importFd >= 0 ? (void *)&import : exportMemory ? (void *)&exportInfo : nullptr;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.pNext = &dedicated;
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkResult result = vkAllocateMemory(device, &ai, nullptr, &memory);
        if (result != VK_SUCCESS && importFd >= 0)
            close(importFd);
        vkcheck(result, "allocate image memory");
        vkcheck(vkBindImageMemory(device, image, memory, 0), "bind image memory");
    }
    void importImage(uint64_t handle, int fd, uint32_t w, uint32_t h, VkFormat format) {
        if (images.count(handle)) {
            close(fd);
            return;
        }
        if (format != VK_FORMAT_R8G8B8A8_UNORM && format != VK_FORMAT_R8G8B8A8_SRGB &&
            format != VK_FORMAT_B8G8R8A8_UNORM && format != VK_FORMAT_B8G8R8A8_SRGB) {
            close(fd);
            throw std::runtime_error("Unsupported SteamVR image format " + std::to_string(format));
        }
        Image image{};
        image.w = w;
        image.h = h;
        image.format = format;
        image.syncfd = dup(fd);
        static bool logged = false;
        if (!logged) {
            logged = true;
            std::fprintf(stderr, "VR source image FD kind: %s (producer write sync %s)\n", fdKind(fd).c_str(),
                         fdKind(fd).find("dmabuf") != std::string::npos ? "dma-buf fence" : "UNAVAILABLE");
        }
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = format;
        ci.extent = {w, h, 1};
        ci.mipLevels = 1;
        ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                   VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        try {
            allocateImage(image.image, image.memory, ci, fd);
            images.emplace(handle, image);
        } catch (...) {
            if (image.image)
                vkDestroyImage(device, image.image, nullptr);
            if (image.memory)
                vkFreeMemory(device, image.memory, nullptr);
            if (image.syncfd >= 0)
                close(image.syncfd);
            throw;
        }
    }
    void erase(uint64_t handle) {
        auto it = images.find(handle);
        if (it == images.end())
            return;
        auto &im = it->second;
        vkDeviceWaitIdle(device);
        vkDestroyImage(device, im.image, nullptr);
        vkFreeMemory(device, im.memory, nullptr);
        if (im.syncfd >= 0)
            close(im.syncfd);
        images.erase(it);
    }
    void resetTarget() {
        if (mapped) {
            vkUnmapMemory(device, bufferMemory);
            mapped = nullptr;
        }
        if (buffer)
            vkDestroyBuffer(device, buffer, nullptr);
        if (bufferMemory)
            vkFreeMemory(device, bufferMemory, nullptr);
        if (target)
            vkDestroyImage(device, target, nullptr);
        if (targetMemory)
            vkFreeMemory(device, targetMemory, nullptr);
        buffer = {};
        bufferMemory = {};
        target = {};
        targetMemory = {};
        width = height = 0;
    }
    void prepare(uint32_t w, uint32_t h, bool srgb) {
        if (width == w && height == h && targetSrgb == srgb)
            return;
        vkcheck(vkDeviceWaitIdle(device), "wait GPU before resizing");
        resetTarget();
        width = w;
        height = h;
        targetSrgb = srgb;
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        ci.extent = {w, h, 1};
        ci.mipLevels = 1;
        ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        allocateImage(target, targetMemory, ci);
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = uint64_t(w) * h * 4;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        vkcheck(vkCreateBuffer(device, &bi, nullptr, &buffer), "create readback buffer");
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(device, buffer, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = readbackMemory(req.memoryTypeBits);
        readbackMemoryType = ai.memoryTypeIndex;
        VkPhysicalDeviceMemoryProperties properties;
        vkGetPhysicalDeviceMemoryProperties(physical, &properties);
        readbackMemoryFlags = properties.memoryTypes[ai.memoryTypeIndex].propertyFlags;
        vkcheck(vkAllocateMemory(device, &ai, nullptr, &bufferMemory), "allocate readback buffer");
        vkcheck(vkBindBufferMemory(device, buffer, bufferMemory, 0), "bind readback buffer");
        vkcheck(vkMapMemory(device, bufferMemory, 0, VK_WHOLE_SIZE, 0, &mapped), "map readback buffer");
    }
    static inline uint64_t writerTimeouts = 0, writerWaits = 0;
    static std::string fdKind(int fd) {
        char link[128]{};
        std::string proc = "/proc/self/fd/" + std::to_string(fd);
        ssize_t count = readlink(proc.c_str(), link, sizeof(link) - 1);
        return count > 0 ? std::string(link, size_t(count)) : "unknown";
    }
    // Waits for the producer's pending GPU writes (implicit dma-buf fences, as ALVR does).
    // A timeout is counted and the frame proceeds: one slow frame must not end VR video.
    static bool waitWriter(int fd) {
#ifdef DMA_BUF_IOCTL_EXPORT_SYNC_FILE
        if (fdKind(fd).find("dmabuf") == std::string::npos)
            return true;
        dma_buf_export_sync_file sync{};
        sync.flags = DMA_BUF_SYNC_READ;
        sync.fd = -1;
        if (ioctl(fd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &sync) == 0) {
            writerWaits++;
            pollfd p{sync.fd, POLLIN, 0};
            int r = poll(&p, 1, 20);
            close(sync.fd);
            if (r <= 0) {
                writerTimeouts++;
                return false;
            }
        }
#endif
        // NVIDIA opaque memory handles are not dma-buf ioctl targets.
        // Producer texture slots remain leased until helper GPU completion.
        return true;
    }
    std::vector<uint8_t> read(uint64_t handles[2], const float bounds[2][4], uint32_t eyeW, uint32_t eyeH) {
        if (eyeW < 64 || eyeW > 4096 || eyeH < 64 || eyeH > 4096)
            throw std::runtime_error("Invalid stereo dimensions");
        for (int e = 0; e < 2; e++) {
            for (int i = 0; i < 4; i++)
                if (!std::isfinite(bounds[e][i]) || bounds[e][i] < 0 || bounds[e][i] > 1)
                    throw std::runtime_error("Invalid SteamVR texture bounds");
            if (bounds[e][0] == bounds[e][2] || bounds[e][1] == bounds[e][3])
                throw std::runtime_error("Empty SteamVR texture bounds");
        }
        Image *eye[2] = {&images.at(handles[0]), &images.at(handles[1])};
        for (auto im : eye)
            waitWriter(im->syncfd);
        bool srgb = eye[0]->format == VK_FORMAT_R8G8B8A8_SRGB || eye[0]->format == VK_FORMAT_B8G8R8A8_SRGB;
        prepare(eyeW * 2, eyeH, srgb);
        vkcheck(vkResetCommandBuffer(command, 0), "reset command");
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkcheck(vkBeginCommandBuffer(command, &begin), "begin command");
        VkImageMemoryBarrier targetBarrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        targetBarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        targetBarrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        targetBarrier.srcQueueFamilyIndex = targetBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        targetBarrier.image = target;
        targetBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        targetBarrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &targetBarrier);
        for (int e = 0; e < 2; e++) {
            // Imported SteamVR images stay in GENERAL. The helper must not
            // mutate the producer's image layout or queue ownership metadata.
            auto &im = *eye[e];
            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            blit.dstSubresource = blit.srcSubresource;
            blit.srcOffsets[0] = {int32_t(std::clamp(bounds[e][0], 0.f, 1.f) * im.w),
                                  int32_t(std::clamp(bounds[e][1], 0.f, 1.f) * im.h), 0};
            blit.srcOffsets[1] = {int32_t(std::clamp(bounds[e][2], 0.f, 1.f) * im.w),
                                  int32_t(std::clamp(bounds[e][3], 0.f, 1.f) * im.h), 1};
            blit.dstOffsets[0] = {int32_t(e * eyeW), 0, 0};
            blit.dstOffsets[1] = {int32_t((e + 1) * eyeW), int32_t(eyeH), 1};
            vkCmdBlitImage(command, im.image, VK_IMAGE_LAYOUT_GENERAL, target,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
        }
        targetBarrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        targetBarrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        targetBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        targetBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &targetBarrier);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {width, height, 1};
        vkCmdCopyImageToBuffer(command, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy);
        VkBufferMemoryBarrier bb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        bb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        bb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        bb.srcQueueFamilyIndex = bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bb.buffer = buffer;
        bb.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0,
                             nullptr, 1, &bb, 0, nullptr);
        vkcheck(vkEndCommandBuffer(command), "end command");
        vkcheck(vkResetFences(device, 1, &fence), "reset fence");
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &command;
        auto gpuStart = std::chrono::steady_clock::now();
        vkcheck(vkQueueSubmit(queue, 1, &si, fence), "submit GPU readback");
        vkcheck(vkWaitForFences(device, 1, &fence, VK_TRUE, 1000000000ull), "wait GPU readback");
        if (!(readbackMemoryFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
            VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
            range.memory = bufferMemory;
            range.size = VK_WHOLE_SIZE;
            vkcheck(vkInvalidateMappedMemoryRanges(device, 1, &range), "invalidate readback memory");
        }
        auto copyStart = std::chrono::steady_clock::now();
        lastGpuMs = std::chrono::duration<double, std::milli>(copyStart - gpuStart).count();
        auto bytes = size_t(width) * height * 4;
        std::vector<uint8_t> pixels(bytes);
        std::memcpy(pixels.data(), mapped, bytes);
        lastCopyMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - copyStart).count();
        return pixels;
    }
    void cleanup() {
        if (device) {
            vkDeviceWaitIdle(device);
            for (auto &[h, im] : images) {
                vkDestroyImage(device, im.image, nullptr);
                vkFreeMemory(device, im.memory, nullptr);
                if (im.syncfd >= 0)
                    close(im.syncfd);
            }
            images.clear();
            resetTarget();
            if (fence)
                vkDestroyFence(device, fence, nullptr);
            if (pool)
                vkDestroyCommandPool(device, pool, nullptr);
            vkDestroyDevice(device, nullptr);
            device = {};
        }
        if (instance) {
            vkDestroyInstance(instance, nullptr);
            instance = {};
        }
    }
};
