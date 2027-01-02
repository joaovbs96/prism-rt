#pragma once

// The volumes of a GPU scene: the content of the kernels' volume buffer
// (shaders/shared/gpu_volumes.h), its size limits, and the thread ranges that
// keep each submission of a scene with volumes short. API neutral.

#include "core/internal_export.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace prism::volume {
struct CoefficientTable;
struct Grid;
struct VolumeSet;
}

namespace prism::device::gpu {

// Where the parts of the volume buffer go (word offsets). Volumes that share
// a grid or a coefficient table share its words.
struct VolumeLayout {
    struct PlacedGrid {
        std::shared_ptr<const prism::volume::Grid> grid;
        uint64_t words = 0;
        uint64_t majorants = 0;
    };
    struct PlacedTable {
        std::shared_ptr<const prism::volume::CoefficientTable> table;
        uint64_t values = 0;
        uint64_t majorants = 0;
    };
    std::vector<PlacedGrid> grids;
    std::vector<PlacedTable> tables;
    uint32_t recordCapacity = 0; // records there is room for
    uint64_t words = 0;          // the whole buffer
    uint64_t bytes() const { return words * 4; }
};

// The layout of `set`; room for a few more records, so edits that keep the
// grids keep the buffer.
PRISM_INTERNAL_API VolumeLayout PlanVolumes(prism::volume::VolumeSet const& set);

// Whether some volume needs PRISM_FEATURE_VOLUME_MATERIALS: a table or an emission.
PRISM_INTERNAL_API bool HasVolumeMaterials(prism::volume::VolumeSet const& set);

// Whether a buffer of layout `held` can hold `wanted`, its grids and tables unchanged.
PRISM_INTERNAL_API bool SameVolumeGrids(VolumeLayout const& held, VolumeLayout const& wanted);

// The header and records of `set` (recordCapacity records, zero past the volumes): the
// volumes that attenuate, then the emission.
PRISM_INTERNAL_API std::vector<uint32_t> VolumeHeader(prism::volume::VolumeSet const& set, VolumeLayout const& layout,
                                                      int maxVolumeDepth);

// Empty when a volume buffer of `bytes` can be bound and addressed (32-bit
// byte offsets; `maxBuffer`: the device's largest buffer, 0: not known) and
// fits in `free` bytes of device memory beside the `others` still to be
// allocated, else the reason (AllocationError's when the memory is short).
PRISM_INTERNAL_API std::string VolumeMemoryError(uint64_t bytes, uint64_t maxBuffer, uint64_t free, uint64_t others);

// Cuts a dispatch into ranges of threads, one submission each, so that none
// runs into the driver's time-out: few threads first, then up to twice as many
// per range while they stay near kTargetSeconds, from the costliest range of
// the last pass. A range lasts as long as its longest path, however few its
// threads: where that takes the target, ranges of m_least and of twice as many
// threads run in turn, and the larger size stays if its threads cost less.
class VolumeRanges {
public:
    static constexpr double kTargetSeconds = 0.05;
    static constexpr double kLongestSeconds = 0.5;       // a longer range shrinks the next ones to the target
    static constexpr uint32_t kMinThreads = 1u << 10;
    static constexpr uint32_t kFirstThreads = 1u << 13;  // for the target, at most, in the first dispatch
    static constexpr uint32_t kMaxThreads = 1u << 17;

    // A new view or scene: nothing is known of its cost.
    void reset() { *this = {}; }
    // Threads of the next range (a multiple of 64).
    uint32_t next() const
    {
        if (inTurn()) return m_least << (m_tried % 2u);
        const double most = m_known ? kMaxThreads : std::max(kFirstThreads, m_size);
        return std::max(kMinThreads, uint32_t(std::min({m_fits, 2.0 * m_size, most})) / 64u * 64u);
    }
    // A range of `threads` threads took `seconds`. Fewer threads than next()
    // (a dispatch's end) tell nothing of the cost of one.
    void note(uint32_t threads, double seconds)
    {
        const uint32_t size = next();
        if (threads < size && seconds <= kLongestSeconds) return;
        const double cost = seconds / double(threads);
        double& highest = size < kFirstThreads && seconds < 0.5 * kTargetSeconds ? m_short : m_highest;
        highest = std::max(highest, cost);
        if (seconds > kLongestSeconds) {
            compare(0.0);
        } else if (inTurn()) {
            m_costs[m_tried++ % 2u] += cost;
            if (seconds < 0.25 * kTargetSeconds) // a cheap region tells nothing of the others
                compare(m_least);
            else if (m_tried == 4u)
                compare(m_costs[1] > 0.75 * m_costs[0]     ? 0.5 * m_least
                        : seconds <= 0.5 * kLongestSeconds ? 2.0 * m_least
                                                           : double(m_least));
        }
        m_size = size;
        m_fits = kTargetSeconds / std::max({cost, m_previous, 1e-12});
        if (!inTurn() && seconds >= 0.5 * kTargetSeconds && seconds <= 0.5 * kLongestSeconds)
            compare(std::max({double(kMinThreads), double(m_least), 0.5 * size}));
    }
    void endDispatch() { m_known = true; }
    // Another pass over the view, whose dispatches each trace a part of it.
    void nextPass()
    {
        const double highest = m_highest > 0.0 ? m_highest : m_short;
        if (highest == 0.0) return;
        m_previous = highest;
        m_highest = m_short = 0.0;
        m_fits = kTargetSeconds / m_previous;
    }

private:
    bool inTurn() const { return m_least > 0u && (m_tried > 0u || m_fits <= 2.0 * m_least); }
    // Compares ranges of `least` threads with twice as many, twice each; the target alone below kMinThreads.
    void compare(double least)
    {
        m_least = least < kMinThreads ? 0u : uint32_t(std::min(least, 0.5 * kMaxThreads)) / 64u * 64u;
        m_tried = 0;
        m_costs[0] = m_costs[1] = 0.0;
    }
    uint32_t m_size = kMinThreads; // the last range's
    double m_fits = kMinThreads;   // threads the target allows
    uint32_t m_least = 0, m_tried = 0;
    double m_costs[2] = {};        // seconds per thread of the two sizes, summed
    // The highest cost of a thread in the last pass and in this one; m_short: in
    // small short ranges, mostly their longest path, used when no other ran.
    double m_previous = 0.0, m_highest = 0.0, m_short = 0.0;
    bool m_known = false;
};

} // namespace prism::device::gpu
