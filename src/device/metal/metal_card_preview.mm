// Approximate previews that stay on the Metal device (metal_card_preview.h).

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "metal_card_preview.h"

#include "device/gpu/acceleration_budget.h"
#include "device/gpu/shader_sources.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace prism::device::metal {

namespace {

// Pictures in turn: one is written while the newest waits for its host and the one before is
// still copied by it.
constexpr size_t kSlots = 3;
// Of large views fewer: a preview that finds none free goes through host memory.
constexpr size_t kLargeSlots = 2, kLargePixels = size_t(2560) * 1440;

// PresentParams of shaders/gpu/metal/preview_present.hlsl.
struct PresentParams {
    uint32_t width = 0, height = 0, previewWidth = 0, previewHeight = 0, mode = 0, rowThreads = 0;
    float values[10] = {};
};
static_assert(sizeof(PresentParams) == 64 && sizeof(PresentParams) <= kMaxPreviewParams);
enum PresentMode : uint32_t { kGather = 0, kFinish = 1, kFinishTransform = 3, kSamples = 4 };

// Bytes of the kept preview per pixel: the filtered colour, the depth, the hit.
constexpr size_t kKeptBytes = 16 + 4 + 8;

struct Slot {
    CardPicture::Memory shared;
    id<MTLBuffer> picture = nil; // private: the view's colour and depth
    id<MTLBuffer> kept = nil;    // shared: the preview itself
    id<MTLBuffer> samples = nil; // shared: CardSamples
    std::atomic<bool> retired{false};
};

class Picture final : public CardPicture {
public:
    Picture(std::shared_ptr<Slot> slot, unsigned width, unsigned height)
        : m_slot(std::move(slot)), m_width(width), m_height(height)
    {
        std::memcpy(&m_samples, m_slot->samples.contents, sizeof(m_samples));
    }

    Memory const& SharedMemory() const override { return m_slot->shared; }
    CardSamples const& Samples() const override { return m_samples; }
    bool ExportHandles(SharedHandle*, SharedHandle*, std::string* error) const override
    {
        *error = "a picture of the Metal device has no handles";
        return false;
    }
    void* MetalBuffer() const override { return (__bridge void*)m_slot->picture; }
    bool TakeSignal() override { return !m_slot->retired.load(); }
    void Retire() override { m_slot->retired.store(true); }
    std::shared_ptr<const CardPixels> Read(std::string*) override
    {
        std::lock_guard lock(m_mutex);
        if (m_pixels) return m_pixels;
        const size_t count = size_t(m_width) * m_height;
        auto pixels = std::make_shared<CardPixels>();
        pixels->width = m_width;
        pixels->height = m_height;
        auto const* data = static_cast<const float*>(m_slot->kept.contents);
        pixels->colour.assign(data, data + 4 * count);
        pixels->depth.assign(data + 4 * count, data + 5 * count);
        pixels->hits.resize(2 * count);
        std::memcpy(pixels->hits.data(), data + 5 * count, count * 8);
        m_pixels = std::move(pixels);
        return m_pixels;
    }

private:
    std::shared_ptr<Slot> m_slot;
    unsigned m_width, m_height;
    CardSamples m_samples;
    std::mutex m_mutex;
    std::shared_ptr<const CardPixels> m_pixels;
};

} // namespace

bool CardPreviewSource(std::string* source, std::string* error)
{
    std::string steps;
    if (!gpu::LoadShaderSource("gpu/metal/preview_present.hlsl", source) ||
        !gpu::LoadShaderSource("gpu/preview_present.hlsl", &steps)) {
        *error = "the shader source of the previews kept on the card is missing";
        return false;
    }
    *source += "\n" + steps;
    return true;
}

struct MetalCardPreview::Impl {
    PreviewFilterDevice d;
    PreviewDispatches dispatches;
    std::vector<std::shared_ptr<Slot>> slots;
    std::shared_ptr<Slot> reserved;
    std::chrono::steady_clock::time_point lastPicture;
    double gpuMilliseconds = 0.0;

    id<MTLBuffer> newBuffer(size_t bytes, MTLResourceOptions options);
    void finish(Slot& slot, CardPreviewInput const& input, CardPreview const& how, MetalPreviewFilter& filter);
};

// Past the recommended working set Metal pages instead of failing: more than the free memory is refused.
id<MTLBuffer> MetalCardPreview::Impl::newBuffer(size_t bytes, MTLResourceOptions options)
{
    id<MTLBuffer> buffer = nil;
    if (bytes <= d.device.maxBufferLength && bytes <= d.freeMemory() && !gpu::SimulateAllocationFailure())
        buffer = [d.device newBufferWithLength:bytes options:options];
    if (!buffer) throw std::runtime_error(gpu::AllocationError("cannot allocate a preview kept on the card", bytes));
    return buffer;
}

