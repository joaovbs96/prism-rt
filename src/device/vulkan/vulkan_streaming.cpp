// Vulkan texture streaming (texture_streaming.h): residency feedback, the
// streaming thread and the images it creates.
#include "vulkan_device_impl.h"

#include "core/exit_guard.h"
#include "core/load_profile.h"

#include <tbb/parallel_for.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <iostream>
#include <optional>
#include "core/numeric_locale.h"

namespace prism::device {

namespace {

uint32_t StreamingSetting(const char* name, uint32_t fallback, uint32_t minimum = 0)
{
    const char* value = std::getenv(name);
    if (!value || !*value) return fallback;
    return uint32_t(std::max<long long>(minimum, std::atoll(value)));
}

// Progressive rendering restarts an accumulation at most once, and only
// before this many samples; later residency changes sharpen it in place.
uint32_t StreamingRestartSamples() { return StreamingSetting("PRISM_GPU_STREAMING_RESTART_SAMPLES", 16); }

} // namespace

// The always resident tail: levels at most this many texels on a side.
uint32_t StreamingTailSize() { return StreamingSetting("PRISM_GPU_STREAMING_TAIL", 128, 1); }
// One pixel of each block of this size records its lookups (1 while settling).
uint32_t StreamingFeedbackStride() { return StreamingSetting("PRISM_GPU_STREAMING_FEEDBACK_STRIDE", 4, 1); }
// Levels finer than the estimated level of detail a request adds, in 1/16
// (implementations approximate the LOD; Vulkan allows sqrt(2) in scale).
uint32_t StreamingLodMargin()
{
    prism::ScopedCNumericLocale numericLocale;
    const char* value = std::getenv("PRISM_GPU_STREAMING_LOD_MARGIN");
    return uint32_t(std::lround(std::clamp(value && *value ? std::atof(value) : 0.5, 0.0, 15.0) * 16.0));
}
// The fraction of an image's throughput-weighted lookups its request may
// leave out (texture_streaming.h); 0 serves every lookup.
double StreamingThreshold()
{
    prism::ScopedCNumericLocale numericLocale;
    const char* value = std::getenv("PRISM_GPU_STREAMING_THRESHOLD");
    return value && *value ? std::max(0.0, std::atof(value)) : 0.001;
}
// Staging per upload batch of the streaming thread.
uint64_t StreamingBatchBytes() { return uint64_t(StreamingSetting("PRISM_GPU_STREAMING_BATCH_MIB", 256, 1)) << 20; }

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

bool VulkanDevice::Impl::createStreamedImages(std::vector<StreamJob> const& jobs, VkCommandPool pool, VkFence fence,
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

void VulkanDevice::Impl::streamLoop()
{
    prism::progress::Bind progressBinding(progressModel);
    prism::logging::Bind logBinding(logger);
    Streaming& s = streaming;
    std::vector<uint32_t> histograms;
    std::vector<uint8_t> failed;
    for (;;) {
        // The exit of a host waits for a round, and none begins after it (core/exit_guard.h).
        std::optional<exit_guard::Work> work;
        std::vector<StreamJob> jobs;
        std::vector<size_t> indices;
        {
            std::unique_lock lock(s.mutex);
            auto filled = [&] {
                for (int k = 0; k < Streaming::kReadbacks; ++k)
                    if (s.readbackState[k] == 2) return true;
                return false;
            };
            s.changed.wait(lock, [&] { return s.stop || (!s.paused && (filled() || s.replan)); });
            work.emplace(exit_guard::Hosted());
            if (s.stop || exit_guard::HostExiting()) return;
            const size_t n = s.sources.size();
            if (failed.size() != n) failed.assign(n, 0);
            // Feedback of the current accumulation; older rounds asked for another view.
            for (int k = 0; k < Streaming::kReadbacks; ++k) {
                if (s.readbackState[k] != 2) continue;
                if (s.readbackAccumulation[k] == s.accumulation && n) {
                    auto const* data = static_cast<uint32_t const*>(s.readback[k].mapped);
                    histograms.resize(n * gpu::kFeedbackLevels);
                    for (size_t p = 0; p < n; ++p)
                        std::memcpy(histograms.data() + p * gpu::kFeedbackLevels,
                                    data + size_t(s.sources[p].image) * gpu::kFeedbackLevels,
                                    gpu::kFeedbackLevels * sizeof(uint32_t));
                    const bool finer = s.planner.addFeedback(histograms.data(), n);
                    ++s.feedbackRounds;
                    if (finer) {
                        s.roundsSinceFiner = 0;
                        s.replan = true;
                    } else {
                        ++s.roundsSinceFiner;
                    }
                }
                s.readbackState[k] = 0;
            }
            if (!s.replan || s.frozen) continue;
            s.replan = false;
            s.lastPlan = s.planner.plan(s.fullFeedback); // settling: from the requests alone (deterministic)
            // Evictions first (they free memory), then promotions, smallest first.
            std::vector<std::pair<uint64_t, size_t>> promotions, demotions;
            uint32_t pending = 0;
            for (size_t p = 0; p < n; ++p) {
                const uint32_t target = s.lastPlan[p], resident = s.planner.resident(p);
                if (target == resident || failed[p]) continue;
                if (target < resident) ++pending;
                if (s.inFlight[p] != gpu::kNoRequest) continue;
                const uint64_t bytes = gpu::StreamedBytes(s.planner.image(p), target);
                (target < resident ? promotions : demotions).push_back({bytes, p});
            }
            s.lastPending = pending;
            std::sort(promotions.begin(), promotions.end());
            demotions.insert(demotions.end(), promotions.begin(), promotions.end());
            uint64_t batch = 0;
            for (auto const& [bytes, p] : demotions) {
                if (!jobs.empty() && batch + bytes > StreamingBatchBytes()) break;
                batch += bytes;
                s.inFlight[p] = s.lastPlan[p];
                jobs.push_back({&s.sources[p].copy, s.lastPlan[p]});
                indices.push_back(p);
            }
            if (pending == 0) {
                // Report what the budget keeps below the requested resolution, once per count.
                const auto stats = s.planner.stats(s.lastPlan);
                if (stats.belowRequested && !s.reportedBelow) {
                    std::cerr << std::format("PrismRT Vulkan: {} of {} streamed textures below the requested "
                                             "resolution to fit GPU memory (prism:materials:gpuTextureBudgetMiB)\n",
                                             stats.belowRequested, stats.requested);
                    s.reportedBelow = true;
                }
            }
            if (jobs.empty()) continue;
            s.busy = true;
        }
        std::vector<Image> images;
        uint64_t bytes = 0;
        std::string error;
        const auto start = Clock::now();
        const bool ok = createStreamedImages(jobs, s.pool, s.fence, &images, &bytes, &error);
        {
            std::lock_guard lock(s.mutex);
            s.busy = false;
            if (ok && !s.paused) {
                for (size_t j = 0; j < jobs.size(); ++j) s.ready.push_back({indices[j], images[j], jobs[j].finest});
                s.uploads += jobs.size();
                s.uploadedBytes += bytes;
                if (gpu::GpuVerbose())
                    std::cerr << std::format("PrismRT Vulkan: streamed {} image{} ({:.1f} MiB) in {:.1f} ms\n",
                                             jobs.size(), jobs.size() == 1 ? "" : "s", double(bytes) / 1048576.0,
                                             SecondsSince(start) * 1e3);
            } else {
                for (auto& image : images) destroyImage(image);
                for (size_t p : indices) {
                    s.inFlight[p] = gpu::kNoRequest;
                    if (!ok && p < failed.size()) failed[p] = 1;
                }
                if (!ok) std::cerr << "PrismRT Vulkan: texture streaming failed: " << error << '\n';
            }
            s.replan = true;
        }
        s.changed.notify_all();
    }
}

void VulkanDevice::Impl::pauseStreaming()
{
    std::unique_lock lock(streaming.mutex);
    streaming.paused = true;
    streaming.active = false;
    streaming.changed.wait(lock, [&] { return !streaming.busy; });
    for (auto& ready : streaming.ready) destroyImage(ready.image);
    streaming.ready.clear();
    for (int k = 0; k < Streaming::kReadbacks; ++k) streaming.readbackState[k] = 0;
}

void VulkanDevice::Impl::resumeStreaming()
{
    {
        std::lock_guard lock(streaming.mutex);
        streaming.paused = false;
        streaming.replan = true;
    }
    streaming.changed.notify_all();
}

void VulkanDevice::Impl::applyStreaming(bool newAccumulation)
{
    Streaming& s = streaming;
    if (!s.active || !descriptorSet) return;
    std::vector<StreamReady> ready;
    {
        std::lock_guard lock(s.mutex);
        if (s.ready.empty()) return;
        // A settled (offline) accumulation keeps its residency.
        if (!newAccumulation && s.frozen) return;
        ready.swap(s.ready);
    }
    auto* records = static_cast<GpuImage*>(buffers[kSlotImages].mapped);
    std::vector<VkDescriptorImageInfo> infos(ready.size());
    std::vector<VkWriteDescriptorSet> writes(ready.size());
    std::vector<Image> retired;
    for (size_t r = 0; r < ready.size(); ++r) {
        StreamReady& item = ready[r];
        StreamSource const& source = s.sources[item.index];
        auto cached = imageCache.find(source.resource);
        if (cached != imageCache.end()) {
            retired.push_back(cached->second.image);
            cached->second.image = item.image;
            cached->second.streamedLevel = int(item.finest);
        }
        imageViews[source.image] = item.image.view;
        uint4& info = records[source.image].info;
        info.w = gpu::LoadedSize(info.x, info.y, item.finest);
        infos[r] = {VK_NULL_HANDLE, item.image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet& write = writes[r];
        write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = descriptorSet;
        write.dstBinding = kImageBinding;
        write.dstArrayElement = uint32_t(source.image);
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        write.pImageInfo = &infos[r];
    }
    // No submission of the render thread is pending (dispatches wait for
    // theirs), and streaming submissions never use these images: the
    // descriptors change, then the replaced images go.
    vkUpdateDescriptorSets(device, uint32_t(writes.size()), writes.data(), 0, nullptr);
    for (Image& image : retired) destroyImage(image);
    uint64_t imageBytes = 0;
    for (auto const& [key, cached] : imageCache) imageBytes += cached.image.bytes;
    s.imageBytes = imageBytes;
    {
        std::lock_guard lock(s.mutex);
        for (StreamReady const& item : ready) {
            const uint32_t old = s.planner.resident(item.index);
            const uint32_t request = s.planner.request(item.index);
            s.planner.setResident(item.index, item.finest);
            s.inFlight[item.index] = gpu::kNoRequest;
            if (item.finest < old && request != gpu::kNoRequest && request < old) s.upgraded = true;
        }
        s.settleChanged = true;
        s.replan = true;
    }
    s.changed.notify_all();
}

bool VulkanDevice::Impl::createFeedbackBuffers(uint32_t images, std::string* error)
{
    Streaming& s = streaming;
    destroyBuffer(buffers[kSlotTextureFeedback]);
    for (auto& readback : s.readback) destroyBuffer(readback);
    const VkDeviceSize bytes = VkDeviceSize(images) * gpu::kFeedbackLevels * 4;
    if (!createBuffer(std::max<VkDeviceSize>(16, bytes),
                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                          VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                      &buffers[kSlotTextureFeedback], false)) {
        if (error) *error = "cannot allocate the texture feedback buffer";
        return false;
    }
    s.feedbackImages = images;
    if (!images) return true;
    for (auto& readback : s.readback)
        if (!createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &readback, true, true)) {
            if (error) *error = "cannot allocate texture feedback readbacks";
            return false;
        }
    VkCommandBuffer commands = beginCommands();
    vkCmdFillBuffer(commands, buffers[kSlotTextureFeedback].buffer, 0, bytes, 0u);
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                             (rayTracing.pipeline ? VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR : 0),
                         0, 1, &barrier, 0, nullptr, 0, nullptr);
    return submit(commands, error);
}

void VulkanDevice::Impl::beginWork(uint32_t mode, int sample)
{
    Streaming& s = streaming;
    if (!s.active) return;
    {
        // Left by work that a stop or an error ended between its parts.
        std::lock_guard lock(s.mutex);
        s.keepFeedback = s.continues = false;
    }
    const bool preview = mode == kModePreview;
    const bool passes = mode == kModePass || mode == kModeImage;
    bool begins = preview || (passes && sample == 0);
    bool held = false;
    if (passes) {
        std::lock_guard lock(s.mutex);
        s.sample = sample;
        // A settle holds residency for the pass it settled for: the first
        // sample, or the sample a CPU preview handed over at (which then
        // continues the accumulation frozen, as one settled at its start).
        held = s.hold && sample == s.holdSample;
        begins = begins || held;
    }
    if (begins) {
        std::lock_guard lock(s.mutex);
        if (s.restartPending) {
            s.restartPending = false; // the same view again: its requests stay
        } else if (held) {
            s.hold = false;           // settled: this accumulation keeps residency
            s.frozen = true;
            s.restarts = 0;
        } else if (!(s.afterPreview && !preview)) {
            // A new view (a pass right after a preview shows the preview's);
            // a hold for another pass (a stop after the settle) is dropped.
            s.hold = false;
            ++s.accumulation;
            s.planner.beginAccumulation();
            s.restarts = 0;
            s.frozen = false;
            s.roundsSinceFiner = 0;
            s.reportedBelow = false;
            s.replan = true;
            s.resetFeedback = true;
        }
        s.afterPreview = preview;
        s.settleChanged = false;
    }
    if (begins) s.changed.notify_all();
    applyStreaming(begins);
    if (begins) {
        // Levels in place before the first sample are not upgrades of it.
        std::lock_guard lock(s.mutex);
        s.upgraded = false;
    }
}

bool VulkanDevice::Impl::accumulationOutdated()
{
    Streaming& s = streaming;
    if (!s.active) return false;
    applyStreaming(false);
    std::lock_guard lock(s.mutex);
    // One restart, early in the accumulation, once the residency the first
    // feedback asked for is in place; later changes sharpen it in place (the
    // samples before them washing out), never restart it.
    if (s.frozen || !s.upgraded || s.restarts >= 1 || s.sample >= int(StreamingRestartSamples())) return false;
    if (s.busy || !s.ready.empty() || s.replan || s.lastPending != 0 || s.roundsSinceFiner < 2) return false;
    ++s.restarts;
    ++s.restartsTotal;
    s.restartPending = true;
    s.upgraded = false;
    return true;
}

bool VulkanDevice::Impl::settleResidency()
{
    Streaming& s = streaming;
    if (!s.active) return false;
    const auto deadline = Clock::now() + std::chrono::seconds(StreamingSetting("PRISM_GPU_STREAMING_SETTLE_SECONDS", 300));
    for (;;) {
        applyStreaming(true);
        std::unique_lock lock(s.mutex);
        bool feedback = false;
        for (int k = 0; k < Streaming::kReadbacks; ++k) feedback = feedback || s.readbackState[k] != 0;
        if (!s.busy && s.ready.empty() && !s.replan && !feedback && s.lastPending == 0) break;
        if (exit_guard::HostExiting()) break; // the streaming worker has ended
        if (Clock::now() > deadline) {
            std::cerr << "PrismRT Vulkan: texture streaming did not settle in time "
                         "(PRISM_GPU_STREAMING_SETTLE_SECONDS); rendering with the levels resident now\n";
            break;
        }
        s.changed.wait_for(lock, std::chrono::milliseconds(5));
    }
    bool changed;
    {
        std::lock_guard lock(s.mutex);
        changed = s.settleChanged;
        s.settleChanged = false;
    }
    if (gpu::GpuVerbose()) {
        const TextureStreamingStats stats = streamingStats();
        std::cerr << std::format("PrismRT Vulkan: texture residency {}: {:.1f} MiB of {:.0f} MiB budget, {} of {} "
                                 "streamed textures requested, {} below requested; image memory {:.1f} MiB, "
                                 "device-local memory {:.1f} MiB\n",
                                 changed ? "changed" : "settled", double(stats.residentBytes) / 1048576.0,
                                 double(stats.budgetBytes) / 1048576.0, stats.requested, stats.images,
                                 stats.belowRequested, double(stats.imageBytes) / 1048576.0,
                                 double(stats.deviceBytes) / 1048576.0);
    }
    return changed;
}

TextureStreamingStats VulkanDevice::Impl::streamingStats()
{
    TextureStreamingStats stats;
    stats.deviceBytes = deviceLocalUsage();
    std::lock_guard lock(streaming.mutex);
    stats.active = streaming.active;
    stats.imageBytes = streaming.imageBytes.load();
    stats.uploads = streaming.uploads.load();
    stats.uploadedBytes = streaming.uploadedBytes.load();
    stats.feedbackRounds = streaming.feedbackRounds.load();
    stats.restarts = streaming.restartsTotal.load();
    if (!streaming.active) return stats;
    const auto planned = streaming.planner.stats(streaming.lastPlan);
    stats.budgetBytes = planned.budget;
    stats.residentBytes = planned.residentBytes;
    stats.images = planned.images;
    stats.requested = planned.requested;
    stats.pending = planned.pending;
    stats.belowRequested = planned.belowRequested;
    return stats;
}

} // namespace prism::device
