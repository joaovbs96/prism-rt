#include "vulkan_card_preview.h"

#include <stdexcept>

#if defined(_WIN32) || defined(__linux__)

#include "vulkan_dispatch_grid.h"
#include "vulkan_material_calls.h"
#include "device/gpu/hlsl_compiler.h"
#include "device/gpu/shader_pack.h"
#include "device/gpu/shader_sources.h"

#if defined(_WIN32)
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <format>
#include <mutex>
#include <new>
#include <thread>
#include <utility>
#include <vector>

namespace prism::device::vulkan {

bool CardPreviewSource(std::string* source, std::string* error)
{
    std::string steps;
    if (gpu::LoadShaderSource("gpu/vulkan/preview_present.hlsl", source) &&
        gpu::LoadShaderSource("gpu/preview_present.hlsl", &steps)) {
        *source += "\n" + steps;
        return true;
    }
    *error = "the shader source of the previews kept on the card is missing";
    return false;
}

namespace {

// Pictures in turn: one is written while the newest waits for its host and the one before is
// still copied by it. A large view does without the third.
constexpr size_t MaxSlots(unsigned width, unsigned height)
{
    return uint64_t(width) * height > 2560ull * 1440 ? 2 : 3;
}
// How long a preview waits for the host to give a picture back.
constexpr std::chrono::milliseconds kSlotWait{10};
// How long a host thread waits for a copy of a preview (nanoseconds).
constexpr uint64_t kReadLimit = 250'000'000;
constexpr VkBufferUsageFlags kCardUsage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
    VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;

// The push constants of shaders/gpu/vulkan/preview_present.hlsl.
struct PresentParams {
    uint64_t traced = 0, hits = 0, colour = 0, guides = 0, kept = 0, target = 0;
    uint32_t width = 0, height = 0, previewWidth = 0, previewHeight = 0, mode = 0, rowThreads = 0;
    float values[10] = {};
};
static_assert(sizeof(PresentParams) == 112);
enum PresentMode : uint32_t { kGather = 0, kFinish = 1, kFinishTransform = 3 };

void Check(VkResult result, const char* what)
{
    if (result != VK_SUCCESS) throw std::runtime_error(std::format("{} failed ({})", what, int(result)));
}

// The handles of the device's objects, as the system has them.
#if defined(_WIN32)
constexpr VkExternalMemoryHandleTypeFlagBits kMemoryHandle = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
constexpr VkExternalSemaphoreHandleTypeFlagBits kSemaphoreHandle = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;

struct HandleFunctions {
    PFN_vkGetMemoryWin32HandleKHR memory = nullptr;
    PFN_vkGetSemaphoreWin32HandleKHR semaphore = nullptr;

    void load(VkDevice device)
    {
        memory = reinterpret_cast<PFN_vkGetMemoryWin32HandleKHR>(
            vkGetDeviceProcAddr(device, "vkGetMemoryWin32HandleKHR"));
        semaphore = reinterpret_cast<PFN_vkGetSemaphoreWin32HandleKHR>(
            vkGetDeviceProcAddr(device, "vkGetSemaphoreWin32HandleKHR"));
    }
    SharedHandle of(VkDevice device, VkDeviceMemory object) const
    {
        VkMemoryGetWin32HandleInfoKHR info{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
        info.memory = object;
        info.handleType = kMemoryHandle;
        HANDLE handle = nullptr;
        Check(memory(device, &info, &handle), "vkGetMemoryWin32HandleKHR");
        return SharedHandle(handle);
    }
    SharedHandle of(VkDevice device, VkSemaphore object) const
    {
        VkSemaphoreGetWin32HandleInfoKHR info{VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};
        info.semaphore = object;
        info.handleType = kSemaphoreHandle;
        HANDLE handle = nullptr;
        Check(semaphore(device, &info, &handle), "vkGetSemaphoreWin32HandleKHR");
        return SharedHandle(handle);
    }
};
#else
constexpr VkExternalMemoryHandleTypeFlagBits kMemoryHandle = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
constexpr VkExternalSemaphoreHandleTypeFlagBits kSemaphoreHandle = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;

struct HandleFunctions {
    PFN_vkGetMemoryFdKHR memory = nullptr;
    PFN_vkGetSemaphoreFdKHR semaphore = nullptr;

