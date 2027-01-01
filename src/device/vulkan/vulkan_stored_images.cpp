// Images from the stored mip levels of their GPU copies (gpu_file.h), at the
// levels the texture plan chose (uploadImages).
#include "vulkan_device_impl.h"

#include <tbb/parallel_for.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace prism::device {

// Staging per upload batch.
uint64_t UploadBatchBytes()
{
    const char* value = std::getenv("PRISM_GPU_STREAMING_BATCH_MIB");
    return uint64_t(value && *value ? std::max(1ll, std::atoll(value)) : 256ll) << 20;
}

uint64_t VulkanDevice::Impl::deviceLocalUsage() const
{
    if (!memoryBudget) return 0;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    properties.pNext = &budget;
    vkGetPhysicalDeviceMemoryProperties2(physical, &properties);
    uint64_t usage = 0;
    for (uint32_t h = 0; h < properties.memoryProperties.memoryHeapCount; ++h)
        if (properties.memoryProperties.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            usage += budget.heapUsage[h];
    return usage;
}

bool VulkanDevice::Impl::createStoredImages(std::vector<LevelJob> const& jobs, VkCommandPool pool, VkFence fence,
                                              std::vector<Image>* images, uint64_t* bytes, std::string* error)
{
    images->assign(jobs.size(), Image{});
    std::vector<Buffer> staging(jobs.size());
    std::vector<std::vector<VkDeviceSize>> offsets(jobs.size());
    std::vector<std::string> errors(jobs.size());
    std::atomic<bool> ok{true};
    std::atomic<uint64_t> staged{0};
    // Each job's levels decoded straight into a host-cached staging buffer
    // (zstd reads what it decoded back), converted only when the storage
    // differs.
    tbb::parallel_for(size_t(0), jobs.size(), [&](size_t j) {
        GpuCopy const& copy = *jobs[j].copy;
        gpu_texture::Header const& h = copy.header;
        const uint32_t first = jobs[j].finest, count = h.levelCount - first;
        const bool direct = SameStorage(h.component, copy.storage) && (h.channels != 3);
        const size_t size = ConvertedBytes(h, copy.storage, first, count);
        if (!createBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &staging[j], true, true)) {
            errors[j] = "cannot allocate a texture staging buffer";
            ok = false;
            return;
        }
        auto* mapped = static_cast<uint8_t*>(staging[j].mapped);
        if (direct) {
            if (!gpu_texture::ReadLevels(copy.path, h, first, count, mapped, &errors[j])) {
                ok = false;
                return;
            }
            for (uint32_t l = first; l < first + count; ++l)
                offsets[j].push_back(VkDeviceSize(h.levels[l].offset - h.levels[first].offset));
        } else {
            Bytes raw(size_t(gpu_texture::LevelRangeBytes(h, first, count)));
            if (!gpu_texture::ReadLevels(copy.path, h, first, count, raw.data.get(), &errors[j])) {
                ok = false;
                return;
            }
            ConvertLevels(h, copy.storage, first, count, raw.data.get(), mapped, &offsets[j]);
        }
        staged += size;
    });
    const VkPipelineStageFlags shaderStages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
        (rayTracing.pipeline ? VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR : 0);
    VkCommandBuffer commands = VK_NULL_HANDLE;
    if (ok) {
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = pool;
        info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        info.commandBufferCount = 1;
        ok = vkAllocateCommandBuffers(device, &info, &commands) == VK_SUCCESS;
        if (!ok) errors.push_back("cannot allocate a command buffer");
    }
    if (ok) {
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(commands, &begin);
        for (size_t j = 0; j < jobs.size() && ok; ++j) {
            GpuCopy const& copy = *jobs[j].copy;
            gpu_texture::Header const& h = copy.header;
            const uint32_t first = jobs[j].finest, levels = h.levelCount - first;
            const int stored = h.channels == 3 ? 4 : int(h.channels);
            Image& image = (*images)[j];
            VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            imageInfo.imageType = VK_IMAGE_TYPE_2D;
            imageInfo.format = StorageFormat(copy.storage, stored);
            imageInfo.extent = {h.levels[first].width, h.levels[first].height, 1};
            imageInfo.mipLevels = levels;
            imageInfo.arrayLayers = 1;
            imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
            imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            imageInfo.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            if (vkCreateImage(device, &imageInfo, nullptr, &image.image) != VK_SUCCESS) {
                errors.push_back("cannot create a streamed image");
                ok = false;
                break;
            }
            VkMemoryRequirements requirements;
            vkGetImageMemoryRequirements(device, image.image, &requirements);
            VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (allocation.memoryTypeIndex == ~0u || allocateMemory(allocation, &image.memory) != VK_SUCCESS) {
                errors.push_back(allocations.takeRefused() ? allocations.limitError()
                                                           : std::string("cannot allocate a streamed image"));
                ok = false;
                break;
            }
            vkBindImageMemory(device, image.image, image.memory, 0);
            image.bytes = requirements.size;
            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.srcAccessMask = 0;
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image.image;
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
            vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                                 nullptr, 0, nullptr, 1, &barrier);
            std::vector<VkBufferImageCopy> regions(levels);
            for (uint32_t l = 0; l < levels; ++l) {
                regions[l] = {};
                regions[l].bufferOffset = offsets[j][l];
                regions[l].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1};
                regions[l].imageExtent = {h.levels[first + l].width, h.levels[first + l].height, 1};
            }
            vkCmdCopyBufferToImage(commands, staging[j].buffer, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                   levels, regions.data());
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, shaderStages, 0, 0, nullptr, 0, nullptr, 1,
                                 &barrier);
            VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            viewInfo.image = image.image;
            viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            viewInfo.format = imageInfo.format;
            viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
            if (vkCreateImageView(device, &viewInfo, nullptr, &image.view) != VK_SUCCESS) {
                errors.push_back("cannot create a streamed image view");
                ok = false;
            }
        }
        vkEndCommandBuffer(commands);
        if (std::string unavailable; ok && unusable(&unavailable)) {
            errors.push_back(unavailable);
            ok = false;
        }
        VkResult result = VK_SUCCESS;
        if (ok) {
            VkSubmitInfo submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submitInfo.commandBufferCount = 1;
            submitInfo.pCommandBuffers = &commands;
            vkResetFences(device, 1, &fence);
            {
                std::lock_guard lock(queueMutex);
                result = noteResult(vkQueueSubmit(queue, 1, &submitInfo, fence));
            }
            if (result == VK_SUCCESS) result = waitFence(fence);
            if (result != VK_SUCCESS) {
                errors.push_back(submissionError(result));
                ok = false;
            }
        }
        // What a copy the GPU may still run uses stays.
        if (result == VK_TIMEOUT) {
            if (error) *error = submissionError(result);
            return false;
        }
        vkFreeCommandBuffers(device, pool, 1, &commands);
    }
    for (auto& buffer : staging) destroyBuffer(buffer);
    if (!ok) {
        for (auto& image : *images) destroyImage(image);
        if (error)
            for (auto const& e : errors)
                if (!e.empty()) { *error = e; break; }
        return false;
    }
    if (bytes) *bytes = staged.load();
    return true;
}

TextureStreamingStats VulkanDevice::Impl::streamingStats()
{
    std::lock_guard lock(textureStatsMutex);
    TextureStreamingStats stats = textureStats;
    stats.deviceBytes = deviceLocalUsage();
    return stats;
}

} // namespace prism::device
