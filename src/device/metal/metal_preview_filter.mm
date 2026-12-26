// The approximate preview's filter on the Metal device (metal_preview_filter.h).

#import <Metal/Metal.h>

#ifndef PRISM_HAS_METAL_IRCONVERTER
#define PRISM_HAS_METAL_IRCONVERTER 0
#endif
#if PRISM_HAS_METAL_IRCONVERTER
#include <metal_irconverter_runtime/metal_irconverter_runtime.h>
#endif

#include "metal_preview_filter.h"

#include "core/frame_timeline.h"
#include "device/gpu/acceleration_budget.h"
#include "device/gpu/shader_sources.h"

#include <tbb/parallel_for.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace prism::device::metal {

namespace {

// Params of shaders/gpu/metal/preview_filter.hlsl.
struct FilterParams {
    uint32_t width = 0, height = 0, mode = 0;
    int32_t step = 0;
};
static_assert(sizeof(FilterParams) == 16);
enum FilterMode : uint32_t { kPrepare = 0, kFireflyScale = 1, kFireflyApply = 2, kVariance = 3, kPass = 4, kCombine = 5 };

// The shader's buffers: its bindings, or the entries of its descriptor heap.
enum FilterBuffer { kColour, kGuides, kPrepared, kDirect, kSource, kTarget, kScale, kParams, kBufferCount };
static_assert(kBufferCount == kPreviewFilterBuffers);

// Each dispatch of the shader converter's kernel has its descriptor heap and,
// after it, its parameters, this many bytes apart.
constexpr size_t kDispatchStride = 256;

// Copies an image between the host's memory and a shared buffer.
void Copy(void* to, void const* from, size_t bytes)
{
    constexpr size_t kPiece = size_t(1) << 20;
    tbb::parallel_for(size_t(0), (bytes + kPiece - 1) / kPiece, [&](size_t piece) {
        const size_t at = piece * kPiece;
        std::memcpy(static_cast<char*>(to) + at, static_cast<char const*>(from) + at, std::min(kPiece, bytes - at));
    });
}

} // namespace

bool PreviewFilterSource(std::string* source, std::string* error)
{
    std::string entry;
    if (!gpu::LoadShaderSource("gpu/approximate_filter.hlsl", source) ||
        !gpu::LoadShaderSource("gpu/metal/preview_filter.hlsl", &entry)) {
        *error = "the preview filter's shader source is missing";
        return false;
    }
    *source += "\n" + entry;
    return true;
}

struct MetalPreviewFilter::Impl {
    PreviewFilterDevice d;
    std::mutex mutex; // one filter at a time
    double gpuMilliseconds = 0.0;
    id<MTLBuffer> colour = nil; // shared: the input, then the filtered colour
    id<MTLBuffer> guides = nil; // shared
    id<MTLBuffer> work = nil;   // private: the filtered light, the pass's other image, the prepared guides, the factors
    id<MTLBuffer> heaps = nil;  // shared: the dispatches' descriptor heaps (shader converter)

    struct Binding {
        id<MTLBuffer> buffer = nil;
        size_t offset = 0;
    };

    void reserve(size_t pixels);
    void dispatch(id<MTLComputeCommandEncoder> encoder, uint32_t index, Binding const (&bindings)[kParams],
                  FilterParams const& params);
    void filter(PreviewFilterRequest const& request);
};

// Buffers for `pixels`, kept for smaller images. Past the recommended working
// set Metal pages instead of failing: images over the free memory are refused.
void MetalPreviewFilter::Impl::reserve(size_t pixels)
{
    const size_t image = pixels * 16, workBytes = pixels * (2 * 16 + 32 + 4);
    if (!colour || colour.length < image) {
        colour = guides = work = nil;
        if (workBytes > d.device.maxBufferLength || 2 * image + workBytes > d.freeMemory() ||
            gpu::SimulateAllocationFailure())
            throw std::runtime_error(gpu::AllocationError("cannot allocate the preview filter's images",
                                                          2 * image + workBytes));
        id<MTLBuffer> newColour = [d.device newBufferWithLength:image options:MTLResourceStorageModeShared];
        id<MTLBuffer> newGuides = [d.device newBufferWithLength:image options:MTLResourceStorageModeShared];
        id<MTLBuffer> newWork = [d.device newBufferWithLength:workBytes options:MTLResourceStorageModePrivate];
        if (!newColour || !newGuides || !newWork)
            throw std::runtime_error(gpu::AllocationError("cannot allocate the preview filter's images",
                                                          2 * image + workBytes));
        colour = newColour;
        guides = newGuides;
        work = newWork;
    }
}