    void load(VkDevice device)
    {
        memory = reinterpret_cast<PFN_vkGetMemoryFdKHR>(vkGetDeviceProcAddr(device, "vkGetMemoryFdKHR"));
        semaphore = reinterpret_cast<PFN_vkGetSemaphoreFdKHR>(vkGetDeviceProcAddr(device, "vkGetSemaphoreFdKHR"));
    }
    SharedHandle of(VkDevice device, VkDeviceMemory object) const
    {
        VkMemoryGetFdInfoKHR info{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
        info.memory = object;
        info.handleType = kMemoryHandle;
        int handle = SharedHandle::kNone;
        Check(memory(device, &info, &handle), "vkGetMemoryFdKHR");
        return SharedHandle(handle);
    }
    SharedHandle of(VkDevice device, VkSemaphore object) const
    {
        VkSemaphoreGetFdInfoKHR info{VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR};
        info.semaphore = object;
        info.handleType = kSemaphoreHandle;
        int handle = SharedHandle::kNone;
        Check(semaphore(device, &info, &handle), "vkGetSemaphoreFdKHR");
        return SharedHandle(handle);
    }
};
#endif

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceSize size = 0, allocated = 0;
    VkDeviceAddress address = 0;
    bool dedicated = false;
};

// Bytes of the kept preview per pixel: the filtered colour, the depth, the hit.
constexpr VkDeviceSize kKeptColour = 16, kKeptGeometry = 4 + 8;
constexpr VkDeviceSize kKeptBytes = kKeptColour + kKeptGeometry;

struct Slot {
    CardPicture::Memory shared;
    Buffer picture; // exported
    Buffer kept;
    Buffer samples; // CardSamples
    VkSemaphore semaphore = VK_NULL_HANDLE;
    std::mutex handleMutex; // an importer duplicates them while pictures are made
    // Importers get duplicates of these: Windows gives each handle only once.
    SharedHandle memoryHandle, semaphoreHandle;
    VkFence fence = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    // The semaphore's last signal has no wait yet.
    std::atomic<bool> signalled{false};
    std::atomic<bool> retired{false};
};

class KeptGeometry;

// Host memory that the card copies a preview's depth and hits into. It belongs to no slot: a reader
// may keep it while the slot takes the next pictures.
struct GeometryBuffer {
    Buffer buffer; // Vulkan calls under Impl::mutex only
    unsigned width = 0, height = 0; // the view's
    std::atomic<bool> used{false};  // a preview is written into it, or `reader` has not copied it
    std::weak_ptr<const KeptGeometry> reader;
};

// The depth and the hits as they lie one after the other in a kept preview.
void CopyGeometry(const float* from, CardPixels* pixels)
{
    const size_t count = size_t(pixels->width) * pixels->height;
    pixels->depth.assign(from, from + count);
    auto const* hits = reinterpret_cast<const uint32_t*>(from + count);
    pixels->hits.assign(hits, hits + 2 * count);
}

class KeptGeometry final : public CardGeometry {
public:
    KeptGeometry(std::shared_ptr<GeometryBuffer> buffer, unsigned width, unsigned height)
        : m_buffer(std::move(buffer)), m_width(width), m_height(height) {}
    ~KeptGeometry() override { letGo(); }

    std::shared_ptr<const CardPixels> Read() const override
    {
        std::lock_guard lock(m_mutex);
        if (!m_buffer) return m_pixels;
        try {
            auto pixels = std::make_shared<CardPixels>();
            pixels->width = m_width;
            pixels->height = m_height;
            CopyGeometry(static_cast<const float*>(m_buffer->buffer.mapped), pixels.get());
            m_pixels = std::move(pixels);
        } catch (std::bad_alloc const&) {
            return nullptr;
        }
        letGo();
        return m_pixels;
    }
    // The buffer goes now: what can be copied is copied.
    void Leave() const
    {
        (void)Read();
        std::lock_guard lock(m_mutex);
        letGo();
    }

private:
    void letGo() const
    {
        if (m_buffer) m_buffer->used.store(false, std::memory_order_release);
        m_buffer.reset();
    }

    mutable std::mutex m_mutex;
    mutable std::shared_ptr<GeometryBuffer> m_buffer; // until it is copied
    mutable std::shared_ptr<const CardPixels> m_pixels;
    unsigned m_width, m_height;
};

bool PresentSpirv(std::vector<char>* bytes, std::string* error)
{
    std::string source;
    if (!CardPreviewSource(&source, error)) return false;
    if (gpu::PackedShader(source, gpu::HlslTarget::Spirv, {}, bytes) && PlausibleSpirv(*bytes)) return true;
    const auto directory = gpu::ShaderCacheDirectory("vulkan");
    const auto cached = directory /
        (gpu::SourceDigest(source + gpu::HlslCompilerSignature(gpu::HlslTarget::Spirv)) + ".spv");
    *bytes = ReadCacheFile(cached);
    if (PlausibleSpirv(*bytes)) return true;
    if (!gpu::CompileHlsl(source, gpu::HlslTarget::Spirv, directory, bytes, error)) return false;
    if (!PlausibleSpirv(*bytes)) {
        *error = "DXC produced no valid SPIR-V for the previews kept on the card";
        return false;
    }
    WriteCacheFile(cached, bytes->data(), bytes->size());
    return true;
}

} // namespace

struct VulkanCardPreview::Impl {
    CardPreviewDevice d;
    VkPhysicalDeviceMemoryProperties memory{};
    HandleFunctions handles;
    uint8_t deviceId[16] = {}, driverId[16] = {};
    bool dedicatedOnly = false;
    DispatchLimits dispatchLimits;

    std::mutex mutex; // what a new picture uses: all but the handles and the readback below
    VkCommandPool pool = VK_NULL_HANDLE;
    VkQueryPool timestamps = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    std::vector<std::shared_ptr<Slot>> slots;
    std::shared_ptr<Slot> reserved;
    std::vector<std::shared_ptr<GeometryBuffer>> geometry;
    std::shared_ptr<GeometryBuffer> reservedGeometry;
    std::chrono::steady_clock::time_point lastPicture; // when one was begun

