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
#include <new>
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

// Bytes of the kept preview per pixel: the filtered colour, and apart from it the depth and the hit.
constexpr size_t kKeptColour = 16, kKeptGeometry = 4 + 8;

struct Slot {
    CardPicture::Memory shared;
    id<MTLBuffer> picture = nil; // private: the view's colour and depth
    id<MTLBuffer> kept = nil;    // shared: the preview's own colour
    id<MTLBuffer> samples = nil; // shared: CardSamples
    std::atomic<bool> retired{false};
};

// Shared memory for the depth and the hits of previews of one view's size. It belongs to no slot: a
// reader may keep a preview's while the slots take the next ones. Any thread, Metal's own too, gives
// memory back, which touches nothing but this list.
class GeometryPool {
public:
    GeometryPool() { m_spare.reserve(kSpare); }
    // One of at least `bytes`, or null: the caller makes one then, and nothing waits.
    id<MTLBuffer> Take(size_t bytes, unsigned width, unsigned height)
    {
        std::lock_guard lock(m_mutex);
        if (width != m_width || height != m_height) m_spare.clear();
        m_width = width;
        m_height = height;
        std::erase_if(m_spare, [&](id<MTLBuffer> buffer) { return buffer.length < bytes; });
        if (m_spare.empty()) return nil;
        id<MTLBuffer> buffer = m_spare.back();
        m_spare.pop_back();
        return buffer;
    }
    void Return(id<MTLBuffer> buffer, unsigned width, unsigned height)
    {
        std::lock_guard lock(m_mutex);
        if (width == m_width && height == m_height && m_spare.size() < kSpare) m_spare.push_back(buffer);
    }
    // Memory that is still out is not kept either.
    void Empty()
    {
        std::lock_guard lock(m_mutex);
        m_spare.clear();
        m_width = m_height = 0;
    }

private:
    static constexpr size_t kSpare = 3;
    std::mutex m_mutex;
    std::vector<id<MTLBuffer>> m_spare;
    unsigned m_width = 0, m_height = 0;
};

// Goes back to the pool, or away when the pool has gone with its device.
struct GeometryBuffer {
    id<MTLBuffer> memory = nil;
    unsigned width = 0, height = 0; // the view's
    std::weak_ptr<GeometryPool> pool;
    ~GeometryBuffer()
    {
        if (auto const owner = memory ? pool.lock() : nullptr) owner->Return(memory, width, height);
    }
};

class KeptGeometry final : public CardGeometry {
public:
    KeptGeometry(std::unique_ptr<GeometryBuffer> buffer, unsigned width, unsigned height)
        : m_buffer(std::move(buffer)), m_width(width), m_height(height) {}

    std::shared_ptr<const CardPixels> Read() const override
    {
        std::lock_guard lock(m_mutex);
        if (!m_buffer) return m_pixels;
        try {
            const size_t count = size_t(m_width) * m_height;
            auto pixels = std::make_shared<CardPixels>();
            pixels->width = m_width;
            pixels->height = m_height;
            auto const* depth = static_cast<const float*>(m_buffer->memory.contents);
            auto const* hits = reinterpret_cast<const uint32_t*>(depth + count);
            pixels->depth.assign(depth, depth + count);
            pixels->hits.assign(hits, hits + 2 * count);
            m_pixels = std::move(pixels);
        } catch (std::bad_alloc const&) {
            return nullptr;
        }
        m_buffer.reset();
        return m_pixels;
    }

private:
    mutable std::mutex m_mutex;
    mutable std::unique_ptr<GeometryBuffer> m_buffer; // until it is copied
    mutable std::shared_ptr<const CardPixels> m_pixels;
    unsigned m_width, m_height;
};

class Picture final : public CardPicture {
public:
    Picture(std::shared_ptr<Slot> slot, std::shared_ptr<const KeptGeometry> geometry, unsigned width, unsigned height)
        : m_slot(std::move(slot)), m_geometry(std::move(geometry)), m_width(width), m_height(height)
    {
        std::memcpy(&m_samples, m_slot->samples.contents, sizeof(m_samples));
    }

    Memory const& SharedMemory() const override { return m_slot->shared; }
    CardSamples const& Samples() const override { return m_samples; }
    std::shared_ptr<const CardGeometry> Geometry() const override { return m_geometry; }
    bool ExportHandles(SharedHandle*, SharedHandle*, std::string* error) const override
    {
        *error = "a picture of the Metal device has no handles";
        return false;
    }
    void* MetalBuffer() const override { return (__bridge void*)m_slot->picture; }
    bool TakeSignal() override { return !m_slot->retired.load(); }
    void Retire() override { m_slot->retired.store(true); }
    std::shared_ptr<const CardPixels> Read(std::string* error) override
    {
        std::lock_guard lock(m_mutex);
        if (m_pixels) return m_pixels;
        auto const geometry = m_geometry->Read();
        if (!geometry) {
            if (error) *error = "no memory for the preview's pixels";
            return nullptr;
        }
        auto pixels = std::make_shared<CardPixels>(*geometry);
        auto const* colour = static_cast<const float*>(m_slot->kept.contents);
        pixels->colour.assign(colour, colour + 4 * size_t(m_width) * m_height);
        m_pixels = std::move(pixels);
        return m_pixels;
    }

private:
    std::shared_ptr<Slot> m_slot;
    std::shared_ptr<const KeptGeometry> m_geometry;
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
    std::shared_ptr<GeometryPool> geometry = std::make_shared<GeometryPool>();
    std::unique_ptr<GeometryBuffer> reservedGeometry;
    std::chrono::steady_clock::time_point lastPicture;
    double gpuMilliseconds = 0.0;

