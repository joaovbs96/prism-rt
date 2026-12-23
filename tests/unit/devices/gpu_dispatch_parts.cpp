// The parts of a dispatch (src/device/gpu/dispatch_parts.h) on modelled GPUs:
// each stays below the display driver's limit on slow ones too, wherever the
// image shows what costs most, and a fast GPU traces its samples whole. No
// GPU needed.

#include "device/gpu/dispatch_parts.h"

#include <algorithm>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

using prism::device::gpu::PartSizes;
using prism::device::gpu::SpreadBlocks;

namespace {

int failures = 0;

void check(bool condition, std::string const& what)
{
    if (condition) return;
    std::cerr << "FAILED: " << what << '\n';
    ++failures;
}

constexpr double kDriverLimit = 2.0, kPartSeconds = 0.24;
constexpr size_t kWidth = 1920, kPixels = 1920 * 1080, kBlock = PartSizes::kBlock;

struct Sample {
    int parts = 0;
    double longest = 0.0, seconds = 0.0;
};

// One dispatch of `paths` paths for each of `pixels` pixels: a part takes
// `walk` seconds (its longest path) and cost(pixel) seconds for each path.
Sample Trace(PartSizes& sizes, size_t pixels, size_t paths, double walk, std::function<double(size_t)> const& cost)
{
    Sample sample;
    const size_t blocks = (pixels + kBlock - 1) / kBlock;
    sizes.Begin(pixels, paths);
    for (size_t first = 0; first < blocks;) {
        const size_t count = sizes.Next(blocks - first);
        if (count == 0 || count > blocks - first) {
            check(false, "a part of " + std::to_string(count) + " blocks, " + std::to_string(blocks - first) + " left");
            break;
        }
        double seconds = walk;
        size_t traced = 0;
        for (const size_t block : SpreadBlocks(blocks, first, count))
            for (size_t p = block * kBlock; p < std::min(pixels, (block + 1) * kBlock); ++p, ++traced)
                seconds += cost(p) * double(paths);
        sizes.Traced(traced * paths, seconds);
        first += count;
        ++sample.parts;
        sample.longest = std::max(sample.longest, seconds);
        sample.seconds += seconds;
    }
    sizes.End();
    return sample;
}

PartSizes NewSizes() { return PartSizes(kPartSeconds, PartSizes::kFirstCost); }

// Every block is in one part, each part's blocks ascend, and a part meets
// any region of the image in proportion to its size.
void Spread()
{
    for (const size_t blocks : {size_t(1), size_t(2), size_t(3), size_t(6), size_t(100), size_t(1024), size_t(32400)}) {
        const std::string of = " of " + std::to_string(blocks) + " blocks";
        std::vector<int> seen(blocks);
        for (size_t first = 0, count = 1; first < blocks; first += count, count = std::min(2 * count, blocks - first)) {
            const std::vector<uint32_t> part = SpreadBlocks(blocks, first, count);
            check(part.size() == count && std::is_sorted(part.begin(), part.end()), "an ascending part" + of);
            for (const uint32_t block : part) ++seen[block];
        }
        check(std::all_of(seen.begin(), seen.end(), [](int n) { return n == 1; }), "each block once" + of);
    }
    const size_t blocks = kPixels / kBlock, rowBlocks = kWidth / kBlock;
    for (const size_t first : {size_t(0), size_t(250), size_t(9000)}) {
        // A window of the image a tenth as wide and half as high: 5 %.
        int inside = 0;
        for (const uint32_t block : SpreadBlocks(blocks, first, 250))
            inside += block % rowBlocks < rowBlocks / 10 && block / rowBlocks >= 540;
        check(inside >= 8 && inside <= 18, std::to_string(inside) + " of 250 blocks in a twentieth of the image");
    }
}

} // namespace