    std::mutex readMutex; // a host thread may read while a picture is made
    VkCommandPool readPool = VK_NULL_HANDLE;
    VkCommandBuffer readCommands = VK_NULL_HANDLE;
    VkFence readFence = VK_NULL_HANDLE;
    Buffer readback;
    std::shared_ptr<Slot> reading; // submitted, and not seen to be done

    // No Vulkan call any more: the device is gone, or takes no more work.
    std::atomic<bool> closed{false};

    bool initialize(CardPreviewDevice const& device, std::string* error);
    void createPipeline(std::vector<char> const& spirv);
    uint32_t memoryType(uint32_t bits, VkMemoryPropertyFlags flags) const;
    enum class Kind { Local, Shared, Readback };
    void createBuffer(VkDeviceSize size, Kind kind, Buffer* buffer);
    void destroyBuffer(Buffer& buffer);
    std::shared_ptr<Slot> createSlot(unsigned width, unsigned height);
    void destroySlot(Slot& slot);
    std::shared_ptr<GeometryBuffer> takeGeometry(VkDeviceSize bytes, unsigned width, unsigned height);
    void dropReservation();
    void dispatch(VkCommandBuffer commands, PresentParams params, uint32_t count);
    static void recordHostCopies(Slot const& slot, Buffer const& geometry, uint32_t previewPixels);
    void finish(Slot& slot, Buffer const& geometry, CardPreviewInput const& input, CardPreview const& how,
                VulkanPreviewFilter& filter);
    void submitRead(Slot const& slot, VkDeviceSize bytes);
    bool readDone(uint64_t limit);
    std::shared_ptr<const CardPixels> read(std::shared_ptr<Slot> const& slot, unsigned width, unsigned height);
    void destroy();
};

uint32_t VulkanCardPreview::Impl::memoryType(uint32_t bits, VkMemoryPropertyFlags flags) const
{
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & flags) == flags) return i;
    return ~0u;
}

