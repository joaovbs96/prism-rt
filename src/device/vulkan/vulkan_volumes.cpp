// Volumes on the Vulkan device: the volume buffer (gpu_volumes.h) and
// dispatches cut into short submissions.
#include "vulkan_device_impl.h"

#include "scene/volume_grid.h"
#include "shared/gpu_volumes.h"

#include <cstring>
#include <format>
#include <iostream>

namespace prism::device {

void VulkanDevice::Impl::releaseVolumes()
{
    destroyBuffer(volumeBuffer);
    destroyBuffer(volumeCounters);
    volumeLayout = {};
    volumeRanges.reset();
}

bool VulkanDevice::Impl::copyToVolumes(uint64_t offset, const uint32_t* words, uint64_t count, std::string* error)
{
    // In slices: grids can take gigabytes, the staging memory does not.
    constexpr uint64_t kSlice = uint64_t(16) << 20;
    Buffer staging;
    if (!createBuffer(std::min(count, kSlice) * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &staging, true)) {
        if (error) *error = "cannot allocate the staging memory of the volume grids";
        return false;
    }
    bool ok = true;
    for (uint64_t done = 0; ok && done < count; done += kSlice) {
        const uint64_t n = std::min(kSlice, count - done);
        std::memcpy(staging.mapped, words + done, size_t(n) * 4);
        VkCommandBuffer commands = beginCommands();
        const VkBufferCopy region{0, (offset + done) * 4, n * 4};
        vkCmdCopyBuffer(commands, staging.buffer, volumeBuffer.buffer, 1, &region);
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1,
                             &barrier, 0, nullptr, 0, nullptr);
        ok = submit(commands, error);
    }
    if (ok || !hung.load()) destroyBuffer(staging);
    return ok;
}

bool VulkanDevice::Impl::uploadVolumes(uint64_t others, std::string* error)
{
    if (!data->volumes) {
        releaseVolumes();
        return true;
    }
    gpu::VolumeLayout layout = gpu::PlanVolumes(*data->volumes);
    const bool kept = volumeBuffer.buffer && gpu::SameVolumeGrids(volumeLayout, layout);
    volumeRanges.reset();
    if (!kept) {
        releaseVolumes();
        // Never in host memory: walks over the bus could run into the
        // driver's time-out.
        std::string reason;
        (void)makeRoom([&] {
            uint64_t free = UINT64_MAX;
            (void)freeDeviceMemory(&free);
            reason = gpu::VolumeMemoryError(layout.bytes(), maxBufferBytes, free, others);
            return reason.empty();
        });
        if (reason.empty() &&
            (!createBuffer(layout.bytes(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                               VK_BUFFER_USAGE_TRANSFER_DST_BIT, &volumeBuffer, false) ||
             !createBuffer(kVolumeHeaderWords * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &volumeCounters, true, true)))
            reason = std::format("cannot allocate {} of GPU memory for the scene's volume grids",
                                 gpu::MemorySize(layout.bytes()));
        if (!reason.empty()) {
            if (error) *error = reason;
            releaseVolumes();
            return false;
        }
    }
    const std::vector<uint32_t> header = gpu::VolumeHeader(*data->volumes, layout, data->maxVolumeDepth);
    bool ok = copyToVolumes(0, header.data(), header.size(), error);
    auto copyFloats = [&](uint64_t offset, std::vector<float> const& values) {
        return copyToVolumes(offset, reinterpret_cast<const uint32_t*>(values.data()), values.size(), error);
    };
    if (!kept) {
        for (auto const& placed : layout.grids)
            ok = ok && copyToVolumes(placed.words, placed.grid->words.data(), placed.grid->words.size(), error) &&
                copyFloats(placed.majorants, placed.grid->majorant);
        for (auto const& placed : layout.tables)
            ok = ok && copyFloats(placed.values, placed.table->values) &&
                copyFloats(placed.majorants, placed.table->majorant);
    }
    if (!ok) {
        if (!hung.load()) releaseVolumes();
        return false;
    }
    if (gpu::GpuVerbose())
        std::cerr << std::format("PrismRT Vulkan: {} volumes, {} grids ({}{})\n", data->volumes->volumes.size(),
                                 layout.grids.size(), gpu::MemorySize(layout.bytes()), kept ? ", kept" : "");
    volumeLayout = std::move(layout);
    return true;
}

bool VulkanDevice::Impl::dispatchVolumes(GpuFrame const& work, uint32_t threads, double* gpuSeconds,
                                         std::string* error, std::function<bool()> const& stop)
{
    GpuFrame frame = work;
    frame.work.w &= 0x7fffffffu; // no persistent threads: a range is its own threads
    // Another view may cost far more per thread.
    if (std::memcmp(frame.inverseProjection, volumeView.inverseProjection, sizeof(frame.inverseProjection)) != 0 ||
        std::memcmp(frame.cameraToWorld, volumeView.cameraToWorld, sizeof(frame.cameraToWorld)) != 0 ||
        std::memcmp(&frame.size, &volumeView.size, sizeof(frame.size)) != 0 || frame.work.z != volumeView.work.z)
        volumeRanges.reset();
    else if (frame.counts.z != volumeView.counts.z) // another sample index
        volumeRanges.nextPass();
    volumeView = frame;
    auto const* counters = static_cast<const uint32_t*>(volumeCounters.mapped);
    uint32_t submissions = 0, most = 0;
    uint64_t lookups = 0;
    double longest = 0.0;
    bool keepFeedback = false;
    {
        std::lock_guard lock(streaming.mutex);
        keepFeedback = streaming.keepFeedback;
    }
    for (ThreadRange range; range.first < threads; range.first = range.end) {
        if (range.first > 0 && stop()) return false;
        const uint32_t size = std::min(volumeRanges.next(), threads - range.first);
        range.end = range.first + size;
        {
            // The ranges are one dispatch for the streamed textures: its feedback is copied after the last.
            std::lock_guard lock(streaming.mutex);
            streaming.keepFeedback = streaming.active && (range.end < threads || keepFeedback);
        }
        double seconds = 0.0;
        const auto start = Clock::now();
        if (!run(frame, threads, nullptr, 0, &seconds, error, &range)) return false;
        if (gpuSeconds) *gpuSeconds += seconds;
        if (!(seconds > 0.0)) seconds = SecondsSince(start);
        volumeRanges.note(size, seconds);
        ++submissions;
        most = std::max(most, size);
        lookups += counters[kVolumeWordLookups];
        longest = std::max(longest, seconds);
    }
    volumeRanges.endDispatch();
    if (gpu::GpuVerbose())
        std::cerr << std::format("PrismRT Vulkan: {} threads through volumes in {} submissions of at most {}, "
                                 "{} lookups, the longest {:.1f} ms\n", threads, submissions, most, lookups,
                                 longest * 1e3);
    // The counters since the upload, for the session's warnings.
    data->volumes->stepCaps = counters[kVolumeWordStepCaps];
    data->volumes->majorantMisses = counters[kVolumeWordMajorantMisses];
    data->volumes->eventCaps = counters[kVolumeWordEventCaps];
    return true;
}

} // namespace prism::device
