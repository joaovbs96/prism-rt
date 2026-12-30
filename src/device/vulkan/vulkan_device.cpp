// Vulkan render device. The kernel is shaders/gpu/kernel.hlsl with the
// scene's MDL code, compiled to SPIR-V with DXC and cached by source hash
// (the same source the Metal device compiles to DXIL). Material sets too
// large for one kernel run as a ray tracing pipeline with one callable
// shader per MDL program instead (vulkan_material_calls.h). Every resource
// slot is a binding of one descriptor set; the scene is mirrored with one
// bottom-level acceleration structure per prototype and one top-level
// structure. The structure follows the Metal device. The kernel, the
// material set's plan and its pipelines are in vulkan_program_pipeline.cpp,
// the speculation while materials compile in vulkan_speculation.cpp.

#include "vulkan_device.h"
#include "vulkan_device_impl.h"
#include "vulkan_material_calls.h"
#include "vulkan_memory_heaps.h"
#include "vulkan_speculation.h"
#if PRISM_HAS_VK_OIDN
#include "vulkan_denoiser.h"
#endif
#include "vulkan_cost_profile.h"

#include "device/device_teardown.h"
#include "cache/cache.h"
#include "cache/store.h"
#include "core/delay_load.h"
#include "device/gpu/link_unit.h"
#include "device/gpu/program_set_cache.h"
#include "device/gpu/gpu_motion.h"
#include "device/gpu/kernel_features.h"
#include "device/gpu/instance_split.h"
#include "device/gpu/texture_budget.h"
#include "device/gpu/texture_streaming.h"
#include "shared/cost_profile.h"
#include "device/gpu/hlsl_compiler.h"
#include "device/gpu/shader_sources.h"
#include "device/gpu/shader_failure.h"
#include "core/progress.h"
#include "scene/scene_manager.h"
#include "scene/volume_grid.h"
#include "texture/texture_service.h"
#include "texture/gpu_file.h"
#include "scene/varying_emitter_signal.h"
#include "core/load_profile.h"
#include "material/program/program_producers.h"
#include "material/program/planner.h"

#include <prism/environment_defaults.h>
#include <prism/types.h>

#include <OpenImageIO/imageio.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_reduce.h>
#include "vulkan_api.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <stdexcept>
#include <fstream>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <iostream>
#include <limits>
#include <thread>
#include <condition_variable>
#include <deque>
#include <unordered_map>
#include <unordered_set>

#ifdef __linux__
#include <dlfcn.h>
#endif

namespace prism::device {

namespace {

// Pipeline-cache data is only valid for the driver that produced it: name the
// files after the cache UUID and the device and driver identifiers, so a
// driver update or another GPU reads its own file. The driver checks the
// data's header again when it is loaded.
std::string PipelineCacheTag(VkPhysicalDeviceProperties const& properties)
{
    std::string tag;
    for (uint8_t byte : properties.pipelineCacheUUID) tag += std::format("{:02x}", byte);
    return tag + std::format("-{:x}-{:x}-{:x}", properties.vendorID, properties.deviceID,
                             properties.driverVersion);
}

} // namespace

// Texture streaming (texture_streaming.h): the device can stream; a scene
// streams when its textureStreaming setting is on too (off uploads whole
// textures, reduced to fit the budget). The setting resolves the flag, the
// render setting and PRISM_GPU_TEXTURE_STREAMING in the front ends.
bool StreamingEnabled() { return GpuCopiesEnabled(); }

// Before a scene arrives: scenes stream unless the environment default
// (PRISM_GPU_TEXTURE_STREAMING=0) turns streaming off; a scene that differs
// only costs a recompile or early uploads.
bool StreamingExpected() { return StreamingEnabled() && prism::EnvironmentDefaults().textureStreaming; }

const char* ResultText(VkResult result)
{
    switch (result) {
    case VK_SUCCESS: return "success";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "out of host memory";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "out of device memory";
    case VK_ERROR_DEVICE_LOST: return "device lost";
    case VK_ERROR_INITIALIZATION_FAILED: return "initialization failed";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "extension not present";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "feature not present";
    case VK_ERROR_INCOMPATIBLE_DRIVER: return "incompatible driver";
    case VK_TIMEOUT: return "timeout";
    case VK_ERROR_OUT_OF_POOL_MEMORY: return "out of pool memory";
    case VK_ERROR_FRAGMENTED_POOL: return "fragmented pool";
    case VK_ERROR_UNKNOWN: return "unknown error (VK_ERROR_UNKNOWN)";
    default: {
        thread_local std::string text;
        text = "Vulkan error " + std::to_string(int(result));
        return text.c_str();
    }
    }
}

// A short reason for a scene the GPU cannot render, for the host's status line.
static std::string FallbackSummary(std::string const& error)
{
    if (error.find("device lost") != std::string::npos) return "GPU device lost";
    if (error.find("out of device memory") != std::string::npos) return "out of GPU memory";
    if (error.find("too large for the driver") != std::string::npos) return "shader too large for the driver";
    if (error.find("too large") != std::string::npos || gpu::HlslTooLarge(error)) return "kernel too large";
    if (error.starts_with("DXC failed") || error.starts_with("cannot run")) return "kernel compile failed";
    if (error.starts_with("too many images")) return "too many textures for the GPU";
    if (error.starts_with("too many GPU memory allocations")) return "too many GPU memory allocations";
    if (error.starts_with("too many lights")) return "too many lights for the GPU";
    std::string first = error.substr(0, error.find_first_of("\r\n"));
    if (first.size() > 60) first = first.substr(0, 57) + "...";
    return first.empty() ? "scene not supported" : first;
}

#if PRISM_HAS_VK_OIDN
namespace {
// PRISM_GPU_DENOISER=cpu: the GPU devices denoise with OIDN's CPU device on
// host copies (and the Vulkan device enables no feature for vk_oidn).
bool GpuDenoiserWanted()
{
    const char* value = std::getenv("PRISM_GPU_DENOISER");
    return !(value && std::string_view(value) == "cpu");
}
} // namespace

std::shared_ptr<vulkan::VulkanDenoiser> VulkanDevice::Impl::gpuDenoiser()
{
    std::lock_guard lock(denoiserMutex);
    if (!denoiserTried) {
        denoiserTried = true;
        if (denoiseUnavailable.empty()) {
            vulkan::DenoiseDevice host;
            host.instance = instance;
            host.physical = physical;
            host.device = device;
            host.queue = queue;
            host.queueFamily = queueFamily;
            host.queueMutex = &queueMutex;
            host.extensions = enabledExtensions;
            host.cardClock = cardClock;
            const auto start = Clock::now();
            denoiser = vulkan::VulkanDenoiser::Create(host, &denoiseUnavailable);
            if (denoiser && gpu::GpuVerbose())
                std::cerr << std::format("PrismRT Vulkan: vk_oidn set up in {:.1f} ms\n",
                                         std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        }
        if (denoiser)
            std::cerr << "PrismRT Vulkan: denoising on the GPU with " << denoiser->Name() << '\n';
        else
            std::cerr << "PrismRT Vulkan: denoising with OIDN's CPU device on host copies (" << denoiseUnavailable
                      << ")\n";
    }
    return denoiser;
}
#endif

void VulkanDevice::Impl::detach()
{
    // Preparation fails fast, queued compiles are dropped and DXC stops.
    cancelled.store(true);
    cancelKernelJob();
    if (callableShaders) callableShaders->cancel();
    // Nothing outside reaches the device after this.
    if (programListener && programEvents) programEvents->unsubscribe(programListener);
    programListener = 0;
    if (emitterListener && varyingEmitters) varyingEmitters->Unsubscribe(emitterListener);
    emitterListener = 0;
    {
        std::lock_guard lock(speculation->mutex);
        speculation->shaders = nullptr;
    }
    if (textureObserver) textures->removePreparedObserver(textureObserver);
    textureObserver = 0;
    // The workers stop at their next step (joined by ~Impl).
    {
        std::lock_guard lock(earlyMutex);
        earlyStop = true;
        earlyQueue.clear();
    }
    earlyChanged.notify_all();
    {
        std::lock_guard lock(streaming.mutex);
        streaming.stop = true;
    }
    streaming.changed.notify_all();
}

VulkanDevice::Impl::~Impl()
{
    prism::load_profile::Scope profile("vulkan.destroy");
    // Called on every return: the registry then counts this device's memory as freed.
    struct Released {
        std::function<void()>& f;
        ~Released() { if (f) f(); }
    } released{memoryReleased};
    if (!device) {
        if (instance) vkDestroyInstance(instance, nullptr);
        return;
    }
    // Its steps, for PRISM_LOAD_PROFILE.
    std::optional<prism::load_profile::Scope> step;
    auto phase = [&](const char* name) {
        step.reset();
        if (prism::load_profile::Enabled()) step.emplace(name);
    };
    phase("vulkan.destroy.workers");
    detach();
    if (earlyWorker.joinable()) earlyWorker.join();
    joinAovSpirv(nullptr);
    kernelWorkers.Join(nullptr);
    if (streaming.worker.joinable()) streaming.worker.join();
#if PRISM_HAS_VK_OIDN
    phase("vulkan.destroy.denoiser");
    // A frontend may still hold the denoiser (the delegate's denoise jobs):
    // its Vulkan objects go now, later calls use the CPU device.
    if (denoiser) denoiser->Shutdown();
#endif
    if (hung.load()) {
        // The GPU may still run a submission: waiting could take forever and
        // what it uses must not be freed. The device and its objects are
        // leaked (the driver frees them with the process).
        (void)previewFilter.release();
        if (cardPreview) cardPreview->Shutdown(true);
        if (callableShaders) {
            callableShaders->cancel();
            (void)callableShaders.release();
        }
        for (auto& [key, callablePipeline] : callablePipelines) (void)callablePipeline.release();
        // Their compiles may wait for the GPU too: left running.
        for (auto& [job, thread] : driverCompiles) thread.detach();
        std::cerr << "PrismRT Vulkan: the device is left as it is after a GPU timeout\n";
        return;
    }
    phase("vulkan.destroy.idle");
    // A host thread may read a preview: no submission may come after the wait.
    if (cardPreview) cardPreview->Close();
    {
        std::lock_guard lock(queueMutex);
        vkDeviceWaitIdle(device);
    }
    previewFilter.reset();
    // A viewport may still hold a picture: it keeps its own reference to the memory.
    if (cardPreview) cardPreview->Shutdown(false);
    destroyBuffer(cardOutput);
    // Device memory first (images, buffers, structures): a device created
    // meanwhile waits for it (WaitForReleasedMemory), not for the compiles.
    phase("vulkan.destroy.images");
    for (auto& ready : streaming.ready) destroyImage(ready.image);
    streaming.ready.clear();
    for (auto& readback : streaming.readback) destroyBuffer(readback);
    destroyBuffer(costBuffer);
    releaseVolumes();
    if (streaming.fence) vkDestroyFence(device, streaming.fence, nullptr);
    if (streaming.pool) vkDestroyCommandPool(device, streaming.pool, nullptr);
    for (auto& [path, early] : earlyImages) destroyImage(early.image);
    earlyImages.clear();
    if (earlyFence) vkDestroyFence(device, earlyFence, nullptr);
    if (earlyPool) vkDestroyCommandPool(device, earlyPool, nullptr);
    for (auto& structure : bottomLevel) destroyStructure(structure);
    for (auto& structure : partLevel) destroyStructure(structure);
    destroyStructure(topLevel);
    releaseMotion();
    for (auto& [key, cached] : imageCache) {
        vkDestroyImageView(device, cached.image.view, nullptr);
        vkDestroyImage(device, cached.image.image, nullptr);
        freeMemory(cached.image.memory);
    }
    imageCache.clear();
    for (auto& buffer : buffers) destroyBuffer(buffer);
    for (auto& buffer : hostViews) destroyBuffer(buffer);
    for (auto& pending : pendingUploads) destroyBuffer(pending.staging);
    for (Chunk& chunk : chunks) finishChunk(chunk);
    for (VkFence spare : spareFences) vkDestroyFence(device, spare, nullptr);
    destroyBuffer(passList);
    if (memoryReleased) {
        memoryReleased();
        memoryReleased = nullptr;
    }
    // Then the compiles that cannot be interrupted (a raygen prediction, a
    // callable library, the compute kernel) end, and their pipelines go.
    phase("vulkan.destroy.callables");
    callables = nullptr;
    callablePipelines.clear();
    callableShaders.reset();
    for (auto& [job, thread] : driverCompiles) thread.join();
    driverCompiles.clear();
    phase("vulkan.destroy.resources");
    for (auto& [key, p] : pipelines) vkDestroyPipeline(device, p, nullptr);
    if (descriptorPool) vkDestroyDescriptorPool(device, descriptorPool, nullptr);
    if (pipelineLayout) vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
    if (setLayout) vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
    for (VkSampler s : samplers) if (s) vkDestroySampler(device, s, nullptr);
    if (timestamps) vkDestroyQueryPool(device, timestamps, nullptr);
    if (fence) vkDestroyFence(device, fence, nullptr);
    if (commandPool) vkDestroyCommandPool(device, commandPool, nullptr);
    phase("vulkan.destroy.device");
    vkDestroyDevice(device, nullptr);
    phase("vulkan.destroy.instance");
    vkDestroyInstance(instance, nullptr);
}

// Keeps NVIDIA's Linux driver library loaded until the process ends. The
// Vulkan loader closes a driver with the last instance, and each time NVIDIA's
// is opened again it uses up more of glibc's static TLS block: after a number
// of devices one after the other (some twenty) it no longer loads, and another
// driver takes its place. RTLD_NOLOAD: a library that is not open yet stays
// out of the process.
static void KeepDriverLoaded()
{
#ifdef __linux__
    for (const char* name : {"libGLX_nvidia.so.0", "libEGL_nvidia.so.0"})   // as driver manifests name it
        if (void* library = dlopen(name, RTLD_LAZY | RTLD_NOLOAD | RTLD_NODELETE)) dlclose(library);
#endif
}

bool VulkanDevice::Impl::initialize(std::string* reason)
{
    auto fail = [&](std::string text) {
        if (reason) *reason = std::move(text);
        return false;
    };
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.pApplicationName = "PrismRT";
    application.apiVersion = VK_API_VERSION_1_3;
    // Portability drivers (MoltenVK, KosmicKrisp) enumerate only on request.
    uint32_t extensionCount = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, nullptr);
    std::vector<VkExtensionProperties> available(extensionCount);
    vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, available.data());
    std::vector<const char*> extensions;
    VkInstanceCreateInfo instanceInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    for (auto const& e : available)
        if (std::strcmp(e.extensionName, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0) {
            extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
            instanceInfo.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        }
    instanceInfo.pApplicationInfo = &application;
    instanceInfo.enabledExtensionCount = uint32_t(extensions.size());
    instanceInfo.ppEnabledExtensionNames = extensions.data();
    {
        prism::load_profile::Scope profile("vulkan.create.instance");
        if (VkResult r = vkCreateInstance(&instanceInfo, nullptr, &instance); r != VK_SUCCESS)
            return fail(std::string("no Vulkan instance (") + ResultText(r) + ")");
    }
    KeepDriverLoaded();

    uint32_t deviceCount = 0;
    vkEnumeratePhysicalDevices(instance, &deviceCount, nullptr);
    std::vector<VkPhysicalDevice> devices(deviceCount);
    vkEnumeratePhysicalDevices(instance, &deviceCount, devices.data());
    const char* required[] = {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
                              VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
    std::string rejected;
    // Discrete GPUs first (the first one enumerated), then integrated and
    // virtual ones, CPU implementations (lavapipe) last; among non-discrete
    // devices of one kind the last enumerated one.
    auto rank = [](VkPhysicalDeviceType type) {
        switch (type) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 4;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 3;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return 2;
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return 0;
        default: return 1;
        }
    };
    int chosenRank = -1;
    for (VkPhysicalDevice candidate : devices) {
        VkPhysicalDeviceProperties properties;
        vkGetPhysicalDeviceProperties(candidate, &properties);
        uint32_t count = 0;
        vkEnumerateDeviceExtensionProperties(candidate, nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> deviceExtensions(count);
        vkEnumerateDeviceExtensionProperties(candidate, nullptr, &count, deviceExtensions.data());
        bool complete = properties.apiVersion >= VK_API_VERSION_1_3;
        for (const char* r : required) {
            bool found = false;
            for (auto const& e : deviceExtensions) found = found || std::strcmp(e.extensionName, r) == 0;
            complete = complete && found;
        }
        if (!complete) {
            if (!rejected.empty()) rejected += ", ";
            rejected += properties.deviceName;
            continue;
        }
        uint32_t families = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families, nullptr);
        std::vector<VkQueueFamilyProperties> familyProperties(families);
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families, familyProperties.data());
        for (uint32_t f = 0; f < families; ++f) {
            if (familyProperties[f].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                if (rank(properties.deviceType) < chosenRank) break;
                chosenRank = rank(properties.deviceType);
                physical = candidate;
                queueFamily = f;
                name = properties.deviceName;
                timestampPeriod = properties.limits.timestampPeriod;
                dispatchLimits = vulkan::DispatchLimitsOf(properties.limits);
                softwareDevice = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
                break;
            }
        }
        // Prefer discrete GPUs.
        if (physical == candidate && properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) break;
    }
    if (std::string refusal = VulkanRefusal(physical ? name : "", softwareDevice, takesSoftwareDevice, rejected);
        !refusal.empty())
        return fail(std::move(refusal));
    if (softwareDevice) {
        vulkan::NoteSoftwareDevice();
        std::cerr << "PrismRT Vulkan: " << name << " is a CPU implementation: back-face culling in the shader\n";
    }

