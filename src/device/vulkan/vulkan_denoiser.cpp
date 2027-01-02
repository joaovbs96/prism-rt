// vk_oidn behind the Denoiser interface (vulkan_denoiser.h, docs/denoising.md).

#include "vulkan_denoiser.h"

#include "vulkan_dispatch_grid.h"
#include "vulkan_material_calls.h"
#include "core/utf8_path.h"
#include "device/gpu/gpu_device.h"
#include "device/gpu/hlsl_compiler.h"
#include "device/gpu/shader_pack.h"
#include "device/gpu/shader_sources.h"
#include "device/gpu/shader_failure.h"

#include <vk_oidn/vk_oidn.h>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace prism::device::vulkan {

namespace {

bool Has(std::vector<VkExtensionProperties> const& extensions, const char* name)
{
    for (auto const& e : extensions)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

std::string VulkanError(const char* what, VkResult result)
{
    return std::format("{} failed (VkResult {}{})", what, int(result),
                       result == VK_ERROR_DEVICE_LOST ? ": device lost" : "");
}

// The denoiser's images: RGBA float, 16 bytes per pixel. In `images`
// (device memory): the inputs, the prefiltered guides and the output.
enum ImageSlot { kColor, kAlbedo, kNormal, kCleanAlbedo, kCleanNormal, kOutput, kImageCount };

// The push constants of shaders/gpu/vulkan/denoise.hlsl.
struct PassParams {
    uint64_t source = 0, scales = 0, color = 0, albedo = 0, normal = 0;
    uint32_t count = 0, mode = 0;
    uint32_t rowThreads = 0, unused = 0; // set by pass(): the threads per row of its dispatch
};
static_assert(sizeof(PassParams) == 56);
enum PassMode : uint32_t { kResolve = 0, kNormalToUnit = 1, kNormalFromUnit = 2, kResolveGuides = 3 };

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceSize size = 0;
    VkDeviceAddress address = 0;
};

enum class Memory { Device, Upload, Readback };

} // namespace

bool EnableDenoiseFeatures(VkPhysicalDevice physical, VkPhysicalDeviceFeatures2& features,
                           VkPhysicalDeviceVulkan11Features& vulkan11, VkPhysicalDeviceVulkan12Features& vulkan12,
                           VkPhysicalDeviceVulkan13Features& vulkan13,
                           VkPhysicalDeviceCooperativeMatrixFeaturesKHR& coopMat, bool* cooperativeMatrix,
                           std::vector<const char*>& extensions, std::string* missing)
{
    *cooperativeMatrix = false;
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> available(count);
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, available.data());
    const bool hasCoopMat = Has(available, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME);

    VkPhysicalDeviceCooperativeMatrixFeaturesKHR coopQuery{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR};
    VkPhysicalDeviceVulkan13Features query13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features query12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan11Features query11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    query.pNext = &query11;
    query11.pNext = &query12;
    query12.pNext = &query13;
    if (hasCoopMat) query13.pNext = &coopQuery;
    vkGetPhysicalDeviceFeatures2(physical, &query);

    // vk_oidn::enableRequiredFeatures' list, without the storage image
    // features (PrismRT passes buffers, not image views).
    std::string absent;
    auto need = [&](VkBool32 value, const char* name) {
        if (value) return;
        if (!absent.empty()) absent += ", ";
        absent += name;
    };
    need(query.features.shaderInt64, "shaderInt64");
    need(query.features.shaderInt16, "shaderInt16");
    need(query11.storageBuffer16BitAccess, "storageBuffer16BitAccess");
    need(query12.bufferDeviceAddress, "bufferDeviceAddress");
    need(query12.shaderFloat16, "shaderFloat16");
    need(query12.vulkanMemoryModel, "vulkanMemoryModel");
    need(query12.vulkanMemoryModelDeviceScope, "vulkanMemoryModelDeviceScope");
    need(query13.maintenance4, "maintenance4");
    need(query13.subgroupSizeControl, "subgroupSizeControl");
    need(query13.computeFullSubgroups, "computeFullSubgroups");
    if (!absent.empty()) {
        if (missing) *missing = "the device lacks " + absent;
        return false;
    }
    features.features.shaderInt64 = VK_TRUE;
    features.features.shaderInt16 = VK_TRUE;
    vulkan11.storageBuffer16BitAccess = VK_TRUE;
    vulkan12.bufferDeviceAddress = VK_TRUE;
    vulkan12.shaderFloat16 = VK_TRUE;
    vulkan12.vulkanMemoryModel = VK_TRUE;
    vulkan12.vulkanMemoryModelDeviceScope = VK_TRUE;
    vulkan13.maintenance4 = VK_TRUE;
    vulkan13.subgroupSizeControl = VK_TRUE;
    vulkan13.computeFullSubgroups = VK_TRUE;
    // Tensor cores, when present (vk_oidn uses them by default on NVIDIA).
    if (hasCoopMat && coopQuery.cooperativeMatrix) {
        coopMat.cooperativeMatrix = VK_TRUE;
        *cooperativeMatrix = true;
        extensions.push_back(VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME);
    }
    return true;
}

