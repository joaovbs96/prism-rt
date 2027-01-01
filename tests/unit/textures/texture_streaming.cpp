// The sizes of an image's mip levels (src/device/gpu/texture_streaming.h) and
// the texture budget (texture_budget.h). No GPU needed.

#include "device/gpu/texture_budget.h"
#include "device/gpu/texture_streaming.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace prism::device::gpu;

namespace {

int failures = 0;

void check(bool condition, std::string const& what)
{
    if (condition) return;
    std::cerr << "FAILED: " << what << '\n';
    ++failures;
}

// A square RGBA8 image with the full chain and a 128-texel tail.
StreamedImage Square(uint32_t size)
{
    StreamedImage image;
    image.width = image.height = size;
    image.levels = 1;
    for (uint32_t s = size; s > 1; s /= 2) ++image.levels;
    image.texelBytes = 4;
    image.tailLevel = TailLevel(size, size, image.levels, 128);
    return image;
}

} // namespace

int main()
{
    // Tails and level sizes.
    check(TailLevel(4096, 4096, 13, 128) == 5, "tail of a 4K image");
    check(TailLevel(4096, 1024, 13, 128) == 5, "tail of a wide image (larger side)");
    check(TailLevel(100, 50, 7, 128) == 0, "small images are their own tail");
    const StreamedImage k1 = Square(1024); // levels 11, tail 3 (128)
    check(k1.levels == 11 && k1.tailLevel == 3, "1K image levels and tail");
    check(StreamedLevelBytes(k1, 0) == 1024ull * 1024 * 4 && StreamedLevelBytes(k1, 10) == 4, "level bytes");
    check(StreamedBytes(k1, 3) == StreamedBytes(k1, 4) + StreamedLevelBytes(k1, 3), "range bytes");
    check(LoadedSize(4096, 1024, 0) == 0 && LoadedSize(4096, 1024, 2) == (1024u | 256u << 16), "the loaded size");
    check(LoadedSize(4096, 2, 3) == (512u | 1u << 16), "a loaded side is at least 1");
    check(LoadedSize(65536, 131071, 1) == (32768u | 65535u << 16), "the largest sides");

    // Scene buffers share the device-local budget with the textures: they go
    // there only when the remaining texture budget still fits after them.
    {
        constexpr uint64_t MiB = 1ull << 20;
        check(SceneBuffersFit(10000 * MiB, 5000 * MiB, 0, 1500 * MiB, 1500 * MiB), "buffers that leave the texture budget");
        check(!SceneBuffersFit(10000 * MiB, 5000 * MiB, 0, 3000 * MiB, 2500 * MiB), "buffers that would squeeze textures");
        check(SceneBuffersFit(10000 * MiB, 5000 * MiB, 4000 * MiB, 4000 * MiB, 4000 * MiB),
              "resident textures count in the usage, not twice");
        check(SceneBuffersFit(1000 * MiB, 512 * MiB, 0, 400 * MiB, 0), "an explicit texture budget reserves only itself");
        check(!SceneBuffersFit(1000 * MiB, 512 * MiB, 0, 400 * MiB, 100 * MiB), "the structures count too");
        check(RemainingTextureBudget(512 * MiB, 200 * MiB) == 312 * MiB && RemainingTextureBudget(512 * MiB, 600 * MiB) == 0,
              "the texture budget less what is resident");
    }

    // The device's largest texture side bounds every image, environments too,
    // on top of the memory budget's halvings.
    {
        const std::vector<ImageFootprint> images = {{32768, 16384, 4, 4, true}, {20000, 16, 4, 1, false},
                                                    {16384, 16384, 4, 1, false}, {8192, 4096, 4, 1, false}};
        std::vector<int> shift = {0, 0, 0, 2};
        check(CapImageDimension(images, shift, 16384) == 2, "two images over the largest side are lowered");
        check(shift == std::vector<int>({1, 1, 0, 2}), "the halvings that fit 16384 px, kept when more");
        for (size_t i = 0; i < images.size(); ++i)
            check(std::max(images[i].width, images[i].height) >> shift[i] <= 16384, "every image fits");
    }

    if (failures) {
        std::cerr << failures << " texture level check(s) failed\n";
        return 1;
    }
    std::cout << "texture level checks passed\n";
    return 0;
}
