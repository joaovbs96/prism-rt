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
// allocated, else the reason.
PRISM_INTERNAL_API std::string VolumeMemoryError(uint64_t bytes, uint64_t maxBuffer, uint64_t free, uint64_t others);

// Cuts a dispatch into ranges of threads, one submission each, so that none
// runs into the driver's time-out: few threads first, then up to twice as many
// per range while they stay near kTargetSeconds, from the costliest range of
// the last dispatch.
class VolumeRanges {
public:
    static constexpr double kTargetSeconds = 0.05;
    static constexpr uint32_t kMinThreads = 1u << 10;
    static constexpr uint32_t kFirstThreads = 1u << 13;  // at most, in the first dispatch
    static constexpr uint32_t kMaxThreads = 1u << 17;

    // A new view or scene: nothing is known of its cost.
    void reset() { *this = {}; }
    // Threads of the next range (a multiple of 64).
    uint32_t next() const { return m_threads; }
    // A range of next() threads took `seconds` (fewer at a dispatch's end).
    void note(double seconds)
    {
        const double cost = seconds / double(m_threads);
        m_highest = std::max(m_highest, cost);
        resize(std::max(cost, m_previous));
    }
    void endDispatch()
    {
        m_previous = m_highest;
        m_highest = 0.0;
        m_known = true;
        resize(m_previous);
    }

private:
    void resize(double cost)
    {
        const double fits = cost > 0.0 ? kTargetSeconds / cost : double(kMaxThreads);
        const double limit = std::min({fits, 2.0 * m_threads, double(m_known ? kMaxThreads : kFirstThreads)});
        m_threads = std::max(kMinThreads, uint32_t(limit) / 64u * 64u);
    }
    uint32_t m_threads = kMinThreads;
    double m_highest = 0.0, m_previous = 0.0;
    bool m_known = false;
};

} // namespace prism::device::gpu
