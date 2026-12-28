#include "vulkan_preview_filter.h"

#include "vulkan_dispatch_grid.h"
#include "vulkan_material_calls.h"
#include "device/gpu/hlsl_compiler.h"
#include "device/gpu/shader_pack.h"
#include "device/gpu/shader_sources.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <format>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace prism::device::vulkan {

namespace {

// The push constants of shaders/gpu/vulkan/preview_filter.hlsl.
struct FilterParams {
    uint64_t colour = 0, guides = 0, prepared = 0, direct = 0, source = 0, target = 0, scale = 0, output = 0;
    uint32_t width = 0, height = 0, mode = 0;
    int32_t step = 0;
    uint32_t rowThreads = 0; // set by dispatch(): the threads per row of its dispatch
};
static_assert(sizeof(FilterParams) == 88);
enum FilterMode : uint32_t { kPrepare = 0, kFireflyScale = 1, kFireflyApply = 2, kVariance = 3, kPass = 4, kCombine = 5 };

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceSize size = 0;
    VkDeviceAddress address = 0;
};

enum class Memory { Device, Upload, Readback };

std::string VkText(const char* what, VkResult result) { return std::format("{} failed ({})", what, int(result)); }

void CheckVk(VkResult result, const char* what)
{
    if (result != VK_SUCCESS) throw std::runtime_error("preview filter: " + VkText(what, result));
}

// The SPIR-V of the filter (the shared functions, then the Vulkan entry
// point), compiled once with DXC and cached like the render kernel.
bool FilterSpirv(std::vector<char>* bytes, std::string* error)
{
    std::string source;
    if (!PreviewFilterSource(&source, error)) return false;
    if (gpu::PackedShader(source, gpu::HlslTarget::Spirv, {}, bytes) && PlausibleSpirv(*bytes)) return true;
    const auto directory = gpu::ShaderCacheDirectory("vulkan");
    const auto cached = directory /
        (gpu::SourceDigest(source + gpu::HlslCompilerSignature(gpu::HlslTarget::Spirv)) + ".spv");
    *bytes = ReadCacheFile(cached);
    if (PlausibleSpirv(*bytes)) return true;
    if (!gpu::CompileHlsl(source, gpu::HlslTarget::Spirv, directory, bytes, error)) return false;
    if (!PlausibleSpirv(*bytes)) {
        *error = "DXC produced no valid SPIR-V for the preview filter";
        return false;
    }
    WriteCacheFile(cached, bytes->data(), bytes->size());
    return true;
}

void Barrier(VkCommandBuffer commands, VkPipelineStageFlags from, VkAccessFlags written, VkPipelineStageFlags to,
             VkAccessFlags used)
{
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = written;
    barrier.dstAccessMask = used;
    vkCmdPipelineBarrier(commands, from, to, 0, 1, &barrier, 0, nullptr, 0, nullptr);
}

// A global barrier between dispatches: every write before is visible after.
void ComputeBarrier(VkCommandBuffer commands)
{
    Barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
}

} // namespace

bool PreviewFilterSource(std::string* source, std::string* error)
{
    std::string entry;
    if (!gpu::LoadShaderSource("gpu/preview_filter_common.hlsl", source) ||
        !gpu::LoadShaderSource("gpu/vulkan/preview_filter.hlsl", &entry)) {
        *error = "the preview filter's shader source is missing";
        return false;
    }
    *source += "\n" + entry;
    return true;
}

struct VulkanPreviewFilter::Impl {
    PreviewFilterDevice d;
    VkPhysicalDeviceMemoryProperties memory{};
    std::mutex mutex; // one filter at a time
    // A submission timed out: nothing is destroyed or submitted again.
    bool hung = false;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkQueryPool timestamps = VK_NULL_HANDLE;
    float timestampPeriod = 1.0f;
    double gpuMilliseconds = 0.0;
    DispatchLimits dispatchLimits;
    Buffer input;   // host: the colour, then the guides
    Buffer work;    // device: the filtered light, the pass's other image, the prepared guides, the factors
    Buffer output;  // host: the filtered colour
    // A card with memory of its own copies the input there and the filtered colour back: shaders
    // take longer, and unevenly long, on the host's memory.
    bool copies = false;
    bool copied = false; // the last filter did
    Buffer images;  // device: the input, copied or made there; filter() puts the filtered colour in it