    // Optional: ray tracing pipelines for the material callables, shader
    // execution reordering, and driver statistics of compiled shaders.
    std::vector<const char*> enabled(std::begin(required), std::end(required));
    const char* calibratedTimestamps = nullptr;
    {
        uint32_t count = 0;
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> deviceExtensions(count);
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, deviceExtensions.data());
        auto has = [&](const char* name) {
            for (auto const& e : deviceExtensions)
                if (std::strcmp(e.extensionName, name) == 0) return true;
            return false;
        };
        VkPhysicalDeviceRayTracingPipelineFeaturesKHR pipelineFeatures{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR};
        VkPhysicalDeviceRayTracingInvocationReorderFeaturesNV reorderFeatures{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_NV};
        VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR statisticsFeatures{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
        VkPhysicalDeviceShaderClockFeaturesKHR clockFeatures{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_CLOCK_FEATURES_KHR};
        pipelineFeatures.pNext = &reorderFeatures;
        reorderFeatures.pNext = &statisticsFeatures;
        statisticsFeatures.pNext = &clockFeatures;
        VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        query.pNext = &pipelineFeatures;
        vkGetPhysicalDeviceFeatures2(physical, &query);
        rayTracing.pipeline = has(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME) && pipelineFeatures.rayTracingPipeline;
        rayTracing.library = rayTracing.pipeline && has(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
        rayTracing.reorder = rayTracing.pipeline && has(VK_NV_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME) &&
            reorderFeatures.rayTracingInvocationReorder;
        // NVIDIA exposes the extension on GPUs that only accept the hints too:
        // their reordering hint says whether the hardware reorders.
        if (rayTracing.reorder) {
            VkPhysicalDeviceRayTracingInvocationReorderPropertiesNV reorderProperties{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_PROPERTIES_NV};
            VkPhysicalDeviceProperties2 properties2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
            properties2.pNext = &reorderProperties;
            vkGetPhysicalDeviceProperties2(physical, &properties2);
            rayTracing.reorderHardware = reorderProperties.rayTracingInvocationReorderReorderingHint ==
                VK_RAY_TRACING_INVOCATION_REORDER_MODE_REORDER_NV;
        }
        // Driver statistics (PRISM_VULKAN_PIPELINE_STATS): the extension and
        // its feature are enabled only when asked for, so a default device is
        // created as without the switch.
        if (vulkan::PipelineStatisticsSetting()) {
            rayTracing.executableStatistics = has(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME) &&
                statisticsFeatures.pipelineExecutableInfo;
            if (!rayTracing.executableStatistics)
                std::cerr << "PrismRT Vulkan: PRISM_VULKAN_PIPELINE_STATS is set, but " << name
                          << " has no pipeline executable statistics (VK_KHR_pipeline_executable_properties)\n";
        }
        if (rayTracing.pipeline) enabled.push_back(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
        if (rayTracing.library) enabled.push_back(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
        if (rayTracing.reorder) enabled.push_back(VK_NV_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME);
        if (rayTracing.executableStatistics) enabled.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
        // This process's device memory use, for the texture statistics.
        memoryBudget = has(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        if (memoryBudget) enabled.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        // Previews that stay on the card (vulkan_card_preview.h).
        sharesMemory = std::ranges::all_of(vulkan::kCardPreviewExtensions, has);
        if (sharesMemory)
            enabled.insert(enabled.end(), std::begin(vulkan::kCardPreviewExtensions),
                           std::end(vulkan::kCardPreviewExtensions));
        // The cost profile (PRISM_GPU_COST_PROFILE) reads the device clock;
        // without it the device renders as usual.
        if (!vulkan::CostProfilePath().empty()) {
            costProfile = has(VK_KHR_SHADER_CLOCK_EXTENSION_NAME) && clockFeatures.shaderDeviceClock;
            if (costProfile)
                enabled.push_back(VK_KHR_SHADER_CLOCK_EXTENSION_NAME);
            else
                std::cerr << "PrismRT Vulkan: PRISM_GPU_COST_PROFILE is set, but " << name
                          << " has no device shader clock (VK_KHR_shader_clock): rendering without the cost "
                             "profile\n";
        }
        vulkan::SetCostProfileSupported(costProfile);
        if (frame_timeline::Enabled()) {
            calibratedTimestamps = vulkan::CalibratedTimestampsExtension(deviceExtensions);
            if (calibratedTimestamps) enabled.push_back(calibratedTimestamps);
        }
    }

    VkPhysicalDeviceRayTracingPipelineFeaturesKHR pipelineFeature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR};
    pipelineFeature.rayTracingPipeline = VK_TRUE;
    VkPhysicalDeviceRayTracingInvocationReorderFeaturesNV reorderFeature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_NV};
    reorderFeature.rayTracingInvocationReorder = VK_TRUE;
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR statisticsFeature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
    statisticsFeature.pipelineExecutableInfo = VK_TRUE;
    VkPhysicalDeviceShaderClockFeaturesKHR clockFeature{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_CLOCK_FEATURES_KHR};
    clockFeature.shaderDeviceClock = VK_TRUE;
    void* optionalFeatures = nullptr;
    if (costProfile) {
        clockFeature.pNext = optionalFeatures;
        optionalFeatures = &clockFeature;
    }
    if (rayTracing.executableStatistics) {
        statisticsFeature.pNext = optionalFeatures;
        optionalFeatures = &statisticsFeature;
    }
    if (rayTracing.reorder) {
        reorderFeature.pNext = optionalFeatures;
        optionalFeatures = &reorderFeature;
    }
    if (rayTracing.pipeline) {
        pipelineFeature.pNext = optionalFeatures;
        optionalFeatures = &pipelineFeature;
    }
    VkPhysicalDeviceRayQueryFeaturesKHR rayQuery{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    rayQuery.rayQuery = VK_TRUE;
    rayQuery.pNext = optionalFeatures;
    VkPhysicalDeviceAccelerationStructureFeaturesKHR acceleration{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    acceleration.accelerationStructure = VK_TRUE;
    acceleration.pNext = &rayQuery;
    // The image array is updated after bind where the device allows it: its
    // larger descriptor limits then apply (scenes with many UDIM tiles).
    {
        VkPhysicalDeviceVulkan12Features supported{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        query.pNext = &supported;
        vkGetPhysicalDeviceFeatures2(physical, &query);
        imagesUpdateAfterBind = supported.descriptorBindingSampledImageUpdateAfterBind == VK_TRUE;
    }
    VkPhysicalDeviceVulkan12Features vulkan12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    vulkan12.bufferDeviceAddress = VK_TRUE;
    vulkan12.descriptorIndexing = VK_TRUE;
    vulkan12.runtimeDescriptorArray = VK_TRUE;
    vulkan12.descriptorBindingPartiallyBound = VK_TRUE;
    vulkan12.descriptorBindingVariableDescriptorCount = VK_TRUE;
    vulkan12.descriptorBindingSampledImageUpdateAfterBind = imagesUpdateAfterBind ? VK_TRUE : VK_FALSE;
    vulkan12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
    vulkan12.pNext = &acceleration;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    features.features.samplerAnisotropy = VK_TRUE;
    features.pNext = &vulkan12;
    {
        // The preview filter's 64-bit integers
        // (shaders/gpu/vulkan/preview_filter.hlsl); without them the host filters.
        VkPhysicalDeviceFeatures supported{};
        vkGetPhysicalDeviceFeatures(physical, &supported);
        if (supported.shaderInt64) {
            features.features.shaderInt64 = VK_TRUE;
        } else {
            previewFilterUnavailable = "the device lacks 64-bit integers in shaders";
        }
    }
#if PRISM_HAS_VK_OIDN
    // The denoiser's features (vk_oidn), when the GPU has them all; chained
    // in front: features -> 1.1 -> 1.3 [-> cooperative matrices] -> 1.2 -> ...
    VkPhysicalDeviceVulkan11Features vulkan11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceVulkan13Features vulkan13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR coopMat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR};
    bool cooperativeMatrix = false;
    if (!GpuDenoiserWanted()) {
        denoiseUnavailable = "PRISM_GPU_DENOISER=cpu";
    } else if (vulkan::EnableDenoiseFeatures(physical, features, vulkan11, vulkan12, vulkan13, coopMat,
                                             &cooperativeMatrix, enabled, &denoiseUnavailable)) {
        coopMat.pNext = &vulkan12;
        vulkan13.pNext = cooperativeMatrix ? static_cast<void*>(&coopMat) : static_cast<void*>(&vulkan12);
        vulkan11.pNext = &vulkan13;
        features.pNext = &vulkan11;
    }
    enabledExtensions = enabled;
#endif
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queueInfo.queueFamilyIndex = queueFamily;
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &priority;
    VkDeviceCreateInfo deviceInfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    deviceInfo.pNext = &features;
    deviceInfo.queueCreateInfoCount = 1;
    deviceInfo.pQueueCreateInfos = &queueInfo;
    deviceInfo.enabledExtensionCount = uint32_t(enabled.size());
    deviceInfo.ppEnabledExtensionNames = enabled.data();
    {
        prism::load_profile::Scope profile("vulkan.create.device");
        // Test hook: a driver that takes this long to create the device.
        if (const char* delay = std::getenv("PRISM_TEST_VULKAN_CREATE_DELAY_MS"); delay && *delay)
            std::this_thread::sleep_for(std::chrono::milliseconds(std::max(0, std::atoi(delay))));
        if (VkResult r = vkCreateDevice(physical, &deviceInfo, nullptr, &device); r != VK_SUCCESS)
            return fail(std::string("cannot create the Vulkan device (") + ResultText(r) + ")");
    }
    vkGetDeviceQueue(device, queueFamily, 0, &queue);
    vkGetPhysicalDeviceMemoryProperties(physical, &memoryProperties);
    localHeap = vulkan::LargestDeviceLocalHeap(memoryProperties);
    // ReBAR: a host-visible type covering the device-local heap (not the
    // 256 MiB BAR window, which drivers expose as a heap of its own).
    rebarType = vulkan::MappedDeviceLocalType(memoryProperties);
    accelerationProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
    VkPhysicalDeviceProperties2 properties2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties2.pNext = &accelerationProperties;
    if (rayTracing.pipeline) accelerationProperties.pNext = &rayTracing.properties;
    vkGetPhysicalDeviceProperties2(physical, &properties2);
    accelerationProperties.pNext = nullptr;
    rayTracing.properties.pNext = nullptr;
    pipelineCacheTag = PipelineCacheTag(properties2.properties);
    // Trims keep the pipeline caches of drivers a device here used recently.
    cache::NoteDriverTag(cache::ShaderRoot(), pipelineCacheTag);
    deviceProperties = properties2.properties;
    {
        VkPhysicalDeviceMaintenance3Properties maintenance3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES};
        VkPhysicalDeviceDescriptorIndexingProperties indexing{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES};
        VkPhysicalDeviceProperties2 limits2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        limits2.pNext = &maintenance3;
        maintenance3.pNext = &indexing;
        vkGetPhysicalDeviceProperties2(physical, &limits2);
        maxBufferBytes = std::min<uint64_t>(deviceProperties.limits.maxStorageBufferRange,
                                            maintenance3.maxMemoryAllocationSize);
        // The image array's capacity: the device's sampled image limits, less
        // the set's other descriptors (the slots, the samplers, the volumes, the cost profile).
        VkPhysicalDeviceLimits const& limits = deviceProperties.limits;
        gpu::ImageLimits imageLimits;
        imageLimits.updateAfterBind = imagesUpdateAfterBind;
        imageLimits.perStageSampledImages = imagesUpdateAfterBind
            ? indexing.maxPerStageDescriptorUpdateAfterBindSampledImages : limits.maxPerStageDescriptorSampledImages;
        imageLimits.perSetSampledImages = imagesUpdateAfterBind
            ? indexing.maxDescriptorSetUpdateAfterBindSampledImages : limits.maxDescriptorSetSampledImages;
        imageLimits.perStageResources = imagesUpdateAfterBind
            ? indexing.maxPerStageUpdateAfterBindResources : limits.maxPerStageResources;
        imageLimits.otherResources = kSlotCount + kSamplerCount + 2u;
        imageCapacity = std::max(1u, gpu::ImageCapacity(imageLimits));
        imageLimit = gpu::EffectiveImageLimit(imageCapacity);
        // Allocations: the driver's limit, less those kept for vk_oidn and the
        // driver (none under the test hook, which sets the limit itself).
        allocations.setLimit(gpu::AllocationCount::EffectiveLimit(limits.maxMemoryAllocationCount),
                             gpu::AllocationCount::Hooked() ? 0u : kReservedAllocations);
        if (gpu::GpuVerbose())
            std::cerr << std::format("PrismRT Vulkan: up to {} images per scene{}; {} device memory allocations "
                                     "({} kept for other users)\n",
                                     imageLimit, imagesUpdateAfterBind ? " (update after bind)" : "",
                                     allocations.limit(), allocations.limit() - allocations.usable());
    }

    createAccelerationStructure = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(
        vkGetDeviceProcAddr(device, "vkCreateAccelerationStructureKHR"));
    destroyAccelerationStructure = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(
        vkGetDeviceProcAddr(device, "vkDestroyAccelerationStructureKHR"));
    getBuildSizes = reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(
        vkGetDeviceProcAddr(device, "vkGetAccelerationStructureBuildSizesKHR"));
    cmdBuild = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(
        vkGetDeviceProcAddr(device, "vkCmdBuildAccelerationStructuresKHR"));
    getStructureAddress = reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(
        vkGetDeviceProcAddr(device, "vkGetAccelerationStructureDeviceAddressKHR"));
    if (!createAccelerationStructure || !destroyAccelerationStructure || !getBuildSizes || !cmdBuild ||
        !getStructureAddress)
        return fail("acceleration structure functions unavailable");

    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT | VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    poolInfo.queueFamilyIndex = queueFamily;
    vkCreateCommandPool(device, &poolInfo, nullptr, &commandPool);
    VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    vkCreateFence(device, &fenceInfo, nullptr, &fence);
    VkQueryPoolCreateInfo queryInfo{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    queryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
    queryInfo.queryCount = 2 * (1 + kChunkQueryPairs);
    vkCreateQueryPool(device, &queryInfo, nullptr, &timestamps);
    if (frame_timeline::Enabled())
        cardClock = std::make_shared<vulkan::CardClock>(instance, physical, device, queueFamily,
                                                        calibratedTimestamps);

    // Samplers: index = wrapS * 3 + wrapT, wraps clamp / repeat / mirror.
    const VkSamplerAddressMode modes[3] = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                           VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT};
    for (int s = 0; s < 3; ++s) for (int t = 0; t < 3; ++t) {
        VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        info.magFilter = VK_FILTER_LINEAR;
        info.minFilter = VK_FILTER_LINEAR;
        info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        info.addressModeU = modes[s];
        info.addressModeV = modes[t];
        info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        info.anisotropyEnable = VK_TRUE;
        info.maxAnisotropy = 16.0f;
        info.maxLod = VK_LOD_CLAMP_NONE;
        vkCreateSampler(device, &info, nullptr, &samplers[s * 3 + t]);
    }

    // One set: a storage buffer per slot, the acceleration structure, and
    // the image and sampler arrays, for the compute kernel and the ray
    // tracing pipeline's shaders.
    const VkShaderStageFlags stages = VK_SHADER_STAGE_COMPUTE_BIT |
        (rayTracing.pipeline ? VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_CALLABLE_BIT_KHR : 0);
    std::vector<VkDescriptorSetLayoutBinding> bindings;
    for (uint32_t slot = 0; slot < kSlotCount; ++slot) {
        VkDescriptorSetLayoutBinding binding{};
        binding.binding = slot;
        binding.descriptorType = slot == kSlotAccel ? VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR
                                                          : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        binding.descriptorCount = 1;
        binding.stageFlags = stages;
        bindings.push_back(binding);
    }
    for (uint32_t slot : {uint32_t(kVolumeSlot), uint32_t(kCostProfileSlot)}) {
        if (slot == kCostProfileSlot && !costProfile) continue;
        VkDescriptorSetLayoutBinding binding{};
        binding.binding = slot;
        binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        binding.descriptorCount = 1;
        binding.stageFlags = stages;
        bindings.push_back(binding);
    }
    VkDescriptorSetLayoutBinding samplerBinding{};
    samplerBinding.binding = kSamplerBinding;
    samplerBinding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    samplerBinding.descriptorCount = kSamplerCount;
    samplerBinding.stageFlags = stages;
    samplerBinding.pImmutableSamplers = samplers;
    bindings.push_back(samplerBinding);
    VkDescriptorSetLayoutBinding imageBinding{};
    imageBinding.binding = kImageBinding;
    imageBinding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    imageBinding.descriptorCount = imageCapacity;
    imageBinding.stageFlags = stages;
    bindings.push_back(imageBinding);
    // The image array, the highest binding, has a variable count: each set
    // holds the scene's images, and only those are written.
    std::vector<VkDescriptorBindingFlags> flags(bindings.size(), 0);
    flags.back() = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT |
        (imagesUpdateAfterBind ? VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT : 0u);
    VkDescriptorSetLayoutBindingFlagsCreateInfo flagInfo{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    flagInfo.bindingCount = uint32_t(flags.size());
    flagInfo.pBindingFlags = flags.data();
    VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layoutInfo.pNext = &flagInfo;
    if (imagesUpdateAfterBind) layoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    layoutInfo.bindingCount = uint32_t(bindings.size());
    layoutInfo.pBindings = bindings.data();
    if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &setLayout) != VK_SUCCESS)
        return fail("cannot create the descriptor set layout");
    VkPipelineLayoutCreateInfo pipelineLayoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &setLayout;
    vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &pipelineLayout);
    if (!createDescriptorPool(std::min(imageCapacity, 4096u))) return fail("cannot create the descriptor pool");
    if (rayTracing.pipeline) {
        prism::load_profile::Scope profile("vulkan.create.callables");
        callableShaders = std::make_unique<vulkan::MaterialCallShaders>(device, deviceProperties, rayTracing,
                                                                         pipelineLayout, pipelineCacheTag);
        callableShaders->setReporting(progressModel, logger);
    }
    // MDL classes are translated as they compile; with callables, their
    // shaders compile meanwhile too, and the raygen shader the scene will
    // likely use (the raygen prediction).
    materialCaps = PlannerCaps(rayTracing.pipeline, vulkan::ReordersCallables(rayTracing.reorderHardware));
    if (gpu::GpuVerbose() && rayTracing.pipeline)
        std::cerr << std::format("PrismRT Vulkan: shader execution reordering {}: material sets {}\n",
                                 rayTracing.reorderHardware ? "in hardware" : rayTracing.reorder ? "hints only" : "none",
                                 materialCaps.reordersCallables ? "of several programs with much shading code take "
                                                                  "callables above the size threshold"
                                                                : "keep the compute kernel up to a larger size");
    {
        std::lock_guard lock(speculation->mutex);
        speculation->shaders = callableShaders && callableShaders->libraries() ? callableShaders.get() : nullptr;
        speculation->caps = materialCaps;
        speculation->policy = PlannerPolicySetting(rayTracing.pipeline);
        speculation->notes = varyingEmitters;
        speculation->reorderSupported = rayTracing.reorder;
    }
    // The renderer's notes (varying emitters, material traits, the scene's
    // outlook), those made before this device included.
    if (varyingEmitters) {
        emitterListener = varyingEmitters->Subscribe([speculation = speculation] { speculation->notesChanged(); });
        speculation->notesChanged();
    }
    // Programs announced from now on.
    if (programEvents) {
        prism::material::ProgramEvents::Listener listener;
        listener.ready = [speculation = speculation](std::shared_ptr<const gpu::MdlProgramCode> const& code) {
            speculation->program(code);
        };
        programListener = programEvents->subscribe(std::move(listener));
    }

    // Early image uploads (PRISM_VULKAN_EARLY_IMAGES=0 disables them).
    auto filterable = [&](VkFormat format) {
        VkFormatProperties properties;
        vkGetPhysicalDeviceFormatProperties(physical, format, &properties);
        const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT |
            VK_FORMAT_FEATURE_BLIT_DST_BIT;
        return (properties.optimalTilingFeatures & needed) == needed;
    };
    unorm16Filterable = filterable(VK_FORMAT_R16_UNORM) && filterable(VK_FORMAT_R16G16_UNORM) &&
        filterable(VK_FORMAT_R16G16B16A16_UNORM);
    // Texture streaming: its own command pool and fence, and a worker that
    // waits for the first streaming scene.
    vkCreateCommandPool(device, &poolInfo, nullptr, &streaming.pool);
    vkCreateFence(device, &fenceInfo, nullptr, &streaming.fence);
    if (streaming.pool && streaming.fence) streaming.worker = std::thread([this] { streamLoop(); });
    // Streamed scenes upload only small mip tails at scene setup, so early
    // full-resolution uploads would only cost memory: they run when
    // streaming is disabled.
    const char* early = std::getenv("PRISM_VULKAN_EARLY_IMAGES");
    if (GpuCopiesEnabled() && !StreamingExpected() && !(early && std::string_view(early) == "0")) {
        const uint64_t deviceLocal =
            memoryProperties.memoryHeaps[vulkan::LargestDeviceLocalHeap(memoryProperties)].size;
        earlyBudget = gpu::TextureBudget(deviceLocal, initialTextureBudgetMiB);
        vkCreateCommandPool(device, &poolInfo, nullptr, &earlyPool);
        vkCreateFence(device, &fenceInfo, nullptr, &earlyFence);
        if (earlyPool && earlyFence)
            textureObserver = textures->addPreparedObserver(
                [this](std::shared_ptr<const prism::TextureResource> const& resource) { earlyPrepared(resource); });
    }
    return true;
}

bool VulkanDevice::Impl::createDescriptorPool(uint32_t images)
{
    if (descriptorPool) vkDestroyDescriptorPool(device, descriptorPool, nullptr);
    descriptorPool = VK_NULL_HANDLE;
    descriptorSet = VK_NULL_HANDLE;
    poolImages = 0;
    images = std::max(1u, images);
    const VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSlotCount + 2u + (costProfile ? 1u : 0u)},
        {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1},
        {VK_DESCRIPTOR_TYPE_SAMPLER, kSamplerCount},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, images},
    };
    VkDescriptorPoolCreateInfo poolCreate{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolCreate.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT |
        (imagesUpdateAfterBind ? VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT : 0u);
    poolCreate.maxSets = 1;
    poolCreate.poolSizeCount = uint32_t(std::size(sizes));
    poolCreate.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(device, &poolCreate, nullptr, &descriptorPool) != VK_SUCCESS) {
        descriptorPool = VK_NULL_HANDLE;
        return false;
    }
    poolImages = images;
    return true;
}

