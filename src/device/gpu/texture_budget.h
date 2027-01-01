#pragma once

// Fitting a scene's images into the GPU memory available for them: the
// largest images are halved (repeatedly) until the estimate fits. Shared by the
// GPU devices; environment images keep full resolution. Its caller gives the
// images at the size the texture size limit leaves them (texture_plan_scene.h).

#include "renderer/render_defaults.h"
#include "texture/mip_filter.h"
#include "texture/texture_size_limit.h"
#include "texture/texture_writer.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <queue>
#include <vector>

namespace prism::device::gpu {

struct ImageFootprint {
    int width = 0, height = 0;
    int storedChannels = 4;   // after padding three channels to four
    int componentBytes = 1;
    bool keepResolution = false;
};

inline uint64_t ImageBytes(ImageFootprint const& image, int shift)
{
    const uint64_t w = uint64_t(std::max(1, image.width >> shift));
    const uint64_t h = uint64_t(std::max(1, image.height >> shift));
    return w * h * uint64_t(image.storedChannels) * uint64_t(image.componentBytes) * 4 / 3; // with mips
}

// Budget in bytes: `budgetMiB` (the scene's prism:materials:gpuTextureBudgetMiB, which
// defaults to PRISM_GPU_TEXTURE_BUDGET_MIB) when positive, else `fraction` of
// `available`.
inline uint64_t TextureBudget(uint64_t available, int budgetMiB, double fraction = 0.45)
{
    if (budgetMiB > 0)
        return uint64_t(std::max(budgetMiB, prism::defaults::kMinGpuTextureBudgetMiB)) << 20;
    return uint64_t(double(available) * fraction);
}

// The part of the texture budget not yet in the heap's usage; `resident`:
// texture memory already in it.
inline uint64_t RemainingTextureBudget(uint64_t textureBudget, uint64_t resident)
{
    return textureBudget - std::min(textureBudget, resident);
}

// One device-local budget for the textures and the scene buffers (Vulkan):
// the read-only scene buffers (`bufferBytes`) may take device-local memory
// only when, after them and the acceleration structures built from them
// (`structureBytes`), the rest of the texture budget still fits in what the
// heap has `available`. `resident`: texture memory already in the heap's
// usage. Textures never shrink for the buffers.
inline bool SceneBuffersFit(uint64_t available, uint64_t textureBudget, uint64_t resident, uint64_t bufferBytes,
                            uint64_t structureBytes)
{
    return bufferBytes + structureBytes + RemainingTextureBudget(textureBudget, resident) <= available;
}

// Per image, how many times to halve its resolution (0: full resolution).
inline std::vector<int> FitImages(std::vector<ImageFootprint> const& images, uint64_t budget,
                                  int minimumSize = 256)
{
    std::vector<int> shift(images.size(), 0);
    uint64_t total = 0;
    for (auto const& image : images) total += ImageBytes(image, 0);
    using Entry = std::pair<uint64_t, size_t>; // current bytes, image
    std::priority_queue<Entry> largest;
    for (size_t i = 0; i < images.size(); ++i)
        if (!images[i].keepResolution) largest.push({ImageBytes(images[i], 0), i});
    while (total > budget && !largest.empty()) {
        const auto [bytes, i] = largest.top();
        largest.pop();
        auto const& image = images[i];
        if (std::max(image.width, image.height) >> (shift[i] + 1) < minimumSize) continue;
        ++shift[i];
        const uint64_t smaller = ImageBytes(image, shift[i]);
        total -= bytes - smaller;
        largest.push({smaller, i});
    }
    return shift;
}

// Whether an image may be uploaded whole before its scene is complete: only
// when the texture size limit that will apply is known and leaves it whole, so
// that no image is uploaded twice. `noted`: the front end's limit for the scene
// it loads; `rendered`: the limit of the scene the device prepared last.
inline bool WholeForEarlyUpload(int width, int height, std::optional<int> noted, std::optional<int> rendered)
{
    if (!noted && !rendered) return false;
    return prism::FinestLevelWithin(width, height, noted.value_or(0)) == 0 &&
        prism::FinestLevelWithin(width, height, rendered.value_or(0)) == 0;
}

// Box-filters `pixels` (width x height x channels) down by 2^shift in place;
// returns the new size. `alphaWeighted`: as texture_writer::BuildMipChain.
inline void Downsample(std::vector<float>& pixels, int& width, int& height, int channels, int shift,
                       bool alphaWeighted = false)
{
    if (alphaWeighted && shift > 0) {
        std::vector<texture_writer::Level> levels(1);
        levels[0] = {width, height, std::move(pixels)};
        texture_writer::BuildMipChain(levels, channels, true);
        texture_writer::Level& level = levels[std::min(size_t(shift), levels.size() - 1)];
        pixels = std::move(level.pixels);
        width = level.width;
        height = level.height;
        return;
    }
    for (int s = 0; s < shift && (width > 1 || height > 1); ++s) {
        const int w = std::max(1, width / 2), h = std::max(1, height / 2);
        // Odd sizes: the 2 x 2 texels below leave out the last row or column.
        const bool odd = (width > 1 && width % 2) || (height > 1 && height % 2);
        const auto columns = mip_filter::Spans(uint32_t(width), uint32_t(w));
        const auto lines = mip_filter::Spans(uint32_t(height), uint32_t(h));
        std::vector<float> out(size_t(w) * h * channels, 0.0f);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                for (int c = 0; c < channels; ++c) {
                    if (odd) {
                        out[(size_t(y) * w + x) * channels + c] =
                            mip_filter::Average(lines[y], columns[x], [&](uint32_t row, uint32_t column) {
                                return pixels[(size_t(row) * width + column) * channels + c];
                            });
                        continue;
                    }
                    float sum = 0.0f;
                    int count = 0;
                    for (int dy = 0; dy < 2; ++dy)
                        for (int dx = 0; dx < 2; ++dx) {
                            const int sx = std::min(width - 1, 2 * x + dx), sy = std::min(height - 1, 2 * y + dy);
                            sum += pixels[(size_t(sy) * width + sx) * channels + c];
                            ++count;
                        }
                    out[(size_t(y) * w + x) * channels + c] = sum / float(count);
                }
        pixels = std::move(out);
        width = w;
        height = h;
    }
}

} // namespace prism::device::gpu