    ~Impl() { destroy(); }
    bool initialize(PreviewFilterDevice const& device, std::string* error);
    void destroy();
    uint32_t memoryType(uint32_t bits, VkMemoryPropertyFlags flags) const;
    void createBuffer(VkDeviceSize size, Memory kind, Buffer* buffer);
    void destroyBuffer(Buffer& buffer);
    void reserve(Buffer& buffer, VkDeviceSize size, Memory kind);
    void reserveWork(uint32_t count);
    bool reserveImages(VkDeviceSize size);
    void dispatch(VkCommandBuffer commands, FilterParams params, uint32_t count);
    void record(VkCommandBuffer commands, FilterParams base, int passes);
    void filter(PreviewFilterRequest const& request);
};

uint32_t VulkanPreviewFilter::Impl::memoryType(uint32_t bits, VkMemoryPropertyFlags flags) const
{
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & flags) == flags) return i;
    return ~0u;
}

void VulkanPreviewFilter::Impl::createBuffer(VkDeviceSize size, Memory kind, Buffer* buffer)
{
    *buffer = {};
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = std::max<VkDeviceSize>(16, size);
    info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                 VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    CheckVk(vkCreateBuffer(d.device, &info, nullptr, &buffer->buffer), "vkCreateBuffer");
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(d.device, buffer->buffer, &requirements);
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = ~0u;
    switch (kind) {
    case Memory::Device: type = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT); break;
    case Memory::Readback:
        // The host reads it: cached memory when there is some.
        type = memoryType(requirements.memoryTypeBits, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        [[fallthrough]];
    case Memory::Upload:
        if (type == ~0u) type = memoryType(requirements.memoryTypeBits, host);
        break;
    }
    VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.pNext = &flags;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = type;
    const VkResult allocated = type == ~0u ? VK_ERROR_OUT_OF_DEVICE_MEMORY
                                           : vkAllocateMemory(d.device, &allocation, nullptr, &buffer->memory);
    if (allocated != VK_SUCCESS) {
        vkDestroyBuffer(d.device, buffer->buffer, nullptr);
        *buffer = {};
        CheckVk(allocated, "vkAllocateMemory (the preview filter's images)");
    }
    vkBindBufferMemory(d.device, buffer->buffer, buffer->memory, 0);
    if (kind != Memory::Device) vkMapMemory(d.device, buffer->memory, 0, VK_WHOLE_SIZE, 0, &buffer->mapped);
    VkBufferDeviceAddressInfo address{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    address.buffer = buffer->buffer;
    buffer->address = vkGetBufferDeviceAddress(d.device, &address);
    buffer->size = info.size;
}

void VulkanPreviewFilter::Impl::destroyBuffer(Buffer& buffer)
{
    if (buffer.buffer) vkDestroyBuffer(d.device, buffer.buffer, nullptr);
    if (buffer.memory) vkFreeMemory(d.device, buffer.memory, nullptr);
    buffer = {};
}

void VulkanPreviewFilter::Impl::reserve(Buffer& buffer, VkDeviceSize size, Memory kind)
{
    if (buffer.size >= size) return;
    destroyBuffer(buffer);
    createBuffer(size, kind, &buffer);
}

// The memory of the passes over `count` pixels. Nothing on the card uses it.
void VulkanPreviewFilter::Impl::reserveWork(uint32_t count)
{
    reserve(work, VkDeviceSize(count) * (2 * 16 + 32 + 4), Memory::Device);
}

// False without device memory for the copies: the shader then works on the host's.
bool VulkanPreviewFilter::Impl::reserveImages(VkDeviceSize size)
{
    if (images.size >= size) return true;
    destroyBuffer(images);
    if (size > d.freeMemory()) return false;
    try {
        createBuffer(size, Memory::Device, &images);
    } catch (std::exception const&) {
        return false;
    }
    return true;
}

bool VulkanPreviewFilter::Impl::initialize(PreviewFilterDevice const& device, std::string* error)
{
    d = device;
    // The filter keeps signed zeros, infinities and NaNs as the host does.
    VkPhysicalDeviceVulkan12Properties controls{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceProperties2 properties2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties2.pNext = &controls;
    vkGetPhysicalDeviceProperties2(d.physical, &properties2);
    if (!controls.shaderSignedZeroInfNanPreserveFloat32) {
        *error = "the device cannot preserve signed zeros, infinities and NaNs in shaders";
        return false;
    }
    vkGetPhysicalDeviceMemoryProperties(d.physical, &memory);
    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT | VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    poolInfo.queueFamilyIndex = d.queueFamily;
    VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkQueryPoolCreateInfo queryInfo{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    queryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
    queryInfo.queryCount = 2;
    if (vkCreateCommandPool(d.device, &poolInfo, nullptr, &pool) != VK_SUCCESS ||
        vkCreateFence(d.device, &fenceInfo, nullptr, &fence) != VK_SUCCESS ||
        vkCreateQueryPool(d.device, &queryInfo, nullptr, &timestamps) != VK_SUCCESS) {
        *error = "cannot create the preview filter's command pool";
        return false;
    }
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(d.physical, &properties);
    timestampPeriod = properties.limits.timestampPeriod;
    copies = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    dispatchLimits = DispatchLimitsOf(properties.limits);
    // Test hook: PRISM_GPU_SIMULATE_PREVIEW_FILTER_FAILURE=1 fails the filter's creation.
    const char* simulate = std::getenv("PRISM_GPU_SIMULATE_PREVIEW_FILTER_FAILURE");
    if (simulate && std::string_view(simulate) == "1") {
        *error = "simulated failure (PRISM_GPU_SIMULATE_PREVIEW_FILTER_FAILURE)";
        return false;
    }
    std::vector<char> spirv;
    if (!FilterSpirv(&spirv, error)) return false;
    VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    moduleInfo.codeSize = spirv.size();
    moduleInfo.pCode = reinterpret_cast<const uint32_t*>(spirv.data());
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(d.device, &moduleInfo, nullptr, &module) != VK_SUCCESS) {
        *error = "cannot create the preview filter's shader module";
        return false;
    }
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(FilterParams)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    VkResult result = vkCreatePipelineLayout(d.device, &layoutInfo, nullptr, &layout);
    if (result == VK_SUCCESS) {
        VkComputePipelineCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        pipelineInfo.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        pipelineInfo.stage.module = module;
        pipelineInfo.stage.pName = "main";
        pipelineInfo.layout = layout;
        result = vkCreateComputePipelines(d.device, d.pipelineCache, 1, &pipelineInfo, nullptr, &pipeline);
    }
    vkDestroyShaderModule(d.device, module, nullptr);
    if (result != VK_SUCCESS) {
        *error = VkText("creating the preview filter's pipeline", result);
        return false;
    }
    return true;
}

void VulkanPreviewFilter::Impl::destroy()
{
    if (!d.device) return;
    if (hung) {
        // Leaked with the device.
        d.device = VK_NULL_HANDLE;
        return;
    }
    for (Buffer* buffer : {&input, &work, &output, &images}) destroyBuffer(*buffer);
    if (pipeline) vkDestroyPipeline(d.device, pipeline, nullptr);
    if (layout) vkDestroyPipelineLayout(d.device, layout, nullptr);
    if (fence) vkDestroyFence(d.device, fence, nullptr);
    if (pool) vkDestroyCommandPool(d.device, pool, nullptr);
    if (timestamps) vkDestroyQueryPool(d.device, timestamps, nullptr);
    pipeline = VK_NULL_HANDLE;
    layout = VK_NULL_HANDLE;
    fence = VK_NULL_HANDLE;
    pool = VK_NULL_HANDLE;
    timestamps = VK_NULL_HANDLE;
    d.device = VK_NULL_HANDLE;
}

void VulkanPreviewFilter::Impl::dispatch(VkCommandBuffer commands, FilterParams params, uint32_t count)
{
    const DispatchGrid grid = ComputeGrid((count + 63) / 64, dispatchLimits);
    if (grid.y == 0) throw std::runtime_error("preview filter: the image exceeds the device's dispatch limits");
    params.rowThreads = grid.x * 64;
    vkCmdPushConstants(commands, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), &params);
    vkCmdDispatch(commands, grid.x, grid.y, 1);
    ComputeBarrier(commands);
}

// The filter's passes over base.colour and base.guides into base.output, after reserveWork.
void VulkanPreviewFilter::Impl::record(VkCommandBuffer commands, FilterParams base, int passes)
{
    const uint32_t count = base.width * base.height;
    const VkDeviceSize image = VkDeviceSize(count) * 16;
    const VkDeviceAddress direct = work.address, directOther = work.address + image;
    base.prepared = work.address + 2 * image;
    base.scale = base.prepared + VkDeviceSize(count) * 32;
    base.direct = direct;
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);

    auto run = [&](FilterMode mode, auto&& set) {
        FilterParams params = base;
        params.mode = mode;
        set(params);
        dispatch(commands, params, count);
    };
    run(kPrepare, [](FilterParams&) {});
    run(kFireflyScale, [](FilterParams&) {});
    run(kFireflyApply, [](FilterParams&) {});
    // The variance into the other image, then the passes back and forth.
    run(kVariance, [&](FilterParams& p) { p.source = direct; p.target = directOther; });
    VkDeviceAddress from = directOther, to = direct;
    for (int pass = 0; pass < passes; ++pass) {
        run(kPass, [&](FilterParams& p) {
            p.source = from;
            p.target = to;
            p.step = 1 << pass;
        });
        std::swap(from, to);
    }
    run(kCombine, [&](FilterParams& p) { p.direct = from; });
}