bool VulkanDevice::Impl::checkImageLimit(bool complete, std::string* error) const
{
    const size_t images = data ? data->images.size() : 0;
    const std::string tooMany = gpu::ImageLimitError(images, imageLimit, imageCapacity, !complete);
    if (tooMany.empty()) return true;
    if (error) *error = tooMany;
    return false;
}

bool VulkanDevice::Impl::setCausticAim(std::vector<float4> const& targets, std::string* error)
{
    gpu::SetCausticAim(*data, targets);
    if (targets.empty()) return true;
    std::vector<float4> const& alias = data->lightAlias;
    const size_t bytes = alias.size() * sizeof(float4);
    allocations.setFailed(0);
    std::string reason = gpu::SceneBufferLimitError("light tables", bytes, deviceProperties.limits.maxStorageBufferRange);
    if (reason.empty()) {
        if (!upload(kSlotLightAlias, alias.data(), bytes)) reason = allocationFailure("cannot allocate the light tables");
        else if (flushUploads(&reason)) {
            bindSlot(kSlotLightAlias, buffers[kSlotLightAlias]);
            auto const* first = reinterpret_cast<const uint8_t*>(alias.data());
            uploadedBytes[kSlotLightAlias].assign(first, first + bytes);
            return true;
        }
    }
    // The slot may have lost its buffer.
    buffersMirrored = false;
    dirty = true;
    if (error) *error = std::move(reason);
    return false;
}

