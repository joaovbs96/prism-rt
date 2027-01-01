#include "texture_streaming.h"

#include <algorithm>
#include <cassert>

namespace prism::device::gpu {

uint64_t StreamedLevelBytes(StreamedImage const& image, uint32_t level)
{
    if (level >= image.levels) return 0;
    const uint64_t w = std::max<uint64_t>(1, image.width >> level);
    const uint64_t h = std::max<uint64_t>(1, image.height >> level);
    return w * h * image.texelBytes;
}

uint64_t StreamedBytes(StreamedImage const& image, uint32_t finest)
{
    uint64_t bytes = 0;
    for (uint32_t l = finest; l < image.levels; ++l) bytes += StreamedLevelBytes(image, l);
    return bytes;
}

uint32_t LoadedSize(uint32_t width, uint32_t height, uint32_t finest)
{
    if (finest == 0) return 0;
    assert(std::max(width, height) >> finest <= 0xffffu);
    return std::max(1u, width >> finest) | std::max(1u, height >> finest) << 16;
}

uint32_t TailLevel(uint32_t width, uint32_t height, uint32_t levels, uint32_t tailSize)
{
    uint32_t level = 0;
    while (level + 1 < levels && std::max(std::max(1u, width >> level), std::max(1u, height >> level)) > tailSize)
        ++level;
    return level;
}

} // namespace prism::device::gpu