void VulkanPreviewFilter::Impl::filter(PreviewFilterRequest const& request)
{
    if (hung) throw std::runtime_error("preview filter: " + FenceTimeoutError());
    const uint32_t count = request.width * request.height;
    const VkDeviceSize image = VkDeviceSize(count) * 16;
    reserve(input, image + VkDeviceSize(count) * 16, Memory::Upload);
    reserveWork(count);
    reserve(output, image, Memory::Readback);
    copied = copies && reserveImages(image * 2);
    std::memcpy(input.mapped, request.colour, size_t(image));
    std::memcpy(static_cast<char*>(input.mapped) + image, request.guides, size_t(count) * 16);

    FilterParams base;
    base.colour = copied ? images.address : input.address;
    base.guides = base.colour + image;
    base.output = copied ? images.address : output.address;
    base.width = request.width;
    base.height = request.height;

    VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    info.commandPool = pool;
    info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    info.commandBufferCount = 1;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    CheckVk(vkAllocateCommandBuffers(d.device, &info, &commands), "vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(commands, &beginInfo);
    vkCmdResetQueryPool(commands, timestamps, 0, 2);
    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timestamps, 0);
    if (copied) {
        const VkBufferCopy whole{0, 0, image * 2};
        vkCmdCopyBuffer(commands, input.buffer, images.buffer, 1, &whole);
        Barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }
    record(commands, base, request.passes);
    if (copied) {
        Barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        const VkBufferCopy filtered{0, 0, image};
        vkCmdCopyBuffer(commands, images.buffer, output.buffer, 1, &filtered);
    }
    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamps, 1);
    // The host reads the output.
    Barrier(commands, copied ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            copied ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
            VK_ACCESS_HOST_READ_BIT);
    vkEndCommandBuffer(commands);

    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    vkResetFences(d.device, 1, &fence);
    const int64_t submitTime = d.cardClock ? frame_timeline::Now() : 0;
    VkResult result;
    {
        std::lock_guard lock(*d.queueMutex);
        result = vkQueueSubmit(d.queue, 1, &submit, fence);
    }
    if (result == VK_SUCCESS) result = vkWaitForFences(d.device, 1, &fence, VK_TRUE, FenceTimeoutNanoseconds());
    if (result == VK_TIMEOUT) {
        // The GPU may still run it: its command buffer and every object stay.
        hung = true;
        throw std::runtime_error("preview filter: " + FenceTimeoutError());
    }
    vkFreeCommandBuffers(d.device, pool, 1, &commands);
    CheckVk(result, "the preview filter's submission");
    uint64_t ticks[2] = {0, 0};
    if (vkGetQueryPoolResults(d.device, timestamps, 0, 2, sizeof(ticks), ticks, sizeof(uint64_t),
                              VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        gpuMilliseconds = double(ticks[1] - ticks[0]) * timestampPeriod * 1e-6;
        if (d.cardClock)
            d.cardClock->Record(frame_timeline::Event::Filter, ticks, submitTime, frame_timeline::Now());
    }
    std::memcpy(request.colour, output.mapped, size_t(image));
}