struct VulkanDenoiser::Impl {
    DenoiseDevice d;
    VkPhysicalDeviceMemoryProperties memory{};
    std::mutex mutex; // one denoise at a time
    bool shutdown = false;
    // A submission timed out (submit): nothing is destroyed or submitted again.
    bool hung = false;
    // A GPU denoise failed (the first error): later denoises of host images
    // use OIDN's CPU device, and DenoiseAccumulation throws (its caller then
    // denoises its host images).
    std::string failure;
    void fail(std::string const& what);
    std::unique_ptr<vkoidn::Context> context;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;

    // The filters of the current size and settings.
    struct Key {
        unsigned width = 0, height = 0;
        DenoiseSettings settings;
        bool albedo = false, normal = false;
        bool operator==(Key const&) const = default;
    } key;
    bool haveFilters = false;
    std::unique_ptr<vkoidn::Denoiser> color, albedoFilter, normalFilter;

    Buffer images;   // device: kImageCount images
    Buffer upload;   // host: colour, albedo, normal
    Buffer readback; // host: the output
    Buffer scales;   // host: 1 / samples per pixel (DenoiseAccumulation)
    // GPU time of each denoise (PRISM_GPU_VERBOSE).
    VkQueryPool timestamps = VK_NULL_HANDLE;
    float timestampPeriod = 1.0f;
    vulkan::DispatchLimits dispatchLimits;
    // Test hook (PRISM_TEST_DENOISE_RESOLVE): the output is the resolved colour.
    bool resolveOnly = false;

    ~Impl() { destroy(); }
    void destroy();
    bool initialize(DenoiseDevice const& device, std::string* error);
    uint32_t memoryType(uint32_t bits, VkMemoryPropertyFlags flags) const;
    void createBuffer(VkDeviceSize size, Memory kind, Buffer* buffer);
    void destroyBuffer(Buffer& buffer);
    void reserve(Buffer& buffer, VkDeviceSize size, Memory kind);
    VkCommandBuffer begin();
    void submit(VkCommandBuffer commands);
    void ensureFilters(Key const& wanted);
    void pass(VkCommandBuffer commands, PassParams params);
    // Records the denoise of the images in `images` (filled by `fill`, which
    // records into the command buffer) and reads the output back.
    // cancel (DenoiseRequest::cancel, may be null) is read before the work
    // and between the networks, each a submission of its own: a set flag
    // throws DenoiseCancelled there.
    template <typename Fill> void run(Key const& wanted, Fill&& fill, std::atomic<bool> const* cancel = nullptr);
    vkoidn::BufferImage image(ImageSlot slot) const
    {
        const VkDeviceSize bytes = VkDeviceSize(key.width) * key.height * 16;
        return {images.address + bytes * slot, vkoidn::Format::eFloat, 3, 16, 0};
    }
};

