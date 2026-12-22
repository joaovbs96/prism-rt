// The sizes of a dispatch's parts (src/device/gpu/dispatch_parts.h) on
// modelled GPUs: a part stays below the display driver's limit on slow ones
// too, also where the first parts show nothing of what costs most, and what
// a fast GPU traces in time stays whole. No GPU needed.

#include "device/gpu/dispatch_parts.h"

#include <algorithm>
#include <functional>
#include <iostream>
#include <string>

using prism::device::gpu::PartSizes;

namespace {

int failures = 0;

void check(bool condition, std::string const& what)
{
    if (condition) return;
    std::cerr << "FAILED: " << what << '\n';
    ++failures;
}

constexpr double kDriverLimit = 2.0, kPartSeconds = 0.24;

struct Sample {
    int parts = 0;
    size_t smallest = ~size_t(0); // paths, but for a part that ends the pixels
    double longest = 0.0, seconds = 0.0;
};

// One sample of `pixels` pixels: a part takes `walk` seconds (its longest
// walk) and the time of its paths, cost(pixel) seconds each.
Sample Trace(PartSizes& sizes, size_t pixels, size_t paths, double walk, std::function<double(size_t)> const& cost)
{
    Sample sample;
    for (size_t first = 0; first < pixels;) {
        const size_t size = sizes.Next(pixels - first, paths);
        if (size == 0 || size > pixels - first) {
            check(false, "a part of " + std::to_string(size) + " pixels, " + std::to_string(pixels - first) + " left");
            break;
        }
        double seconds = walk;
        for (size_t p = first; p < first + size; ++p) seconds += cost(p) * double(paths);
        sizes.Traced(size * paths, seconds);
        first += size;
        ++sample.parts;
        if (first < pixels) sample.smallest = std::min(sample.smallest, size * paths);
        sample.longest = std::max(sample.longest, seconds);
        sample.seconds += seconds;
    }
    sizes.EndSample();
    return sample;
}

} // namespace

int main()
{
    constexpr size_t kPixels = 1920 * 1080;
    const auto uniform = [](double cost) { return [cost](size_t) { return cost; }; };

    // No limit: always one part.
    PartSizes whole(0.0);
    check(Trace(whole, kPixels, 1, 0.0, uniform(1.0)).parts == 1 && whole.Dispatches() == 1, "no limit: one part");

    // Fast paths: parts until every pixel was measured, then none.
    PartSizes fast(kPartSeconds);
    check(Trace(fast, kPixels, 1, 0.0002, uniform(2e-8)).parts > 1, "a first sample is traced in parts");
    check(Trace(fast, kPixels, 1, 0.0002, uniform(2e-8)).parts == 1, "a measured sample in time is one part");
    // Its samples in one dispatch take their time.
    check(Trace(fast, kPixels, 16, 0.0002, uniform(2e-8)).longest < 2.0 * kPartSeconds, "a batch of samples in time");

    // The lower half shows a dense medium, on GPUs up to 45 times slower than the first.
    for (const double slower : {1.0, 10.0, 45.0}) {
        const std::string gpu = " on a GPU " + std::to_string(int(slower)) + " times slower";
        const double walk = slower > 1.0 ? 0.02 : 0.005;
        const auto half = [&](size_t p) { return slower * (p < kPixels / 2 ? 1e-8 : 6.6e-7); };
        PartSizes sizes(kPartSeconds);
        const Sample first = Trace(sizes, kPixels, 1, walk, half);
        check(first.longest < kDriverLimit, "the first sample" + gpu);
        const Sample second = Trace(sizes, kPixels, 1, walk, half);
        check(second.longest < 2.5 * kPartSeconds, "the second sample" + gpu);
        const double undivided = walk + slower * double(kPixels) * 0.5 * (1e-8 + 6.6e-7);
        check(second.seconds < 1.25 * undivided, "the parts take much longer than one dispatch" + gpu);
        // Adaptive sampling leaves the medium, with several samples per pixel.
        sizes.PixelsChanged();
        check(Trace(sizes, kPixels / 40, 16, walk, uniform(slower * 6.6e-7)).longest < kDriverLimit,
              "the pixels an adaptive check leaves" + gpu);
    }

    // The medium covers 30 % of every part: after an adaptive check nothing
    // but the medium is left, and a part of the old size takes too long.
    PartSizes check30(kPartSeconds);
    const auto mixed = [](size_t p) { return p % 10 < 3 ? 6.4e-5 : 0.0; };
    check(Trace(check30, kPixels, 1, 0.0, mixed).longest < kDriverLimit, "a slow GPU's first sample");
    check(Trace(check30, kPixels, 1, 0.0, mixed).longest < kDriverLimit, "a slow GPU's second sample");
    check30.PixelsChanged();
    check(Trace(check30, kPixels / 10 * 3, 1, 0.0, uniform(6.4e-5)).longest < kDriverLimit,
          "a slow GPU after an adaptive check");
    check(Trace(check30, kPixels / 10 * 3, 1, 0.0, uniform(6.4e-5)).longest < 2.5 * kPartSeconds,
          "a slow GPU's measured sample");

    // Where one long walk takes most of a part's time, smaller parts don't
    // help: they stay near the first one's size.
    PartSizes longWalks(kPartSeconds);
    Trace(longWalks, kPixels, 1, 0.2, uniform(6.3e-6));
    const Sample walks = Trace(longWalks, kPixels, 1, 0.2, uniform(6.3e-6));
    check(walks.smallest >= size_t(0.95 * kPartSeconds / PartSizes::kFirstCost), "parts shrink below what saves time");
    check(walks.longest < 2.5 * kPartSeconds, "parts with one long walk");

    if (failures == 0) std::cout << "dispatch parts: all checks passed\n";
    return failures == 0 ? 0 : 1;
}
