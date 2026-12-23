// The parts of a dispatch (src/device/gpu/dispatch_parts.h) on modelled GPUs:
// each stays below the display driver's limit on slow ones too, whatever was
// traced before and wherever the image shows what costs most, and a fast GPU
// traces its samples whole. No GPU needed. -v prints the parts.

#include "device/gpu/dispatch_parts.h"
#include "session/refinement_tiles.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace prism::device::gpu;

namespace {

int failures = 0;
bool verbose = false;

void check(bool condition, std::string const& what)
{
    if (condition) return;
    std::cerr << "FAILED: " << what << '\n';
    ++failures;
}

void setMaxLights(const char* value)
{
#ifdef _WIN32
    _putenv_s("PRISM_GPU_MAX_LIGHTS", value);
#else
    setenv("PRISM_GPU_MAX_LIGHTS", value, 1);
#endif
}

constexpr double kDriverLimit = 2.0, kPartSeconds = 0.24;
constexpr size_t kWidth = 1920, kPixels = 1920 * 1080, kBlock = PartSizes::kBlock;

// The mean seconds of a pixel's paths, and those of its longest one.
struct Paths {
    double cost = 0.0, longest = 0.0;
};

struct Sample {
    int parts = 0;
    double longest = 0.0, seconds = 0.0;
};

// The seconds of a part: those of its paths, and of its longest one.
struct Part {
    double seconds = 0.0, longest = 0.0;
    void add(Paths const& pixel, double paths)
    {
        seconds += pixel.cost * paths;
        longest = std::max(longest, pixel.longest);
    }
    double total() const { return seconds + longest; }
};

// One dispatch of `paths` paths for each of `pixels` pixels; view(pixel) are its Paths.
template <typename View>
Sample Trace(PartSizes& sizes, size_t pixels, size_t paths, View const& view)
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
        Part part;
        size_t traced = 0;
        for (const size_t block : SpreadBlocks(blocks, first, count))
            for (size_t p = block * kBlock; p < std::min(pixels, (block + 1) * kBlock); ++p, ++traced)
                part.add(view(p), double(paths));
        const double seconds = part.total();
        sizes.Traced(traced * paths, seconds);
        first += count;
        ++sample.parts;
        sample.longest = std::max(sample.longest, seconds);
        sample.seconds += seconds;
    }
    sizes.End();
    return sample;
}

// One pass in chunks of an interactive render's tiles, two of them submitted
// ahead (GpuRenderDevice::RenderPass).
template <typename View>
Sample TracePass(PartSizes& sizes, unsigned width, unsigned height, View const& view)
{
    struct Chunk {
        size_t pixels;
        double seconds;
    };
    Sample sample;
    std::deque<Chunk> queued;
    auto wait = [&] {
        sizes.Traced(queued.front().pixels, queued.front().seconds);
        queued.pop_front();
    };
    const auto tiles = prism::session::MakeRefinementTiles(width, height);
    sizes.Begin(size_t(width) * height, 1);
    for (size_t first = 0; first < tiles.size();) {
        if (queued.size() == 2) wait();
        const size_t most = std::min(size_t(1) << 18, size_t(sizes.Paths()));
        Chunk chunk{0, 0.0};
        Part part;
        for (; first < tiles.size() && chunk.pixels < most; ++first) {
            auto const& tile = tiles[first];
            for (size_t y = tile.y; y < tile.y + tile.height; ++y)
                for (size_t x = tile.x; x < tile.x + tile.width; ++x) part.add(view(y * width + x), 1.0);
            chunk.pixels += size_t(tile.width) * tile.height;
        }
        chunk.seconds = part.total();
        queued.push_back(chunk);
        ++sample.parts;
        sample.longest = std::max(sample.longest, chunk.seconds);
        sample.seconds += chunk.seconds;
    }
    while (!queued.empty()) wait();
    sizes.End();
    return sample;
}