namespace {

void Check(vkoidn::Result result, const char* what)
{
    if (result != vkoidn::Result::eSuccess)
        throw std::runtime_error(std::format("vk_oidn: {}: {}", what, vkoidn::getResultString(result)));
}

void CheckVk(VkResult result, const char* what)
{
    if (result != VK_SUCCESS) throw std::runtime_error("vk_oidn denoiser: " + VulkanError(what, result));
}

// A global barrier: everything `src` wrote is visible to `dst`.
void Barrier(VkCommandBuffer commands, VkPipelineStageFlags srcStage, VkAccessFlags srcAccess,
             VkPipelineStageFlags dstStage, VkAccessFlags dstAccess)
{
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = srcAccess;
    barrier.dstAccessMask = dstAccess;
    vkCmdPipelineBarrier(commands, srcStage, dstStage, 0, 1, &barrier, 0, nullptr, 0, nullptr);
}

void ComputeBarrier(VkCommandBuffer commands)
{
    Barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
}

vkoidn::Quality ToVkOidn(DenoiseQuality quality)
{
    switch (quality) {
    case DenoiseQuality::Fast: return vkoidn::Quality::eFast;
    case DenoiseQuality::Balanced: return vkoidn::Quality::eBalanced;
    case DenoiseQuality::High: return vkoidn::Quality::eHigh;
    }
    return vkoidn::Quality::eHigh;
}

// OIDN's prefilter weights for a quality (core/rt_filter.cpp: the albedo and
// normal models have a base and a large network; fast uses the base one).
std::string PrefilterModel(const char* base, DenoiseQuality quality)
{
    return quality == DenoiseQuality::High ? std::string(base) + "_large" : std::string(base);
}

// OIDN's albedo and normal prefilter networks in vk_oidn's format
// (tools/ci/fetch_vk_oidn.ps1's prefilter\*.vkoidnw), read from a directory:
// PRISM_VK_OIDN_WEIGHTS, else vk_oidn/ next to the loaded prism module, where
// the build, the install and the wheel put them.
constexpr const char* kPrefilterModels[] = {"rt_alb", "rt_alb_large", "rt_nrm", "rt_nrm_large"};

std::filesystem::path PrefilterWeightsDirectory()
{
    if (const char* dir = Utf8Getenv("PRISM_VK_OIDN_WEIGHTS"); dir && *dir) return Utf8Path(dir);
#ifdef _WIN32
    HMODULE self = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&PrefilterWeightsDirectory), &self)) {
        std::wstring path(MAX_PATH, L'\0');
        DWORD length = 0;
        while ((length = GetModuleFileNameW(self, path.data(), DWORD(path.size()))) == path.size())
            path.resize(path.size() * 2);
        path.resize(length);
        return std::filesystem::path(path).parent_path() / "vk_oidn";
    }
#else
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(&PrefilterWeightsDirectory), &info) && info.dli_fname && *info.dli_fname)
        return std::filesystem::absolute(info.dli_fname).parent_path() / "vk_oidn";
#endif
    return std::filesystem::path("vk_oidn");
}

std::filesystem::path PrefilterWeightsFile(std::string const& model)
{
    return PrefilterWeightsDirectory() / (model + ".vkoidnw");
}

// Empty when every prefilter network is there, else which one is missing.
std::string MissingPrefilterWeights()
{
    std::error_code ignored;
    for (const char* model : kPrefilterModels)
        if (!std::filesystem::is_regular_file(PrefilterWeightsFile(model), ignored))
            return "vk_oidn's prefilter weights are missing (" + Utf8(PrefilterWeightsFile(model)) +
                   "; PRISM_VK_OIDN_WEIGHTS names their directory)";
    return {};
}

// A network's file in 8-byte aligned words; empty when it cannot be read.
std::vector<uint64_t> ReadPrefilterWeights(std::string const& model, size_t* bytes)
{
    *bytes = 0;
    std::ifstream file(PrefilterWeightsFile(model), std::ios::binary | std::ios::ate);
    if (!file) return {};
    const std::streamoff size = file.tellg();
    if (size <= 0) return {};
    std::vector<uint64_t> words((size_t(size) + 7) / 8, 0);
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(words.data()), size)) return {};
    *bytes = size_t(size);
    return words;
}

// The SPIR-V of shaders/gpu/vulkan/denoise.hlsl, compiled once with DXC and
// cached like the render kernel.
bool PassSpirv(std::vector<char>* bytes, std::string* error)
{
    std::string source;
    if (!DenoiserPassSource(&source, error)) return false;
    if (gpu::PackedShader(source, gpu::HlslTarget::Spirv, {}, bytes) && PlausibleSpirv(*bytes)) return true;
    const auto directory = gpu::ShaderCacheDirectory("vulkan");
    const auto cached = directory /
        (gpu::SourceDigest(source + gpu::HlslCompilerSignature(gpu::HlslTarget::Spirv)) + ".spv");
    *bytes = ReadCacheFile(cached);
    if (PlausibleSpirv(*bytes)) return true;
    if (!gpu::CompileHlsl(source, gpu::HlslTarget::Spirv, directory, bytes, error)) return false;
    if (!PlausibleSpirv(*bytes)) {
        *error = "DXC produced no valid SPIR-V for the denoiser's passes";
        return false;
    }
    WriteCacheFile(cached, bytes->data(), bytes->size());
    return true;
}

} // namespace

bool DenoiserPassSource(std::string* source, std::string* error)
{
    if (gpu::LoadShaderSource("gpu/vulkan/denoise.hlsl", source)) return true;
    *error = "the denoiser's shader source is missing";
    return false;
}

uint32_t VulkanDenoiser::Impl::memoryType(uint32_t bits, VkMemoryPropertyFlags flags) const
{
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & flags) == flags) return i;
    return ~0u;
}