void VulkanCardPreview::Impl::createBuffer(VkDeviceSize size, Kind kind, Buffer* buffer)
{
    *buffer = {};
    VkExternalMemoryBufferCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    external.handleTypes = kMemoryHandle;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    if (kind == Kind::Shared) info.pNext = &external;
    info.size = std::max<VkDeviceSize>(16, size);
    info.usage = kind == Kind::Readback ? VK_BUFFER_USAGE_TRANSFER_DST_BIT : kCardUsage;
    Check(vkCreateBuffer(d.device, &info, nullptr, &buffer->buffer), "vkCreateBuffer");
    VkMemoryDedicatedRequirements wants{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 needs{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
    needs.pNext = &wants;
    VkBufferMemoryRequirementsInfo2 of{VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2};
    of.buffer = buffer->buffer;
    vkGetBufferMemoryRequirements2(d.device, &of, &needs);
    VkMemoryRequirements const& requirements = needs.memoryRequirements;

    uint32_t type = ~0u;
    if (kind == Kind::Readback) {
        const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        type = memoryType(requirements.memoryTypeBits, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        if (type == ~0u) type = memoryType(requirements.memoryTypeBits, host);
    } else {
        type = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    }
    buffer->dedicated = kind == Kind::Shared &&
        (dedicatedOnly || wants.requiresDedicatedAllocation || wants.prefersDedicatedAllocation);
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    dedicated.buffer = buffer->buffer;
    VkExportMemoryAllocateInfo exported{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
    exported.handleTypes = kMemoryHandle;
    if (buffer->dedicated) exported.pNext = &dedicated;
    VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    if (kind == Kind::Shared) flags.pNext = &exported;
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    if (kind != Kind::Readback) allocation.pNext = &flags;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = type;
    const VkResult result = type == ~0u ? VK_ERROR_OUT_OF_DEVICE_MEMORY
                                        : vkAllocateMemory(d.device, &allocation, nullptr, &buffer->memory);
    if (result != VK_SUCCESS) {
        vkDestroyBuffer(d.device, buffer->buffer, nullptr);
        *buffer = {};
        Check(result, "vkAllocateMemory");
    }
    buffer->size = info.size;
    buffer->allocated = requirements.size;
    Check(vkBindBufferMemory(d.device, buffer->buffer, buffer->memory, 0), "vkBindBufferMemory");
    if (kind == Kind::Readback) {
        Check(vkMapMemory(d.device, buffer->memory, 0, VK_WHOLE_SIZE, 0, &buffer->mapped), "vkMapMemory");
        return;
    }
    VkBufferDeviceAddressInfo address{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    address.buffer = buffer->buffer;
    buffer->address = vkGetBufferDeviceAddress(d.device, &address);
}

void VulkanCardPreview::Impl::destroyBuffer(Buffer& buffer)
{
    if (buffer.buffer) vkDestroyBuffer(d.device, buffer.buffer, nullptr);
    if (buffer.memory) vkFreeMemory(d.device, buffer.memory, nullptr);
    buffer = {};
}

std::shared_ptr<Slot> VulkanCardPreview::Impl::createSlot(unsigned width, unsigned height)
{
    static std::atomic<uint64_t> ids{0};
    auto slot = std::make_shared<Slot>();
    CardPicture::Memory& shared = slot->shared;
    shared.id = ++ids;
    shared.alive = slot;
    shared.width = width;
    shared.height = height;
    shared.depthOffset = uint64_t(width) * height * 16;
    shared.bytes = shared.depthOffset + uint64_t(width) * height * 4;
    std::memcpy(shared.deviceId, deviceId, sizeof(deviceId));
    std::memcpy(shared.driverId, driverId, sizeof(driverId));
    try {
        createBuffer(shared.bytes, Kind::Shared, &slot->picture);
        createBuffer(sizeof(CardSamples), Kind::Readback, &slot->samples);
        shared.allocationBytes = slot->picture.allocated;
        shared.dedicated = slot->picture.dedicated;
        slot->memoryHandle = handles.of(d.device, slot->picture.memory);
        VkExportSemaphoreCreateInfo exported{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
        exported.handleTypes = kSemaphoreHandle;
        VkSemaphoreCreateInfo semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        semaphoreInfo.pNext = &exported;
        Check(vkCreateSemaphore(d.device, &semaphoreInfo, nullptr, &slot->semaphore), "vkCreateSemaphore");
        slot->semaphoreHandle = handles.of(d.device, slot->semaphore);
        VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        Check(vkCreateFence(d.device, &fenceInfo, nullptr, &slot->fence), "vkCreateFence");
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = pool;
        info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        info.commandBufferCount = 1;
        Check(vkAllocateCommandBuffers(d.device, &info, &slot->commands), "vkAllocateCommandBuffers");
    } catch (...) {
        destroySlot(*slot);
        throw;
    }
    return slot;
}

void VulkanCardPreview::Impl::destroySlot(Slot& slot)
{
    {
        std::lock_guard lock(slot.handleMutex);
        slot.memoryHandle.Close();
        slot.semaphoreHandle.Close();
    }
    if (slot.commands) vkFreeCommandBuffers(d.device, pool, 1, &slot.commands);
    if (slot.fence) vkDestroyFence(d.device, slot.fence, nullptr);
    if (slot.semaphore) vkDestroySemaphore(d.device, slot.semaphore, nullptr);
    slot.commands = VK_NULL_HANDLE;
    slot.fence = VK_NULL_HANDLE;
    slot.semaphore = VK_NULL_HANDLE;
    destroyBuffer(slot.picture);
    destroyBuffer(slot.kept);
    destroyBuffer(slot.samples);
}

// A free buffer of at least `bytes`, or one more: as many come together as previews are read or
// held, and nothing waits for one.
std::shared_ptr<GeometryBuffer> VulkanCardPreview::Impl::takeGeometry(VkDeviceSize bytes, unsigned width,
                                                                      unsigned height)
{
    std::shared_ptr<GeometryBuffer> taken;
    std::erase_if(geometry, [&](std::shared_ptr<GeometryBuffer> const& one) {
        // Whatever its reader did with the memory comes before this.
        if (one->used.load(std::memory_order_acquire)) return false;
        if (one->width == width && one->height == height && one->buffer.size >= bytes) {
            if (!taken) taken = one;
            return false;
        }
        destroyBuffer(one->buffer);
        return true;
    });
    if (!taken) {
        taken = std::make_shared<GeometryBuffer>();
        taken->width = width;
        taken->height = height;
        geometry.reserve(geometry.size() + 1);
        try {
            createBuffer(bytes, Kind::Readback, &taken->buffer);
        } catch (...) {
            destroyBuffer(taken->buffer);
            throw;
        }
        geometry.push_back(taken);
    }
    taken->reader.reset();
    taken->used.store(true, std::memory_order_relaxed);
    return taken;
}

void VulkanCardPreview::Impl::dropReservation()
{
    reserved.reset();
    if (reservedGeometry) reservedGeometry->used.store(false, std::memory_order_release);
    reservedGeometry.reset();
}

void VulkanCardPreview::Impl::createPipeline(std::vector<char> const& spirv)
{
    VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    moduleInfo.codeSize = spirv.size();
    moduleInfo.pCode = reinterpret_cast<const uint32_t*>(spirv.data());
    VkShaderModule module = VK_NULL_HANDLE;
    Check(vkCreateShaderModule(d.device, &moduleInfo, nullptr, &module), "vkCreateShaderModule");
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PresentParams)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    VkResult result = vkCreatePipelineLayout(d.device, &layoutInfo, nullptr, &layout);
    if (result == VK_SUCCESS) {
        VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        info.stage.module = module;
        info.stage.pName = "main";
        info.layout = layout;
        result = vkCreateComputePipelines(d.device, d.pipelineCache, 1, &info, nullptr, &pipeline);
    }
    vkDestroyShaderModule(d.device, module, nullptr);
    Check(result, "vkCreateComputePipelines");
}

bool VulkanCardPreview::Impl::initialize(CardPreviewDevice const& device, std::string* error)
{
    d = device;
    handles.load(d.device);
    VkPhysicalDeviceExternalBufferInfo bufferInfo{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
    bufferInfo.usage = kCardUsage;
    bufferInfo.handleType = kMemoryHandle;
    VkExternalBufferProperties buffers{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    vkGetPhysicalDeviceExternalBufferProperties(d.physical, &bufferInfo, &buffers);
    VkPhysicalDeviceExternalSemaphoreInfo semaphoreInfo{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};
    semaphoreInfo.handleType = kSemaphoreHandle;
    VkExternalSemaphoreProperties semaphores{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    vkGetPhysicalDeviceExternalSemaphoreProperties(d.physical, &semaphoreInfo, &semaphores);
    const VkExternalMemoryFeatureFlags features = buffers.externalMemoryProperties.externalMemoryFeatures;
    if (!handles.memory || !handles.semaphore || !(features & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) ||
        !(semaphores.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT)) {
        *error = "the device cannot export buffers and semaphores";
        return false;
    }
    dedicatedOnly = (features & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT) != 0;
    VkPhysicalDeviceIDProperties ids{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties.pNext = &ids;
    vkGetPhysicalDeviceProperties2(d.physical, &properties);
    std::memcpy(deviceId, ids.deviceUUID, sizeof(deviceId));
    std::memcpy(driverId, ids.driverUUID, sizeof(driverId));
    dispatchLimits = DispatchLimitsOf(properties.properties.limits);
    vkGetPhysicalDeviceMemoryProperties(d.physical, &memory);

    std::vector<char> spirv;
    if (!PresentSpirv(&spirv, error)) return false;
    try {
        VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT | VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        poolInfo.queueFamilyIndex = d.queueFamily;
        Check(vkCreateCommandPool(d.device, &poolInfo, nullptr, &pool), "vkCreateCommandPool");
        Check(vkCreateCommandPool(d.device, &poolInfo, nullptr, &readPool), "vkCreateCommandPool");
        VkCommandBufferAllocateInfo readInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        readInfo.commandPool = readPool;
        readInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        readInfo.commandBufferCount = 1;
        Check(vkAllocateCommandBuffers(d.device, &readInfo, &readCommands), "vkAllocateCommandBuffers");
        VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        Check(vkCreateFence(d.device, &fenceInfo, nullptr, &readFence), "vkCreateFence");
        VkQueryPoolCreateInfo queryInfo{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        queryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
        queryInfo.queryCount = 2;
        Check(vkCreateQueryPool(d.device, &queryInfo, nullptr, &timestamps), "vkCreateQueryPool");
        createPipeline(spirv);
    } catch (std::exception const& e) {
        *error = e.what();
        return false;
    }
    return true;
}

void VulkanCardPreview::Impl::dispatch(VkCommandBuffer commands, PresentParams params, uint32_t count)
{
    const DispatchGrid grid = ComputeGrid((count + 63) / 64, dispatchLimits);
    if (grid.y == 0) throw std::runtime_error("the picture exceeds the device's dispatch limits");
    params.rowThreads = grid.x * 64;
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdPushConstants(commands, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), &params);
    vkCmdDispatch(commands, grid.x, grid.y, 1);
}

// The samples of the picture, and the preview's depth and hits.
void VulkanCardPreview::Impl::recordHostCopies(Slot const& slot, Buffer const& geometry, uint32_t previewPixels)
{
    CardPicture::Memory const& shared = slot.shared;
    std::vector<VkBufferCopy> regions;
    for (unsigned y = 0; y < CardSamples::kSide; ++y)
        for (unsigned x = 0; x < CardSamples::kSide; ++x) {
            const VkDeviceSize sample = VkDeviceSize(y) * CardSamples::kSide + x;
            const VkDeviceSize pixel = VkDeviceSize(CardSamples::Place(y, shared.height)) * shared.width +
                CardSamples::Place(x, shared.width);
            regions.push_back({shared.colourOffset + pixel * 16, offsetof(CardSamples, colour) + sample * 16, 16});
            regions.push_back({shared.depthOffset + pixel * 4, offsetof(CardSamples, depth) + sample * 4, 4});
        }
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(slot.commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1,
                         &barrier, 0, nullptr, 0, nullptr);
    vkCmdCopyBuffer(slot.commands, slot.picture.buffer, slot.samples.buffer, uint32_t(regions.size()), regions.data());
    const VkBufferCopy region{previewPixels * kKeptColour, 0, previewPixels * kKeptGeometry};
    vkCmdCopyBuffer(slot.commands, slot.kept.buffer, geometry.buffer, 1, &region);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(slot.commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0,
                         nullptr, 0, nullptr);
}

void VulkanCardPreview::Impl::finish(Slot& slot, Buffer const& geometry, CardPreviewInput const& input,
                                     CardPreview const& how, VulkanPreviewFilter& filter)
{
    const uint32_t count = input.previewWidth * input.previewHeight;
    PresentParams params;
    params.traced = input.colour;
    params.hits = input.hits;
    params.colour = filter.Input();
    params.guides = params.colour + VkDeviceSize(count) * 16;
    params.kept = slot.kept.address;
    params.target = slot.picture.address;
    params.width = input.width;
    params.height = input.height;
    params.previewWidth = input.previewWidth;
    params.previewHeight = input.previewHeight;

    // A recording that failed half way is dropped.
    Check(vkResetCommandBuffer(slot.commands, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Check(vkBeginCommandBuffer(slot.commands, &begin), "vkBeginCommandBuffer");
    vkCmdResetQueryPool(slot.commands, timestamps, 0, 2);
    vkCmdWriteTimestamp(slot.commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timestamps, 0);
    auto barrier = [&](VkPipelineStageFlags from, VkAccessFlags written) {
        VkMemoryBarrier all{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        all.srcAccessMask = written;
        all.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(slot.commands, from, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &all, 0, nullptr, 0,
                             nullptr);
    };
    // After the trace's submissions, and an earlier picture's.
    barrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT);
    params.mode = kGather;
    std::copy_n(how.depthZ, 4, params.values);
    std::copy_n(how.depthW, 4, params.values + 4);
    params.values[8] = how.depthBias;
    dispatch(slot.commands, params, count);
    barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    std::string error;
    if (!filter.Record(slot.commands, params.kept, input.previewWidth, input.previewHeight, how.filterPasses, &error))
        throw std::runtime_error(error);
    params.mode = how.transform ? kFinishTransform : kFinish;
    std::copy_n(how.matrix, 9, params.values);
    dispatch(slot.commands, params, input.width * input.height);
    recordHostCopies(slot, geometry, count);
    // The picture goes to the other graphics API. Its next writer discards the contents, so it
    // takes no ownership back.
    VkBufferMemoryBarrier release{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    release.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    release.srcQueueFamilyIndex = d.queueFamily;
    release.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    release.buffer = slot.picture.buffer;
    release.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(slot.commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 1, &release, 0, nullptr);
    vkCmdWriteTimestamp(slot.commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamps, 1);
    Check(vkEndCommandBuffer(slot.commands), "vkEndCommandBuffer");

    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &slot.commands;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &slot.semaphore;
    // A picture that nobody took left its semaphore signalled: this submission takes the signal.
    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    if (slot.signalled.exchange(false)) {
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &slot.semaphore;
        submit.pWaitDstStageMask = &waitStage;
    }
    Check(vkResetFences(d.device, 1, &slot.fence), "vkResetFences");
    const int64_t submitTime = d.cardClock ? frame_timeline::Now() : 0;
    VkResult result;
    {
        std::lock_guard lock(*d.queueMutex);
        result = vkQueueSubmit(d.queue, 1, &submit, slot.fence);
    }
    if (result == VK_SUCCESS) result = d.wait(slot.fence);
    if (result != VK_SUCCESS) {
        // Its semaphore's state is not known, and the card may still run the submission.
        slot.retired.store(true);
        closed.store(true);
        Check(result, "the submission of a preview kept on the card");
    }
    slot.signalled.store(true);
    uint64_t ticks[2] = {0, 0};
    if (d.cardClock && vkGetQueryPoolResults(d.device, timestamps, 0, 2, sizeof(ticks), ticks, sizeof(uint64_t),
                                             VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
        d.cardClock->Record(frame_timeline::Event::Filter, ticks, submitTime, frame_timeline::Now());
}

// Whether the copy of `reading` is done after at most `limit` nanoseconds. The render thread's own
// waits, not this one, tell whether the device hangs.
bool VulkanCardPreview::Impl::readDone(uint64_t limit)
{
    const VkResult result = vkWaitForFences(d.device, 1, &readFence, VK_TRUE, limit);
    if (result == VK_TIMEOUT) return false;
    reading.reset();
    if (result != VK_SUCCESS) closed.store(true);
    Check(result, "copying a preview back from the card");
    return true;
}

std::shared_ptr<const CardPixels> VulkanCardPreview::Impl::read(std::shared_ptr<Slot> const& slot, unsigned width,
                                                                unsigned height)
{
    std::lock_guard lock(readMutex);
    if (closed.load() || (d.unusable && d.unusable())) throw std::runtime_error("the graphics device is gone");
    const size_t count = size_t(width) * height;
    // A copy that came too late keeps its memory, so that a later call takes it without a wait.
    const bool late = reading == slot;
    if (!late) {
        if (reading && !readDone(0)) throw std::runtime_error("an earlier copy is not done");
        submitRead(*slot, VkDeviceSize(count) * kKeptBytes);
        reading = slot;
    }
    if (!readDone(late ? 0 : kReadLimit)) throw std::runtime_error("the card is busy");
    auto pixels = std::make_shared<CardPixels>();
    pixels->width = width;
    pixels->height = height;
    auto const* data = static_cast<const float*>(readback.mapped);
    pixels->colour.assign(data, data + 4 * count);
    CopyGeometry(data + 4 * count, pixels.get());
    return pixels;
}

void VulkanCardPreview::Impl::submitRead(Slot const& slot, VkDeviceSize bytes)
{
    if (readback.size < bytes) {
        destroyBuffer(readback);
        createBuffer(bytes, Kind::Readback, &readback);
    }
    const VkCommandBuffer commands = readCommands;
    Check(vkResetCommandBuffer(commands, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(commands, &begin);
    VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    before.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before,
                         0, nullptr, 0, nullptr);
    const VkBufferCopy region{0, 0, bytes};
    vkCmdCopyBuffer(commands, slot.kept.buffer, readback.buffer, 1, &region);
    VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &after, 0, nullptr,
                         0, nullptr);
    vkEndCommandBuffer(commands);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    vkResetFences(d.device, 1, &readFence);
    VkResult result;
    {
        std::lock_guard queue(*d.queueMutex);
        result = vkQueueSubmit(d.queue, 1, &submit, readFence);
    }
    if (result != VK_SUCCESS) closed.store(true);
    Check(result, "the submission of a preview's copy");
}

void VulkanCardPreview::Impl::destroy()
{
    for (auto& slot : slots) destroySlot(*slot);
    slots.clear();
    for (auto& one : geometry) destroyBuffer(one->buffer);
    geometry.clear();
    reading.reset();
    destroyBuffer(readback);
    if (pipeline) vkDestroyPipeline(d.device, pipeline, nullptr);
    if (layout) vkDestroyPipelineLayout(d.device, layout, nullptr);
    if (timestamps) vkDestroyQueryPool(d.device, timestamps, nullptr);
    if (readFence) vkDestroyFence(d.device, readFence, nullptr);
    if (pool) vkDestroyCommandPool(d.device, pool, nullptr);
    if (readPool) vkDestroyCommandPool(d.device, readPool, nullptr);
    d.device = VK_NULL_HANDLE;
}

namespace {

class Picture final : public CardPicture {
public:
    Picture(std::shared_ptr<VulkanCardPreview> owner, VulkanCardPreview::Impl* impl, std::shared_ptr<Slot> slot,
            std::shared_ptr<const KeptGeometry> geometry, unsigned width, unsigned height)
        : m_owner(std::move(owner)), m_impl(impl), m_slot(std::move(slot)), m_width(width), m_height(height),
          m_geometry(std::move(geometry))
    {
        std::memcpy(&m_samples, m_slot->samples.mapped, sizeof(m_samples));
    }

    Memory const& SharedMemory() const override { return m_slot->shared; }
    CardSamples const& Samples() const override { return m_samples; }
    std::shared_ptr<const CardGeometry> Geometry() const override { return m_geometry; }
    bool ExportHandles(SharedHandle* memory, SharedHandle* semaphore, std::string* error) const override
    {
        std::lock_guard lock(m_slot->handleMutex);
        if (!m_impl->closed.load()) {
            *memory = m_slot->memoryHandle.Duplicate();
            *semaphore = m_slot->semaphoreHandle.Duplicate();
            if (*memory && *semaphore) return true;
        }
        if (error) *error = "the memory of the picture has no handle";
        return false;
    }
    bool TakeSignal() override { return !m_impl->closed.load() && !m_slot->retired.load() && m_slot->signalled.exchange(false); }
    void Retire() override { m_slot->retired.store(true); }
    std::shared_ptr<const CardPixels> Read(std::string* error) override
    {
        std::lock_guard lock(m_mutex);
        if (!m_pixels) {
            try {
                m_pixels = m_impl->read(m_slot, m_width, m_height);
            } catch (std::exception const& e) {
                if (error) *error = e.what();
            }
        }
        return m_pixels;
    }

private:
    std::shared_ptr<VulkanCardPreview> m_owner; // keeps *m_impl
    VulkanCardPreview::Impl* m_impl;
    std::shared_ptr<Slot> m_slot;
    unsigned m_width, m_height;
    CardSamples m_samples;
    std::shared_ptr<const CardGeometry> m_geometry;
    std::mutex m_mutex;
    std::shared_ptr<const CardPixels> m_pixels;
};

} // namespace

VulkanCardPreview::VulkanCardPreview(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
VulkanCardPreview::~VulkanCardPreview() = default; // Shutdown has run

std::shared_ptr<VulkanCardPreview> VulkanCardPreview::Create(CardPreviewDevice const& device, std::string* error)
{
    auto impl = std::make_unique<Impl>();
    if (!impl->initialize(device, error)) {
        impl->destroy();
        return nullptr;
    }
    return std::shared_ptr<VulkanCardPreview>(new VulkanCardPreview(std::move(impl)));
}

bool VulkanCardPreview::Reserve(unsigned previewWidth, unsigned previewHeight, unsigned width, unsigned height,
                                VulkanPreviewFilter& filter, std::function<bool()> const& stop, std::string* error)
{
    Impl& i = *m_impl;
    std::lock_guard lock(i.mutex);
    i.dropReservation();
    i.lastPicture = std::chrono::steady_clock::now();
    if (i.closed.load()) {
        *error = "the graphics device takes no more work";
        return false;
    }
    const VkDeviceSize kept = VkDeviceSize(previewWidth) * previewHeight * kKeptBytes;
    const VkDeviceSize geometry = VkDeviceSize(previewWidth) * previewHeight * kKeptGeometry;
    try {
        // A copy to the host that nobody asked for again.
        if (std::unique_lock reads(i.readMutex, std::try_to_lock); reads && i.reading) (void)i.readDone(0);
        // Only this list holds a slot whose picture is gone, and nothing on the card uses it.
        auto take = [&] {
            for (auto it = i.slots.begin(); it != i.slots.end();) {
                Slot& slot = **it;
                const bool idle = it->use_count() == 1;
                // An importer that still reads a retired one keeps the memory itself.
                if (idle && (slot.retired.load() || slot.shared.width != width || slot.shared.height != height)) {
                    i.destroySlot(slot);
                    it = i.slots.erase(it);
                    continue;
                }
                if (idle && !i.reserved) i.reserved = *it;
                ++it;
            }
        };
        take();
        if (!i.reserved && i.slots.size() < MaxSlots(width, height) &&
            (!i.d.fits || i.d.fits(VkDeviceSize(width) * height * 20 + kept + geometry))) {
            i.reserved = i.createSlot(width, height);
            i.slots.push_back(i.reserved);
        }
        // Of two, one stays with the host: it gives the other back when it draws.
        while (!i.reserved && i.slots.size() > 1 && !(stop && stop()) &&
               std::chrono::steady_clock::now() - i.lastPicture < kSlotWait) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            take();
        }
        if (!i.reserved) {
            *error = i.slots.size() > 1 ? "every picture is still in use" : "too little device memory is free";
            return false;
        }
        if (i.reserved->kept.size < kept) {
            i.destroyBuffer(i.reserved->kept);
            i.createBuffer(kept, Impl::Kind::Local, &i.reserved->kept);
        }
        i.reservedGeometry = i.takeGeometry(geometry, width, height);
        const auto filterLock = filter.Lock();
        if (filter.Reserve(previewWidth, previewHeight, error)) return true;
    } catch (std::exception const& e) {
        *error = e.what();
    }
    i.dropReservation();
    return false;
}

std::shared_ptr<CardPicture> VulkanCardPreview::Finish(CardPreviewInput const& input, CardPreview const& how,
                                                       VulkanPreviewFilter& filter, std::string* error)
{
    Impl& i = *m_impl;
    std::lock_guard lock(i.mutex);
    const std::shared_ptr<Slot> slot = i.reserved;
    if (!slot || i.closed.load()) {
        i.dropReservation();
        *error = "the graphics device takes no more work";
        return nullptr;
    }
    const auto filterLock = filter.Lock();
    // The filter of another view may have run since Reserve.
    if (!filter.Reserve(input.previewWidth, input.previewHeight, error)) {
        i.dropReservation();
        return nullptr;
    }
    std::shared_ptr<GeometryBuffer> const& kept = i.reservedGeometry;
    try {
        i.finish(*slot, kept->buffer, input, how, filter);
    } catch (std::exception const& e) {
        // After a submission that the card may still run, `closed` lets no other picture in.
        i.dropReservation();
        *error = e.what();
        return nullptr;
    }
    const auto geometry = std::make_shared<const KeptGeometry>(kept, input.previewWidth, input.previewHeight);
    kept->reader = geometry;
    i.reservedGeometry.reset(); // the reader's now
    i.reserved.reset();
    return std::make_shared<Picture>(shared_from_this(), &i, slot, geometry, input.previewWidth, input.previewHeight);
}

void VulkanCardPreview::Cancel()
{
    std::lock_guard lock(m_impl->mutex);
    m_impl->dropReservation();
}

bool VulkanCardPreview::Trim(std::chrono::milliseconds unused, bool* freed)
{
    Impl& i = *m_impl;
    std::lock_guard lock(i.mutex);
    if (i.closed.load()) return true;
    if (std::chrono::steady_clock::now() - i.lastPicture < unused) return false;
    if (std::unique_lock reads(i.readMutex, std::try_to_lock); reads) {
        try {
            if (!i.reading || i.readDone(0)) i.destroyBuffer(i.readback);
        } catch (std::exception const&) {
            return true; // closed now
        }
    }
    const size_t before = i.slots.size();
    std::erase_if(i.slots, [&](std::shared_ptr<Slot> const& slot) {
        if (slot.use_count() > 1) return false;
        i.destroySlot(*slot);
        return true;
    });
    if (freed) *freed = i.slots.size() < before;
    std::erase_if(i.geometry, [&](std::shared_ptr<GeometryBuffer> const& one) {
        if (one->used.load(std::memory_order_acquire)) return false;
        i.destroyBuffer(one->buffer);
        return true;
    });
    return i.slots.empty() && i.geometry.empty();
}

void VulkanCardPreview::Close()
{
    // Under both locks: what a thread began under one of them is submitted.
    std::scoped_lock lock(m_impl->mutex, m_impl->readMutex);
    m_impl->closed.store(true);
}

void VulkanCardPreview::Shutdown(bool hung)
{
    Close();
    std::scoped_lock lock(m_impl->mutex, m_impl->readMutex);
    m_impl->dropReservation();
    // Who still holds a preview's ids and depth keeps them.
    for (auto const& one : m_impl->geometry)
        if (auto const reader = one->reader.lock()) reader->Leave();
    if (!hung && m_impl->d.device) m_impl->destroy();
}

} // namespace prism::device::vulkan

#else

namespace prism::device::vulkan {

bool CardPreviewSource(std::string* source, std::string*)
{
    source->clear();
    return true;
}

struct VulkanCardPreview::Impl {};

VulkanCardPreview::VulkanCardPreview(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
VulkanCardPreview::~VulkanCardPreview() = default;
std::shared_ptr<VulkanCardPreview> VulkanCardPreview::Create(CardPreviewDevice const&, std::string* error)
{
    *error = "previews stay on the card on Windows and Linux only";
    return nullptr;
}
bool VulkanCardPreview::Reserve(unsigned, unsigned, unsigned, unsigned, VulkanPreviewFilter&,
                                std::function<bool()> const&, std::string*)
{
    return false;
}
std::shared_ptr<CardPicture> VulkanCardPreview::Finish(CardPreviewInput const&, CardPreview const&,
                                                       VulkanPreviewFilter&, std::string*)
{
    return nullptr;
}
void VulkanCardPreview::Cancel() {}
bool VulkanCardPreview::Trim(std::chrono::milliseconds, bool*) { return true; }
void VulkanCardPreview::Close() {}
void VulkanCardPreview::Shutdown(bool) {}

} // namespace prism::device::vulkan

#endif
