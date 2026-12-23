// The GPU kernels' volume buffer (src/device/gpu/gpu_volumes.h): its layout
// and records, the memory check, the thread ranges of a dispatch, and the
// volume kernel feature. No GPU device is opened.
#include "device/gpu/gpu_volumes.h"
#include "device/gpu/kernel_features.h"
#include "device/gpu/shader_sources.h"
#include "scene/volume_grid.h"
#include "integrator/cpp/hlsl_math.h"
#include "integrator/volumes.h"
#include "shared/gpu_volumes.h"

#include <prism/defaults.h>

#include <algorithm>
#include <bit>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

using namespace prism::device::gpu;

namespace {
int failures = 0;
void Check(bool ok, std::string const& what)
{
    if (!ok) {
        std::fprintf(stderr, "FAILED: %s\n", what.c_str());
        ++failures;
    }
}

void Layout()
{
    const std::vector<float> values(4 * 4 * 4, 2.0f);
    const auto a = prism::volume::DenseGrid({4, 4, 4}, values.data(), prism::Matrix4d());
    const auto b = prism::volume::DenseGrid({2, 4, 4}, values.data(), prism::Matrix4d());
    prism::volume::VolumeSet set;
    for (auto const& grid : {a, b, a})
        set.volumes.push_back(prism::volume::PlaceDefault(grid, prism::Matrix4d(), {1.0f, 2.0f, 3.0f},
                                                          {0.5f, 0.5f, 0.5f}, 0.25f, 1.0f));
    const VolumeLayout layout = PlanVolumes(set);
    Check(layout.grids.size() == 2, "volumes of one grid share its words");
    uint64_t end = kVolumeHeaderWords + uint64_t(layout.recordCapacity) * kVolumeRecordWords;
    for (auto const& grid : layout.grids) {
        Check(grid.words >= end && grid.words % 8 == 0, "grids are apart and aligned to 32 bytes");
        Check(grid.majorants >= grid.words + grid.grid->words.size(), "the majorants follow their grid");
        end = grid.majorants + grid.grid->majorant.size();
    }
    Check(layout.words >= end, "the buffer holds every grid");

    const std::vector<uint32_t> words = VolumeHeader(set, layout, 12);
    Check(words[kVolumeWordCount] == 3 && words[kVolumeWordMaxDepth] == 12, "the header's count and depth");
    auto record = [&](int v, int word) { return words[kVolumeHeaderWords + size_t(v) * kVolumeRecordWords + word]; };
    Check(record(0, kVolumeRecordGrid) == layout.grids[0].words * 4 &&
              record(1, kVolumeRecordGrid) == layout.grids[1].words * 4 &&
              record(2, kVolumeRecordGrid) == record(0, kVolumeRecordGrid),
          "the records' grid byte offsets");
    Check(record(1, kVolumeRecordMajorant) == layout.grids[1].majorants, "the records' majorant offsets");
    Check(std::bit_cast<float>(record(0, 24)) == 0.25f && std::bit_cast<float>(record(0, 25)) == 3.0f,
          "the records' anisotropy and majorant scale");

    prism::volume::VolumeSet edited;
    edited.volumes = set.volumes;
    edited.volumes[0].g = 0.0f;
    Check(SameVolumeGrids(layout, PlanVolumes(edited)), "an edit of a coefficient keeps the grids");
    edited.volumes.erase(edited.volumes.begin() + 1);
    Check(!SameVolumeGrids(layout, PlanVolumes(edited)), "a removed grid changes the layout");
    Check(!HasVolumeMaterials(set), "volumes in proportion to their field need no material code");
}

void Materials()
{
    const std::vector<float> values(4 * 4 * 4, 2.0f);
    const auto grid = prism::volume::DenseGrid({4, 4, 4}, values.data(), prism::Matrix4d());
    auto table = std::make_shared<prism::volume::CoefficientTable>();
    table->intervals = 4;
    table->scale = 2.0f;
    table->values.assign(5 * 6, 1.0f);
    table->majorant.assign(grid->majorant.size(), 2.0f);
    // An emission, two volumes of one table, a volume without.
    prism::volume::VolumeSet set;
    for (int i = 0; i < 4; ++i)
        set.volumes.push_back(prism::volume::PlaceDefault(grid, prism::Matrix4d(), {1.0f, 1.0f, 1.0f},
                                                          {0.0f, 0.0f, 0.0f}, 0.25f * float(i), 1.0f));
    set.volumes[0].emission = true;
    set.volumes[1].table = set.volumes[2].table = table;
    Check(HasVolumeMaterials(set), "tables and emission need the material code");
    const VolumeLayout layout = PlanVolumes(set);
    Check(layout.grids.size() == 1 && layout.tables.size() == 1, "volumes of one table share it");
    auto const& placed = layout.tables[0];
    Check(placed.values >= layout.grids[0].majorants + grid->majorant.size() &&
              placed.majorants >= placed.values + table->values.size() &&
              layout.words >= placed.majorants + table->majorant.size(),
          "the tables follow the grids");
    const std::vector<uint32_t> words = VolumeHeader(set, layout, 12);
    Check(words[kVolumeWordCount] == 3 && words[kVolumeWordEmissionCount] == 1, "the header's counts");
    auto record = [&](int v, int word) { return words[kVolumeHeaderWords + size_t(v) * kVolumeRecordWords + word]; };
    Check(std::bit_cast<float>(record(0, 24)) == 0.25f && std::bit_cast<float>(record(3, 24)) == 0.0f,
          "the emission follows the volumes");
    Check(record(0, kVolumeRecordTableSize) == 4 && record(1, kVolumeRecordTable) == placed.values &&
              std::bit_cast<float>(record(0, kVolumeRecordTableScale)) == 2.0f &&
              record(0, kVolumeRecordMajorant) == placed.majorants && std::bit_cast<float>(record(0, 25)) == 1.0f,
          "a record with a table");
    Check(record(2, kVolumeRecordTableSize) == 0 && record(2, kVolumeRecordMajorant) == layout.grids[0].majorants,
          "a record without a table");
    prism::volume::VolumeSet edited;
    edited.volumes = set.volumes;
    edited.volumes[1].table = std::make_shared<prism::volume::CoefficientTable>(*table);
    Check(!SameVolumeGrids(layout, PlanVolumes(edited)), "another table changes the layout");
}

void Memory()
{
    constexpr uint64_t mib = uint64_t(1) << 20, gib = mib << 10;
    Check(VolumeMemoryError(64 * mib, 0, gib, 128 * mib).empty(), "a small grid fits");
    Check(!VolumeMemoryError(900 * mib, 0, gib, 200 * mib).empty(), "grids and the scene beside them");
    Check(VolumeMemoryError(2 * gib, 0, gib, 0).starts_with("out of device memory"), "more than the free memory");
    Check(!VolumeMemoryError(4 * gib, 0, 64 * gib, 0).empty(), "more than 32-bit byte offsets reach");
    Check(!VolumeMemoryError(3 * gib, 2 * gib, 64 * gib, 0).empty(), "more than the device's largest buffer");
}

struct Dispatched {
    uint32_t ranges = 0, largest = 0;
    double longest = 0.0;
};

// A dispatch of `threads` threads whose ranges take seconds(first, count).
Dispatched Dispatch(VolumeRanges& ranges, uint32_t threads, std::function<double(uint32_t, uint32_t)> const& seconds)
{
    Dispatched result;
    for (uint32_t first = 0; first < threads;) {
        const uint32_t n = std::min(ranges.next(), threads - first);
        Check(n > 0, "a range has threads");
        const double s = seconds(first, n);
        ranges.note(n, s);
        first += n;
        ++result.ranges;
        result.largest = std::max(result.largest, n);
        result.longest = std::max(result.longest, s);
    }
    ranges.endDispatch();
    return result;
}

void Ranges()
{
    // Threads that take turns: each adds its cost.
    auto each = [](double cost) { return [cost](uint32_t, uint32_t n) { return n * cost; }; };
    constexpr double kTarget = 1.01 * VolumeRanges::kTargetSeconds;
    VolumeRanges cheap;
    Check(cheap.next() == VolumeRanges::kMinThreads, "the first range is the smallest");
    // Nothing is known of its paths: a higher event cap needs a smaller one.
    Check(uint64_t(VolumeRanges::kMinThreads) * kMaxVolumeScatters <= 1u << 20, "the events of the smallest range");
    Check(kMaxVolumeScatters == prism::defaults::kMaxVolumeDepth, "the limit of a path's events in volumes");
    Dispatch(cheap, 1u << 20, each(1e-9));
    cheap.nextPass();
    Dispatch(cheap, 1u << 20, each(1e-9));
    Check(cheap.next() == VolumeRanges::kMaxThreads, "cheap threads reach the largest range");
    const uint32_t full = cheap.next();
    cheap.note(64, 0.04);
    Check(cheap.next() == full, "a dispatch's short last range tells nothing of the cost");
    cheap.reset();
    for (int i = 0; i < 4; ++i) Dispatch(cheap, 1u << 18, [](uint32_t, uint32_t n) { return 1e-3 + n * 1e-9; });
    cheap.nextPass();
    Check(cheap.next() == VolumeRanges::kMaxThreads, "the first small ranges do not shrink the next pass's");

    VolumeRanges costly;
    double longest = 0.0;
    for (int i = 0; i < 4; ++i) {
        longest = std::max(longest, Dispatch(costly, 1u << 18, each(1e-5)).longest);
        costly.nextPass();
    }
    Check(longest <= kTarget, "costly threads stay within the target");
    Check(costly.next() % 64 == 0, "ranges are whole workgroups");

    // A costly region: the range shrinks at once and stays small in the next dispatch and pass.
    VolumeRanges mixed;
    Dispatch(mixed, 1u << 20, each(1e-7));
    mixed.nextPass();
    Dispatch(mixed, 1u << 20, each(1e-7));
    mixed.nextPass();
    mixed.note(mixed.next(), mixed.next() * 2e-5);
    Check(mixed.next() * 2e-5 <= kTarget, "a costly range shrinks the next one");
    mixed.endDispatch();
    Check(mixed.next() * 2e-5 <= kTarget, "the next dispatch remembers it");
    Dispatch(mixed, 1u << 20, each(1e-7));
    mixed.nextPass();
    Check(mixed.next() * 2e-5 <= kTarget, "the next pass remembers it");
    mixed.reset();
    Check(mixed.next() == VolumeRanges::kMinThreads, "a reset starts small again");

    // Threads side by side: a range takes its longest path, more than the target, and little per thread.
    auto path = [](uint32_t, uint32_t n) { return 0.06 + n * 1e-7; };
    VolumeRanges parallel;
    const Dispatched first = Dispatch(parallel, 1u << 21, path);
    Check(first.ranges < 64 && first.largest == VolumeRanges::kMaxThreads && first.longest < 0.1,
          "ranges as long as one path grow while their threads cost less: " + std::to_string(first.ranges));
    parallel.nextPass();
    const Dispatched second = Dispatch(parallel, 1u << 21, path);
    Check(second.ranges < 32, "the next pass keeps the size: " + std::to_string(second.ranges));

    // The target is out of reach and more threads take longer in proportion: about the fewest threads.
    VolumeRanges slow;
    for (int i = 0; i < 3; ++i) {
        const Dispatched d = Dispatch(slow, 1u << 16, each(1e-4));
        Check(d.largest <= 2 * VolumeRanges::kMinThreads, "threads that take turns do not grow a long range");
        slow.nextPass();
    }

    // Cheap rows above the long paths: the later passes keep the size that the long paths need.
    auto rows = [](uint32_t at, uint32_t n) { return at + n <= (1u << 19) ? 1e-3 + n * 1e-9 : 0.06 + n * 1e-7; };
    VolumeRanges image;
    Dispatched last;
    for (int i = 0; i < 4; ++i) {
        last = Dispatch(image, 1u << 21, rows);
        image.nextPass();
    }
    Check(last.ranges < 64 && last.longest <= VolumeRanges::kLongestSeconds,
          "cheap rows do not shrink the ranges of the long paths: " + std::to_string(last.ranges));
}

void Feature()
{
    Check((kAllKernelFeatures & kFeatureVolumes) == 0u, "the full kernel has no volumes");
    Check(KernelFeatureDefines(kAllKernelFeatures | kFeatureVolumes) == "#define PRISM_FEATURE_VOLUMES 1\n",
          "the volume define");
    Check((kAllKernelFeatures & kFeatureVolumeMaterials) == 0u, "the full kernel has no volume materials");
    Check(AbsentKernelFeatures(kAllKernelFeatures) == "none", "volumes are not an absent feature");
    std::string plain, volumes, error;
    Check(AssembleShader("gpu/kernel.hlsl", {"gpu/vulkan"}, "", &plain, &error), error);
    Check(AssembleShader("gpu/kernel.hlsl", {"gpu/vulkan"}, "", &volumes, &error, false, true), error);
    Check(plain.find("pnanovdb_") == std::string::npos, "a kernel without volumes holds no grid code");
    Check(volumes.find("pnanovdb_") != std::string::npos, "a kernel with volumes holds the grid code");
}
} // namespace

int main()
{
    Layout();
    Materials();
    Memory();
    Ranges();
    Feature();
    if (failures) return 1;
    std::printf("gpu volumes: ok\n");
    return 0;
}
