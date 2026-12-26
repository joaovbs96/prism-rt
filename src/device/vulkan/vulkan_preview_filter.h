#pragma once

// The approximate preview's filter on a Vulkan device
// (shaders/gpu/vulkan/preview_filter.hlsl): the host's colour and guides are
// uploaded, filtered in one submission and read back, bit-identical to the
// session's FilterApproximatePreview.

#include "device/device.h"
#include "vulkan_api.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace prism::device::vulkan {

// What the filter uses of the render device. Submissions to `queue` hold
// *queueMutex.
struct PreviewFilterDevice {
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    std::mutex* queueMutex = nullptr;
    VkPipelineCache pipelineCache = VK_NULL_HANDLE;
    std::function<uint64_t()> freeMemory; // free device-local memory, bytes
};

class VulkanPreviewFilter {
public:
    // Null with the reason when the filter cannot run on the device.
    static std::unique_ptr<VulkanPreviewFilter> Create(PreviewFilterDevice const& device, std::string* error);
    ~VulkanPreviewFilter();
    // False (with the reason) when the submission fails; *request.colour is
    // then unchanged.
    bool Filter(PreviewFilterRequest const& request, std::string* error);
    // The GPU time of the last filter, milliseconds.
    double LastGpuMilliseconds() const;
    // Whether the last filter copied its images to the card's own memory.
    bool LastCopied() const;

    struct Impl;

private:
    explicit VulkanPreviewFilter(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

// The filter's shader source.
bool PreviewFilterSource(std::string* source, std::string* error);

} // namespace prism::device::vulkan