PartSizes NewSizes(size_t block = kBlock, double worst = PartSizes::kWorstCost) { return PartSizes(kPartSeconds, worst, block); }

auto Uniform(double cost, double longest)
{
    return [=](size_t) { return Paths{cost, longest}; };
}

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

// A view, pass or preview that nothing before it resembles: the sky, then
// what costs 1300 to 5800 times as much over all or some of an image.
void NewViews()
{
    // `walk`: the seconds of the longest path. The second is a white medium
    // behind an index-matched boundary, whose longest walks reach the event cap.
    struct Content {
        const char* name;
        double cost, walk, worst;
    };
    const Content contents[] = {{"long paths", 6.56e-7, 0.006, PartSizes::kWorstCost},
                                {"a dense medium", 2.9e-6, 0.065, PartSizes::kWorstMediumCost}};
    struct Size {
        unsigned width, height;
    };
    struct Region {
        const char* name;
        std::function<bool(double x, double y)> dear;
    };
    const Region regions[] = {{"all of", [](double, double) { return true; }},
                              {"the last rows of", [](double, double y) { return y >= 0.98; }},
                              {"the lower half of", [](double, double y) { return y >= 0.5; }},
                              {"a column of", [](double x, double) { return x >= 0.45 && x < 0.55; }},
                              {"a tile of", [](double x, double y) { return x >= 0.61 && x < 0.71 && y >= 0.13 && y < 0.38; }}};
    for (Content const& content : contents) {
        double longest = 0.0, longestPass = 0.0;
        for (Size const& size : {Size{960, 540}, Size{1920, 1080}, Size{3440, 1440}, Size{3840, 2160}})
            for (Region const& region : regions) {
                const size_t pixels = size_t(size.width) * size.height;
                std::vector<char> dear(pixels);
                for (size_t p = 0; p < pixels; ++p)
                    dear[p] = region.dear((double(p % size.width) + 0.5) / size.width, (double(p / size.width) + 0.5) / size.height);
                for (const double slower : {5.0, 20.0}) {
                    const std::string what = content.name + std::string(" over ") + region.name + " a " + std::to_string(size.width) +
                                             "x" + std::to_string(size.height) + " view, a GPU " + std::to_string(int(slower)) + " times slower";
                    // A part that shows only sky tells nothing of the longest paths.
                    const auto view = [&](size_t p) {
                        return dear[p] ? Paths{slower * content.cost, slower * content.walk} : Paths{slower * 5e-10, 0.0};
                    };
                    PartSizes image = NewSizes(kBlock, content.worst), pass = NewSizes(1024, content.worst);
                    for (const char* nth : {"first", "second"}) {
                        const Sample traced = Trace(image, pixels, 1, view), passed = TracePass(pass, size.width, size.height, view);
                        check(traced.longest < 0.9 * kDriverLimit,
                              std::string(nth) + " sample, " + what + ": " + std::to_string(traced.longest) + " s");
                        check(passed.longest < 0.9 * kDriverLimit,
                              std::string(nth) + " pass, " + what + ": " + std::to_string(passed.longest) + " s");
                        longest = std::max(longest, traced.longest);
                        longestPass = std::max(longestPass, passed.longest);
                    }
                }
            }
        if (verbose)
            std::cout << content.name << ", a GPU 20 times slower: longest part " << longest << " s, of a pass " << longestPass << " s\n";
    }
    // What a view cost, times what its dearest pixels may cost each: a pass
    // over those only.
    PartSizes known = NewSizes(1024);
    known.Known(20.0 * (0.02 * kPixels * 6.56e-7 + kPixels * 5e-10));
    check(TracePass(known, 256, 160, Uniform(20.0 * 6.56e-7, 0.12)).longest < 0.5 * kDriverLimit, "a pass over the medium only");
    if (!verbose) return;
    for (Content const& content : contents)
        for (Size const& size : {Size{960, 540}, Size{1280, 720}, Size{1920, 1080}, Size{2560, 1440}, Size{3840, 2160}}) {
            PartSizes image = NewSizes(kBlock, content.worst), pass = NewSizes(1024, content.worst);
            const size_t pixels = size_t(size.width) * size.height;
            const auto parts = [&] { return Trace(image, pixels, 1, Uniform(5e-9, 0.001)).parts; };
            const auto chunks = [&] { return TracePass(pass, size.width, size.height, Uniform(5e-9, 0.001)).parts; };
            const int first = parts(), next = parts(), firstPass = chunks(), nextPass = chunks();
            std::cout << size.width << 'x' << size.height << ", 5 ns a path, sized for " << content.name << ": " << first
                      << " parts in a new view, " << next << " in the next sample; passes of " << firstPass << " and " << nextPass
                      << " chunks\n";
        }
}

} // namespace

