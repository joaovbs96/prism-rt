#pragma once

// Previews that stay on the graphics card (prism:hydra:gpuPresentation) in a host that keeps its own
// Hydra tasks: what the render buffers of such a preview share, and what shows its colour.

#include "render_buffer.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace prism::device { class CardGeometry; }

namespace prism::hydra {

// One preview in all its outputs. It does not hold the picture, whose memory the next previews need.
struct CardPublication {
    struct Output {
        pxr::PrismRenderBuffer *buffer = nullptr; // may be gone later: only compared then
        pxr::PrismRenderBuffer::CardRole role = pxr::PrismRenderBuffer::CardRole::Colour;
        pxr::PrismRenderBuffer::CardValues values;
    };
    uint64_t serial = 0; // counts the previews from the card
    pxr::PrismRenderBuffer::Frame frame;
    // The hits and the depth; null when the device does not give them without a read.
    std::shared_ptr<const prism::device::CardGeometry> geometry;
    std::vector<Output> outputs;
    std::weak_ptr<StockOutput> colour; // the colour buffer's
    std::shared_ptr<CardPresentation> presentation;

    Output const *Of(pxr::PrismRenderBuffer const *buffer) const
    {
        for (Output const &output : outputs)
            if (output.buffer == buffer) return &output;
        return nullptr;
    }
};

// What a colour buffer's viewport shows, between the calls of a host's tasks. A pick or a selection
// resolves the depth before it maps: that ends the offer of the depth, not what is shown.
class ShownPreview final {
public:
    // The colour gave its texture of this preview, or (null) none. True when a reader was given the
    // preview before this one though a newer one was published: its pixels are other ones now.
    bool Show(std::shared_ptr<const CardPublication> publication)
    {
        std::lock_guard lock(_mutex);
        _depthOffered = publication != nullptr;
        if (publication == _shown) return false;
        _shown.swap(publication); // the last one goes after the lock
        return std::exchange(_readOld, false);
    }
    void DepthResolved()
    {
        std::lock_guard lock(_mutex);
        _depthOffered = false;
    }
    // Whether the depth of the shown preview is still to be had; once for each answer of the colour.
    bool TakeDepth()
    {
        std::lock_guard lock(_mutex);
        return std::exchange(_depthOffered, false);
    }
    std::shared_ptr<const CardPublication> Get() const
    {
        std::lock_guard lock(_mutex);
        return _shown;
    }
    void NoteOldRead()
    {
        std::lock_guard lock(_mutex);
        _readOld = true;
    }

private:
    mutable std::mutex _mutex;
    std::shared_ptr<const CardPublication> _shown;
    bool _depthOffered = false, _readOld = false;
};

// Answers GetResource for one colour buffer. Called on the thread that draws, but for the shown
// preview. The render thread holds no strong reference: the last one frees textures.
class StockOutput {
public:
    virtual ~StockOutput() = default;
    virtual pxr::VtValue Colour(pxr::PrismRenderBuffer const &buffer) = 0;
    virtual pxr::VtValue Depth(pxr::PrismRenderBuffer const &buffer) = 0;
    // Gives back the pictures that the card has finished copying. A large view has two: the render pass
    // calls it at each Execute, before the next preview may start, so on the thread that draws.
    virtual void Release() {}
    // The setting is still on.
    virtual bool Enabled() const = 0;
    ShownPreview shown;
};

} // namespace prism::hydra