void MetalPreviewFilter::Impl::dispatch(id<MTLComputeCommandEncoder> encoder, uint32_t index,
                                        Binding const (&bindings)[kParams], FilterParams const& params)
{
    if (d.spirvCross) {
        for (NSUInteger i = 0; i < kParams; ++i)
            [encoder setBuffer:bindings[i].buffer offset:bindings[i].offset atIndex:i];
        [encoder setBytes:&params length:sizeof(params) atIndex:kParams];
    }
#if PRISM_HAS_METAL_IRCONVERTER
    else {
        static_assert(kBufferCount * sizeof(IRDescriptorTableEntry) + sizeof(FilterParams) <= kDispatchStride);
        const size_t at = index * kDispatchStride, paramsAt = at + kBufferCount * sizeof(IRDescriptorTableEntry);
        auto* bytes = static_cast<char*>(heaps.contents);
        auto* heap = reinterpret_cast<IRDescriptorTableEntry*>(bytes + at);
        std::memcpy(bytes + paramsAt, &params, sizeof(params));
        for (int i = 0; i < kParams; ++i)
            IRDescriptorTableSetBuffer(&heap[i], bindings[i].buffer.gpuAddress + bindings[i].offset,
                                       bindings[i].buffer.length - bindings[i].offset);
        IRDescriptorTableSetBuffer(&heap[kParams], heaps.gpuAddress + paramsAt, sizeof(params));
        [encoder setBuffer:heaps offset:at atIndex:kIRDescriptorHeapBindPoint];
    }
#endif
    [encoder dispatchThreads:MTLSizeMake(NSUInteger(params.width) * params.height, 1, 1)
        threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
}

void MetalPreviewFilter::Impl::filter(PreviewFilterRequest const& request)
{
    const size_t count = size_t(request.width) * request.height, image = count * 16;
    const uint32_t dispatches = 5 + uint32_t(std::max(0, request.passes));
    reserve(count);
    if (!d.spirvCross && (!heaps || heaps.length < dispatches * kDispatchStride)) {
        heaps = [d.device newBufferWithLength:dispatches * kDispatchStride options:MTLResourceStorageModeShared];
        if (!heaps) throw std::runtime_error("cannot allocate the preview filter's descriptors");
    }
    Copy(colour.contents, request.colour, image);
    Copy(guides.contents, request.guides, image);

    @autoreleasepool {
        id<MTLCommandBuffer> commands = [d.queue commandBuffer];
        // Dispatches of a serial encoder see the writes of those before.
        id<MTLComputeCommandEncoder> encoder = [commands computeCommandEncoder];
        [encoder setComputePipelineState:d.pipeline];
        if (!d.spirvCross) {
            for (id<MTLBuffer> buffer in @[ colour, work ])
                [encoder useResource:buffer usage:MTLResourceUsageRead | MTLResourceUsageWrite];
            for (id<MTLBuffer> buffer in @[ guides, heaps ])
                [encoder useResource:buffer usage:MTLResourceUsageRead];
        }
        uint32_t index = 0;
        auto run = [&](FilterMode mode, Binding direct, Binding source, Binding target, int32_t step) {
            const Binding bindings[kParams] = {{colour, 0}, {guides, 0}, {work, 2 * image}, direct, source, target,
                                               {work, 4 * image}};
            dispatch(encoder, index++, bindings, {request.width, request.height, mode, step});
        };
        const Binding first{work, 0}, second{work, image};
        run(kPrepare, first, first, second, 0);
        run(kFireflyScale, first, first, second, 0);
        run(kFireflyApply, first, first, second, 0);
        // The variance into the other image, then the passes back and forth.
        run(kVariance, first, first, second, 0);
        Binding from = second, to = first;
        for (int pass = 0; pass < request.passes; ++pass) {
            run(kPass, first, from, to, 1 << pass);
            std::swap(from, to);
        }
        run(kCombine, from, from, to, 0);
        [encoder endEncoding];
        [commands commit];
        [commands waitUntilCompleted];
        if (commands.status != MTLCommandBufferStatusCompleted)
            throw std::runtime_error("Metal command buffer failed: " + d.commandError(commands));
        gpuMilliseconds = (commands.GPUEndTime - commands.GPUStartTime) * 1e3;
        // Metal gives these times on the timeline's clock, in seconds.
        if (frame_timeline::Enabled())
            frame_timeline::RecordCard(frame_timeline::Event::Filter, int64_t(commands.GPUStartTime * 1e9),
                                       int64_t((commands.GPUEndTime - commands.GPUStartTime) * 1e9), 0);
    }
    Copy(request.colour, colour.contents, image);
}

MetalPreviewFilter::MetalPreviewFilter(PreviewFilterDevice device) : m_impl(std::make_unique<Impl>())
{
    m_impl->d = std::move(device);
}

MetalPreviewFilter::~MetalPreviewFilter() = default;

bool MetalPreviewFilter::Filter(PreviewFilterRequest const& request, std::string* error)
{
    if (!request.colour || !request.guides || request.width == 0 || request.height == 0) {
        if (error) *error = "an empty image";
        return false;
    }
    std::lock_guard lock(m_impl->mutex);
    try {
        m_impl->filter(request);
        return true;
    } catch (std::exception const& e) {
        if (error) *error = e.what();
        return false;
    }
}

double MetalPreviewFilter::LastGpuMilliseconds() const { return m_impl->gpuMilliseconds; }

} // namespace prism::device::metal
