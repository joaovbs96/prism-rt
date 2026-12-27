#pragma once

// The approximate preview's filter on the Metal device
// (shaders/gpu/metal/preview_filter.hlsl): the host's colour and guides are
// copied to shared buffers, filtered in one command buffer and copied back,
// bit-identical to the session's FilterApproximatePreview. A preview kept on
// the device is filtered in place (metal_card_preview.h).
//
// Objective-C++ (built only with the Metal device).

#include "device/device.h"

#import <Metal/Metal.h>

#include <functional>
#include <memory>
#include <mutex>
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

// The buffers of a preview shader (the filter's and metal_card_preview.mm's),
// its parameters last.
inline constexpr uint32_t kPreviewShaderBuffers = 8;
inline constexpr size_t kMaxPreviewParams = 64;

struct PreviewBinding {
    id<MTLBuffer> buffer = nil;
    size_t offset = 0;
};

// The dispatches of a preview shader. The shader converter's kernels read each
// dispatch's descriptor heap and, after it, its parameters from one buffer.
class PreviewDispatches {
public:
    // Room for `dispatches`; throws when it cannot be had.
    void Reserve(PreviewFilterDevice const& device, uint32_t dispatches);
    // Sets the pipeline, for dispatches that read `read` and also write `written`.
    void Begin(PreviewFilterDevice const& device, id<MTLComputeCommandEncoder> encoder, NSArray<id<MTLBuffer>>* read,
               NSArray<id<MTLBuffer>>* written);
    // One thread per pixel.
    void Run(PreviewBinding const (&bindings)[kPreviewShaderBuffers - 1], void const* params, size_t paramBytes,
             size_t threads);

private:
    PreviewFilterDevice const* m_device = nullptr;
    id<MTLComputeCommandEncoder> m_encoder = nil;
    id<MTLBuffer> m_heaps = nil; // shared
    uint32_t m_next = 0;
};

// Commits the commands of a preview and waits for them; their GPU time,
// milliseconds. Throws when they fail.
double CompletePreviewCommands(PreviewFilterDevice const& device, id<MTLCommandBuffer> commands);

class MetalPreviewFilter {
public:
    explicit MetalPreviewFilter(PreviewFilterDevice device);
    ~MetalPreviewFilter();
    // False (with the reason) when the images do not fit the free memory or
    // the command buffer fails; *request.colour is then unchanged.
    bool Filter(PreviewFilterRequest const& request, std::string* error);
    // The GPU time of the last filter, milliseconds.
    double LastGpuMilliseconds() const;

    // Filters a colour that is on the device already, as part of the caller's
    // command buffer. The lock is held from Reserve until that has completed.
    std::unique_lock<std::mutex> Lock();
    // The images of `width` x `height`; throws when they do not fit.
    void Reserve(uint32_t width, uint32_t height, int passes);
    // Where the caller writes the guides (as PreviewFilterRequest::guides).
    id<MTLBuffer> Guides() const;
    void Encode(id<MTLComputeCommandEncoder> encoder, PreviewBinding colour, uint32_t width, uint32_t height,
                int passes);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// The filter's shader source.
bool PreviewFilterSource(std::string* source, std::string* error);

} // namespace prism::device::metal
