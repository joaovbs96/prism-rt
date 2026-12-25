// Vulkan dispatch: command buffers, fences and submissions, the cost
// profile, pass chunks and kernel runs.
#include "vulkan_device_impl.h"
#include "vulkan_cost_profile.h"

#include "shared/cost_profile.h"
#include "shared/gpu_volumes.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <iostream>

namespace prism::device {

// Threads of a persistent image dispatch (kernel.hlsl renderThreads): enough
// to fill this generation of GPUs several times over.
constexpr uint32_t kPersistentThreads = 1u << 17;

VkCommandBuffer VulkanDevice::Impl::beginCommands()
{
    VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    info.commandPool = commandPool;
    info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    info.commandBufferCount = 1;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(device, &info, &commands);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(commands, &begin);
    return commands;
}

void VulkanDevice::Impl::markLost()
{
    if (!lost.exchange(true)) std::cerr << "PrismRT Vulkan: " << vulkan::DeviceLostAdvice() << '\n';
}

VkResult VulkanDevice::Impl::noteResult(VkResult result)
{
    if (result == VK_ERROR_DEVICE_LOST) markLost();
    return result;
}

bool VulkanDevice::Impl::unusable(std::string* error) const
{
    if (hung.load()) {
        if (error) *error = vulkan::FenceTimeoutError();
        return true;
    }
    if (lost.load()) {
        if (error) *error = vulkan::DeviceLostError();
        return true;
    }
    return false;
}

VkResult VulkanDevice::Impl::waitFence(VkFence fence, bool kernel)
{
    const bool wasHung = hung.load();
    VkResult result = vkWaitForFences(device, 1, &fence, VK_TRUE, wasHung ? 0 : vulkan::FenceTimeoutNanoseconds());
    // Test hooks: the first kernel wait reports a timeout, or the n-th
    // (PRISM_GPU_SIMULATE_DEVICE_LOST=<n>, 1 the first) a lost device (after
    // the real wait, so no work is left running when the process ends).
    static std::atomic<bool> simulateTimeout = [] {
        const char* value = std::getenv("PRISM_GPU_SIMULATE_TIMEOUT");
        return value && std::string_view(value) == "1";
    }();
    static std::atomic<int> simulateLost = [] {
        const char* value = std::getenv("PRISM_GPU_SIMULATE_DEVICE_LOST");
        return value && *value ? std::max(0, std::atoi(value)) : 0;
    }();
    if (kernel && result == VK_SUCCESS && simulateTimeout.exchange(false)) result = VK_TIMEOUT;
    if (kernel && result == VK_SUCCESS && simulateLost.load() > 0 && simulateLost.fetch_sub(1) == 1)
        result = VK_ERROR_DEVICE_LOST;
    if (result == VK_TIMEOUT && !hung.exchange(true))
        std::cerr << "PrismRT Vulkan: " << vulkan::FenceTimeoutError() << '\n';
    return noteResult(result);
}

std::string VulkanDevice::Impl::submissionError(VkResult result)
{
    if (result == VK_TIMEOUT) return vulkan::FenceTimeoutError();
    return std::string("Vulkan submission failed: ") + ResultText(result);
}

bool VulkanDevice::Impl::submit(VkCommandBuffer commands, std::string* error, bool kernel)
{
    vkEndCommandBuffer(commands);
    if (unusable(error)) {
        vkFreeCommandBuffers(device, commandPool, 1, &commands);
        return false;
    }
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount = 1;
    info.pCommandBuffers = &commands;
    vkResetFences(device, 1, &fence);
    VkResult result;
    {
        std::lock_guard lock(queueMutex);
        result = noteResult(vkQueueSubmit(queue, 1, &info, fence));
    }
    if (result == VK_SUCCESS) result = waitFence(fence, kernel);
    // A command buffer the GPU may still run stays allocated.
    if (result != VK_TIMEOUT) vkFreeCommandBuffers(device, commandPool, 1, &commands);
    if (result != VK_SUCCESS) {
        if (error) *error = submissionError(result);
        return false;
    }
    return true;
}

bool VulkanDevice::Impl::bindCostBuffer(VkDeviceSize bytes, std::string* error)
{
    if (costBuffer.size < bytes || !costBuffer.buffer) {
        destroyBuffer(costBuffer);
        if (!createBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                     VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          &costBuffer, false)) {
            if (error) *error = std::format("cannot allocate the cost profile's {} bytes", bytes);
            return false;
        }
    }
    if (!descriptorSet) return true;
    VkDescriptorBufferInfo info{costBuffer.buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = descriptorSet;
    write.dstBinding = kCostProfileSlot;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &info;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    return true;
}

bool VulkanDevice::Impl::beginCostProfile(uint32_t pixels, std::string* error)
{
    if (!costProfile || !descriptorSet) return false;
    const VkDeviceSize bytes = VkDeviceSize(pixels) * kCostEntries * 4;
    // The descriptor and the buffer change only with nothing in flight.
    if (!drainChunks(error)) return false;
    {
        std::lock_guard lock(queueMutex);
        vkDeviceWaitIdle(device);
    }
    if (!bindCostBuffer(bytes, error)) return false;
    VkCommandBuffer commands = beginCommands();
    VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    before.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before,
                         0, nullptr, 0, nullptr);
    vkCmdFillBuffer(commands, costBuffer.buffer, 0, VK_WHOLE_SIZE, 0u);
    VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &after,
                         0, nullptr, 0, nullptr);
    return submit(commands, error);
}

