#include "gpu_volumes.h"

#include "acceleration_budget.h"
#include "device/volume_record.h"
#include "shared/gpu_volumes.h"

#include <bit>
#include <cstdlib>
#include <cstring>
#include <format>

namespace prism::device::gpu {

namespace {

// Lookups of one path sample and of one submission. A thread's own bound is
// far below a second; a submission stops soon after its bound, however many
// threads it has. PRISM_GPU_VOLUME_STEP_LIMIT lowers the first (a test hook).
constexpr uint32_t kStepLimit = 1u << 18;
constexpr uint32_t kSubmissionLimit = 1u << 30;

uint32_t StepLimit()
{
    const char* value = std::getenv("PRISM_GPU_VOLUME_STEP_LIMIT");
    const long limit = value && *value ? std::atol(value) : 0;
    return limit > 0 ? uint32_t(std::min<long>(limit, kStepLimit)) : kStepLimit;
}

// NanoVDB aligns grids to 32 bytes.
uint64_t Aligned(uint64_t words) { return (words + 7) / 8 * 8; }

} // namespace

VolumeLayout PlanVolumes(prism::volume::VolumeSet const& set)
{
    VolumeLayout layout;
    layout.recordCapacity = std::bit_ceil(std::max(16u, uint32_t(set.volumes.size())));
    layout.words = Aligned(kVolumeHeaderWords + uint64_t(layout.recordCapacity) * kVolumeRecordWords);
    for (auto const& placed : set.volumes) {
        const bool known = std::any_of(layout.grids.begin(), layout.grids.end(),
                                       [&](auto const& g) { return g.grid == placed.grid; });
        if (known) continue;
        VolumeLayout::PlacedGrid grid{placed.grid, layout.words, 0};
        grid.majorants = grid.words + Aligned(placed.grid->words.size());
        layout.words = grid.majorants + Aligned(placed.grid->majorant.size());
        layout.grids.push_back(std::move(grid));
    }
    for (auto const& placed : set.volumes) {
        const bool known = std::any_of(layout.tables.begin(), layout.tables.end(),
                                       [&](auto const& t) { return t.table == placed.table; });
        if (!placed.table || known) continue;
        VolumeLayout::PlacedTable table{placed.table, layout.words, 0};
        table.majorants = table.values + Aligned(placed.table->values.size());
        layout.words = table.majorants + Aligned(placed.table->majorant.size());
        layout.tables.push_back(std::move(table));
    }
    return layout;
}

bool HasVolumeMaterials(prism::volume::VolumeSet const& set)
{
    return std::any_of(set.volumes.begin(), set.volumes.end(),
                       [](auto const& placed) { return placed.table || placed.emission; });
}

bool SameVolumeGrids(VolumeLayout const& held, VolumeLayout const& wanted)
{
    return held.recordCapacity == wanted.recordCapacity && held.words == wanted.words &&
        std::equal(held.grids.begin(), held.grids.end(), wanted.grids.begin(), wanted.grids.end(),
                   [](auto const& a, auto const& b) { return a.grid == b.grid; }) &&
        std::equal(held.tables.begin(), held.tables.end(), wanted.tables.begin(), wanted.tables.end(),
                   [](auto const& a, auto const& b) { return a.table == b.table; });
}

std::vector<uint32_t> VolumeHeader(prism::volume::VolumeSet const& set, VolumeLayout const& layout, int maxVolumeDepth)
{
    std::vector<uint32_t> words(kVolumeHeaderWords + size_t(layout.recordCapacity) * kVolumeRecordWords, 0u);
    const auto emissions = uint32_t(std::count_if(set.volumes.begin(), set.volumes.end(),
                                                  [](auto const& placed) { return placed.emission; }));
    words[kVolumeWordCount] = uint32_t(set.volumes.size()) - emissions;
    words[kVolumeWordEmissionCount] = emissions;
    words[kVolumeWordMaxDepth] = uint32_t(std::max(0, maxVolumeDepth));
    words[kVolumeWordStepLimit] = StepLimit();
    words[kVolumeWordSubmissionLimit] = kSubmissionLimit;
    uint32_t next[] = {0u, words[kVolumeWordCount]}; // records of volumes and of emission
    for (auto const& placed : set.volumes) {
        uint32_t* out = words.data() + kVolumeHeaderWords + size_t(next[placed.emission]++) * kVolumeRecordWords;
        const VolumeRecord r = MakeVolumeRecord(placed);
        // The order gpu_volume_record (shaders/gpu/gpu_volumes.hlsl) reads.
        const float floats[] = {r.toIndex0.x, r.toIndex0.y, r.toIndex0.z, r.toIndex0.w, r.toIndex1.x, r.toIndex1.y,
                                r.toIndex1.z, r.toIndex1.w, r.toIndex2.x, r.toIndex2.y, r.toIndex2.z, r.toIndex2.w,
                                r.boxMin.x, r.boxMin.y, r.boxMin.z, r.boxMax.x, r.boxMax.y, r.boxMax.z,
                                r.sigmaA.x, r.sigmaA.y, r.sigmaA.z, r.sigmaS.x, r.sigmaS.y, r.sigmaS.z,
                                r.g, r.majorantScale};
        std::memcpy(out, floats, sizeof(floats));
        out[26] = r.cellsX;
        out[27] = r.cellsY;
        out[28] = r.cellsZ;
        const float cell[] = {r.cellSize.x, r.cellSize.y, r.cellSize.z};
        std::memcpy(out + 29, cell, sizeof(cell));
        for (auto const& grid : layout.grids)
            if (grid.grid == placed.grid) {
                out[kVolumeRecordGrid] = uint32_t(grid.words * 4);
                out[kVolumeRecordMajorant] = uint32_t(grid.majorants);
            }
        out[kVolumeRecordTableSize] = r.tableSize;
        std::memcpy(out + kVolumeRecordTableScale, &r.tableScale, sizeof(float));
        for (auto const& table : layout.tables)
            if (table.table == placed.table) {
                out[kVolumeRecordTable] = uint32_t(table.values);
                out[kVolumeRecordMajorant] = uint32_t(table.majorants);
            }
    }
    return words;
}

std::string VolumeMemoryError(uint64_t bytes, uint64_t maxBuffer, uint64_t free, uint64_t others)
{
    const uint64_t addressable = (uint64_t(1) << 32) - 4096;
    const uint64_t limit = maxBuffer ? std::min(maxBuffer, addressable) : addressable;
    if (bytes > limit)
        return std::format("the scene's volume grids take {} and the GPU kernels read at most {}", MemorySize(bytes),
                           MemorySize(limit));
    if (bytes > free || others > free - bytes)
        return AllocationError(std::format("the scene's volume grids need {} of GPU memory beside {} for the rest of "
                                           "the scene, and {} is free",
                                           MemorySize(bytes), MemorySize(others), MemorySize(free)), 0);
    return {};
}

} // namespace prism::device::gpu
