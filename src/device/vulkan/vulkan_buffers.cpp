// Vulkan device buffers: memory types, scene buffer placement and uploads,
// and the render buffers the host reads and writes.
#include "vulkan_device_impl.h"
#include "prism/types.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <iostream>

namespace prism::device {

namespace {

// PRISM_GPU_SCENE_BUFFERS: where the read-only scene buffers go (auto:
// device-local when the GPU memory budget allows; device: device-local
// regardless of the budget; staging: device-local through staging copies even
// with ReBAR, for testing; host: system memory).
enum class SceneBuffers { Auto, Device, Staging, Host };
SceneBuffers SceneBuffersSetting()
{
    const char* value = std::getenv("PRISM_GPU_SCENE_BUFFERS");
    const std::string_view v = value ? value : "";
    if (v == "device") return SceneBuffers::Device;
    if (v == "staging") return SceneBuffers::Staging;
    if (v == "host") return SceneBuffers::Host;
    return SceneBuffers::Auto;
}

} // namespace

uint32_t VulkanDevice::Impl::memoryType(uint32_t bits, VkMemoryPropertyFlags flags) const
{
    for (uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memoryProperties.memoryTypes[i].propertyFlags & flags) == flags) return i;
    return ~0u;
}

VkResult VulkanDevice::Impl::allocateMemory(VkMemoryAllocateInfo const& info, VkDeviceMemory* memory)
{
    *memory = VK_NULL_HANDLE;
    if (!allocations.acquire()) return VK_ERROR_TOO_MANY_OBJECTS;
    const VkResult result = gpu::SimulateAllocationFailure() ? VK_ERROR_OUT_OF_DEVICE_MEMORY
                                                             : vkAllocateMemory(device, &info, nullptr, memory);
    if (result != VK_SUCCESS) {
        *memory = VK_NULL_HANDLE;
        allocations.release();
        allocations.setFailed(info.allocationSize);
    }
    return result;
}

void VulkanDevice::Impl::freeMemory(VkDeviceMemory memory)
{
    if (!memory) return;
    vkFreeMemory(device, memory, nullptr);
    allocations.release();
}

std::string VulkanDevice::Impl::allocationFailure(std::string const& reason) const
{
    const uint64_t bytes = allocations.failed();
    if (!bytes || reason.find("out of device memory") != std::string::npos) return reason;
    return gpu::AllocationError(reason, bytes);
}