bool VulkanDevice::Impl::endCostProfile(unsigned width, unsigned height, std::string* error)
{
    if (!costProfile || !costBuffer.buffer) return false;
    const VkDeviceSize bytes = VkDeviceSize(width) * height * kCostEntries * 4;
    if (bytes > costBuffer.size) {
        if (error) *error = "the cost profile was not set up for this image";
        return false;
    }
    if (!drainChunks(error)) return false;
    Buffer readback;
    if (!createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &readback, true, true)) {
        if (error) *error = std::format("cannot allocate the cost profile's {} byte readback", bytes);
        return false;
    }
    VkCommandBuffer commands = beginCommands();
    VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    before.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before,
                         0, nullptr, 0, nullptr);
    const VkBufferCopy region{0, 0, bytes};
    vkCmdCopyBuffer(commands, costBuffer.buffer, readback.buffer, 1, &region);
    VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &after, 0,
                         nullptr, 0, nullptr);
    bool ok = submit(commands, error);
    if (ok) {
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = readback.memory;
        range.size = VK_WHOLE_SIZE;
        vkInvalidateMappedMemoryRanges(device, 1, &range);
        const std::string summary = vulkan::WriteCostProfile(vulkan::CostProfilePath(), width, height,
                                                             static_cast<const uint32_t*>(readback.mapped), error);
        ok = !summary.empty();
        if (ok) std::cerr << "PrismRT Vulkan: cost profile " << summary << '\n';
    }
    destroyBuffer(readback);
    return ok;
}

bool VulkanDevice::Impl::dispatch(GpuFrame const& work, uint32_t threads, double* gpuSeconds, std::string* error,
                                  std::function<bool()> const& stop)
{
    if (threads == 0) return true;
    // The frame is written from the host: no queued chunk may still read it.
    if (!drainChunks(error)) return false;
    if (rendersVolumes()) return dispatchVolumes(work, threads, gpuSeconds, error, stop);
    return run(work, threads, nullptr, 0, gpuSeconds, error);
}

bool VulkanDevice::Impl::beginChunks(size_t entries, std::string* error)
{
    // Leftovers of a pass that ended early (an exception in a callback).
    while (!chunks.empty()) {
        finishChunk(chunks.front());
        chunks.pop_front();
    }
    const VkDeviceSize bytes = std::max<VkDeviceSize>(16, VkDeviceSize(entries) * 4);
    if (passList.size < bytes) {
        destroyBuffer(passList);
        if (!createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &passList, true)) {
            if (error)
                *error = std::format("out of device memory: cannot allocate the pass pixel list of {} bytes", bytes);
            return false;
        }
    }
    // Every chunk's list fits.
    renderBuffer(kSlotPixels, size_t(bytes));
    return true;
}