void MetalCardPreview::Impl::finish(Slot& slot, CardPreviewInput const& input, CardPreview const& how,
                                    MetalPreviewFilter& filter)
{
    const uint32_t count = input.previewWidth * input.previewHeight;
    PresentParams params;
    params.width = input.width;
    params.height = input.height;
    params.previewWidth = input.previewWidth;
    params.previewHeight = input.previewHeight;
    dispatches.Reserve(d, 3);
    @autoreleasepool {
        id<MTLCommandBuffer> commands = [d.queue commandBuffer];
        // Dispatches of a serial encoder see the writes of those before.
        id<MTLComputeCommandEncoder> encoder = [commands computeCommandEncoder];
        const PreviewBinding bindings[kPreviewShaderBuffers - 1] = {
            {input.colour, 0}, {input.hits, 0}, {filter.Guides(), 0}, {slot.kept, 0}, {slot.kept, size_t(count) * 16},
            {slot.picture, slot.shared.colourOffset}, {slot.picture, slot.shared.depthOffset}};
        PreviewBinding samples[kPreviewShaderBuffers - 1];
        std::ranges::copy(bindings, samples);
        samples[5] = {slot.samples, offsetof(CardSamples, colour)};
        samples[6] = {slot.samples, offsetof(CardSamples, depth)};
        auto run = [&](PreviewBinding const (&buffers)[kPreviewShaderBuffers - 1], uint32_t threads) {
            params.rowThreads = threads;
            dispatches.Run(buffers, &params, sizeof(params), threads);
        };
        dispatches.Begin(d, encoder, @[ input.colour, input.hits ],
                         @[ filter.Guides(), slot.kept, slot.picture, slot.samples ]);
        params.mode = kGather;
        std::copy_n(how.depthZ, 4, params.values);
        std::copy_n(how.depthW, 4, params.values + 4);
        params.values[8] = how.depthBias;
        run(bindings, count);
        filter.Encode(encoder, {slot.kept, 0}, input.previewWidth, input.previewHeight, how.filterPasses);
        [encoder setComputePipelineState:d.pipeline];
        params.mode = how.transform ? kFinishTransform : kFinish;
        std::copy_n(how.matrix, 9, params.values);
        run(bindings, input.width * input.height);
        params.mode |= kSamples;
        run(samples, CardSamples::kSide * CardSamples::kSide);
        [encoder endEncoding];
        gpuMilliseconds = CompletePreviewCommands(d, commands);
    }
}

MetalCardPreview::MetalCardPreview(PreviewFilterDevice device) : m_impl(std::make_unique<Impl>())
{
    m_impl->d = std::move(device);
}

MetalCardPreview::~MetalCardPreview() = default;

bool MetalCardPreview::Reserve(unsigned previewWidth, unsigned previewHeight, unsigned width, unsigned height,
                               int filterPasses, MetalPreviewFilter& filter, std::string* error)
{
    Impl& i = *m_impl;
    i.reserved.reset();
    // Only this list holds a slot whose picture is gone, and no host copies it any more.
    std::erase_if(i.slots, [&](std::shared_ptr<Slot> const& slot) {
        return slot->retired.load() ||
            (slot.use_count() == 1 && (slot->shared.width != width || slot->shared.height != height));
    });
    for (auto const& slot : i.slots)
        if (slot.use_count() == 1) i.reserved = slot;
    try {
        if (!i.reserved) {
            if (i.slots.size() >= (size_t(width) * height > kLargePixels ? kLargeSlots : kSlots)) {
                *error = "every picture is still in use";
                return false;
            }
            static std::atomic<uint64_t> ids{0};
            auto slot = std::make_shared<Slot>();
            CardPicture::Memory& shared = slot->shared;
            shared.id = ++ids;
            shared.width = width;
            shared.height = height;
            shared.depthOffset = uint64_t(width) * height * 16;
            shared.bytes = shared.allocationBytes = shared.depthOffset + uint64_t(width) * height * 4;
            const uint64_t registryId = i.d.device.registryID;
            std::memcpy(shared.deviceId, &registryId, sizeof(registryId));
            shared.alive = slot;
            slot->picture = i.newBuffer(shared.bytes, MTLResourceStorageModePrivate);
            slot->samples = i.newBuffer(sizeof(CardSamples), MTLResourceStorageModeShared);
            i.slots.push_back(slot);
            i.reserved = std::move(slot);
        }
        const size_t kept = size_t(previewWidth) * previewHeight * kKeptBytes;
        if (!i.reserved->kept || i.reserved->kept.length < kept) {
            i.reserved->kept = nil;
            i.reserved->kept = i.newBuffer(kept, MTLResourceStorageModeShared);
        }
        const auto lock = filter.Lock();
        filter.Reserve(previewWidth, previewHeight, filterPasses);
        return true;
    } catch (std::exception const& e) {
        *error = e.what();
    }
    // Memory is short: what no picture uses goes back.
    i.reserved.reset();
    std::erase_if(i.slots, [](std::shared_ptr<Slot> const& slot) { return slot.use_count() == 1; });
    return false;
}

std::shared_ptr<CardPicture> MetalCardPreview::Finish(CardPreviewInput const& input, CardPreview const& how,
                                                      MetalPreviewFilter& filter, std::string* error)
{
    const std::shared_ptr<Slot> slot = std::exchange(m_impl->reserved, nullptr);
    if (!slot) {
        *error = "no memory was reserved for the picture";
        return nullptr;
    }
    const auto lock = filter.Lock();
    try {
        // Another preview's filter may have failed to grow the images since Reserve.
        filter.Reserve(input.previewWidth, input.previewHeight, how.filterPasses);
        m_impl->finish(*slot, input, how, filter);
    } catch (std::exception const& e) {
        *error = e.what();
        return nullptr;
    }
    m_impl->lastPicture = std::chrono::steady_clock::now();
    return std::make_shared<Picture>(slot, input.previewWidth, input.previewHeight);
}

void MetalCardPreview::Free()
{
    m_impl->reserved.reset();
    m_impl->slots.clear();
}

bool MetalCardPreview::Trim(std::chrono::milliseconds unused)
{
    Impl& i = *m_impl;
    if (i.slots.empty()) return true;
    if (std::chrono::steady_clock::now() - i.lastPicture < unused) return false;
    // A picture that another thread still reads or copies keeps its slot.
    i.reserved.reset();
    std::erase_if(i.slots, [](std::shared_ptr<Slot> const& slot) { return slot.use_count() == 1; });
    return i.slots.empty();
}

double MetalCardPreview::LastGpuMilliseconds() const { return m_impl->gpuMilliseconds; }

} // namespace prism::device::metal