bool VulkanDevice::Impl::writeDescriptors(std::string* error)
{
    if (descriptorSet) vkFreeDescriptorSets(device, descriptorPool, 1, &descriptorSet);
    descriptorSet = VK_NULL_HANDLE;
    // The set holds the scene's images (at least one descriptor); a pool too
    // small for them is made again, with room to grow.
    const uint32_t images = std::max<uint32_t>(1u, uint32_t(imageViews.size()));
    if (images > imageCapacity) {
        if (error) *error = gpu::ImageLimitError(images, imageCapacity, imageCapacity, false);
        return false;
    }
    if (images > poolImages || !descriptorPool) {
        uint32_t size = std::max(poolImages, 4096u);
        while (size < images) size = size > imageCapacity / 2 ? imageCapacity : size * 2;
        if (!createDescriptorPool(std::min(size, imageCapacity))) {
            if (error) *error = "cannot create the descriptor pool";
            return false;
        }
    }
    VkDescriptorSetVariableDescriptorCountAllocateInfo variable{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO};
    variable.descriptorSetCount = 1;
    variable.pDescriptorCounts = &images;
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.pNext = &variable;
    allocate.descriptorPool = descriptorPool;
    allocate.descriptorSetCount = 1;
    allocate.pSetLayouts = &setLayout;
    if (vkAllocateDescriptorSets(device, &allocate, &descriptorSet) != VK_SUCCESS) {
        descriptorSet = VK_NULL_HANDLE;
        if (error) *error = "cannot allocate the descriptor set";
        return false;
    }
    std::vector<VkWriteDescriptorSet> writes;
    std::vector<VkDescriptorBufferInfo> bufferInfos(kSlotCount);
    for (uint32_t slot = 0; slot < kSlotCount; ++slot) {
        if (slot == kSlotAccel || !buffers[slot].buffer) continue;
        bufferInfos[slot] = {buffers[slot].buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = descriptorSet;
        write.dstBinding = slot;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos[slot];
        writes.push_back(write);
    }
    // Only the kernels of scenes with volumes read this binding.
    const VkDescriptorBufferInfo volumeInfo{volumeBuffer.buffer, 0, VK_WHOLE_SIZE};
    if (volumeBuffer.buffer) {
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = descriptorSet;
        write.dstBinding = kVolumeSlot;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &volumeInfo;
        writes.push_back(write);
    }
    VkWriteDescriptorSetAccelerationStructureKHR structureWrite{
        VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    structureWrite.accelerationStructureCount = 1;
    structureWrite.pAccelerationStructures = &topLevel.handle;
    VkWriteDescriptorSet accel{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    accel.pNext = &structureWrite;
    accel.dstSet = descriptorSet;
    accel.dstBinding = kSlotAccel;
    accel.descriptorCount = 1;
    accel.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    writes.push_back(accel);
    std::vector<VkDescriptorImageInfo> imageInfos;
    for (VkImageView view : imageViews)
        imageInfos.push_back({VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
    if (!imageInfos.empty()) {
        VkWriteDescriptorSet images{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        images.dstSet = descriptorSet;
        images.dstBinding = kImageBinding;
        images.descriptorCount = uint32_t(imageInfos.size());
        images.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        images.pImageInfo = imageInfos.data();
        writes.push_back(images);
    }
    vkUpdateDescriptorSets(device, uint32_t(writes.size()), writes.data(), 0, nullptr);
    // The cost profile's sums: bound at all times (renders other than images
    // record nothing), sized by beginCostProfile.
    if (costProfile) return bindCostBuffer(std::max<VkDeviceSize>(costBuffer.size, 16), error);
    return true;
}

bool VulkanDevice::Impl::checkSceneAllocations(GpuSceneData const& d, std::string* error) const
{
    gpu::SceneAllocations need;
    need.images = d.images.size();
    need.structures = d.prototypes.size() + 1;
    need.buffers = kSlotCount + (d.volumes ? 2u : 0u);
    const std::string tooMany = gpu::SceneAllocationError(need, allocations.usable(), allocations.limit());
    if (tooMany.empty()) return true;
    if (error) *error = tooMany;
    return false;
}

void VulkanDevice::Impl::releaseScene()
{
    // A hung submission may still use them: they stay (the device runs nothing again).
    if (hung.load()) return;
    {
        std::lock_guard lock(queueMutex);
        vkDeviceWaitIdle(device);
    }
    {
        std::lock_guard lock(streaming.mutex);
        streaming.active = false;
        streaming.sources.clear();
        for (auto& ready : streaming.ready) destroyImage(ready.image);
        streaming.ready.clear();
    }
    releaseMotion();
    const size_t triangles = data ? data->triangleCount() : 0;
    const size_t structures = bottomLevel.size() + partLevel.size() + (topLevel.handle ? 1 : 0);
    for (auto& structure : bottomLevel) destroyStructure(structure);
    for (auto& structure : partLevel) destroyStructure(structure);
    destroyStructure(topLevel);
    bottomLevel.clear();
    bottomKeys.clear();
    bottomRefits.clear();
    structureOfPrototype.clear();
    partLevel.clear();
    builtParts.clear();
    geometryCurrent = false;
    VkDeviceSize imageBytes = 0, bufferBytes = 0;
    const size_t images = imageCache.size();
    for (auto& [key, cached] : imageCache) {
        imageBytes += cached.image.bytes;
        destroyImage(cached.image);
    }
    imageCache.clear();
    std::vector<VkImageView>().swap(imageViews);
    reportedReducedImages = 0;
    {
        std::lock_guard lock(earlyMutex);
        residentPaths.clear();
    }
    // The scene's slots; the render buffers (frame, pixel list, RNG, output,
    // accumulation, texture feedback) stay for the next scene.
    for (int slot = 0; slot < int(kSlotCount); ++slot) {
        if (slot == kSlotAccel || slot == kSlotFrame || slot == kSlotPixels || slot == kSlotRng ||
            slot == kSlotOutput || slot == kSlotAccumulation || slot == kSlotTextureFeedback)
            continue;
        bufferBytes += buffers[slot].buffer ? buffers[slot].size : 0;
        destroyBuffer(buffers[slot]);
    }
    bufferBytes += volumeBuffer.size;
    releaseVolumes();
    for (auto& pending : pendingUploads) destroyBuffer(pending.staging);
    pendingUploads.clear();
    // The set names the freed resources: a new one is written for the next scene.
    if (descriptorSet) vkFreeDescriptorSets(device, descriptorPool, 1, &descriptorSet);
    descriptorSet = VK_NULL_HANDLE;
    data.reset();
    boundState = 0;
    if (gpu::GpuVerbose())
        std::cerr << std::format("PrismRT Vulkan: released the GPU scene ({} triangles, {:.0f} MiB of buffers, "
                                 "{} images ({:.0f} MiB), {} acceleration structures); {} device memory allocations "
                                 "remain\n",
                                 triangles, double(bufferBytes) / 1048576.0, images, double(imageBytes) / 1048576.0,
                                 structures, allocations.live());
}

bool VulkanDevice::Impl::ensureScene(SceneManager& scene, std::string* error)
{
    // After a GPU timeout or a lost device the scene renders on the CPU
    // (RendersOnCpu), without being converted for a device that runs nothing.
    if (unusable(error)) return false;
    if (boundScene == &scene && !dirty.load() && pipeline && (!interim || interimAllowed)) return true;
    if (failedScene == &scene && !dirty.load()) {
        if (error) *error = failedError;
        return false;
    }
    if (cancelled.load()) {
        if (error) *error = "preparation cancelled";
        return false;
    }
    failedScene = nullptr;
    failedShaders = false;
    (void)allocations.takeRefused();
    allocations.setFailed(0);
    std::string reason;
    bool prepared = false;
    try {
        prepared = moveInstances(scene) || prepareScene(scene, &reason);
    } catch (std::bad_alloc const&) {
        reason = "out of host memory while preparing the scene for the GPU";
    } catch (std::exception const& e) {
        reason = std::string("preparing the scene for the GPU failed: ") + e.what();
    } catch (...) {
        reason = "preparing the scene for the GPU failed with an unknown exception";
    }
    if (prepared) return true;
    // An allocation the device's limit refused fails as that, whatever step
    // it was part of.
    if (allocations.takeRefused() && reason.find("allocations") == std::string::npos)
        reason = allocations.limitError() + (reason.empty() ? std::string() : " (" + reason + ")");
    else if (!failedShaders) reason = allocationFailure(reason);
    pipeline = VK_NULL_HANDLE;
    interim = false;
    cancelKernelJob();
    boundScene = nullptr;
    failedScene = &scene;
    failedError = reason.empty() ? std::string("the scene could not be prepared") : reason;
    if (error) *error = failedError;
    // The CPU device renders the scene instead: what this device holds for
    // it goes first, so the two never hold a copy of the scene at once. A
    // cancelled preparation leaves it to the device's destruction.
    if (!cancelled.load()) {
        try {
            releaseScene();
        } catch (...) {
            data.reset();
        }
    }
    return false;
}

bool VulkanDevice::Impl::prepareScene(SceneManager& scene, std::string* error)
{
    // Streaming stops while the scene's images change (and resumes for a
    // scene that streams).
    pauseStreaming();
    streamScene = StreamingEnabled() && scene.textureStreaming;
    sceneTextureBudgetMiB = scene.gpuTextureBudgetMiB;
    // The reference texture filter reads the CPU's levels at 16 bits: 8-bit
    // storage would round the k/255 images' minified levels it filters.
    sceneTexturePrecision =
        scene.gpuTextureFilter == prism::GpuTextureFilter::Reference ? 16 : scene.gpuTexturePrecision;
    {
        std::lock_guard lock(queueMutex);
        vkDeviceWaitIdle(device);
    }
    auto const sceneStart = Clock::now();
    // Loading timeline spans of the phases below (PRISM_LOAD_PROFILE).
    std::optional<prism::load_profile::Scope> phase;
    auto beginPhase = [&](std::string_view name) {
        phase.reset();
        if (prism::load_profile::Enabled()) phase.emplace(name);
    };
    beginPhase("vulkan.prepare.gpu_scene");
    dirty = false;
    boundScene = &scene;
    boundState = 0;
    // The buffers kept from the last preparation: only after it succeeded
    // (a failed one may have replaced some of them).
    const bool mirrored = buffersMirrored;
    buffersMirrored = false;
    ++totalScenePreparations;
    progress::Scope uploadPhase(Phase::Upload);
    progress::Detail(Phase::Upload, "converting the scene");
    auto previous = std::move(data);
    // Vulkan traces the caustic pass's light paths (kModeCaustic). The
    // previous build lends its geometry arrays when the prototypes are the
    // same. Curves are traced as procedural boxes.
    data = std::make_unique<GpuSceneData>(
        gpu::BuildGpuScene(scene, /*causticPass=*/true, previous.get()));
    // Edits that keep the geometry (placements, materials, lights) keep the
    // geometry buffers and the bottom-level structures, as on Metal; edits of
    // some meshes keep the other meshes' structures (buildAccelerationStructures).
    // A blurring render's instant may have moved the geometry buffers: they
    // are uploaded again.
    const bool sameGeometry = previous && geometryCurrent && !motion.bound && gpu::SameGeometry(*previous, *data);
    releaseMotion();
    // What the instance buffer and the top level were made from, compared
    // with this scene's below.
    const std::vector<GpuInstance> previousInstances =
        mirrored && previous ? std::move(previous->instances) : std::vector<GpuInstance>();
    const std::vector<std::array<float, 12>> previousTransforms =
        mirrored && previous ? std::move(previous->instanceTransforms) : std::vector<std::array<float, 12>>();
    previous.reset();
    geometryCurrent = false;
    auto const sceneBuilt = Clock::now();
    beginPhase("vulkan.prepare.programs");
    for (auto const& warning : data->warnings) std::cerr << "PrismRT Vulkan: " << warning << '\n';
    // The pipeline compiles while the scene uploads: it needs only the
    // generated code, and the uploads do not touch the pipeline.
    std::string compileError;
    std::future<bool> compiled;
    // ensureScene records the failure and releases the scene.
    auto fail = [&] {
        if (compiled.valid()) compiled.wait();
        return false;
    };
    std::shared_ptr<const gpu::MdlShaderCode> code;
    bool compile = false;
    // Between steps, a cancel (teardown) ends the preparation; the scene is
    // left unprepared (it would be prepared again, but the device goes).
    auto stop = [&] {
        if (!cancelled.load()) return false;
        if (error) *error = "preparation cancelled";
        return true;
    };
    // A scene over the device's limits fails before MDL code generation, the
    // kernel compile and any upload: its own images (textures, domes) and
    // the allocations they and its structures need, then again with the
    // images MDL code generation adds.
    if (std::string limit = gpu::LightLimitError(data->analyticLights, data->maxDepth); !limit.empty()) {
        if (error) *error = std::move(limit);
        return fail();
    }
    if (!checkImageLimit(false, error) || !checkSceneAllocations(*data, error)) return fail();
    if (!prepareMaterials(&code, &compile, error, mirrored)) return fail();
    if (!checkImageLimit(true, error) || !checkSceneAllocations(*data, error)) return fail();
    if (stop()) return fail();
    auto const piped = Clock::now();
    beginPhase("vulkan.prepare.buffers");
    if (compile)
        compiled = std::async(std::launch::async, [this, code, &compileError,
                                                   model = prism::Progress::Current(),
                                                   log = &prism::logging::Current()] {
            prism::progress::Bind progressBinding(model);
            prism::logging::Bind logBinding(log);
            return compilePipeline(code, &compileError);
        });
    struct Join {
        std::future<bool>& f;
        ~Join() { if (f.valid()) f.wait(); }
    } join{compiled};
    GpuSceneData const& d = *data;
    progress::Detail(Phase::Upload, "buffers");
    const gpu::InstanceSplit previousSplit = std::move(instanceSplit);
    planInstanceSplit(d, false);
    auto sameBytes = [](auto const& a, auto const& b) {
        return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(a[0])) == 0);
    };
    const bool sameEntries = mirrored && instanceSplit.entries == previousSplit.entries;
    const bool sameInstances = sameEntries && sameBytes(previousInstances, d.instances);
    const bool sameTopLevel = sameEntries && sameBytes(previousTransforms, d.instanceTransforms) &&
        previousInstances.size() == d.instances.size() &&
        std::equal(d.instances.begin(), d.instances.end(), previousInstances.begin(),
                   [](GpuInstance const& a, GpuInstance const& b) {
                       return a.info.x == b.info.x && ((a.info.y ^ b.info.y) & kInstanceShadowCatcher) == 0u;
                   });
    const bool direct = gpu::TracesRecords(d.instances, instanceSplit);
    const std::vector<GpuInstance> split =
        direct ? std::vector<GpuInstance>() : gpu::TracedInstances(d.instances, instanceSplit);
    std::vector<GpuInstance> const& tracedInstances = direct ? d.instances : split;
    struct SlotData {
        int slot;
        const char* name;
        const void* data;
        size_t bytes;
    };
    auto of = [](int slot, const char* name, auto const& v) {
        return SlotData{slot, name, v.data(), v.size() * sizeof(v[0])};
    };
    static const GpuSceneData::EnvironmentTables noTables;
    auto const& tables = d.environmentTables ? *d.environmentTables : noTables;
    const SlotData slots[] = {
        of(kSlotPositions, "vertex positions", d.positions), of(kSlotNormals, "vertex normals", d.normals),
        of(kSlotTexcoords, "texture coordinates", d.texcoords), of(kSlotTangents, "tangents", d.tangents),
        of(kSlotIndices, "triangle indices", d.indices), of(kSlotPrototypes, "prototypes", d.prototypes),
        of(kSlotInstances, "instances", tracedInstances),
        of(kSlotPrimitiveMaterials, "per-primitive materials", d.primitiveMaterials),
        of(kSlotMaterials, "materials", d.materials), of(kSlotLegacyTextures, "texture records", d.legacyTextures),
        of(kSlotSpheres, "spheres", d.spheres), of(kSlotEnvironment, "environments", d.environments),
        of(kSlotLights, "lights", d.lights), of(kSlotLightAlias, "light tables", d.lightAlias),
        of(kSlotPrimvarValues, "primvar values", d.primvarValues),
        of(kSlotPrimvarDirectory, "primvar directory", d.primvars),
        of(kSlotEnvTexelPdf, "environment tables", tables.texelPdf),
        of(kSlotEnvRowStart, "environment tables", tables.rowStart),
        of(kSlotEnvColumnStart, "environment tables", tables.columnStart),
        of(kSlotMdlTextures, "MDL texture records", d.mdlTextures), of(kSlotMdlTiles, "MDL texture tiles", d.mdlTiles),
        of(kSlotBsdfData, "MDL BSDF data", d.bsdfData)};
    // Every slot is bound whole: one over the device's range is an error, not
    // a binding the kernel would read past.
    for (SlotData const& s : slots) {
        // Padded to 16 bytes (createBuffer); the positions end with the split
        // parts' inactive vertex.
        const uint64_t bytes = (uint64_t(s.bytes) + (s.slot == kSlotPositions ? 12 : 0) + 15) / 16 * 16;
        const std::string tooLarge =
            gpu::SceneBufferLimitError(s.name, bytes, deviceProperties.limits.maxStorageBufferRange);
        if (!tooLarge.empty()) {
            if (error) *error = tooLarge;
            return fail();
        }
    }
    // The acceleration structures are counted at what their build allocates
    // (storage, scratch, instances).
    uint64_t sceneBytes = 0;
    for (SlotData const& s : slots) sceneBytes += s.bytes;
    const uint64_t structureBytes = accelerationMemory(d, sameGeometry).total();
    // The volumes first (device-local or not at all); the textures keep the rest of their budget.
    const uint64_t textureBytes = d.volumes && !d.images.empty()
        ? gpu::RemainingTextureBudget(
              gpu::TextureBudget(memoryProperties.memoryHeaps[localHeap].size, sceneTextureBudgetMiB),
              residentTextures())
        : 0u;
    if (!uploadVolumes(structureBytes + textureBytes, error)) return fail();
    placement = choosePlacement(sceneBytes, structureBytes);
    auto geometrySlot = [](int slot) {
        return slot == kSlotPositions || slot == kSlotNormals || slot == kSlotTexcoords || slot == kSlotTangents ||
               slot == kSlotIndices || slot == kSlotPrototypes || slot == kSlotSpheres;
    };
    // With split instances, the positions end with the vertex that the parts'
    // structures put their inactive triangles on (NaN coordinates).
    static const float inactiveVertex[3] = {std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN()};
    const bool splits = SplitCutouts() || vulkan::HardwareCullingSetting();
    // A failed allocation leaves its slot without a buffer: the scene then
    // renders on the CPU instead of binding nothing.
    bool allocated = true;
    // An edit of lights only (a dome rotation or intensity) changes the
    // lights' and domes' slots: the other slots of the same bytes keep their
    // buffers, and the environment's tables are kept while they are the same
    // (immutable) tables. The slots' contents are what the kernel reads, so
    // a kept buffer renders the same image as a new one.
    auto environmentTable = [](int slot) {
        return slot == kSlotEnvTexelPdf || slot == kSlotEnvRowStart || slot == kSlotEnvColumnStart;
    };
    auto lightingSlot = [&](int slot) {
        return slot == kSlotEnvironment || slot == kSlotLights || slot == kSlotLightAlias || environmentTable(slot);
    };
    const bool keepTables = mirrored && d.environmentTables == uploadedEnvironmentTables &&
        buffers[kSlotEnvTexelPdf].buffer && buffers[kSlotEnvRowStart].buffer && buffers[kSlotEnvColumnStart].buffer;
    if (!keepTables) uploadedEnvironmentTables.reset();
    uint64_t keptBuffers = 0, uploadedBuffers = 0, lightingUploads = 0, tableUploads = 0;
    for (SlotData const& s : slots) {
        if (sameGeometry && geometrySlot(s.slot)) continue;
        std::vector<uint8_t>& kept = uploadedBytes[s.slot];
        if (environmentTable(s.slot)) {
            if (keepTables) {
                ++keptBuffers;
                continue;
            }
        } else if (s.slot == kSlotInstances) {
            if (sameInstances && buffers[s.slot].buffer) {
                ++keptBuffers;
                continue;
            }
        } else if (!geometrySlot(s.slot)) {
            if (mirrored && buffers[s.slot].buffer && kept.size() == s.bytes &&
                (s.bytes == 0 || std::memcmp(kept.data(), s.data, s.bytes) == 0)) {
                ++keptBuffers;
                continue;
            }
        }
        kept.clear();
        if (s.slot == kSlotPositions && splits)
            allocated &= upload(s.slot, s.data, s.bytes, inactiveVertex, sizeof(inactiveVertex));
        else allocated &= upload(s.slot, s.data, s.bytes);
        // The geometry slots are kept by SameGeometry and the tables by
        // identity; the others by their bytes.
        if (!geometrySlot(s.slot) && !environmentTable(s.slot) && s.slot != kSlotInstances && s.bytes)
            kept.assign(static_cast<const uint8_t*>(s.data), static_cast<const uint8_t*>(s.data) + s.bytes);
        if (lightingSlot(s.slot)) ++lightingUploads;
        else ++uploadedBuffers;
        if (environmentTable(s.slot)) ++tableUploads;
    }
    if (!keepTables) uploadedEnvironmentTables = d.environmentTables;
    totalBuffersKept += keptBuffers;
    totalBufferUploads += uploadedBuffers;
    totalLightingUploads += lightingUploads;
    totalEnvironmentTableUploads += tableUploads;
    if (!sameGeometry) ++totalGeometryUploads;
    if (!buffers[kSlotFrame].buffer) allocated &= upload(kSlotFrame, nullptr, sizeof(GpuFrame));
    for (int slot : {kSlotPixels, kSlotRng, kSlotOutput, kSlotAccumulation})
        if (!buffers[slot].buffer) allocated &= upload(slot, nullptr, 16);
    if (!allocated) {
        if (error) *error = "cannot allocate the scene's buffers";
        return fail();
    }
    if (!flushUploads(error) || stop()) return fail();
    if (gpu::GpuVerbose()) {
        uint64_t local = 0;
        int count = 0;
        for (Buffer const& buffer : buffers)
            if (buffer.deviceLocal) {
                local += buffer.size;
                ++count;
            }
        std::cerr << std::format("PrismRT Vulkan: {} scene buffers ({:.1f} MiB) in device-local memory ({})\n",
                                 count, double(local) / 1048576.0,
                                 placement == Placement::Mapped ? "ReBAR, written directly"
                                 : placement == Placement::Staged ? "staging copies" : "none: host memory");
    }
    auto const uploaded = Clock::now();
    beginPhase("vulkan.prepare.images");
    if (!uploadImages(error) || stop()) return fail();
    if (!createFeedbackBuffers(streaming.sources.empty() ? 0u : uint32_t(d.images.size()), error)) return fail();
    auto const imaged = Clock::now();
    beginPhase("vulkan.prepare.acceleration");
    progress::SetTotal(Phase::Upload, 0);
    progress::Detail(Phase::Upload, "acceleration structures");
    if (stop() || !buildAccelerationStructures(sameGeometry, error, false, sameTopLevel)) return fail();
    totalKeptStructures += keptStructures;
    totalBuiltStructures += builtStructures;
    geometryCurrent = true;
    auto const structured = Clock::now();
    phase.reset();
    progress::Detail(Phase::Upload, "waiting for the shaders");
    std::optional<prism::load_profile::Scope> shaderWait;
    if (prism::load_profile::Enabled()) shaderWait.emplace("vulkan.prepare.shader_wait");
    if (compiled.valid() && !compiled.get()) {
        if (error) *error = compileError;
        failedShaders = !cancelled.load();
        return fail();
    }
    if (!pipeline) {
        if (error && error->empty()) *error = "no pipeline";
        return fail();
    }
    auto const shadersReady = Clock::now();
    if (compile) notePlanOutcome();
    if (!writeDescriptors(error)) return fail();
    buffersMirrored = true;
    {
        std::lock_guard lock(streaming.mutex);
        streaming.active = !streaming.sources.empty();
    }
    if (streaming.active) resumeStreaming();
    prism::load_profile::Mark("vulkan.scene",
        std::format("total_s={:.3f} gpu_scene_s={:.3f} mdl_code_s={:.3f} buffers_s={:.3f} images_s={:.3f} "
                    "acceleration_s={:.3f} shader_wait_s={:.3f} images={} geometry_kept={} structures_kept={} "
                    "structures_built={} top_level_kept={} buffers_kept={} buffers_uploaded={} lighting_uploaded={} "
                    "tables_uploaded={}",
                    SecondsSince(sceneStart), std::chrono::duration<double>(sceneBuilt - sceneStart).count(),
                    std::chrono::duration<double>(piped - sceneBuilt).count(),
                    std::chrono::duration<double>(uploaded - piped).count(),
                    std::chrono::duration<double>(imaged - uploaded).count(),
                    std::chrono::duration<double>(structured - imaged).count(),
                    std::chrono::duration<double>(shadersReady - structured).count(), d.images.size(),
                    sameGeometry ? 1 : 0, keptStructures, builtStructures, keptTopLevel ? 1 : 0, keptBuffers,
                    uploadedBuffers, lightingUploads, tableUploads));
    if (gpu::GpuVerbose())
        std::cerr << std::format("PrismRT Vulkan: scene {:.3f} s (buffers {:.3f}, images {:.3f}, "
                                 "acceleration structures {:.3f}; {} prototypes, {} instances{})\n",
                                 SecondsSince(sceneStart), std::chrono::duration<double>(uploaded - sceneStart).count(),
                                 std::chrono::duration<double>(imaged - uploaded).count(), SecondsSince(imaged),
                                 d.prototypes.size(), d.instances.size(),
                                 sameGeometry ? "; geometry kept" : "");
    boundState = scene.state;
    return true;
}

bool VulkanDevice::Impl::moveInstances(SceneManager& scene)
{
    // The geometry, materials, images and bottom levels stay: the moved
    // instances' records and the top level change. Interim callables that are no
    // longer allowed need the full preparation, which builds the kernel.
    if (interim && !interimAllowed) return false;
    auto const moves = scene.moves;
    if (!moves || !boundState || moves->from != boundState || !data || !pipeline || !descriptorSet ||
        !geometryCurrent || motion.bound || !buffersMirrored || !topLevelMirrored)
        return false;
    auto const start = Clock::now();
    const std::optional<gpu::GpuMoves> moved = gpu::MoveGpuInstances(scene, *data, moves->placements);
    if (!moved) return false;
    std::vector<uint32_t> const& records = moved->records;
    dirty = false;
    boundScene = &scene;
    boundState = 0;
    pauseStreaming();
    {
        std::lock_guard lock(queueMutex);
        vkDeviceWaitIdle(device);
    }
    GpuSceneData const& d = *data;
    const gpu::InstanceSplit before = instanceSplit;
    planInstanceSplit(d, false);
    bool ok = true;
    std::string error;
    // The same parts, and the same extra entries for every record: only the
    // moved records' entries change.
    if (instanceSplit.parts == before.parts && instanceSplit.extraFirst == before.extraFirst &&
        instanceSplit.extraCount == before.extraCount) {
        // The moved records' entries (a split record's other parts follow its
        // extra entries).
        std::vector<std::pair<int, VkBufferCopy>> copies;
        std::vector<uint8_t> staged;
        for (uint32_t record : records) {
            const uint32_t count = 1u + instanceSplit.extraCount[record];
            for (uint32_t k = 0; k < count; ++k) {
                const uint32_t index = k == 0 ? record : instanceSplit.extraFirst[record] + k - 1u;
                const GpuInstance traced = gpu::TracedRecord(d.instances[record], instanceSplit.entries[index]);
                const size_t offset = size_t(index) * sizeof(GpuInstance);
                writeEntries(kSlotInstances, offset, &traced, sizeof(traced), copies, staged);
            }
        }
        if (!copies.empty()) {
            Buffer staging;
            ok = createBuffer(staged.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &staging);
            if (ok) {
                std::memcpy(staging.mapped, staged.data(), staged.size());
                VkCommandBuffer commands = beginCommands();
                for (auto const& [slot, region] : copies)
                    vkCmdCopyBuffer(commands, staging.buffer, buffers[slot].buffer, 1, &region);
                VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                                     1, &barrier, 0, nullptr, 0, nullptr);
                ok = submit(commands, &error);
                if (ok || !hung.load()) destroyBuffer(staging);
            }
        }
    } else {
        // Another split (a mirrored instance culled in hardware): the whole slot.
        const std::vector<GpuInstance> traced = gpu::TracedInstances(d.instances, instanceSplit);
        const size_t bytes = traced.size() * sizeof(GpuInstance);
        ok = upload(kSlotInstances, traced.data(), bytes) && flushUploads(&error);
    }
    if (ok && moved->lights) {
        // Light records and alias table weighed with the new bounds.
        for (int slot : {kSlotLights, kSlotLightAlias}) {
            const void* bytes = slot == kSlotLights ? static_cast<const void*>(d.lights.data()) : d.lightAlias.data();
            const size_t size = slot == kSlotLights ? d.lights.size() * sizeof(LightRecord)
                                                    : d.lightAlias.size() * sizeof(float4);
            ok = ok && upload(slot, bytes, size);
            uploadedBytes[slot].assign(static_cast<const uint8_t*>(bytes), static_cast<const uint8_t*>(bytes) + size);
        }
        ok = ok && flushUploads(&error);
    }
    ok = ok && buildAccelerationStructures(true, &error) && writeDescriptors(&error);
    {
        std::lock_guard lock(streaming.mutex);
        streaming.active = !streaming.sources.empty();
    }
    if (streaming.active) resumeStreaming();
    if (!ok) {
        // prepareScene converts the scene again, its geometry included.
        geometryCurrent = false;
        buffersMirrored = false;
        topLevelMirrored = false;
        if (gpu::GpuVerbose()) std::cerr << "PrismRT Vulkan: moving instances failed (" << error << ")\n";
        return false;
    }
    ++totalInstanceMoves;
    boundState = scene.state;
    if (gpu::GpuVerbose())
        std::cerr << std::format("PrismRT Vulkan: moved {} instances in {:.3f} s (top level rebuilt{})\n",
                                 records.size(), SecondsSince(start), moved->lights ? ", lights weighed again" : "");
    return true;
}

void VulkanDevice::Impl::startAovSpirv(std::shared_ptr<const gpu::MdlShaderCode> const& base)
{
    aovSpirv.Start(base, [this, base] {
        std::vector<uint32_t> variant;
        std::string ignored;
        CompileVulkanKernel(base->code, &variant, &ignored, base->programCount, true, cancelled.flag(),
                            base->kernelFeatures, base->form);
    });
}

std::shared_future<std::shared_ptr<const vulkan::ShaderBuild>>
VulkanDevice::Impl::warmRaygen(gpu::MdlShaderCode const& code, bool lightAovs)
{
    // The raygen shader buildCallablePipeline asks for (MaterialCallSources).
    const vulkan::ReorderMode reorder = vulkan::ResolveReorderMode(rayTracing.reorder, code.programCount);
    const uint32_t programs = uint32_t(code.perProgram ? code.programs.size() : code.programDispatch.size());
    std::string source, error;
    if (!vulkan::RaygenSource(reorder, programs, code.varyingEmitters, &source, &error, lightAovs,
                              code.nestedDielectrics, code.kernelFeatures))
        return {}; // the pipeline's build reports it
    return callableShaders->warmRaygen(std::move(source), lightAovs);
}

void VulkanDevice::Impl::warmLightAovs(std::shared_ptr<const gpu::MdlShaderCode> const& base)
{
    if (!callableShaders || cancelled.load()) return;
    {
        std::lock_guard lock(kernelCompilingMutex);
        if (aovWarmBase == base && aovWarm.valid()) return;
    }
    // The raygen shader of prepareLightAovs' build of the variant.
    auto warm = warmRaygen(*base, true);
    if (!warm.valid()) return;
    std::lock_guard lock(kernelCompilingMutex);
    aovWarmBase = base;
    aovWarm = std::move(warm);
}

bool VulkanDevice::Impl::lightAovsPending()
{
    std::lock_guard lock(kernelCompilingMutex);
    return callableBase && aovWarmBase == callableBase && aovWarm.valid() &&
        aovWarm.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
}

void VulkanDevice::Impl::joinAovSpirv(std::shared_ptr<const gpu::MdlShaderCode> const* base)
{
    aovSpirv.Join(base);
}

bool VulkanDevice::Impl::prepareLightAovs(std::string* error)
{
    if (!pipelineCode || !pipeline) {
        if (error) *error = "no pipeline";
        return false;
    }
    if (aovBase == pipelineCode && aovPipeline) return true;
    expectLightAovs.store(true);
    joinAovSpirv(&pipelineCode);
    // compilePipeline builds the variant as the scene's pipeline (cached by
    // its SPIR-V or callable key): keep it aside and restore the scene's.
    const VkPipeline base = pipeline;
    vulkan::MaterialCallPipeline const* const baseCallables = callables;
    const auto baseCode = pipelineCode;
    auto variant = std::make_shared<gpu::MdlShaderCode>(*pipelineCode);
    variant->lightAovs = true;
    callables = nullptr;
    // The variant of interim callables is callable too, whatever the plan gives the kernel.
    const bool built = interim ? buildCallablePipeline(variant, programPlan.layoutReason, error)
                               : compilePipeline(variant, error);
    if (built) {
        aovPipeline = pipeline;
        aovCallables = callables;
        aovBase = baseCode;
    }
    pipeline = base;
    callables = baseCallables;
    pipelineCode = baseCode;
    return built;
}

std::unique_ptr<VulkanDevice> VulkanDevice::Create(DeviceResources const& options, std::string* reason)
{
    // DeviceOptions::disableVulkan (PRISM_DISABLE_VULKAN) is checked by
    // CreateDevice (device.cpp).
    // prism.dll delay-loads the Vulkan loader (src/core/delay_load.h).
    if (!prism::delay_load::Load("vulkan-1.dll")) {
        if (reason) *reason = "the Vulkan loader (vulkan-1.dll) is not installed";
        return nullptr;
    }
#if defined(PRISM_VULKAN_RUNTIME_LOADER)
    // Elsewhere the loader is opened here, at the first Vulkan call (vulkan_api.h).
    if (!prism::vulkan::LoadVulkanLoader(reason)) return nullptr;
#endif
    std::string source;
    if (!gpu::LoadShaderSource("gpu/kernel.hlsl", &source)) {
        if (reason) *reason = "the Vulkan kernel sources are missing";
        return nullptr;
    }
    // A device still being destroyed frees its memory first: this one never
    // shares the memory budget (VK_EXT_memory_budget usage) with it.
    {
        prism::load_profile::Scope profile("vulkan.create.wait_released");
        if (!WaitForReleasedMemory(std::chrono::seconds(10)) && gpu::GpuVerbose())
            std::cerr << "PrismRT Vulkan: a device being destroyed still holds memory after 10 s\n";
    }
    auto impl = std::make_unique<Impl>();
    impl->speculation = std::make_shared<CallableSpeculation>();
    impl->initialTextureBudgetMiB = options.initialTextureBudgetMiB;
    impl->initialTexturePrecision = options.initialTexturePrecision;
    impl->textures = options.textures ? options.textures : prism::TextureService::Acquire();
    impl->progressModel = options.progress;
    if (options.logger) impl->logger = options.logger;
    impl->varyingEmitters = options.varyingEmitters;
    impl->programEvents = options.programEvents;
    impl->owner = options.owner;
    impl->takesSoftwareDevice = options.softwareVulkan;
    if (!impl->initialize(reason)) return nullptr;
    return std::unique_ptr<VulkanDevice>(new VulkanDevice(std::move(impl)));
}

VulkanDevice::VulkanDevice(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}

VulkanDevice::~VulkanDevice()
{
    // The rest of the destruction waits for the GPU and for driver compiles
    // that cannot be interrupted (seconds): a teardown thread does it
    // (device_teardown.h). It owns the device and every object of it, its
    // workers and compile threads, and the renderer context its threads
    // report to, so nothing it touches belongs to the caller. Without that
    // owner (a progress model or logger it cannot hold) it runs here.
    if (!m_impl) return;
    prism::load_profile::Scope profile("vulkan.teardown");
    m_impl->detach();
    const bool holdsReporting = m_impl->owner || (!m_impl->progressModel && m_impl->logger == &prism::logging::Default());
    if (!holdsReporting) return;
    WaitForTeardownsAtExit();
    // The lambda holds the only reference (std::function needs a copyable one).
    RunTeardown([impl = std::shared_ptr<Impl>(std::move(m_impl))](
                    std::function<void()> const& memoryReleased) mutable {
        impl->memoryReleased = memoryReleased;
        // The owner (the renderer context) goes after the device.
        auto owner = impl->owner;
        impl.reset();
    }, "vulkan.teardown.background");
}

prism::material::DeviceMaterialCaps const* VulkanDevice::MaterialCaps() const { return &m_impl->materialCaps; }

DeviceInfo VulkanDevice::Info() const
{
    DeviceInfo info;
    info.kind = DeviceKind::Vulkan;
    info.name = m_impl->name + " (Vulkan)";
    info.hardwareRayTracing = !m_impl->softwareDevice;
    // One instant per pass (docs/motion_blur.md).
    info.motionBlur = true;
    info.volumes = prism::volume::Supported();
    return info;
}

void VulkanDevice::SceneChanged(SceneManager& scene)
{
    m_impl->dirty = true;
    m_cpu.SceneChanged(scene);
}

bool VulkanDevice::RendersOnCpu(SceneManager& scene)
{
    std::lock_guard lock(m_renderMutex);
    std::string error;
    if (m_impl->ensureScene(scene, &error)) {
        if (!m_cpuReason.empty()) progress::Device("vulkan: " + m_impl->name);
        std::lock_guard reasonLock(m_cpuReasonMutex);
        m_cpuReason.clear();
        return false;
    }
    // A cancelled preparation (the device goes away) is not a GPU failure.
    if (m_impl->cancelled.load()) return true;
    // A lost device fails every later scene the same way: one report (the
    // submission's error the first time, then this one) instead of one per scene.
    if (m_impl->lost.load()) error = vulkan::DeviceLostError();
    if (m_required) {
        gpu::ThrowRenderFailure("the vulkan device was requested and cannot render the scene (" +
                                    FallbackSummary(error) + "): " + error, error);
    }
    if (error != m_cpuReason) {
        const std::string summary = FallbackSummary(error);
        progress::Device("cpu (Vulkan fallback: " + summary + ")");
        const std::string message = std::string(LogPrefix()) + error + '\n' + LogPrefix() +
            "warning: cannot render the scene on the GPU (" + summary + "); rendering it with the CPU device";
        // Strict mode ends the process instead: no word of a CPU render.
        gpu::StrictFallback(std::string(LogPrefix()) + "cannot render the scene on the GPU (" + summary + "): " + error);
        if (m_impl->failedShaders) {
            gpu::ReportShaderFailure(message, gpu::ShaderFailureEffect::CpuFallback, m_impl->logger,
                                     m_impl->progressModel);
        } else {
            std::cerr << message << '\n';
        }
        {
            std::lock_guard lock(m_cpuReasonMutex);
            m_cpuReason = error;
        }
    }
    return true;
}

bool VulkanDevice::LostDuringWork(SceneManager& scene, bool lostBefore)
{
    if (lostBefore || m_required || !m_impl->lost.load()) return false;
    return RendersOnCpu(scene);
}

// A device lost during the GPU's work (VK_ERROR_DEVICE_LOST): its results
// are discarded and, with the automatic placement, the work is done again
// from its start with the CPU device, which renders every later scene too.
// An image then equals the CPU device's render of the same request.

std::vector<float> VulkanDevice::RenderImage(SceneManager& scene, ImageRequest const& request)
{
    // An image is the same whatever the compile timing (AllowInterimLayout).
    m_impl->interimAllowed.store(false);
    if (RendersOnCpu(scene)) return m_cpu.RenderImage(scene, request);
    const bool lostBefore = m_impl->lost.load();
    try {
        return GpuRenderDevice::RenderImage(scene, request);
    } catch (...) {
        if (!LostDuringWork(scene, lostBefore)) throw;
    }
    return m_cpu.RenderImage(scene, request);
}

void VulkanDevice::RenderPass(SceneManager& scene, PassRequest const& request)
{
    m_restartAccumulation.store(false);
    const bool traces = request.traceColor || (request.tracePrimary && request.resolvePrimary);
    if (traces && RendersOnCpu(scene)) return m_cpu.RenderPass(scene, request);
    if (request.traceColor) TakeBackgroundKernel();
    const bool lostBefore = m_impl->lost.load();
    try {
        GpuRenderDevice::RenderPass(scene, request);
    } catch (...) {
        if (!LostDuringWork(scene, lostBefore)) throw;
        m_restartAccumulation.store(true);
        return;
    }
    // A failed pass returns early with part of its output: the frontend
    // starts the accumulation again (TakeAccumulationRestart), on the CPU.
    // After a timeout too; a device that was asked for then throws.
    if (traces && (LostDuringWork(scene, lostBefore) || m_impl->unusable(nullptr)))
        m_restartAccumulation.store(true);
}

bool VulkanDevice::KeepsPreviews() const
{
    return m_impl->sharesMemory && m_impl->cardPreviewUnavailable.empty() && !Unusable();
}

bool VulkanDevice::RenderPreview(SceneManager& scene, PreviewRequest const& request)
{
    if (request.card && RendersOnCpu(scene)) {
        request.card->reason = "the scene renders on the CPU";
        request.card->refused = true;
        return false;
    }
    if (RendersOnCpu(scene)) return m_cpu.RenderPreview(scene, request);
    TakeBackgroundKernel();
    const bool lostBefore = m_impl->lost.load();
    bool rendered = false;
    try {
        rendered = GpuRenderDevice::RenderPreview(scene, request);
    } catch (...) {
        if (!LostDuringWork(scene, lostBefore)) throw;
        if (request.card) return !(request.card->refused = true);
        return m_cpu.RenderPreview(scene, request);
    }
    if (LostDuringWork(scene, lostBefore)) {
        if (request.card) return !(request.card->refused = true);
        return m_cpu.RenderPreview(scene, request);
    }
    return rendered;
}

void VulkanDevice::Prepare(SceneManager& scene)
{
    if (RendersOnCpu(scene)) {
        if (!m_impl->cancelled.load()) m_cpu.Prepare(scene);
        return;
    }
    // Compiling in the background, it stays pending: the front end waits where it can stop.
    if (!m_impl->expectLightAovs.load() || (m_impl->interimAllowed.load() && m_impl->lightAovsPending())) return;
    std::lock_guard lock(m_renderMutex);
    std::string ignored; // reported by the frame that needs the variant
    (void)m_impl->prepareLightAovs(&ignored);
}

bool VulkanDevice::AllowInterimLayout(bool allow)
{
    m_impl->interimAllowed.store(allow);
    return allow || !m_impl->interim.load();
}

void VulkanDevice::TakeBackgroundKernel()
{
    std::lock_guard lock(m_renderMutex);
    m_impl->takeBackgroundKernel();
}

void VulkanDevice::CancelPreparation()
{
    m_impl->cancelled.store(true);
    {
        std::lock_guard lock(m_impl->kernelJobMutex);
        if (m_impl->kernelJob) m_impl->kernelJob->cancel.store(true);
    }
    // Thread safe; the device and its shader set outlive this call (the
    // caller holds the device).
    if (m_impl->callableShaders) m_impl->callableShaders->cancel();
    m_cpu.CancelPreparation();
}

bool VulkanDevice::AccumulationOutdated(SceneManager& scene)
{
    std::lock_guard lock(m_renderMutex);
    if (m_impl->boundScene != &scene || m_impl->dirty.load()) return false;
    return m_impl->accumulationOutdated();
}

bool VulkanDevice::SettleTextures(SceneManager& scene, PassRequest const& request)
{
    if (RendersOnCpu(scene)) return false;
    return GpuRenderDevice::SettleTextures(scene, request);
}

TextureStreamingStats VulkanDevice::TextureStreaming() const { return m_impl->streamingStats(); }

AccelerationStats VulkanDevice::Acceleration() const
{
    AccelerationStats stats;
    stats.structuresKept = m_impl->totalKeptStructures.load();
    stats.structuresBuilt = m_impl->totalBuiltStructures.load();
    stats.topLevelBuilt = m_impl->totalTopLevelBuilt.load();
    stats.topLevelKept = m_impl->totalTopLevelKept.load();
    stats.scenePreparations = m_impl->totalScenePreparations.load();
    stats.instanceMoves = m_impl->totalInstanceMoves.load();
    stats.geometryUploads = m_impl->totalGeometryUploads.load();
    stats.bufferUploads = m_impl->totalBufferUploads.load();
    stats.lightingUploads = m_impl->totalLightingUploads.load();
    stats.environmentTableUploads = m_impl->totalEnvironmentTableUploads.load();
    stats.buffersKept = m_impl->totalBuffersKept.load();
    return stats;
}
prism::material::PlanCounts VulkanDevice::MaterialPlan() const
{
    std::lock_guard lock(m_impl->planCountsMutex);
    return m_impl->planCounts;
}
void VulkanDevice::BeginWork(uint32_t mode, int sample) { m_impl->beginWork(mode, sample); }
bool VulkanDevice::StreamsTextures() const { return m_impl->streaming.active; }
bool VulkanDevice::SettleResidency() { return m_impl->settleResidency(); }
void VulkanDevice::FullFeedback(bool full)
{
    std::lock_guard lock(m_impl->streaming.mutex);
    m_impl->streaming.fullFeedback = full;
    // A settle plans its view afresh: a hold left by an earlier settle that
    // a stop ended before its pass does not freeze it.
    if (full) m_impl->streaming.hold = false;
}
void VulkanDevice::KeepFeedback()
{
    std::lock_guard lock(m_impl->streaming.mutex);
    m_impl->streaming.keepFeedback = m_impl->streaming.active;
}
void VulkanDevice::HoldResidency(int sample)
{
    std::lock_guard lock(m_impl->streaming.mutex);
    m_impl->streaming.hold = m_impl->streaming.active;
    m_impl->streaming.holdSample = sample;
}

bool VulkanDevice::Unusable() const { return m_impl->unusable(nullptr); }

bool VulkanDevice::PrepareScene(SceneManager& scene, std::string* error) { return m_impl->ensureScene(scene, error); }
bool VulkanDevice::SetInstant(SceneManager& scene, std::shared_ptr<const prism::motion::Layer> const& layer, double time,
                              std::string* error)
{
    m_impl->allocations.setFailed(0);
    if (m_impl->setInstant(scene, layer, time, error)) return true;
    // A failed instant may have released the scene's structures and buffers:
    // the scene is prepared again, in full, only after an edit, and renders on
    // the CPU until then.
    if (!m_impl->hung.load()) m_impl->releaseMotion();  // a hung submission may still use them
    m_impl->geometryCurrent = false;
    m_impl->boundScene = nullptr;
    m_impl->boundState = 0;
    m_impl->failedScene = &scene;
    m_impl->failedError = m_impl->allocationFailure(
        error && !error->empty() ? *error : std::string("the scene could not be placed at its shutter time"));
    if (error) *error = m_impl->failedError;
    // A pass only logs the failure: a device that was asked for throws it.
    if (m_required)
        gpu::ThrowRenderFailure(std::string(LogPrefix()) + "cannot place the scene at its shutter time: " +
                                    m_impl->failedError, m_impl->failedError);
    return false;
}
bool VulkanDevice::PrepareLightAovs(std::string* error) { return m_impl->prepareLightAovs(error); }
bool VulkanDevice::ExpectLightAovs()
{
    if (m_impl->expectLightAovs.exchange(true) || m_impl->cancelled.load()) return true;
    std::shared_ptr<const gpu::MdlShaderCode> compiling;
    {
        std::lock_guard lock(m_impl->kernelCompilingMutex);
        compiling = m_impl->kernelCompiling;
    }
    if (compiling) m_impl->startAovSpirv(compiling);
    // A callable pipeline built before the hint (denoising turned on later).
    std::shared_ptr<const gpu::MdlShaderCode> callable;
    {
        std::lock_guard lock(m_impl->kernelCompilingMutex);
        callable = m_impl->callableBase;
    }
    if (callable) m_impl->warmLightAovs(callable);
    return false;
}
bool VulkanDevice::LightAovsPending() const { return m_impl->lightAovsPending(); }
void VulkanDevice::BeginCostProfile(uint32_t pixels)
{
    std::string error;
    if (!m_impl->beginCostProfile(pixels, &error) && !error.empty())
        std::cerr << "PrismRT Vulkan: cost profile not recorded: " << error << '\n';
}
void VulkanDevice::EndCostProfile(unsigned width, unsigned height)
{
    std::string error;
    if (!m_impl->endCostProfile(width, height, &error) && !error.empty())
        std::cerr << "PrismRT Vulkan: cost profile not written: " << error << '\n';
}
bool VulkanDevice::GuidesOnlyAovs() const
{
    // PRISM_GPU_GUIDES_ONLY=0 (diagnostics): always the four-entry layout.
    static const bool enabled = [] {
        const char* value = std::getenv("PRISM_GPU_GUIDES_ONLY");
        return !(value && std::string_view(value) == "0");
    }();
    return enabled;
}
GpuSceneData const& VulkanDevice::Data() const { return *m_impl->data; }
bool VulkanDevice::SetCausticAim(std::vector<float4> const& targets, std::string* error)
{
    return m_impl->setCausticAim(targets, error);
}
uint32_t VulkanDevice::MdlTextureCount() const { return m_impl->mdlTextureCount; }
void* VulkanDevice::RenderBuffer(int slot, size_t bytes) { return m_impl->renderBuffer(slot, bytes); }
static std::vector<VkBufferCopy> CopyRegions(std::vector<gpu::ByteRange> const& ranges)
{
    std::vector<VkBufferCopy> regions;
    for (auto const& range : ranges) regions.push_back({range.offset, range.offset, range.bytes});
    return regions;
}
bool VulkanDevice::DownloadRenderBuffer(int slot, std::vector<gpu::ByteRange> const& ranges, std::string* error)
{
    return m_impl->syncRenderBuffer(slot, CopyRegions(ranges), Impl::Sync::Download, error);
}
bool VulkanDevice::UploadRenderBuffer(int slot, std::vector<gpu::ByteRange> const& ranges, std::string* error)
{
    return m_impl->syncRenderBuffer(slot, CopyRegions(ranges), Impl::Sync::Upload, error);
}
bool VulkanDevice::ClearRenderBuffer(int slot, size_t bytes, std::string* error)
{
    RenderBuffer(slot, bytes);
    return m_impl->syncRenderBuffer(slot, {{0, 0, bytes}}, Impl::Sync::Clear, error);
}
uint64_t VulkanDevice::MaxBufferBytes() const { return m_impl->maxBufferBytes; }
bool VulkanDevice::PersistentThreads() const
{
    // Off unless PRISM_VULKAN_PERSISTENT_THREADS=1 (vulkan::PersistentThreadsSetting). Lavapipe loses
    // pixels from the counter loop (its images differed from run to run).
    return vulkan::PersistentThreadsSetting() == vulkan::Persistent::Always;
}

bool VulkanDevice::SampleBatches() const
{
    if (m_impl->rendersVolumes()) return false;
    return m_impl->kernelLayout() || (m_impl->callables && vulkan::CallableSampleBatchesSetting());
}

bool VulkanDevice::Dispatch(GpuFrame const& frame, uint32_t threads, double* gpuSeconds, std::string* error)
{
    return m_impl->dispatch(frame, threads, gpuSeconds, error, [this] { return StopsDispatch(); });
}
int VulkanDevice::ChunksInFlight() const
{
    // Scenes with volumes run each chunk at its submission, in ranges.
    if (m_impl->rendersVolumes()) return 1;
    // Two: one traced while the host reads the other back. Each more one
    // delays a stop (an abandoned pass waits for its submitted chunks).
    // PRISM_GPU_PASS_CHUNKS_IN_FLIGHT=1 (diagnostics): one at a time, as before.
    static const int chunks = [] {
        const char* value = std::getenv("PRISM_GPU_PASS_CHUNKS_IN_FLIGHT");
        return value && *value ? std::clamp(std::atoi(value), 1, int(Impl::kChunkQueryPairs)) : 2;
    }();
    return chunks;
}
bool VulkanDevice::BeginChunks(size_t entries, std::string* error)
{
    return m_impl->rendersVolumes() ? GpuRenderDevice::BeginChunks(entries, error)
                                    : m_impl->beginChunks(entries, error);
}
bool VulkanDevice::SubmitChunk(GpuFrame const& frame, uint32_t const* list, uint32_t count, size_t offset,
                               std::string* error)
{
    if (count == 0) return true;
    if (m_impl->rendersVolumes()) return GpuRenderDevice::SubmitChunk(frame, list, count, offset, error);
    // Host-coherent: written before the submission that copies it.
    std::memcpy(static_cast<uint32_t*>(m_impl->passList.mapped) + offset, list, size_t(count) * 4);
    return m_impl->submitChunk(frame, count, offset, error);
}
bool VulkanDevice::WaitChunk(double* gpuSeconds, std::string* error)
{
    return m_impl->rendersVolumes() ? GpuRenderDevice::WaitChunk(gpuSeconds, error)
                                    : m_impl->waitChunk(gpuSeconds, error);
}

vulkan::VulkanPreviewFilter* VulkanDevice::Impl::gpuPreviewFilter()
{
    std::lock_guard lock(previewFilterMutex);
    if (!previewFilterTried) {
        previewFilterTried = true;
        if (previewFilterUnavailable.empty()) {
            vulkan::PreviewFilterDevice host;
            host.physical = physical;
            host.device = device;
            host.queue = queue;
            host.queueFamily = queueFamily;
            host.queueMutex = &queueMutex;
            host.freeMemory = [this] {
                uint64_t free = UINT64_MAX;
                (void)freeDeviceMemory(&free);
                return free;
            };
            host.cardClock = cardClock;
            previewFilter = vulkan::VulkanPreviewFilter::Create(host, &previewFilterUnavailable);
        }
        if (!previewFilter)
            std::cerr << "PrismRT Vulkan: the preview is filtered on the host ("
                      << previewFilterUnavailable << ")\n";
    }
    return previewFilter.get();
}

bool VulkanDevice::Impl::beginCardPreview(PreviewRequest const& request, std::string* error)
{
    if (!sharesMemory) cardPreviewUnavailable = "the device does not share its memory";
    vulkan::VulkanPreviewFilter* filter = cardPreviewUnavailable.empty() ? gpuPreviewFilter() : nullptr;
    if (!filter && cardPreviewUnavailable.empty()) cardPreviewUnavailable = "the device has no preview filter";
    if (cardPreviewUnavailable.empty() && !cardPreview) {
        vulkan::CardPreviewDevice host;
        host.physical = physical;
        host.device = device;
        host.queue = queue;
        host.queueFamily = queueFamily;
        host.queueMutex = &queueMutex;
        host.cardClock = cardClock;
        host.wait = [this](VkFence fence) { return waitFence(fence, true); };
        host.fits = [this](uint64_t bytes) { return renderBufferFits(bytes); };
        host.unusable = [this] { return unusable(nullptr); };
        cardPreview = vulkan::VulkanCardPreview::Create(host, &cardPreviewUnavailable);
    }
    if (!cardPreviewUnavailable.empty()) {
        *error = cardPreviewUnavailable;
        return false;
    }
    if (!cardPreview->Reserve(request.previewWidth, request.previewHeight, request.width, request.height, *filter,
                              request.stopRequested, error))
        return false;
    const VkDeviceSize bytes = VkDeviceSize(request.previewWidth) * request.previewHeight * 16;
    if (cardOutput.size < bytes) {
        destroyBuffer(cardOutput);
        if (!createBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &cardOutput, false)) {
            cardPreview->Cancel();
            *error = "too little device memory is free";
            return false;
        }
    }
    (void)drainChunks(nullptr);
    if (unusable(error)) {
        cardPreview->Cancel();
        return false;
    }
    bindSlot(kSlotOutput, cardOutput);
    return true;
}

bool VulkanDevice::Impl::finishCardPreview(PreviewRequest const& request, std::string* error)
{
    vulkan::CardPreviewInput input;
    input.colour = cardOutput.address;
    input.hits = buffers[kSlotAccumulation].address;
    input.previewWidth = request.previewWidth;
    input.previewHeight = request.previewHeight;
    input.width = request.width;
    input.height = request.height;
    request.card->picture = cardPreview->Finish(input, *request.card, *gpuPreviewFilter(), error);
    if (request.card->picture) return true;
    // It failed once: the previews go through host memory from now on.
    cardPreviewUnavailable = *error;
    return false;
}

bool VulkanDevice::Impl::trimCardPreviews(std::chrono::milliseconds unused, bool* freed)
{
    if (!cardPreview || unusable(nullptr)) return true;
    const bool done = cardPreview->Trim(unused, freed);
    if (done) destroyBuffer(cardOutput);
    return done;
}

bool VulkanDevice::TrimPreviews(std::chrono::milliseconds unused)
{
    const std::unique_lock lock(m_renderMutex, std::try_to_lock);
    return lock && m_impl->trimCardPreviews(unused);
}

bool VulkanDevice::BeginCardPreview(PreviewRequest const& request, std::string* error)
{
    return m_impl->beginCardPreview(request, error);
}
bool VulkanDevice::FinishCardPreview(PreviewRequest const& request, std::string* error)
{
    return m_impl->finishCardPreview(request, error);
}
void VulkanDevice::EndCardPreview()
{
    m_impl->cardPreview->Cancel();
    // A submission that timed out may still use the set.
    if (!m_impl->hung.load()) m_impl->bindSlot(kSlotOutput, m_impl->buffers[kSlotOutput]);
}

bool VulkanDevice::FilterPreview(PreviewFilterRequest const& request)
{
    if (m_impl->hung.load()) return false;
    vulkan::VulkanPreviewFilter* filter = m_impl->gpuPreviewFilter();
    if (!filter) return false;
    std::string error;
    if (filter->Filter(request, &error)) {
        if (gpu::GpuVerbose())
            std::cerr << std::format("PrismRT Vulkan: preview filter {}x{}, GPU {:.2f} ms, images in {} memory\n",
                                     request.width, request.height, filter->LastGpuMilliseconds(),
                                     filter->LastCopied() ? "device" : "host");
        return true;
    }
    std::cerr << "PrismRT Vulkan: the preview filter failed (" << error << "); filtering on the host\n";
    return false;
}

std::shared_ptr<Denoiser> VulkanDevice::CreateDenoiser(std::string* error)
{
#if PRISM_HAS_VK_OIDN
    // A lost device denoises with OIDN's CPU device.
    if (!m_impl->lost.load())
        if (auto denoiser = m_impl->gpuDenoiser()) return denoiser;
#endif
    return GpuRenderDevice::CreateDenoiser(error);
}

bool VulkanDevice::DenoiseAccumulation(ImageRequest const& request, std::vector<int> const& samples)
{
#if PRISM_HAS_VK_OIDN
    // Under m_renderMutex (RenderImage): the accumulation stays in place.
    // False (RenderImage then denoises its host images on the CPU) without a
    // GPU denoiser, on a lost device, and when the GPU denoise fails.
    if (m_impl->lost.load()) return false;
    auto denoiser = m_impl->gpuDenoiser();
    if (!denoiser || denoiser->Failed()) return false;
    try {
        denoiser->DenoiseAccumulation(m_impl->buffers[kSlotAccumulation].address, samples, request.width,
                                      request.height, request.denoise, m_accumulationGuidesOnly, request.denoised);
    } catch (std::exception const& failure) {
        // The denoiser warned; a lost device is not used again.
        if (std::string_view(failure.what()).find("device lost") != std::string_view::npos) m_impl->markLost();
        return false;
    }
    if (request.denoiser) *request.denoiser = denoiser->Name();
    return true;
#else
    (void)request;
    (void)samples;
    return false;
#endif
}

} // namespace prism::device