VulkanPreviewFilter::VulkanPreviewFilter(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
VulkanPreviewFilter::~VulkanPreviewFilter() = default;

std::unique_ptr<VulkanPreviewFilter> VulkanPreviewFilter::Create(PreviewFilterDevice const& device, std::string* error)
{
    auto impl = std::make_unique<Impl>();
    if (!impl->initialize(device, error)) return nullptr;
    return std::unique_ptr<VulkanPreviewFilter>(new VulkanPreviewFilter(std::move(impl)));
}

bool VulkanPreviewFilter::Filter(PreviewFilterRequest const& request, std::string* error)
{
    if (!request.colour || !request.guides || request.width == 0 || request.height == 0) return false;
    std::lock_guard lock(m_impl->mutex);
    try {
        m_impl->filter(request);
        return true;
    } catch (std::exception const& e) {
        if (error) *error = e.what();
        return false;
    }
}

std::unique_lock<std::mutex> VulkanPreviewFilter::Lock() { return std::unique_lock(m_impl->mutex); }

bool VulkanPreviewFilter::Reserve(unsigned width, unsigned height, std::string* error)
{
    const uint32_t count = width * height;
    try {
        if (m_impl->hung) throw std::runtime_error("preview filter: " + FenceTimeoutError());
        m_impl->reserveWork(count);
        if (m_impl->reserveImages(VkDeviceSize(count) * 32)) return true;
        *error = "too little device memory is free";
    } catch (std::exception const& e) {
        *error = e.what();
    }
    return false;
}

VkDeviceAddress VulkanPreviewFilter::Input() const { return m_impl->images.address; }

bool VulkanPreviewFilter::Record(VkCommandBuffer commands, VkDeviceAddress output, unsigned width, unsigned height,
                                 int passes, std::string* error)
{
    FilterParams base;
    base.colour = Input();
    base.guides = base.colour + VkDeviceSize(width) * height * 16;
    base.output = output;
    base.width = width;
    base.height = height;
    try {
        m_impl->record(commands, base, passes);
        return true;
    } catch (std::exception const& e) {
        if (error) *error = e.what();
        return false;
    }
}

double VulkanPreviewFilter::LastGpuMilliseconds() const { return m_impl->gpuMilliseconds; }
bool VulkanPreviewFilter::LastCopied() const { return m_impl->copied; }

} // namespace prism::device::vulkan