void VulkanDenoiser::Impl::createBuffer(VkDeviceSize size, Memory kind, Buffer* buffer)
{
    *buffer = {};
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = std::max<VkDeviceSize>(16, size);
    info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                 VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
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
        CheckVk(allocated, "vkAllocateMemory (the denoiser's images)");
    }
    vkBindBufferMemory(d.device, buffer->buffer, buffer->memory, 0);
    if (kind != Memory::Device) vkMapMemory(d.device, buffer->memory, 0, VK_WHOLE_SIZE, 0, &buffer->mapped);
    VkBufferDeviceAddressInfo address{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    address.buffer = buffer->buffer;
    buffer->address = vkGetBufferDeviceAddress(d.device, &address);
    buffer->size = info.size;
}

void VulkanDenoiser::Impl::destroyBuffer(Buffer& buffer)
{
    if (buffer.buffer) vkDestroyBuffer(d.device, buffer.buffer, nullptr);
    if (buffer.memory) vkFreeMemory(d.device, buffer.memory, nullptr);
    buffer = {};
}

void VulkanDenoiser::Impl::reserve(Buffer& buffer, VkDeviceSize size, Memory kind)
{
    if (buffer.size >= size) return;
    destroyBuffer(buffer);
    createBuffer(size, kind, &buffer);
}

bool VulkanDenoiser::Impl::initialize(DenoiseDevice const& device, std::string* error)
{
    d = device;
    vkGetPhysicalDeviceMemoryProperties(d.physical, &memory);
    vkoidn::ContextCreateInfo info;
    info.instance = d.instance;
    info.physicalDevice = d.physical;
    info.device = d.device;
    info.getInstanceProcAddr = vkGetInstanceProcAddr;
    info.getDeviceProcAddr = vkGetDeviceProcAddr;
    info.enabledExtensions = d.extensions.data();
    info.enabledExtensionCount = uint32_t(d.extensions.size());
    info.pipelineCache = d.pipelineCache;
    if (const vkoidn::Result r = vkoidn::Context::create(info, context); r != vkoidn::Result::eSuccess) {
        *error = std::string("vk_oidn cannot run on this device (") + vkoidn::getResultString(r) + ")";
        return false;
    }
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
        *error = "cannot create the denoiser's command pool";
        return false;
    }
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(d.physical, &properties);
    timestampPeriod = properties.limits.timestampPeriod;
    dispatchLimits = vulkan::DispatchLimitsOf(properties.limits);
    std::vector<char> spirv;
    // The denoiser's own shader: a failure denoises with OIDN's CPU device.
    auto shaderFailed = [&] {
        gpu::ReportShaderFailure("PrismRT Vulkan: the GPU denoiser's shader failed; denoising with OIDN's CPU "
                                 "device instead: " + *error,
                                 gpu::ShaderFailureEffect::Degraded);
        return false;
    };
    if (!PassSpirv(&spirv, error)) return shaderFailed();
    VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    moduleInfo.codeSize = spirv.size();
    moduleInfo.pCode = reinterpret_cast<const uint32_t*>(spirv.data());
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(d.device, &moduleInfo, nullptr, &module) != VK_SUCCESS) {
        *error = "cannot create the denoiser's shader module";
        return shaderFailed();
    }
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PassParams)};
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
        *error = VulkanError("creating the denoiser's pipeline", result);
        return shaderFailed();
    }
    return true;
}

void VulkanDenoiser::Impl::destroy()
{
    if (!d.device) return;
    if (hung) {
        // Leaked with the device (VulkanDevice::Impl::hung).
        (void)color.release();
        (void)albedoFilter.release();
        (void)normalFilter.release();
        (void)context.release();
        haveFilters = false;
        d.device = VK_NULL_HANDLE;
        return;
    }
    color.reset();
    albedoFilter.reset();
    normalFilter.reset();
    haveFilters = false;
    for (Buffer* buffer : {&images, &upload, &readback, &scales}) destroyBuffer(*buffer);
    if (pipeline) vkDestroyPipeline(d.device, pipeline, nullptr);
    if (layout) vkDestroyPipelineLayout(d.device, layout, nullptr);
    if (fence) vkDestroyFence(d.device, fence, nullptr);
    if (pool) vkDestroyCommandPool(d.device, pool, nullptr);
    if (timestamps) vkDestroyQueryPool(d.device, timestamps, nullptr);
    timestamps = VK_NULL_HANDLE;
    pipeline = VK_NULL_HANDLE;
    layout = VK_NULL_HANDLE;
    fence = VK_NULL_HANDLE;
    pool = VK_NULL_HANDLE;
    context.reset();
    d.device = VK_NULL_HANDLE;
}

