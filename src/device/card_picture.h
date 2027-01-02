#pragma once

// A preview that stays on the graphics card (PreviewRequest::card): its finished picture lies in
// memory that the host's graphics API imports, so showing it copies nothing through host memory.

#include "shared_handle.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace prism::device {

// The preview's own size, rows bottom-up, as the session's previews.
struct CardPixels {
    unsigned width = 0, height = 0;
    std::vector<float> colour;    // the filtered RGBA, in the working space
    std::vector<float> depth;     // NDC z in [0, 1], 1 on a miss
    std::vector<uint32_t> hits;   // placement and primitive of the pixel-centre hit; ~0u twice on a miss
};

// A preview's hits and depth, without its colour. The device chooses where it keeps them; whoever
// holds this holds neither the picture nor its memory.
class CardGeometry {
public:
    virtual ~CardGeometry() = default;
    // In host memory, copied at the first call at the latest: the same pixels each time, also after
    // the picture and the device are gone. Any thread. Null only when no host memory was left.
    virtual std::shared_ptr<const CardPixels> Read() const = 0;
};

// A grid of pixels of a finished picture, which its copies are checked against.
struct CardSamples {
    static constexpr unsigned kSide = 16;
    // Where the sample `i` of an axis lies among `size` pixels.
    static constexpr unsigned Place(unsigned i, unsigned size) { return unsigned(uint64_t(2 * i + 1) * size / (2 * kSide)); }
    std::array<float, 4 * kSide * kSide> colour{};
    std::array<float, kSide * kSide> depth{};
};

class CardPicture {
public:
    virtual ~CardPicture() = default;

    // The shared memory: RGBA32F at `colourOffset`, then R32F at `depthOffset`, both of the
    // view's size, rows bottom-up without padding, in the output space.
    struct Memory {
        uint64_t id = 0;      // of the memory, unique in the process: pictures take turns in it
        uint64_t allocationBytes = 0;
        uint64_t bytes = 0;
        uint64_t colourOffset = 0, depthOffset = 0;
        bool dedicated = false;
        unsigned width = 0, height = 0;
        uint8_t deviceId[16] = {}, driverId[16] = {};
        // Expires when the device gives the memory back: the importer lets go of its side then.
        std::weak_ptr<const void> alive;
    };
    virtual Memory const& SharedMemory() const = 0;
    // As the device itself reads them back; Metal finishes them apart from the memory.
    virtual CardSamples const& Samples() const = 0;
    // The preview's hits and depth, which take no read of the card. Null when the device does not
    // give them.
    virtual std::shared_ptr<const CardGeometry> Geometry() const { return nullptr; }
    // New handles of the memory and of the semaphore signalled with each picture in it.
    virtual bool ExportHandles(SharedHandle* memory, SharedHandle* semaphore, std::string* error) const = 0;
    // Metal: the memory itself, an MTLBuffer that lives as long as the picture, without a semaphore.
    virtual void* MetalBuffer() const { return nullptr; }
    // True for one caller (Metal: every caller), who then waits for the semaphore in its graphics
    // API. The signal has been given: PrismRT offers a picture only after its own fence passed.
    virtual bool TakeSignal() = 0;
    // The importer failed after TakeSignal, or lets go before its copy is done: the memory is not
    // written again.
    virtual void Retire() = 0;
    // The preview in host memory, copied from the card at the first call. Null when the card
    // cannot give it, or not within a fraction of a second: a later call may then get it.
    virtual std::shared_ptr<const CardPixels> Read(std::string* error) = 0;
};

// How a preview kept on the card is finished. PreviewRequest::card points to one.
struct CardPreview {
    // depth = bias + dot(p, z) / dot(p, w) of a world position p (homogeneous), as the depth AOV.
    float depthZ[4] = {}, depthW[4] = {};
    float depthBias = 0.0f;
    // Working space to output space, row-major.
    bool transform = false;
    float matrix[9] = {};
    int filterPasses = 0;
    // The finished picture; null with `refused` when the device made none and the caller asks
    // again without a card preview.
    std::shared_ptr<CardPicture> picture;
    bool refused = false;
    std::string reason;
};

} // namespace prism::device
