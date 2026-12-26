#pragma once

// The approximate preview's filter on the Metal device
// (shaders/gpu/metal/preview_filter.hlsl): the host's colour and guides are
// copied to shared buffers, filtered in one command buffer and copied back,
// bit-identical to the session's FilterApproximatePreview.
//
// Objective-C++ (built only with the Metal device).

#include "device/device.h"

#import <Metal/Metal.h>

#include <functional>
#include <memory>
#include <string>

namespace prism::device::metal {

// What the filter uses of the render device.
struct PreviewFilterDevice {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    // The filter's pipeline, and whether the SPIRV-Cross path compiled it
    // (each buffer bound at its index, not a descriptor heap).
    id<MTLComputePipelineState> pipeline = nil;
    bool spirvCross = true;
    std::function<uint64_t()> freeMemory;                          // for new allocations, bytes
    std::function<std::string(id<MTLCommandBuffer>)> commandError; // of one that did not complete
};

class MetalPreviewFilter {
public:
    explicit MetalPreviewFilter(PreviewFilterDevice device);
    ~MetalPreviewFilter();
    // False (with the reason) when the images do not fit the free memory or
    // the command buffer fails; *request.colour is then unchanged.
    bool Filter(PreviewFilterRequest const& request, std::string* error);
    // The GPU time of the last filter, milliseconds.
    double LastGpuMilliseconds() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// The buffers the filter's shader binds, its parameters last.
inline constexpr uint32_t kPreviewFilterBuffers = 8;

// The filter's shader source.
bool PreviewFilterSource(std::string* source, std::string* error);

} // namespace prism::device::metal