VkCommandBuffer VulkanDenoiser::Impl::begin()
{
    VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    info.commandPool = pool;
    info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    info.commandBufferCount = 1;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    CheckVk(vkAllocateCommandBuffers(d.device, &info, &commands), "vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(commands, &beginInfo);
    return commands;
}

void VulkanDenoiser::Impl::submit(VkCommandBuffer commands)
{
    vkEndCommandBuffer(commands);
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount = 1;
    info.pCommandBuffers = &commands;
    if (hung) {
        vkFreeCommandBuffers(d.device, pool, 1, &commands);
        throw std::runtime_error("vk_oidn denoiser: " + FenceTimeoutError());
    }
    vkResetFences(d.device, 1, &fence);
    VkResult result;
    {
        std::lock_guard lock(*d.queueMutex);
        result = vkQueueSubmit(d.queue, 1, &info, fence);
    }
    if (result == VK_SUCCESS) result = vkWaitForFences(d.device, 1, &fence, VK_TRUE, FenceTimeoutNanoseconds());
    if (result == VK_TIMEOUT) {
        // The GPU may still run it: its command buffer and every object stay.
        hung = true;
        throw std::runtime_error("vk_oidn denoiser: " + FenceTimeoutError());
    }
    vkFreeCommandBuffers(d.device, pool, 1, &commands);
    CheckVk(result, "the denoise submission");
}

void VulkanDenoiser::Impl::ensureFilters(Key const& wanted)
{
    if (haveFilters && key == wanted) return;
    color.reset();
    albedoFilter.reset();
    normalFilter.reset();
    haveFilters = false;
    key = wanted;
    const bool prefilter = wanted.settings.prefilter && wanted.albedo;
    VkCommandBuffer commands = begin();
    try {
        // OIDN's colour filter: the guides it has, clean once prefiltered.
        vkoidn::DenoiserCreateInfo info;
        info.width = wanted.width;
        info.height = wanted.height;
        info.hdr = wanted.settings.hdr;
        info.albedo = wanted.albedo;
        info.normal = wanted.normal;
        info.cleanAux = prefilter;
        info.quality = ToVkOidn(wanted.settings.quality);
        Check(vkoidn::Denoiser::create(*context, commands, info, color), "creating the colour filter");
        if (prefilter) {
            // OIDN's albedo filter: LDR, sRGB transfer (srgb off); its normal
            // filter: LDR, linear transfer, on [0, 1] normals (kNormalToUnit).
            auto create = [&](const char* base, bool srgb, std::unique_ptr<vkoidn::Denoiser>* filter) {
                const std::string model = PrefilterModel(base, wanted.settings.quality);
                vkoidn::DenoiserCreateInfo guide;
                guide.width = wanted.width;
                guide.height = wanted.height;
                guide.hdr = false;
                guide.srgb = srgb;
                guide.quality = info.quality;
                // Valid until Denoiser::create returns, which uploads them.
                const std::vector<uint64_t> weights = ReadPrefilterWeights(model, &guide.weightsByteSize);
                if (weights.empty())
                    throw std::runtime_error("vk_oidn: cannot read " + Utf8(PrefilterWeightsFile(model)));
                guide.weights = weights.data();
                Check(vkoidn::Denoiser::create(*context, commands, guide, *filter),
                      ("creating the " + model + " prefilter").c_str());
            };
            create("rt_alb", false, &albedoFilter);
            if (wanted.normal) create("rt_nrm", true, &normalFilter);
        }
    } catch (...) {
        vkEndCommandBuffer(commands);
        vkFreeCommandBuffers(d.device, pool, 1, &commands);
        throw;
    }
    // The weights' uploads, before any denoise.
    submit(commands);
    haveFilters = true;
    if (gpu::GpuVerbose()) {
        uint64_t bytes = color->getMemoryUsage();
        if (albedoFilter) bytes += albedoFilter->getMemoryUsage();
        if (normalFilter) bytes += normalFilter->getMemoryUsage();
        std::cerr << std::format("PrismRT Vulkan: vk_oidn filters for {}x{} ({}{}): {} MiB, {} tile(s)\n",
                                 wanted.width, wanted.height, color->getWeightsName(),
                                 prefilter ? ", prefiltered guides" : "", bytes >> 20, color->getTileCount());
    }
}

void VulkanDenoiser::Impl::pass(VkCommandBuffer commands, PassParams params)
{
    // Past the device's group count limit the pixels continue in further rows.
    const vulkan::DispatchGrid grid = vulkan::ComputeGrid((params.count + 63) / 64, dispatchLimits);
    if (grid.y == 0)
        throw std::runtime_error(std::format("vk_oidn denoiser: {} pixels exceed the device's dispatch limits",
                                             params.count));
    params.rowThreads = grid.x * 64u;
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdPushConstants(commands, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), &params);
    vkCmdDispatch(commands, grid.x, grid.y, 1);
}

