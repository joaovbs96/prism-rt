#pragma once

// The sizes of the parts a dispatch is traced in. The display driver resets
// a device whose dispatch runs too long (two seconds on Windows), which one
// sample of a large image of dense scattering media could. Each part is
// sized from the times of those before it, never beyond what the slowest
// allows.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

namespace prism::device::gpu {

class PartSizes {
public:
    // GPU seconds a path is assumed to take in the first part of pixels not
    // traced yet, and at least in the later ones until all of them were:
    // those before may not have shown the pixels that cost most.
    static constexpr double kFirstCost = 1.5e-5, kUnmeasuredCost = 4e-6;
    static constexpr double kFewestPaths = 1024.0;

    // A part should take about `seconds`; 0: every dispatch is one part.
    explicit PartSizes(double seconds) : m_seconds(seconds) {}

    // The pixels of the next part, of `rest` left with `paths` paths each.
    size_t Next(size_t rest, size_t paths) const
    {
        if (!(m_seconds > 0.0)) return rest;
        double cost = std::max(m_expected, m_slowest);
        if (!m_measured) cost = std::max(cost, m_slowest > 0.0 ? kUnmeasuredCost : kFirstCost);
        // A part never takes less than its longest walk: parts smaller than
        // the first one save little, so they may take twice the time.
        if (cost > kFirstCost) cost = std::max(kFirstCost, 0.5 * cost);
        const double size = std::max(m_seconds / cost, kFewestPaths) / double(paths);
        // The rest in equal parts of whole thread groups.
        const size_t parts = std::max<size_t>(size_t(std::ceil(double(rest) / size)), 1);
        return std::min(rest, ((rest + parts - 1) / parts + 63) / 64 * 64);
    }
    // A part of `paths` paths took `seconds`.
    void Traced(size_t paths, double seconds)
    {
        m_slowest = std::max(m_slowest, seconds / double(paths));
        ++m_dispatches;
    }
    // Every pixel was traced; the next sample expects the slowest part's cost.
    void EndSample()
    {
        m_expected = std::exchange(m_slowest, 0.0);
        m_measured = true;
    }
    // Only some of the pixels follow, perhaps those that cost most.
    void PixelsChanged() { m_measured = false; }

    int Dispatches() const { return m_dispatches; }

private:
    double m_seconds;
    double m_expected = 0.0, m_slowest = 0.0; // per path: of the last sample's slowest part, of this one's so far
    bool m_measured = false;
    int m_dispatches = 0;
};

} // namespace prism::device::gpu
