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
static_assert(sizeof(FilterParams) == 16 && sizeof(FilterParams) <= kMaxPreviewParams);
enum FilterMode : uint32_t { kPrepare = 0, kFireflyScale = 1, kFireflyApply = 2, kVariance = 3, kPass = 4, kCombine = 5 };

// The shader's buffers: its bindings, or the entries of its descriptor heap.
enum FilterBuffer { kColour, kGuides, kPrepared, kDirect, kSource, kTarget, kScale, kParams, kBufferCount };
static_assert(kBufferCount == kPreviewShaderBuffers);

// From one dispatch's descriptor heap and parameters to the next's, bytes.
constexpr size_t kDispatchStride = 256;
#if PRISM_HAS_METAL_IRCONVERTER
static_assert(kPreviewShaderBuffers * sizeof(IRDescriptorTableEntry) + kMaxPreviewParams <= kDispatchStride);
#endif

// Copies an image between the host's memory and a shared buffer.
void Copy(void* to, void const* from, size_t bytes)
{
    constexpr size_t kPiece = size_t(1) << 20;
    tbb::parallel_for(size_t(0), (bytes + kPiece - 1) / kPiece, [&](size_t piece) {
        const size_t at = piece * kPiece;
        std::memcpy(static_cast<char*>(to) + at, static_cast<char const*>(from) + at, std::min(kPiece, bytes - at));
    });
}

uint32_t FilterDispatches(int passes) { return 5 + uint32_t(std::max(0, passes)); }

} // namespace

void PreviewDispatches::Reserve(PreviewFilterDevice const& device, uint32_t dispatches)
{
    if (device.spirvCross || (m_heaps && m_heaps.length >= dispatches * kDispatchStride)) return;
    m_heaps = [device.device newBufferWithLength:dispatches * kDispatchStride options:MTLResourceStorageModeShared];
    if (!m_heaps) throw std::runtime_error("cannot allocate the preview filter's descriptors");
}

void PreviewDispatches::Begin(PreviewFilterDevice const& device, id<MTLComputeCommandEncoder> encoder,
                              NSArray<id<MTLBuffer>>* read, NSArray<id<MTLBuffer>>* written)
{
    m_device = &device;
    m_encoder = encoder;
    m_next = 0;
    [encoder setComputePipelineState:device.pipeline];
    if (device.spirvCross) return;
    for (id<MTLBuffer> buffer in written)
        [encoder useResource:buffer usage:MTLResourceUsageRead | MTLResourceUsageWrite];
    for (id<MTLBuffer> buffer in read) [encoder useResource:buffer usage:MTLResourceUsageRead];
    [encoder useResource:m_heaps usage:MTLResourceUsageRead];
}