void VulkanDenoiser::Impl::fail(std::string const& what)
{
    if (!failure.empty()) return;
    failure = what;
    std::cerr << "PrismRT Vulkan: warning: the GPU denoiser failed (" << what
              << "); denoising with OIDN's CPU device from now on\n";
}

template <typename Fill> void VulkanDenoiser::Impl::run(Key const& wanted, Fill&& fill, std::atomic<bool> const* cancel)
{
    // Test hook: PRISM_GPU_SIMULATE_DENOISE_FAILURE=1 fails the first GPU
    // denoise, =lost as a lost device would.
    static std::atomic<int> simulate = [] {
        const char* value = std::getenv("PRISM_GPU_SIMULATE_DENOISE_FAILURE");
        const std::string_view v = value ? value : "";
        return v == "lost" ? 2 : v == "1" ? 1 : 0;
    }();
    if (const int mode = simulate.exchange(0))
        throw std::runtime_error(std::string("vk_oidn denoiser: simulated failure "
                                             "(PRISM_GPU_SIMULATE_DENOISE_FAILURE)") +
                                 (mode == 2 ? ": device lost" : ""));
    auto cancelled = [cancel] { return cancel && cancel->load(std::memory_order_relaxed); };
    if (cancelled()) throw DenoiseCancelled();
    const auto start = std::chrono::steady_clock::now();
    ensureFilters(wanted);
    const auto filtered = std::chrono::steady_clock::now();
    const VkDeviceSize count = VkDeviceSize(wanted.width) * wanted.height, bytes = count * 16;
    reserve(images, bytes * kImageCount, Memory::Device);
    reserve(readback, bytes, Memory::Readback);
    const bool prefilter = albedoFilter != nullptr;
    const int64_t submitTime = d.cardClock ? frame_timeline::Now() : 0;
    VkCommandBuffer commands = begin();
    vkCmdResetQueryPool(commands, timestamps, 0, 2);
    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timestamps, 0);
    // Earlier submissions (the render's dispatches into the accumulation,
    // the last denoise's reads of these images) come first.
    Barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT |
                VK_ACCESS_SHADER_WRITE_BIT);
    // Submits what is recorded: a submission per network stays clear of the
    // display driver's time limit, and a cancel skips the networks after it.
    auto nextSubmission = [&] {
        submit(std::exchange(commands, VK_NULL_HANDLE));
        if (cancelled()) throw DenoiseCancelled();
        commands = begin();
        ComputeBarrier(commands);
    };
    // fill() leaves the colour and the guides in `images`, written by
    // transfers or compute shaders.
    try {
        fill(commands);
        Barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        if (prefilter && !resolveOnly) {
            vkoidn::DenoiseInputs albedo;
            albedo.color = image(kAlbedo);
            albedo.output = image(kCleanAlbedo);
            Check(albedoFilter->cmdDenoise(commands, albedo), "the albedo prefilter");
            nextSubmission();
            if (normalFilter) {
                const uint32_t pixels = uint32_t(count);
                pass(commands, {image(kNormal).address, 0, image(kNormal).address, 0, 0, pixels, kNormalToUnit});
                ComputeBarrier(commands);
                vkoidn::DenoiseInputs normal;
                normal.color = image(kNormal);
                normal.output = image(kCleanNormal);
                Check(normalFilter->cmdDenoise(commands, normal), "the normal prefilter");
                ComputeBarrier(commands);
                pass(commands, {image(kCleanNormal).address, 0, image(kCleanNormal).address, 0, 0, pixels,
                                kNormalFromUnit});
                nextSubmission();
            }
        }
        vkoidn::DenoiseInputs inputs;
        inputs.color = image(kColor);
        inputs.output = image(kOutput);
        if (wanted.albedo) inputs.albedo = image(prefilter ? kCleanAlbedo : kAlbedo);
        if (wanted.normal) inputs.normal = image(prefilter ? kCleanNormal : kNormal);
        if (!resolveOnly) Check(color->cmdDenoise(commands, inputs), "the colour filter");
    } catch (...) {
        if (commands) {
            vkEndCommandBuffer(commands);
            vkFreeCommandBuffers(d.device, pool, 1, &commands);
        }
        throw;
    }
    Barrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT);
    VkBufferCopy region{bytes * (resolveOnly ? kColor : kOutput), 0, bytes};
    vkCmdCopyBuffer(commands, images.buffer, readback.buffer, 1, &region);
    Barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
            VK_ACCESS_HOST_READ_BIT);
    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamps, 1);
    submit(commands);
    if (gpu::GpuVerbose() || d.cardClock) {
        uint64_t ticks[2] = {};
        double gpuMilliseconds = -1.0;
        if (vkGetQueryPoolResults(d.device, timestamps, 0, 2, sizeof(ticks), ticks, sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            gpuMilliseconds = double(ticks[1] - ticks[0]) * timestampPeriod * 1e-6;
            if (d.cardClock)
                d.cardClock->Record(frame_timeline::Event::Denoise, ticks, submitTime, frame_timeline::Now());
        }
        if (!gpu::GpuVerbose()) return;
        auto const end = std::chrono::steady_clock::now();
        std::cerr << std::format("PrismRT Vulkan: vk_oidn denoise {}x{}: filters {:.1f} ms, submission {:.1f} ms "
                                 "(GPU {:.2f} ms)\n", wanted.width, wanted.height,
                                 std::chrono::duration<double, std::milli>(filtered - start).count(),
                                 std::chrono::duration<double, std::milli>(end - filtered).count(), gpuMilliseconds);
    }
}

