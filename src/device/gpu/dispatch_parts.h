#pragma once

// The sizes of a dispatch's parts, so that none outlasts the display driver's
// time limit (two seconds on Windows). A part takes blocks of pixels from all
// over the image, so the parts before it tell what it will take.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <functional>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

namespace prism::device::gpu {

class PartSizes {
public:
    static constexpr size_t kBlock = 64; // pixels, as a thread group
    // The GPU seconds that a path may take before any was traced, those in a
    // scene with scattering media, and the fewest paths of a part.
    static constexpr double kWorstCost = 1.5e-5, kWorstMediumCost = 6e-5, kFewestPaths = 1024.0;
    // n blocks spread over an image can all miss a region of about kUnseen / n
    // of it, n tiles of a pass one of kUnseenTiles / n.
    static constexpr double kUnseen = 16.0, kUnseenTiles = 32.0;
    // A smaller part can take the time of its longest path alone.
    static constexpr double kManyPaths = 16384.0;

    // A part should take about `seconds`; where nothing is known yet a path
    // may cost `worst`. `block`: the pixels that lie together in the image.
    PartSizes(double seconds, double worst, size_t block = kBlock)
        : m_seconds(seconds), m_worst(worst), m_block(double(block)),
          m_unseen(block > kBlock ? kUnseenTiles : kUnseen) {}

    // One path of every pixel took `seconds` before, in the same view (0: not
    // known).
    void Known(double seconds) { m_sample = seconds; }
    double SampleSeconds() const { return m_sample; }

    // Starts a dispatch of `paths` paths for each of `pixels` pixels: those
    // of the dispatch before it, or some of them.
    void Begin(size_t pixels, size_t paths)
    {
        m_pixels = double(pixels);
        m_paths = double(paths);
        m_spent = m_traced = 0.0;
    }
    // The paths the next part may have.
    double Paths() const
    {
        // The mean of the parts so far, and in a new view the dearest paths
        // over what they can have missed. Otherwise the rest may cost all
        // that the last sample leaves.
        double cost = m_traced > 0.0 ? m_spent / m_traced : 0.0;
        if (m_sample > 0.0)
            cost = std::max(cost, (m_sample * m_paths - m_spent) / std::max(m_pixels * m_paths - m_traced, 1.0));
        else
            cost += m_worst * (m_traced > 0.0 ? std::min(m_unseen * m_block * m_paths / m_traced, 1.0) : 1.0);
        // A part may take twice as long once every pixel was traced, or where
        // it is small: none takes less than its longest path.
        const double paths = m_seconds / cost;
        const double most = m_sample > 0.0 ? 2.0 * paths : std::clamp(m_seconds / m_worst, paths, 2.0 * paths);
        return std::max(most, kFewestPaths);
    }
    // The blocks of the next part, of `rest` left, which go into equal parts.
    size_t Next(size_t rest) const
    {
        const double parts = std::ceil(double(rest * kBlock) * m_paths / Paths());
        return size_t(std::ceil(double(rest) / std::max(parts, 1.0)));
    }
    // A part of `paths` paths took `seconds`.
    void Traced(size_t paths, double seconds)
    {
        m_spent += seconds;
        m_traced += double(paths);
        m_longest = std::max(m_longest, seconds);
        m_shown = std::max(m_shown, seconds / std::max(double(paths), kManyPaths));
        ++m_dispatches;
    }
    // Every pixel was traced.
    void End() { m_sample = m_spent / m_paths; }

    int Dispatches() const { return m_dispatches; }
    double Longest() const { return m_longest; } // the seconds of the longest part
    // What a path cost at least in the dearest part: the least to assume of
    // another view (`worst`).
    double ShownCost() const { return m_shown; }

private:
    double m_seconds, m_worst, m_block, m_unseen;
    double m_sample = 0.0; // the last dispatch's seconds for one path of every pixel (0: none yet)
    // This dispatch: its pixels, the paths of each, and the seconds and paths
    // of its parts so far.
    double m_pixels = 1.0, m_paths = 1.0, m_spent = 0.0, m_traced = 0.0;
    double m_longest = 0.0, m_shown = 0.0;
    int m_dispatches = 0;
};

// The time of a dispatch: `reported` by the GPU (0: its queue has no
// timestamps), and no more than the host waited.
inline double DispatchSeconds(double reported, double waited)
{
    return reported > 0.0 ? std::min(reported, waited) : waited;
}

// `stop`, but never within `seconds` from now: short work that has begun is
// finished.
inline std::function<bool()> StopAfter(double seconds, std::function<bool()> stop)
{
    if (!stop) return stop;
    const auto start = std::chrono::steady_clock::now();
    return [=, stop = std::move(stop)] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >= seconds && stop();
    };
}

// Blocks `first` to `first + count` of an order that spreads every run of them
// over all `blocks`, ascending.
inline std::vector<uint32_t> SpreadBlocks(size_t blocks, size_t first, size_t count)
{
    // Steps of about the golden ratio.
    size_t step = std::max<size_t>(size_t(0.618034 * double(blocks)), 1);
    while (std::gcd(step, blocks) != 1) ++step;
    std::vector<bool> taken(blocks);
    for (size_t i = first; i < first + count; ++i) taken[i * step % blocks] = true;
    std::vector<uint32_t> list;
    list.reserve(count);
    for (size_t block = 0; block < blocks; ++block)
        if (taken[block]) list.push_back(uint32_t(block));
    return list;
}

// Each path segment tests every analytic light: the GPU seconds assumed per
// light and path, and the most tests of one path, which no part can divide.
inline constexpr double kLightCost = 1e-8;
inline constexpr uint64_t kMaxLightTests = 264000;

// The most analytic lights the GPU devices take with paths of up to `maxDepth`
// bounces, or PRISM_GPU_MAX_LIGHTS (0: no limit).
inline uint64_t MaxAnalyticLights(int maxDepth)
{
    const char* value = std::getenv("PRISM_GPU_MAX_LIGHTS");
    if (value && *value >= '0' && *value <= '9') {
        char* end = nullptr;
        const unsigned long long lights = std::strtoull(value, &end, 10);
        if (*end == 0) return lights > 0 ? lights : UINT64_MAX;
    }
    return kMaxLightTests / uint64_t(std::max(maxDepth, 0) + 1);
}

// Empty when the GPU devices take a scene of `lights` analytic lights, else
// the error.
inline std::string LightLimitError(uint32_t lights, int maxDepth)
{
    if (lights <= MaxAnalyticLights(maxDepth)) return {};
    return std::format("too many lights for the GPU: every ray tests each of the scene's {} lights, and the GPU devices "
                       "take at most {} with a maximum depth of {}; use emissive geometry for some or a lower depth, "
                       "or raise PRISM_GPU_MAX_LIGHTS (0: no limit), at the risk that the driver resets a slow GPU",
                       lights, MaxAnalyticLights(maxDepth), maxDepth);
}

} // namespace prism::device::gpu
