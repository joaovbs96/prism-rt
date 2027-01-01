#pragma once

// The mip levels that a GPU device loads of an image: a contiguous range from a
// finest level to the end of the chain, and never less than its tail, so every
// lookup has something to sample. texture_plan.h chooses the finest levels.

#include "core/internal_export.h"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace prism::device::gpu {

constexpr uint32_t kNoRequest = 0xffffffffu; // no level

struct StreamedImage {
    uint32_t width = 0, height = 0; // level 0
    uint32_t levels = 1;            // full chain
    uint32_t texelBytes = 4;        // as stored on the GPU
    uint32_t tailLevel = 0;         // finest level of the tail, which is always loaded
};

PRISM_INTERNAL_API uint64_t StreamedLevelBytes(StreamedImage const& image, uint32_t level);
// Bytes of levels [finest, levels).
PRISM_INTERNAL_API uint64_t StreamedBytes(StreamedImage const& image, uint32_t finest);
// GpuImage::info.w of an image whose finest level on the device is `finest`: that
// level's size, or 0 for the image's own. Two 16-bit numbers: a level below an
// image of up to 131071 texels a side, which is more than any device takes.
PRISM_INTERNAL_API uint32_t LoadedSize(uint32_t width, uint32_t height, uint32_t finest);
// The finest level whose larger side is at most `tailSize` (0 for small images).
PRISM_INTERNAL_API uint32_t TailLevel(uint32_t width, uint32_t height, uint32_t levels, uint32_t tailSize);

} // namespace prism::device::gpu