std::shared_ptr<VulkanDenoiser> VulkanDenoiser::Create(DenoiseDevice const& device, std::string* error)
{
    // Without the prefilter networks the device denoises with OIDN's CPU device.
    if (std::string missing = MissingPrefilterWeights(); !missing.empty()) {
        if (error) *error = std::move(missing);
        return nullptr;
    }
    auto impl = std::make_unique<Impl>();
    std::string reason;
    if (!impl->initialize(device, &reason)) {
        if (error) *error = reason;
        return nullptr;
    }
    return std::shared_ptr<VulkanDenoiser>(new VulkanDenoiser(std::move(impl)));
}

VulkanDenoiser::VulkanDenoiser(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}

VulkanDenoiser::~VulkanDenoiser() { Shutdown(); }

void VulkanDenoiser::Shutdown()
{
    std::lock_guard lock(m_impl->mutex);
    m_impl->destroy();
    m_impl->shutdown = true;
}

std::string VulkanDenoiser::Name() const
{
    std::lock_guard lock(m_impl->mutex);
    if (m_impl->shutdown) return "OIDN CPU (the Vulkan device was released)";
    if (!m_impl->failure.empty()) return "OIDN CPU (after a vk_oidn failure)";
    return std::format("vk_oidn {}.{}.{} Vulkan ({})", VK_OIDN_VERSION_MAJOR, VK_OIDN_VERSION_MINOR,
                       VK_OIDN_VERSION_PATCH,
                       m_impl->context->isCooperativeMatrixEnabled() ? "cooperative matrices"
                                                                     : "generic convolutions");
}

bool VulkanDenoiser::Failed() const
{
    std::lock_guard lock(m_impl->mutex);
    return !m_impl->failure.empty();
}

// OIDN's CPU device, for a released device or after a failed GPU denoise.
static void DenoiseOnCpu(DenoiseRequest const& request, const char* why)
{
    auto cpu = SharedCpuDenoiser();
    if (!cpu) throw std::runtime_error(std::string("denoise: ") + why + " and there is no CPU denoiser");
    cpu->Denoise(request);
}

