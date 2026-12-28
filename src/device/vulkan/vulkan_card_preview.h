#pragma once

// Approximate previews that stay on a Vulkan device (device/card_picture.h): the traced colour
// and hits are filtered and finished there (shaders/gpu/preview_present.hlsl, after the Vulkan
// file of that name), into memory that OpenGL or another Vulkan device imports. Windows and Linux.

#include "device/card_picture.h"
#include "vulkan_preview_filter.h"

#include <chrono>
#include <functional>
#include <memory>
#include <string>

namespace prism::device::vulkan {

// The device extensions the shared memory needs; the device enables them when it offers both.
#if defined(_WIN32)
constexpr const char* kCardPreviewExtensions[] = {"VK_KHR_external_memory_win32", "VK_KHR_external_semaphore_win32"};
#else
constexpr const char* kCardPreviewExtensions[] = {"VK_KHR_external_memory_fd", "VK_KHR_external_semaphore_fd"};
#endif

// The shader's source, for its key in the shader pack too; empty where no picture is shared.
bool CardPreviewSource(std::string* source, std::string* error);

struct CardPreviewDevice : PreviewFilterDevice {
    // Waits for a fence for at most the device's limit, and notes a lost or hung device.
    std::function<VkResult(VkFence)> wait;
    // Whether so many more bytes of device memory may be taken.
    std::function<bool(uint64_t)> fits;
    // Whether the device is lost or hung.
    std::function<bool()> unusable;
};

// What the device traced for one preview, top row first.
struct CardPreviewInput {
    VkDeviceAddress colour = 0, hits = 0;
    unsigned previewWidth = 0, previewHeight = 0; // of the traced picture
    unsigned width = 0, height = 0;               // of the view
};

class VulkanCardPreview : public std::enable_shared_from_this<VulkanCardPreview> {
public:
    // Null with the reason when the device cannot share its memory.
    static std::shared_ptr<VulkanCardPreview> Create(CardPreviewDevice const& device, std::string* error);
    ~VulkanCardPreview();

    // Takes memory for the next picture and its filter. False with the reason: none is free (after
    // a moment, which `stop` ends), or none fits.
    bool Reserve(unsigned previewWidth, unsigned previewHeight, unsigned width, unsigned height,
                 VulkanPreviewFilter& filter, std::function<bool()> const& stop, std::string* error);
    // Filters and finishes the preview in the reserved memory and waits for it; the picture, or
    // null with the reason. No other submission writes `input`.
    std::shared_ptr<CardPicture> Finish(CardPreviewInput const& input, CardPreview const& how,
                                        VulkanPreviewFilter& filter, std::string* error);
    // Drops what Reserve took, when no picture came of it.
    void Cancel();
    // Gives back the memory that no picture uses, unless a picture was made within `unused`; true
    // when none is left. `freed`: whether some was.
    bool Trim(std::chrono::milliseconds unused, bool* freed = nullptr);
    // Ends all work: pictures still held give no pixels but their hits and depth.
    void Close();
    // The device goes (idle, or `hung`: its objects are left). Closes too.
    void Shutdown(bool hung);

    struct Impl;

private:
    explicit VulkanCardPreview(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

} // namespace prism::device::vulkan