int main(int argc, char** argv)
{
    verbose = argc > 1 && std::string(argv[1]) == "-v";
    Spread();
    NewViews();

    // A fast GPU measures its first sample with a small part, one sized for
    // what that may have missed, and the rest, and traces the others whole,
    // also several of each pixel at once.
    {
        PartSizes sizes = NewSizes();
        const Sample first = Trace(sizes, kPixels, 1, Uniform(2e-8, 0.001));
        check(first.parts == 3, "a fast GPU's first sample in " + std::to_string(first.parts) + " parts");
        check(Trace(sizes, kPixels, 1, Uniform(2e-8, 0.001)).parts == 1, "a fast GPU's second sample");
        // The few pixels left may be those that took most of the last sample.
        const int left = Trace(sizes, kPixels / 16, 16, Uniform(4e-8, 0.001)).parts;
        check(left <= 12, "the pixels an adaptive check leaves in " + std::to_string(left) + " parts");
        check(Trace(sizes, kPixels / 16, 16, Uniform(4e-8, 0.001)).parts == 1, "their next samples");
        // The view again, and another instant of it.
        PartSizes again = NewSizes();
        again.Known(sizes.SampleSeconds());
        check(Trace(again, kPixels, 1, Uniform(4e-8, 0.001)).parts == 1, "the same view again");
        again.Known(0.0);
        check(Trace(again, kPixels, 1, Uniform(2e-8, 0.001)).parts == 3, "another instant");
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
            const auto view = [&](size_t p) { return region.medium(p) ? Paths{slower * 6.6e-7, walk} : Paths{slower * 1e-8, 0.0}; };
            double undivided = walk;
            for (size_t p = 0; p < kPixels; ++p) undivided += view(p).cost;
            PartSizes sizes = NewSizes();
            const Sample first = Trace(sizes, kPixels, 1, view), second = Trace(sizes, kPixels, 1, view);
            check(first.longest < kDriverLimit, "the first sample" + on);
            check(second.longest < 3.0 * kPartSeconds, "the second sample" + on);
            // The parts take little longer than one dispatch would.
            check(second.seconds < 1.08 * undivided && double(second.parts) < 2.5 * undivided / kPartSeconds + 1.0,
                  std::to_string(second.parts) + " parts of the second sample" + on);
            // Adaptive sampling leaves the medium, with several samples per pixel.
            const auto medium = Uniform(slower * 6.6e-7, walk);
            check(Trace(sizes, region.pixels / 4, 4, medium).longest < 3.0 * kPartSeconds,
                  "the pixels an adaptive check leaves" + on);
            check(Trace(sizes, region.pixels / 4, 4, medium).longest < 3.0 * kPartSeconds, "their next samples" + on);
        }

    // Where one long path takes most of a part's time, smaller parts don't
    // help: they stay near the first one's size.
    {
        PartSizes sizes = NewSizes();
        Trace(sizes, kPixels, 1, Uniform(6.3e-6, 0.2));
        const Sample sample = Trace(sizes, kPixels, 1, Uniform(6.3e-6, 0.2));
        check(sample.longest < 3.0 * kPartSeconds, "parts with one long path");
        check(sample.parts < 1.5 * double(kPixels) * PartSizes::kWorstCost / kPartSeconds, "parts smaller than saves time");
    }

    // A GPU that is slower than assumed shows it with its first view, and the
    // parts of the next one start smaller. A long path in a small part is no
    // such sign.
    for (const double cost : {2e-5, 3e-5, 6e-5, 1e-4}) {
        PartSizes sizes = NewSizes();
        Trace(sizes, kPixels, 1, Uniform(cost, 0.0));
        PartSizes next = NewSizes(kBlock, std::max(PartSizes::kWorstCost, sizes.ShownCost()));
        next.Begin(kPixels, 1);
        const double seconds = cost * double(next.Next(kPixels / kBlock) * kBlock);
        check(seconds < 1.1 * kPartSeconds, "the next view on a slow GPU starts with " + std::to_string(seconds) + " s");
    }
    {
        PartSizes sizes = NewSizes();
        sizes.Begin(kPixels, 1);
        sizes.Traced(1024, 0.2);
        check(sizes.ShownCost() < PartSizes::kWorstCost, "a small part's longest path");
    }

    // What has begun is not stopped before its time, and then by its stop only.
    {
        using namespace std::chrono_literals;
        bool stop = true;
        const auto later = StopAfter(3600.0, [&] { return stop; }), soon = StopAfter(0.001, [&] { return stop; });
        std::this_thread::sleep_for(5ms);
        check(!later(), "no stop before its time");
        check(soon(), "a stop after its time");
        stop = false;
        check(!soon(), "no stop without a request");
        check(!StopAfter(0.0, nullptr), "nothing that stops");
    }

    // A queue without timestamps reports 0: the host's wait counts. Parts of
    // no measurable time still grow only with what was traced.
    {
        check(DispatchSeconds(0.0, 0.3) == 0.3 && DispatchSeconds(0.2, 0.3) == 0.2 && DispatchSeconds(5.0, 0.3) == 0.3,
              "the time of a dispatch");
        PartSizes sizes = NewSizes();
        for (int k = 0; k < 2; ++k) {
            sizes.Begin(kPixels, 1);
            size_t traced = sizes.Next(kPixels / kBlock) * kBlock;
            check(double(traced) * PartSizes::kWorstCost <= 1.01 * kPartSeconds, "the first part without a time");
            sizes.Traced(traced, 0.0);
            check(sizes.Paths() <= 16.1 * double(traced), "the second part without a time");
            sizes.Traced(kPixels - traced, 0.0);
            sizes.End();
        }
    }

    // Each path tests every light: more of them, smaller first parts.
    {
        setMaxLights("");
        const uint32_t most = uint32_t(MaxAnalyticLights(32));
        const double cost = kLightCost * double(most);
        PartSizes sizes(kPartSeconds, cost);
        check(Trace(sizes, kPixels / 64, 1, Uniform(3.0 * cost, 0.0)).longest < kDriverLimit, "the most lights");
        check(LightLimitError(most, 32).empty() && !LightLimitError(most + 1, 32).empty(), "the limit on the lights");
        check(MaxAnalyticLights(64) < most && MaxAnalyticLights(4) > most, "the limit follows the depth");
        check(LightLimitError(most + 1, 32).find("PRISM_GPU_MAX_LIGHTS") != std::string::npos, "the error names the variable");
        setMaxLights("20000");
        check(LightLimitError(20000, 32).empty() && !LightLimitError(20001, 32).empty(), "a raised limit");
        setMaxLights("0");
        check(LightLimitError(UINT32_MAX, 32).empty(), "no limit");
        for (const char* text : {"junk", "-1", "5x", " 5"}) {
            setMaxLights(text);
            check(MaxAnalyticLights(32) == most, std::string("the default limit with \"") + text + '"');
        }
        setMaxLights("");
    }

    if (failures == 0) std::cout << "dispatch parts: all checks passed\n";
    return failures == 0 ? 0 : 1;
}
