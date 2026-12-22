#include "selftest/system_info.h"

#ifdef PRISM_HAS_VULKAN
#include "core/delay_load.h"
#include "device/vulkan/vulkan_api.h"

#include <cstdio>
#include <cstring>
#endif

namespace prism::selftest {

namespace {

Section note(std::string text) { return {"Vulkan", {{"note", std::move(text)}}}; }

#ifdef PRISM_HAS_VULKAN

std::string version(uint32_t v)
{
    return std::to_string(VK_API_VERSION_MAJOR(v)) + "." + std::to_string(VK_API_VERSION_MINOR(v)) + "." +
           std::to_string(VK_API_VERSION_PATCH(v));
}

std::string hex(uint32_t v)
{
    char text[16];
    std::snprintf(text, sizeof text, "0x%04x", v);
    return text;
}

std::string vendorName(uint32_t id)
{
    switch (id) {
    case 0x10de: return "NVIDIA";
    case 0x1002: return "AMD";
    case 0x8086: return "Intel";
    case 0x106b: return "Apple";
    case 0x13b5: return "Arm";
    case 0x5143: return "Qualcomm";
    case 0x10005: return "Mesa (software)";
    }
    return "unknown";
}

void describe(VkPhysicalDevice device, Section& section)
{
    auto add = [&](std::string key, std::string value) { section.entries.push_back({std::move(key), std::move(value)}); };
    auto count = [&](std::string key, uint64_t value) { add(std::move(key), std::to_string(value)); };

    // The structures below need a Vulkan 1.1 device.
    VkPhysicalDeviceProperties basic{};
    vkGetPhysicalDeviceProperties(device, &basic);
    if (basic.apiVersion < VK_API_VERSION_1_1) {
        add("name", basic.deviceName);
        add("vendor", vendorName(basic.vendorID) + " (" + hex(basic.vendorID) + ")");
        add("api version", version(basic.apiVersion));
        return;
    }

    uint32_t extensionCount = 0;
    vkEnumerateDeviceExtensionProperties(device, nullptr, &extensionCount, nullptr);
    std::vector<VkExtensionProperties> extensions(extensionCount);
    vkEnumerateDeviceExtensionProperties(device, nullptr, &extensionCount, extensions.data());
    auto has = [&](char const* name) {
        for (auto const& extension : extensions)
            if (std::strcmp(extension.extensionName, name) == 0) return true;
        return false;
    };

    VkPhysicalDeviceAccelerationStructurePropertiesKHR acceleration{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceMaintenance3Properties maintenance{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES};
    VkPhysicalDeviceDescriptorIndexingProperties indexing{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties.pNext = &driver;
    driver.pNext = &maintenance;
    maintenance.pNext = &indexing;
    if (has(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME)) indexing.pNext = &acceleration;
    vkGetPhysicalDeviceProperties2(device, &properties);
    VkPhysicalDeviceProperties const& p = properties.properties;
    VkPhysicalDeviceLimits const& l = p.limits;

    add("name", p.deviceName);
    add("vendor", vendorName(p.vendorID) + " (" + hex(p.vendorID) + ", device " + hex(p.deviceID) + ")");
    add("type", p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? "discrete"
                : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? "integrated"
                : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU            ? "software"
                                                                         : "other");
    add("api version", version(p.apiVersion));
    add("driver", std::string(driver.driverName) + " " + driver.driverInfo);
    // NVIDIA packs its version 10.8.8.6 bits; the others are given as they come.
    if (p.vendorID == 0x10de)
        add("driver version", std::to_string(p.driverVersion >> 22) + "." +
                                  std::to_string((p.driverVersion >> 14) & 0xff) + "." +
                                  std::to_string((p.driverVersion >> 6) & 0xff));
    else
        add("driver version", version(p.driverVersion) + " (" + std::to_string(p.driverVersion) + ")");

    VkPhysicalDeviceMemoryProperties heaps{};
    vkGetPhysicalDeviceMemoryProperties(device, &heaps);
    uint64_t local = 0;
    for (uint32_t h = 0; h < heaps.memoryHeapCount; ++h)
        if ((heaps.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && heaps.memoryHeaps[h].size > local)
            local = heaps.memoryHeaps[h].size;
    add("device memory", std::to_string(local >> 20) + " MiB");

    for (char const* name : {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
                             VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
                             VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME, VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME,
                             "VK_NV_ray_tracing_invocation_reorder", "VK_KHR_cooperative_matrix"})
        add(name, has(name) ? "yes" : "no");

    count("maxStorageBufferRange", l.maxStorageBufferRange);
    count("maxMemoryAllocationSize", maintenance.maxMemoryAllocationSize);
    count("maxMemoryAllocationCount", l.maxMemoryAllocationCount);
    count("maxPerStageDescriptorSampledImages", l.maxPerStageDescriptorSampledImages);
    count("maxDescriptorSetSampledImages", l.maxDescriptorSetSampledImages);
    count("maxPerStageResources", l.maxPerStageResources);
    count("maxPerStageDescriptorUpdateAfterBindSampledImages",
          indexing.maxPerStageDescriptorUpdateAfterBindSampledImages);
    count("maxDescriptorSetUpdateAfterBindSampledImages", indexing.maxDescriptorSetUpdateAfterBindSampledImages);
    count("maxPerStageUpdateAfterBindResources", indexing.maxPerStageUpdateAfterBindResources);
    count("maxPerStageDescriptorStorageBuffers", l.maxPerStageDescriptorStorageBuffers);
    count("maxPushConstantsSize", l.maxPushConstantsSize);
    count("maxComputeWorkGroupInvocations", l.maxComputeWorkGroupInvocations);
    count("maxComputeSharedMemorySize", l.maxComputeSharedMemorySize);
    add("timestampPeriod", std::to_string(l.timestampPeriod));
    if (indexing.pNext) {
        count("maxInstanceCount", acceleration.maxInstanceCount);
        count("maxPrimitiveCount", acceleration.maxPrimitiveCount);
        count("maxGeometryCount", acceleration.maxGeometryCount);
    }

    VkPhysicalDeviceVulkan12Features features12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    features.pNext = &features12;
    vkGetPhysicalDeviceFeatures2(device, &features);
    auto feature = [&](char const* key, VkBool32 value) { add(key, value ? "yes" : "no"); };
    feature("samplerAnisotropy", features.features.samplerAnisotropy);
    feature("shaderFloat64", features.features.shaderFloat64);
    feature("shaderInt64", features.features.shaderInt64);
    feature("bufferDeviceAddress", features12.bufferDeviceAddress);
    feature("descriptorIndexing", features12.descriptorIndexing);
    feature("runtimeDescriptorArray", features12.runtimeDescriptorArray);
    feature("descriptorBindingPartiallyBound", features12.descriptorBindingPartiallyBound);
    feature("descriptorBindingVariableDescriptorCount", features12.descriptorBindingVariableDescriptorCount);
    feature("descriptorBindingSampledImageUpdateAfterBind", features12.descriptorBindingSampledImageUpdateAfterBind);
    feature("shaderSampledImageArrayNonUniformIndexing", features12.shaderSampledImageArrayNonUniformIndexing);
}

#endif

} // namespace

std::vector<Section> VulkanSections(bool disabled)
{
#ifdef PRISM_HAS_VULKAN
    if (disabled) return {note("disabled by PRISM_DISABLE_VULKAN")};
#ifdef PRISM_DELAY_LOAD
    if (!delay_load::Load("vulkan-1.dll")) return {note("no Vulkan loader (vulkan-1.dll) on this system")};
#endif
#ifdef PRISM_VULKAN_RUNTIME_LOADER
    if (std::string reason; !prism::vulkan::LoadVulkanLoader(&reason)) return {note(reason)};
#endif
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.pApplicationName = "PrismRT self-test";
    application.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
    // Portability drivers (MoltenVK, KosmicKrisp) enumerate only on request.
    char const* const portability = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
    VkInstance instance = VK_NULL_HANDLE;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = &portability;
    info.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    VkResult result = vkCreateInstance(&info, nullptr, &instance);
    if (result == VK_ERROR_EXTENSION_NOT_PRESENT) {
        info.enabledExtensionCount = 0;
        info.flags = 0;
        result = vkCreateInstance(&info, nullptr, &instance);
    }
    if (result != VK_SUCCESS) return {note("no Vulkan instance (VkResult " + std::to_string(result) + ")")};
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());
    std::vector<Section> sections;
    for (uint32_t i = 0; i < count; ++i) {
        Section section{"Vulkan device " + std::to_string(i), {}};
        describe(devices[i], section);
        sections.push_back(std::move(section));
    }
    vkDestroyInstance(instance, nullptr);
    if (sections.empty()) sections.push_back(note("no Vulkan device"));
    return sections;
#else
    (void)disabled;
    return {note("the Vulkan device is not part of this build")};
#endif
}

} // namespace prism::selftest