bool VulkanDevice::Impl::submitChunk(GpuFrame const& work, uint32_t threads, size_t offset, std::string* error)
{
    Chunk chunk;
    if (!run(work, threads, &chunk, offset, nullptr, error)) return false;
    chunks.push_back(std::move(chunk));
    return true;
}

void VulkanDevice::Impl::finishChunk(Chunk& chunk)
{
    if (chunk.done) return;
    chunk.done = true;
    const VkResult result = waitFence(chunk.fence, true);
    if (result != VK_SUCCESS) {
        chunk.ok = false;
        chunk.error = submissionError(result);
    } else {
        uint64_t ticks[2] = {};
        if (vkGetQueryPoolResults(device, timestamps, chunk.query, 2, sizeof(ticks), ticks, sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            chunk.seconds = double(ticks[1] - ticks[0]) * timestampPeriod * 1e-9;
            if (cardClock)
                cardClock->Record(frame_timeline::Event::Trace, ticks, chunk.submitted, frame_timeline::Now());
        }
    }
    // The command buffer and fence of a submission the GPU may still run stay.
    if (result != VK_TIMEOUT) {
        vkFreeCommandBuffers(device, commandPool, 1, &chunk.commands);
        spareFences.push_back(chunk.fence);
    }
    chunk.commands = VK_NULL_HANDLE;
    chunk.fence = VK_NULL_HANDLE;
    if (chunk.readback >= 0) {
        Streaming& s = streaming;
        {
            std::lock_guard lock(s.mutex);
            s.readbackState[chunk.readback] = chunk.ok ? 2 : 0;
        }
        s.changed.notify_all();
    }
}

bool VulkanDevice::Impl::drainChunks(std::string* error)
{
    bool ok = true;
    for (Chunk& chunk : chunks) {
        finishChunk(chunk);
        if (!chunk.ok && ok) {
            ok = false;
            if (error) *error = chunk.error;
        }
    }
    return ok;
}

bool VulkanDevice::Impl::waitChunk(double* gpuSeconds, std::string* error)
{
    if (chunks.empty()) return true;
    Chunk chunk = std::move(chunks.front());
    chunks.pop_front();
    finishChunk(chunk);
    if (!chunk.ok) {
        if (error) *error = chunk.error;
        return false;
    }
    if (gpuSeconds) *gpuSeconds += chunk.seconds;
    return true;
}

bool VulkanDevice::Impl::run(GpuFrame const& work, uint32_t threads, Chunk* chunk, size_t offset,
                             double* gpuSeconds, std::string* error, ThreadRange const* range)
{
    if (unusable(error) || gpu::SimulateSubmissionFailure(error)) return false;
    if (range) threads = range->end - range->first;
    GpuFrame frame = work;
    // Persistent threads (work.w bit 31): enough threads to fill the GPU take
    // the pixels from the counter in the output buffer's first word.
    const bool persistent = !chunk && (frame.work.w & 0x80000000u) != 0u;
    if (persistent) threads = std::min(threads, kPersistentThreads);
    // The light AOV variant (prepareLightAovs) for frames that ask for it.
    const bool aovs = (frame.settings.z & kFrameLightAovs) != 0u && aovPipeline && aovBase == pipelineCode;
    vulkan::MaterialCallPipeline const* const calls = aovs ? aovCallables : callables;
    // Past the device's group count limit the threads continue in further
    // rows; the kernel rebuilds the index from the row width (frame.dispatch.x).
    const vulkan::DispatchGrid grid =
        calls ? vulkan::TraceGrid(threads, dispatchLimits, rayTracing.properties.maxRayDispatchInvocationCount)
              : vulkan::ComputeGrid((threads + 63) / 64, dispatchLimits);
    if (grid.y == 0) {
        if (error) *error = std::format("{} GPU threads exceed the device's dispatch limits", threads);
        return false;
    }
    frame.dispatch = {calls ? grid.x : grid.x * 64u, range ? range->first : 0u, range ? range->end : 0u, 0u};
    // Texture streaming: finished images swap in now, and the dispatch
    // records texture feedback into a free readback (none free, or
    // KeepFeedback: it stays in the device buffer for the next copy).
    Streaming& s = streaming;
    int readback = -1;
    if (s.active && descriptorSet) {
        bool swaps;
        {
            std::lock_guard lock(s.mutex);
            swaps = !s.ready.empty() && !s.frozen;
        }
        // The descriptors change only with no queued chunk using them.
        if (swaps && chunk && !drainChunks(error)) return false;
    }
    if (s.active && !s.continues) applyStreaming(false);
    // Feedback is recorded while residency can still change in this
    // accumulation (PRISM_GPU_STREAMING_FEEDBACK=1: always, for measuring
    // its cost; 0: only while settling).
    static const int feedbackMode = [] {
        const char* value = std::getenv("PRISM_GPU_STREAMING_FEEDBACK");
        return value && *value ? std::atoi(value) : -1;
    }();
    bool feedback = false, keep = false;
    if (s.active) {
        std::lock_guard lock(s.mutex);
        feedback = s.fullFeedback || feedbackMode == 1 ||
            (feedbackMode != 0 && !s.frozen);
        keep = std::exchange(s.keepFeedback, false);
    }
    if (feedback) {
        std::lock_guard lock(s.mutex);
        frame.settings.z |= kFrameTextureFeedback;
        frame.streaming = {s.feedbackImages, StreamingLodMargin(), uint32_t(s.continues ? s.phase - 1 : s.phase++),
                           s.fullFeedback ? 1u : StreamingFeedbackStride()};
        for (int k = 0; k < Streaming::kReadbacks && readback < 0 && !keep; ++k)
            if (s.readbackState[k] == 0) {
                readback = k;
                s.readbackState[k] = 1;
                s.readbackAccumulation[k] = s.accumulation;
            }
    }
    s.continues = keep;
    const VkPipelineStageFlags shaderStages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
        (rayTracing.pipeline ? VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR : 0);
    if (persistent) renderBuffer(kSlotOutput, 16);
    VkCommandBuffer commands = beginCommands();
    if (persistent) {
        VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        before.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(commands, shaderStages, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before, 0, nullptr, 0,
                             nullptr);
        vkCmdFillBuffer(commands, buffers[kSlotOutput].buffer, 0, 4, 0u);
        VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        after.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, shaderStages, 0, 1, &after, 0, nullptr, 0,
                             nullptr);
    }
    if (range) {
        // The submission's lookups count from zero.
        vkCmdFillBuffer(commands, volumeBuffer.buffer, kVolumeWordLookups * 4, 4, 0u);
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, shaderStages, 0, 1, &barrier, 0, nullptr, 0,
                             nullptr);
    }
    if (!chunk) {
        std::memcpy(buffers[kSlotFrame].mapped, &frame, sizeof(frame));
    } else {
        // After the kernels queued before (which read the frame and the
        // list, and write the same buffers at other pixels), this chunk's
        // frame and pixels, then its kernel.
        VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        before.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(commands, shaderStages, VK_PIPELINE_STAGE_TRANSFER_BIT | shaderStages, 0, 1, &before, 0,
                             nullptr, 0, nullptr);
        static_assert(sizeof(GpuFrame) % 4 == 0 && sizeof(GpuFrame) <= 65536);
        vkCmdUpdateBuffer(commands, buffers[kSlotFrame].buffer, 0, sizeof(frame), &frame);
        const VkBufferCopy region{VkDeviceSize(offset) * 4, 0, VkDeviceSize(threads) * 4};
        vkCmdCopyBuffer(commands, passList.buffer, buffers[kSlotPixels].buffer, 1, &region);
        VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        after.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, shaderStages, 0, 1, &after, 0, nullptr, 0,
                             nullptr);
    }
    bool resetFeedback = false;
    if (feedback) {
        std::lock_guard lock(s.mutex);
        resetFeedback = std::exchange(s.resetFeedback, false);
    }
    if (resetFeedback) {
        // A new view: what earlier dispatches recorded without a readback goes.
        const VkDeviceSize bytes = VkDeviceSize(s.feedbackImages) * gpu::kFeedbackLevels * 4;
        VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        before.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(commands, shaderStages, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before, 0, nullptr, 0,
                             nullptr);
        vkCmdFillBuffer(commands, buffers[kSlotTextureFeedback].buffer, 0, bytes, 0u);
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, shaderStages, 0, 1, &barrier, 0, nullptr, 0,
                             nullptr);
    }
    const uint32_t query = chunk ? 2 * (1 + chunkQueries++ % kChunkQueryPairs) : 0;
    vkCmdResetQueryPool(commands, timestamps, query, 2);
    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timestamps, query);
    if (calls) {
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, pipelineLayout, 0, 1,
                                &descriptorSet, 0, nullptr);
        calls->trace(commands, grid.x, grid.y);
    } else {
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, aovs ? aovPipeline : pipeline);
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &descriptorSet, 0,
                                nullptr);
        vkCmdDispatch(commands, grid.x, grid.y, 1);
    }
    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamps, query + 1);
    if (range) {
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(commands, shaderStages, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, nullptr, 0,
                             nullptr);
        const VkBufferCopy region{0, 0, kVolumeHeaderWords * 4};
        vkCmdCopyBuffer(commands, volumeBuffer.buffer, volumeCounters.buffer, 1, &region);
        VkMemoryBarrier copied{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        copied.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        copied.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &copied, 0,
                             nullptr, 0, nullptr);
    }
    if (readback >= 0) {
        Buffer const& feedback = buffers[kSlotTextureFeedback];
        const VkDeviceSize bytes = VkDeviceSize(s.feedbackImages) * gpu::kFeedbackLevels * 4;
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(commands, shaderStages, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, nullptr, 0,
                             nullptr);
        VkBufferCopy region{0, 0, bytes};
        vkCmdCopyBuffer(commands, feedback.buffer, s.readback[readback].buffer, 1, &region);
        VkMemoryBarrier copied{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        copied.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        copied.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &copied, 0,
                             nullptr, 0, nullptr);
        vkCmdFillBuffer(commands, feedback.buffer, 0, bytes, 0u);
        VkMemoryBarrier reset{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        reset.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        reset.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, shaderStages | VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                             &reset, 0, nullptr, 0, nullptr);
    }
    if (chunk) {
        // Queued: finishChunk waits for it and hands over the readback.
        vkEndCommandBuffer(commands);
        VkFence chunkFence = VK_NULL_HANDLE;
        if (!spareFences.empty()) {
            chunkFence = spareFences.back();
            spareFences.pop_back();
            vkResetFences(device, 1, &chunkFence);
        } else {
            VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            vkCreateFence(device, &fenceInfo, nullptr, &chunkFence);
        }
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &commands;
        if (cardClock) chunk->submitted = frame_timeline::Now();
        VkResult result;
        {
            std::lock_guard lock(queueMutex);
            result = noteResult(vkQueueSubmit(queue, 1, &info, chunkFence));
        }
        if (result != VK_SUCCESS) {
            vkFreeCommandBuffers(device, commandPool, 1, &commands);
            spareFences.push_back(chunkFence);
            if (readback >= 0) {
                {
                    std::lock_guard lock(s.mutex);
                    s.readbackState[readback] = 0;
                }
                s.changed.notify_all();
            }
            if (error) *error = submissionError(result);
            return false;
        }
        chunk->commands = commands;
        chunk->fence = chunkFence;
        chunk->query = query;
        chunk->readback = readback;
        return true;
    }
    const int64_t submitTime = cardClock ? frame_timeline::Now() : 0;
    const bool submitted = submit(commands, error, true);
    if (readback >= 0) {
        {
            std::lock_guard lock(s.mutex);
            s.readbackState[readback] = submitted ? 2 : 0;
        }
        s.changed.notify_all();
    }
    if (!submitted) return false;
    if (gpuSeconds || cardClock) {
        uint64_t ticks[2] = {};
        if (vkGetQueryPoolResults(device, timestamps, 0, 2, sizeof(ticks), ticks, sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            if (gpuSeconds) *gpuSeconds += double(ticks[1] - ticks[0]) * timestampPeriod * 1e-9;
            if (cardClock)
                cardClock->Record(frame_timeline::Event::Trace, ticks, submitTime, frame_timeline::Now());
        }
    }
    return true;
}

} // namespace prism::device