void VulkanDenoiser::Denoise(DenoiseRequest const& request)
{
    std::unique_lock lock(m_impl->mutex);
    if (m_impl->shutdown) {
        lock.unlock();
        DenoiseOnCpu(request, "the Vulkan device was released");
        return;
    }
    if (!m_impl->failure.empty()) {
        lock.unlock();
        DenoiseOnCpu(request, "the GPU denoiser failed");
        return;
    }
    Impl& impl = *m_impl;
    const size_t width = request.width, height = request.height;
    if (!width || !height || !request.color.pixels || !request.output || request.color.stride < 3 ||
        request.outputStride < 3 || (request.albedo.pixels && request.albedo.stride < 3) ||
        (request.normal.pixels && request.normal.stride < 3))
        throw std::runtime_error("denoise: empty or malformed images");
    Impl::Key wanted;
    wanted.width = request.width;
    wanted.height = request.height;
    wanted.settings = request.settings;
    // OIDN takes a normal only together with an albedo.
    wanted.albedo = request.albedo.pixels != nullptr;
    wanted.normal = wanted.albedo && request.normal.pixels != nullptr;
    const size_t count = width * height;
    const VkDeviceSize bytes = VkDeviceSize(count) * 16;
    try {
        impl.reserve(impl.upload, bytes * 3, Memory::Upload);
        auto* staging = static_cast<float*>(impl.upload.mapped);
        const HostImage sources[3] = {request.color, wanted.albedo ? request.albedo : HostImage{},
                                      wanted.normal ? request.normal : HostImage{}};
        tbb::parallel_for(tbb::blocked_range<size_t>(0, count, 16384), [&](tbb::blocked_range<size_t> const& range) {
            for (int k = 0; k < 3; ++k) {
                if (!sources[k].pixels) continue;
                float* out = staging + 4 * count * k;
                for (size_t p = range.begin(); p != range.end(); ++p) {
                    const float* in = sources[k].pixels + p * sources[k].stride;
                    out[4 * p] = in[0];
                    out[4 * p + 1] = in[1];
                    out[4 * p + 2] = in[2];
                    out[4 * p + 3] = 1.0f;
                }
            }
        });
        impl.run(wanted, [&](VkCommandBuffer commands) {
            VkBufferCopy region{0, 0, bytes * (wanted.normal ? 3 : wanted.albedo ? 2 : 1)};
            vkCmdCopyBuffer(commands, impl.upload.buffer, impl.images.buffer, 1, &region);
        }, request.cancel);
    } catch (DenoiseCancelled const&) {
        // A cancel is not a failure: the GPU denoiser stays in use.
        throw;
    } catch (std::exception const& error) {
        // Out of memory, a lost device, a timeout: the host images are
        // denoised on the CPU instead.
        impl.fail(error.what());
        lock.unlock();
        DenoiseOnCpu(request, "the GPU denoiser failed");
        return;
    }
    auto const* denoised = static_cast<const float*>(impl.readback.mapped);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, count, 16384), [&](tbb::blocked_range<size_t> const& range) {
        for (size_t p = range.begin(); p != range.end(); ++p)
            for (int c = 0; c < 3; ++c) request.output[p * request.outputStride + c] = denoised[4 * p + c];
    });
}

void VulkanDenoiser::DenoiseAccumulation(VkDeviceAddress accumulation, std::vector<int> const& samples,
                                         unsigned width, unsigned height, DenoiseSettings const& settings,
                                         bool guidesOnly, std::vector<float>* output)
{
    std::lock_guard lock(m_impl->mutex);
    Impl& impl = *m_impl;
    if (impl.shutdown) throw std::runtime_error("denoise: the Vulkan device was released");
    if (!impl.failure.empty()) throw std::runtime_error("the GPU denoiser failed earlier: " + impl.failure);
    const size_t count = size_t(width) * height;
    if (!count || samples.size() != count || !accumulation)
        throw std::runtime_error("denoise: the render has no accumulation to denoise");
    Impl::Key wanted;
    wanted.width = width;
    wanted.height = height;
    wanted.settings = settings;
    wanted.albedo = wanted.normal = true;
    try {
        impl.reserve(impl.scales, VkDeviceSize(count) * 4, Memory::Upload);
        auto* scales = static_cast<float*>(impl.scales.mapped);
        // The scale the host applies to the same sums (gpu_device.cpp).
        for (size_t p = 0; p < count; ++p) scales[p] = samples[p] > 0 ? 1.0f / float(samples[p]) : 0.0f;
        // Test hook: PRISM_TEST_DENOISE_RESOLVE=1 returns the resolved colour
        // without filtering, =poison also makes the first pixels' scales
        // NaN and infinite, so the resolve sees non-finite input.
        static const std::string_view hook = [] {
            const char* value = std::getenv("PRISM_TEST_DENOISE_RESOLVE");
            return std::string_view(value ? value : "");
        }();
        impl.resolveOnly = !hook.empty();
        if (hook == "poison" && count >= 4) {
            scales[0] = std::numeric_limits<float>::quiet_NaN();
            scales[1] = std::numeric_limits<float>::infinity();
            scales[2] = -std::numeric_limits<float>::infinity();
            scales[3] = std::numeric_limits<float>::infinity();
        }
        impl.run(wanted, [&](VkCommandBuffer commands) {
            PassParams params;
            params.source = accumulation;
            params.scales = impl.scales.address;
            params.color = impl.image(kColor).address;
            params.albedo = impl.image(kAlbedo).address;
            params.normal = impl.image(kNormal).address;
            params.count = uint32_t(count);
            params.mode = guidesOnly ? kResolveGuides : kResolve;
            impl.pass(commands, params);
        });
    } catch (std::exception const& error) {
        // The caller denoises its host images on the CPU.
        impl.fail(error.what());
        throw;
    }
    impl.resolveOnly = false;
    output->resize(3 * count);
    auto const* denoised = static_cast<const float*>(impl.readback.mapped);
    for (size_t p = 0; p < count; ++p)
        for (int c = 0; c < 3; ++c) (*output)[3 * p + c] = denoised[4 * p + c];
}

} // namespace prism::device::vulkan