void PreviewDispatches::Run(PreviewBinding const (&bindings)[kPreviewShaderBuffers - 1], void const* params,
                            size_t paramBytes, size_t threads)
{
    constexpr uint32_t kLast = kPreviewShaderBuffers - 1;
    if (m_device->spirvCross) {
        for (NSUInteger i = 0; i < kLast; ++i)
            [m_encoder setBuffer:bindings[i].buffer offset:bindings[i].offset atIndex:i];
        [m_encoder setBytes:params length:paramBytes atIndex:kLast];
    }
#if PRISM_HAS_METAL_IRCONVERTER
    else {
        const size_t at = m_next++ * kDispatchStride;
        const size_t paramsAt = at + kPreviewShaderBuffers * sizeof(IRDescriptorTableEntry);
        auto* bytes = static_cast<char*>(m_heaps.contents);
        auto* heap = reinterpret_cast<IRDescriptorTableEntry*>(bytes + at);
        std::memcpy(bytes + paramsAt, params, paramBytes);
        for (uint32_t i = 0; i < kLast; ++i)
            IRDescriptorTableSetBuffer(&heap[i], bindings[i].buffer.gpuAddress + bindings[i].offset,
                                       bindings[i].buffer.length - bindings[i].offset);
        IRDescriptorTableSetBuffer(&heap[kLast], m_heaps.gpuAddress + paramsAt, paramBytes);
        [m_encoder setBuffer:m_heaps offset:at atIndex:kIRDescriptorHeapBindPoint];
    }
#endif
    [m_encoder dispatchThreads:MTLSizeMake(threads, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
}

double CompletePreviewCommands(PreviewFilterDevice const& device, id<MTLCommandBuffer> commands)
{
    [commands commit];
    [commands waitUntilCompleted];
    if (commands.status != MTLCommandBufferStatusCompleted)
        throw std::runtime_error("Metal command buffer failed: " + device.commandError(commands));
    // Metal gives these times on the timeline's clock, in seconds.
    if (frame_timeline::Enabled())
        frame_timeline::RecordCard(frame_timeline::Event::Filter, int64_t(commands.GPUStartTime * 1e9),
                                   int64_t((commands.GPUEndTime - commands.GPUStartTime) * 1e9), 0);
    return (commands.GPUEndTime - commands.GPUStartTime) * 1e3;
}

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
    PreviewDispatches dispatches;

    void reserve(size_t pixels);
    void encode(id<MTLComputeCommandEncoder> encoder, PreviewBinding image, uint32_t width, uint32_t height,
                int passes);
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

void MetalPreviewFilter::Impl::encode(id<MTLComputeCommandEncoder> encoder, PreviewBinding image, uint32_t width,
                                      uint32_t height, int passes)
{
    const size_t count = size_t(width) * height, bytes = count * 16;
    dispatches.Begin(d, encoder, @[ guides ], @[ image.buffer, work ]);
    auto run = [&](FilterMode mode, PreviewBinding direct, PreviewBinding source, PreviewBinding target, int32_t step) {
        const PreviewBinding bindings[kParams] = {image, {guides, 0}, {work, 2 * bytes}, direct, source, target,
                                                  {work, 4 * bytes}};
        const FilterParams params{width, height, mode, step};
        dispatches.Run(bindings, &params, sizeof(params), count);
    };
    const PreviewBinding first{work, 0}, second{work, bytes};
    run(kPrepare, first, first, second, 0);
    run(kFireflyScale, first, first, second, 0);
    run(kFireflyApply, first, first, second, 0);
    // The variance into the other image, then the passes back and forth.
    run(kVariance, first, first, second, 0);
    PreviewBinding from = second, to = first;
    for (int pass = 0; pass < passes; ++pass) {
        run(kPass, first, from, to, 1 << pass);
        std::swap(from, to);
    }
    run(kCombine, from, from, to, 0);
}

void MetalPreviewFilter::Impl::filter(PreviewFilterRequest const& request)
{
    const size_t count = size_t(request.width) * request.height, image = count * 16;
    reserve(count);
    dispatches.Reserve(d, FilterDispatches(request.passes));
    Copy(colour.contents, request.colour, image);
    Copy(guides.contents, request.guides, image);

    @autoreleasepool {
        id<MTLCommandBuffer> commands = [d.queue commandBuffer];
        // Dispatches of a serial encoder see the writes of those before.
        id<MTLComputeCommandEncoder> encoder = [commands computeCommandEncoder];
        encode(encoder, {colour, 0}, request.width, request.height, request.passes);
        [encoder endEncoding];
        gpuMilliseconds = CompletePreviewCommands(d, commands);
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

std::unique_lock<std::mutex> MetalPreviewFilter::Lock() { return std::unique_lock(m_impl->mutex); }

void MetalPreviewFilter::Reserve(uint32_t width, uint32_t height, int passes)
{
    m_impl->reserve(size_t(width) * height);
    m_impl->dispatches.Reserve(m_impl->d, FilterDispatches(passes));
}

id<MTLBuffer> MetalPreviewFilter::Guides() const { return m_impl->guides; }

void MetalPreviewFilter::Encode(id<MTLComputeCommandEncoder> encoder, PreviewBinding colour, uint32_t width,
                                uint32_t height, int passes)
{
    m_impl->encode(encoder, colour, width, height, passes);
}

} // namespace prism::device::metal
