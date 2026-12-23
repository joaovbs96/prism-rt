#pragma once

// The sizes of a dispatch's parts, so that none outlasts the display driver's
// time limit (two seconds on Windows). A part takes blocks of pixels from all
// over the image, so the parts before it tell what it will take.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <numeric>
#include <string>
#include <vector>

namespace prism::device::gpu {

class PartSizes {
public:
    static constexpr size_t kBlock = 64; // pixels, as a thread group
    // The GPU seconds assumed per path before any was traced, and the fewest
    // paths of a part.
    static constexpr double kFirstCost = 1.5e-5, kFewestPaths = 1024.0;

    // A part should take about `seconds`; the first one's paths are taken to
    // cost `firstCost` each.
    PartSizes(double seconds, double firstCost) : m_seconds(seconds), m_firstCost(firstCost) {}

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
        // The mean cost of the parts so far; before them the last sample's
        // time, which is the most that some of its pixels can take.
        double cost = m_firstCost;
        if (m_traced > 0.0) cost = m_spent / m_traced;
        else if (m_sample > 0.0) cost = m_sample / m_pixels;
        // A part may take twice as long once every pixel was traced, or where
        // it is small: none takes less than its longest path.
        const double paths = m_seconds / cost;
        const double most = m_sample > 0.0 ? 2.0 * paths : std::clamp(m_seconds / kFirstCost, paths, 2.0 * paths);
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
        m_allSpent += seconds;
        m_allTraced += double(paths);
        ++m_dispatches;
    }
    // Every pixel was traced.
    void End() { m_sample = m_spent / m_paths; }

    // The mean seconds per path of all parts.
    double PathSeconds() const { return m_allTraced > 0.0 ? m_allSpent / m_allTraced : 0.0; }
    int Dispatches() const { return m_dispatches; }

private:
    double m_seconds, m_firstCost;
    double m_sample = 0.0; // the last dispatch's seconds for one path of every pixel (0: none yet)
    // This dispatch: its pixels, the paths of each, and the seconds and paths
    // of its parts so far; then those of all parts.
    double m_pixels = 1.0, m_paths = 1.0, m_spent = 0.0, m_traced = 0.0;
    double m_allSpent = 0.0, m_allTraced = 0.0;
    int m_dispatches = 0;
};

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
inline constexpr double kLightCost = 5e-9;
inline constexpr uint64_t kMaxLightTests = 660000;

// The most analytic lights the GPU devices take with paths of up to `maxDepth`
// bounces.
inline uint64_t MaxAnalyticLights(int maxDepth) { return kMaxLightTests / uint64_t(std::max(maxDepth, 0) + 1); }

// Empty when the GPU devices take a scene of `lights` analytic lights, else
// the error.
inline std::string LightLimitError(uint32_t lights, int maxDepth)
{
    if (lights <= MaxAnalyticLights(maxDepth)) return {};
    return std::format("too many lights for the GPU: every ray tests each of the scene's {} lights, and the GPU devices "
                       "take at most {} with a maximum depth of {}; use emissive geometry for some, or a lower depth",
                       lights, MaxAnalyticLights(maxDepth), maxDepth);
}

} // namespace prism::device::gpu