int main()
{
    const auto uniform = [](double cost) { return [cost](size_t) { return cost; }; };
    Spread();

    // A fast GPU measures its first sample with a small part and traces the
    // others whole, also several of each pixel at once.
    {
        PartSizes sizes = NewSizes();
        const Sample first = Trace(sizes, kPixels, 1, 0.001, uniform(2e-8));
        check(first.parts == 2, "a fast GPU's first sample in " + std::to_string(first.parts) + " parts");
        check(Trace(sizes, kPixels, 1, 0.001, uniform(2e-8)).parts == 1, "a fast GPU's second sample");
        check(Trace(sizes, kPixels / 16, 16, 0.001, uniform(4e-8)).parts <= 2, "the pixels an adaptive check leaves");
        check(Trace(sizes, kPixels / 16, 16, 0.001, uniform(4e-8)).parts == 1, "their next samples");
        // The next image expects up to 16 times what this one's paths cost.
        PartSizes next(kPartSeconds, 16.0 * sizes.PathSeconds());
        check(Trace(next, kPixels / 16, 1, 0.001, uniform(2e-8)).parts == 1, "a fast GPU's preview");
    }

    // A dense medium, 66 times the cost of the rest, over a part of the image
    // and on GPUs up to 100 times slower than one that needs no parts.
    struct Region {
        const char* name;
        std::function<bool(size_t)> medium;
        size_t pixels;
    };
    const Region regions[] = {
        {"the lower half", [](size_t p) { return p >= kPixels / 2; }, kPixels / 2},
        {"a small object", [](size_t p) { return p % kWidth - 900 < 120 && p / kWidth - 700 < 200; }, 120 * 200},
        {"30 % of every row", [](size_t p) { return p % 10 < 3; }, kPixels / 10 * 3},
        {"the whole image", [](size_t) { return true; }, kPixels}};
    for (Region const& region : regions)
        for (const double slower : {1.0, 10.0, 45.0, 100.0}) {
            const std::string on = std::string(", ") + region.name + ", a GPU " + std::to_string(int(slower)) + " times slower";
            const double walk = slower > 1.0 ? 0.02 : 0.005;
            const auto cost = [&](size_t p) { return slower * (region.medium(p) ? 6.6e-7 : 1e-8); };
            double undivided = walk;
            for (size_t p = 0; p < kPixels; ++p) undivided += cost(p);
            PartSizes sizes = NewSizes();
            const Sample first = Trace(sizes, kPixels, 1, walk, cost), second = Trace(sizes, kPixels, 1, walk, cost);
            check(first.longest < kDriverLimit, "the first sample" + on);
            check(second.longest < 3.0 * kPartSeconds, "the second sample" + on);
            // The parts take little longer than one dispatch would.
            check(second.seconds < 1.08 * undivided && double(second.parts) < 2.5 * undivided / kPartSeconds + 1.0,
                  std::to_string(second.parts) + " parts of the second sample" + on);
            // Adaptive sampling leaves the medium, with several samples per pixel.
            const auto medium = uniform(slower * 6.6e-7);
            check(Trace(sizes, region.pixels / 4, 4, walk, medium).longest < 3.0 * kPartSeconds,
                  "the pixels an adaptive check leaves" + on);
            check(Trace(sizes, region.pixels / 4, 4, walk, medium).longest < 3.0 * kPartSeconds, "their next samples" + on);
            // Another image of the scene, whose view the medium fills, after
            // one that hardly shows it.
            PartSizes next(kPartSeconds, std::min(PartSizes::kFirstCost, 16.0 * slower * 1e-8));
            check(Trace(next, kPixels / 4, 1, walk, medium).longest < kDriverLimit, "a view full of the medium" + on);
        }

    // Where one long path takes most of a part's time, smaller parts don't
    // help: they stay near the first one's size.
    {
        PartSizes sizes = NewSizes();
        Trace(sizes, kPixels, 1, 0.2, uniform(6.3e-6));
        const Sample sample = Trace(sizes, kPixels, 1, 0.2, uniform(6.3e-6));
        check(sample.longest < 3.0 * kPartSeconds, "parts with one long path");
        check(sample.parts < 1.5 * double(kPixels) * PartSizes::kFirstCost / kPartSeconds, "parts smaller than saves time");
    }

    // Each path tests every light: more of them, smaller first parts.
    {
        using namespace prism::device::gpu;
        const uint32_t most = uint32_t(MaxAnalyticLights(32));
        const double cost = kLightCost * double(most);
        PartSizes sizes(kPartSeconds, cost);
        check(Trace(sizes, kPixels / 64, 1, 0.0, uniform(3.0 * cost)).longest < kDriverLimit, "the most lights");
        check(LightLimitError(most, 32).empty() && !LightLimitError(most + 1, 32).empty(), "the limit on the lights");
        check(MaxAnalyticLights(64) < most && MaxAnalyticLights(4) > most, "the limit follows the depth");
    }

    if (failures == 0) std::cout << "dispatch parts: all checks passed\n";
    return failures == 0 ? 0 : 1;
}