bool VulkanDevice::Impl::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, Buffer* buffer, bool hostVisible,
                                      bool hostCached, uint32_t type)
{
    *buffer = {};
    buffer->size = std::max<VkDeviceSize>(16, (size + 15) & ~VkDeviceSize(15));
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = buffer->size;
    info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (vkCreateBuffer(device, &info, nullptr, &buffer->buffer) != VK_SUCCESS) {
        allocations.setFailed(buffer->size);
        return false;
    }
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device, buffer->buffer, &requirements);
    VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.pNext = &flags;
    allocation.allocationSize = requirements.size;
    const VkMemoryPropertyFlags hostFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    allocation.memoryTypeIndex = type != ~0u && (requirements.memoryTypeBits & (1u << type)) ? type : ~0u;
    if (type != ~0u && allocation.memoryTypeIndex == ~0u) {
        vkDestroyBuffer(device, buffer->buffer, nullptr);
        *buffer = {};
        return false;
    }
    // The host reads results back from these buffers every pass. Uncached
    // (write-combined) memory makes those reads several times slower than
    // the dispatch itself, so prefer a cached type when one exists.
    if (hostVisible && hostCached && type == ~0u)
        allocation.memoryTypeIndex = memoryType(requirements.memoryTypeBits,
            hostFlags | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (allocation.memoryTypeIndex == ~0u)
        allocation.memoryTypeIndex = memoryType(requirements.memoryTypeBits,
            hostVisible ? hostFlags : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (allocation.memoryTypeIndex == ~0u || allocateMemory(allocation, &buffer->memory) != VK_SUCCESS) {
        vkDestroyBuffer(device, buffer->buffer, nullptr);
        *buffer = {};
        return false;
    }
    vkBindBufferMemory(device, buffer->buffer, buffer->memory, 0);
    if (hostVisible) vkMapMemory(device, buffer->memory, 0, VK_WHOLE_SIZE, 0, &buffer->mapped);
    VkBufferDeviceAddressInfo addressInfo{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    addressInfo.buffer = buffer->buffer;
    buffer->address = vkGetBufferDeviceAddress(device, &addressInfo);
    return true;
}

void VulkanDevice::Impl::destroyBuffer(Buffer& buffer)
{
    if (buffer.buffer) vkDestroyBuffer(device, buffer.buffer, nullptr);
    freeMemory(buffer.memory);
    buffer = {};
}

// Slots the host writes or reads after their upload: the per-dispatch frame
// and pixel list, the RNG, output and accumulation, and the image records
// (texture streaming rewrites their levels). They stay host-visible; every
// other slot is read only by the kernels and the AS builds, and lives in
// device-local memory.
static bool HostVisibleSlot(int slot)
{
    return slot == kSlotFrame || slot == kSlotPixels || slot == kSlotRng || slot == kSlotOutput ||
           slot == kSlotAccumulation || slot == kSlotImages;
}

// Of those, the RNG states and the accumulation, which the kernel reads and
// writes at every pixel of every sample, go to device-local memory when it
// has room (renderBufferFits): over the bus they cost more than the paths. The host
// reaches them through host-cached copies (hostViews, syncRenderBuffer).
// PRISM_GPU_SCENE_BUFFERS=host keeps them in host memory too.
static bool DeviceRenderSlot(int slot)
{
    return slot == kSlotRng || slot == kSlotAccumulation;
}

uint64_t VulkanDevice::Impl::residentTextures()
{
    uint64_t bytes = 0;
    for (auto const& [key, cached] : imageCache) bytes += cached.image.bytes;
    std::lock_guard lock(earlyMutex);
    return bytes + earlyBytes;
}

VulkanDevice::Impl::Placement VulkanDevice::Impl::choosePlacement(uint64_t bufferBytes, uint64_t structureBytes)
{
    const SceneBuffers setting = SceneBuffersSetting();
    if (setting == SceneBuffers::Host) return Placement::Host;
    const Placement local =
        rebarType != ~0u && setting != SceneBuffers::Staging ? Placement::Mapped : Placement::Staged;
    if (setting != SceneBuffers::Auto) return local;
    // One budget with the textures: the buffers go to device-local memory
    // only when the whole texture budget still fits after them (the placement
    // never changes an image; a smaller texture budget would).
    if (!memoryBudget) return Placement::Host;
    // The usage includes this device's current scene buffers (the upload
    // replaces them) and its resident images (part of the texture budget).
    uint64_t own = 0;
    const uint64_t resident = residentTextures();
    for (Buffer const& buffer : buffers)
        if (buffer.deviceLocal) own += buffer.size;
    const uint64_t textures = gpu::TextureBudget(memoryProperties.memoryHeaps[localHeap].size, sceneTextureBudgetMiB);
    uint64_t available = 0;
    const bool fits = makeRoom([&] {
        VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
        VkPhysicalDeviceMemoryProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
        properties.pNext = &budget;
        vkGetPhysicalDeviceMemoryProperties2(physical, &properties);
        const uint64_t limit = budget.heapBudget[localHeap] + own;
        available = limit - std::min(limit, budget.heapUsage[localHeap]);
        return gpu::SceneBuffersFit(available, textures, resident, bufferBytes, structureBytes);
    });
    if (gpu::GpuVerbose())
        std::cerr << std::format("PrismRT Vulkan: scene buffers {:.1f} MiB (+{:.1f} MiB for structures), "
                                 "{:.1f} MiB available, texture budget {:.1f} MiB ({:.1f} resident): {}\n",
                                 double(bufferBytes) / 1048576.0, double(structureBytes) / 1048576.0,
                                 double(available) / 1048576.0, double(textures) / 1048576.0,
                                 double(resident) / 1048576.0, fits ? "device-local" : "host memory");
    return fits ? local : Placement::Host;
}

bool VulkanDevice::Impl::freeDeviceMemory(uint64_t* bytes, uint64_t* heapBudget)
{
    if (!memoryBudget) return false;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    properties.pNext = &budget;
    vkGetPhysicalDeviceMemoryProperties2(physical, &properties);
    *bytes = gpu::FreeDeviceMemory(budget.heapBudget[localHeap], budget.heapUsage[localHeap]);
    if (heapBudget) *heapBudget = budget.heapBudget[localHeap];
    return true;
}

// Writes `size` bytes (none when `bytes` is null) and zeroes the rest of a
// mapped buffer of `capacity` bytes.
static void Fill(void* mapped, const void* bytes, size_t size, size_t capacity)
{
    const size_t copied = bytes ? size : 0;
    if (copied) std::memcpy(mapped, bytes, copied);
    std::memset(static_cast<uint8_t*>(mapped) + copied, 0, capacity - copied);
}

bool VulkanDevice::Impl::renderBufferFits(uint64_t bytes)
{
    const SceneBuffers setting = SceneBuffersSetting();
    if (setting == SceneBuffers::Host) return false;
    if (setting != SceneBuffers::Auto) return true;
    if (!memoryBudget) return false;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    properties.pNext = &budget;
    vkGetPhysicalDeviceMemoryProperties2(physical, &properties);
    const uint64_t available = gpu::FreeDeviceMemory(budget.heapBudget[localHeap], budget.heapUsage[localHeap]);
    const uint64_t textures = gpu::TextureBudget(memoryProperties.memoryHeaps[localHeap].size, sceneTextureBudgetMiB);
    return gpu::SceneBuffersFit(available, textures, residentTextures(), bytes, 0);
}

bool VulkanDevice::Impl::makeRoom(std::function<bool()> const& enough)
{
    if (enough()) return true;
    bool freed = false;
    (void)trimCardPreviews(std::chrono::milliseconds(0), &freed);
    // A viewport that imported the memory lets go of it at its next draw.
    const auto limit = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    while (freed && !enough()) {
        if (std::chrono::steady_clock::now() > limit) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return freed;
}

bool VulkanDevice::Impl::upload(int slot, const void* bytes, size_t size, const void* tail, size_t tailSize)
{
    if (tail && tailSize && !DeviceRenderSlot(slot)) {
        // A zeroed buffer of both sizes, then the bytes and the tail written
        // into its mapping (or into its staging buffer).
        if (!upload(slot, nullptr, size + tailSize)) return false;
        void* mapped = buffers[slot].mapped;
        for (PendingUpload const& pending : pendingUploads)
            if (pending.slot == slot) mapped = pending.staging.mapped;
        if (!mapped) return false;
        if (bytes && size) std::memcpy(mapped, bytes, size);
        std::memcpy(static_cast<uint8_t*>(mapped) + size, tail, tailSize);
        return true;
    }
    destroyBuffer(buffers[slot]);
    destroyBuffer(hostViews[slot]);
    // A slot uploaded again before the copies ran drops its earlier copy.
    for (auto it = pendingUploads.begin(); it != pendingUploads.end();)
        if (it->slot == slot) {
            destroyBuffer(it->staging);
            it = pendingUploads.erase(it);
        } else {
            ++it;
        }
    // Pass chunks update the frame and copy the pixel list in their command
    // buffers (run).
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
        (slot == kSlotFrame || slot == kSlotPixels || slot == kSlotOutput ? VK_BUFFER_USAGE_TRANSFER_DST_BIT : 0);
    const uint64_t failedBefore = allocations.failed();
    if (DeviceRenderSlot(slot) && !bytes && makeRoom([&] { return renderBufferFits(size); })) {
        // Device-local, with a host-cached view of the same size in host
        // memory (otherwise both fall back to the host placement below).
        const VkBufferUsageFlags transfer = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (createBuffer(size, usage | transfer, &buffers[slot], false)) {
            if (createBuffer(buffers[slot].size, transfer, &hostViews[slot], true, true)) return true;
            destroyBuffer(buffers[slot]);
        }
    }
    const Placement where = HostVisibleSlot(slot) ? Placement::Host : placement;
    if (where == Placement::Mapped && createBuffer(size, usage, &buffers[slot], true, false, rebarType)) {
        // ReBAR: written like host memory. Host writes to host-coherent
        // memory made before a queue submission are visible to its commands.
        Fill(buffers[slot].mapped, bytes, size, size_t(buffers[slot].size));
        buffers[slot].deviceLocal = true;
        return true;
    }
    if (where == Placement::Staged) {
        // Filled from a staging buffer of the whole (padded) size by
        // flushUploads.
        PendingUpload pending{slot};
        if (createBuffer(size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &buffers[slot], false)) {
            if (createBuffer(buffers[slot].size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &pending.staging, true)) {
                Fill(pending.staging.mapped, bytes, size, size_t(pending.staging.size));
                buffers[slot].deviceLocal = true;
                pendingUploads.push_back(pending);
                return true;
            }
            destroyBuffer(buffers[slot]);
        }
    }
    // Host-visible (also when no device-local memory is left).
    const bool readBack = slot == kSlotRng || slot == kSlotOutput || slot == kSlotAccumulation;
    if (!createBuffer(size, usage, &buffers[slot], true, readBack)) return false;
    allocations.setFailed(failedBefore); // of the device-local tries, made up for
    if (bytes && size) std::memcpy(buffers[slot].mapped, bytes, size);
    return true;
}

bool VulkanDevice::Impl::flushUploads(std::string* error)
{
    if (pendingUploads.empty()) return true;
    VkCommandBuffer commands = beginCommands();
    for (PendingUpload const& pending : pendingUploads) {
        const VkBufferCopy region{0, 0, pending.staging.size};
        vkCmdCopyBuffer(commands, pending.staging.buffer, buffers[pending.slot].buffer, 1, &region);
    }
    // The kernels and the AS builds of later submissions read the copies.
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1,
                         &barrier, 0, nullptr, 0, nullptr);
    // submit waits for the copies, so the staging buffers can go.
    const bool ok = submit(commands, error);
    for (PendingUpload& pending : pendingUploads) destroyBuffer(pending.staging);
    pendingUploads.clear();
    return ok;
}

void VulkanDevice::Impl::bindSlot(int slot, Buffer const& buffer)
{
    if (!descriptorSet) return;
    VkDescriptorBufferInfo info{buffer.buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = descriptorSet;
    write.dstBinding = uint32_t(slot);
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &info;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
}

void* VulkanDevice::Impl::renderBuffer(int slot, size_t bytes)
{
    if (buffers[slot].size < bytes) {
        // Queued chunks may use the buffer (their results stay for waitChunk).
        (void)drainChunks(nullptr);
        if (hung.load()) {
            // Hung work may still use the old buffer: it stays (nothing runs
            // on the device again, the new one only keeps callers going).
            buffers[slot] = {};
            hostViews[slot] = {};
        } else {
            std::lock_guard lock(queueMutex);
            vkDeviceWaitIdle(device);
        }
        // A buffer over the device's limits, or one that cannot be allocated,
        // is an error: callers write through the returned pointer.
        if (maxBufferBytes && bytes > maxBufferBytes)
            throw std::runtime_error(std::format("cannot create a render buffer of {} bytes (slot {}): the device "
                                                 "allows {} bytes per buffer", bytes, slot, maxBufferBytes));
        if (!upload(slot, nullptr, bytes))
            throw prism::Error(prism::ErrorCode::OutOfMemory,
                               gpu::AllocationError("cannot allocate a render buffer", bytes));
        bindSlot(slot, buffers[slot]);
    }
    return hostViews[slot].buffer ? hostViews[slot].mapped : buffers[slot].mapped;
}

bool VulkanDevice::Impl::syncRenderBuffer(int slot, std::vector<VkBufferCopy> const& regions, Sync sync,
                                          std::string* error)
{
    Buffer const& target = buffers[slot];
    Buffer const& view = hostViews[slot];
    for (VkBufferCopy const& region : regions)
        if (region.srcOffset + region.size > target.size) {
            if (error) *error = std::format("a copy of {} bytes at {} is outside render buffer {} ({} bytes)",
                                            region.size, region.srcOffset, slot, target.size);
            return false;
        }
    if (!view.buffer) {
        // Host memory: the view is the buffer.
        if (sync == Sync::Clear && target.mapped)
            for (VkBufferCopy const& region : regions)
                std::memset(static_cast<uint8_t*>(target.mapped) + region.srcOffset, 0, size_t(region.size));
        return true;
    }
    if (regions.empty()) return true;
    if (gpu::SimulateSubmissionFailure(error)) return false;
    VkCommandBuffer commands = beginCommands();
    // After the work submitted before (kernels and queued chunks writing or
    // reading the slot; host writes to the view are visible at submission).
    VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    before.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before,
                         0, nullptr, 0, nullptr);
    if (sync == Sync::Clear) {
        for (VkBufferCopy const& region : regions)
            if (region.size) vkCmdFillBuffer(commands, target.buffer, region.srcOffset, region.size, 0u);
    } else {
        std::vector<VkBufferCopy> copies;
        for (VkBufferCopy const& region : regions)
            if (region.size) copies.push_back(region);
        if (!copies.empty()) {
            if (sync == Sync::Download)
                vkCmdCopyBuffer(commands, target.buffer, view.buffer, uint32_t(copies.size()), copies.data());
            else
                vkCmdCopyBuffer(commands, view.buffer, target.buffer, uint32_t(copies.size()), copies.data());
        }
    }
    // Before later kernels, and the host's reads of the view.
    VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &after, 0, nullptr, 0,
                         nullptr);
    return submit(commands, error);
}

} // namespace prism::device