    id<MTLBuffer> newBuffer(size_t bytes, MTLResourceOptions options);
    std::unique_ptr<GeometryBuffer> takeGeometry(size_t bytes, unsigned width, unsigned height);
    void dropReservation();
    void finish(Slot& slot, id<MTLBuffer> geometry, CardPreviewInput const& input, CardPreview const& how,
                MetalPreviewFilter& filter);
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

std::unique_ptr<GeometryBuffer> MetalCardPreview::Impl::takeGeometry(size_t bytes, unsigned width, unsigned height)
{
    auto taken = std::make_unique<GeometryBuffer>();
    taken->width = width;
    taken->height = height;
    taken->pool = geometry;
    taken->memory = geometry->Take(bytes, width, height);
    if (!taken->memory) taken->memory = newBuffer(bytes, MTLResourceStorageModeShared);
    return taken;
}

void MetalCardPreview::Impl::dropReservation()
{
    reserved.reset();
    reservedGeometry.reset();
}

void MetalCardPreview::Impl::finish(Slot& slot, id<MTLBuffer> geometry, CardPreviewInput const& input,
                                    CardPreview const& how, MetalPreviewFilter& filter)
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
            {input.colour, 0}, {input.hits, 0}, {filter.Guides(), 0}, {slot.kept, 0}, {geometry, 0},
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
                         @[ filter.Guides(), slot.kept, geometry, slot.picture, slot.samples ]);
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
    i.dropReservation();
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
        const size_t pixels = size_t(previewWidth) * previewHeight, kept = pixels * kKeptColour;
        if (!i.reserved->kept || i.reserved->kept.length < kept) {
            i.reserved->kept = nil;
            i.reserved->kept = i.newBuffer(kept, MTLResourceStorageModeShared);
        }
        i.reservedGeometry = i.takeGeometry(pixels * kKeptGeometry, width, height);
        const auto lock = filter.Lock();
        filter.Reserve(previewWidth, previewHeight, filterPasses);
        return true;
    } catch (std::exception const& e) {
        *error = e.what();
    }
    // Memory is short: what no picture uses goes back.
    i.dropReservation();
    i.geometry->Empty();
    std::erase_if(i.slots, [](std::shared_ptr<Slot> const& slot) { return slot.use_count() == 1; });
    return false;
}

std::shared_ptr<CardPicture> MetalCardPreview::Finish(CardPreviewInput const& input, CardPreview const& how,
                                                      MetalPreviewFilter& filter, std::string* error)
{
    const std::shared_ptr<Slot> slot = std::exchange(m_impl->reserved, nullptr);
    std::unique_ptr<GeometryBuffer> kept = std::move(m_impl->reservedGeometry);
    if (!slot) {
        *error = "no memory was reserved for the picture";
        return nullptr;
    }
    const auto lock = filter.Lock();
    try {
        // Another preview's filter may have failed to grow the images since Reserve.
        filter.Reserve(input.previewWidth, input.previewHeight, how.filterPasses);
        m_impl->finish(*slot, kept->memory, input, how, filter);
    } catch (std::exception const& e) {
        *error = e.what();
        return nullptr;
    }
    m_impl->lastPicture = std::chrono::steady_clock::now();
    return std::make_shared<Picture>(
        slot, std::make_shared<const KeptGeometry>(std::move(kept), input.previewWidth, input.previewHeight),
        input.previewWidth, input.previewHeight);
}

void MetalCardPreview::Free()
{
    m_impl->dropReservation();
    m_impl->geometry->Empty();
    m_impl->slots.clear();
}

bool MetalCardPreview::Trim(std::chrono::milliseconds unused)
{
    Impl& i = *m_impl;
    if (i.slots.empty()) return true;
    if (std::chrono::steady_clock::now() - i.lastPicture < unused) return false;
    // A picture that another thread still reads or copies keeps its slot.
    i.dropReservation();
    i.geometry->Empty();
    std::erase_if(i.slots, [](std::shared_ptr<Slot> const& slot) { return slot.use_count() == 1; });
    return i.slots.empty();
}

double MetalCardPreview::LastGpuMilliseconds() const { return m_impl->gpuMilliseconds; }

} // namespace prism::device::metal
