#pragma once

// The sizes of the parts of a dispatch that could outlast the display driver's
// time limit (two seconds on Windows), such as one sample of a large image of
// dense scattering media. Each is sized from the slowest part before it.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

namespace prism::device::gpu {

class PartSizes {
public:
    // The GPU seconds assumed per path of the first part, and the fewest of
    // the later ones until every pixel was traced: costly ones may follow.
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
        // A part takes at least its longest walk's time: smaller parts than
        // the first save little, so they may take twice as long.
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
