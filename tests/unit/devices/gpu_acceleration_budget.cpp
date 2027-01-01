// The memory arithmetic of the Vulkan acceleration structure build
// (src/device/gpu/acceleration_budget.h). No GPU needed.

#include "device/gpu/acceleration_budget.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace prism::device::gpu;

namespace {

int failures = 0;

void check(bool condition, std::string const& what)
{
    if (condition) return;
    std::cerr << "FAILED: " << what << '\n';
    ++failures;
}

void setEnv(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

bool contains(std::string const& text, std::string const& part) { return text.find(part) != std::string::npos; }

} // namespace

int main()
{
    setEnv("PRISM_GPU_FREE_MEMORY_MIB", nullptr);
    constexpr uint64_t MiB = 1ull << 20, GB = 1000000000ull;

    // Free memory: the budget less the usage, never below zero.
    check(FreeDeviceMemory(8 * GB, 5 * GB) == 3 * GB, "budget less usage");
    check(FreeDeviceMemory(4 * GB, 5 * GB) == 0, "usage over the budget leaves nothing");
    // The test hook lowers it, and never raises it.
    setEnv("PRISM_GPU_FREE_MEMORY_MIB", "64");
    check(FreeDeviceMemory(8 * GB, 5 * GB) == 64 * MiB, "the hook lowers the free memory");
    check(FreeDeviceMemory(8 * GB, 8 * GB - 16 * MiB) == 16 * MiB, "the hook never raises it");
    setEnv("PRISM_GPU_FREE_MEMORY_MIB", "junk");
    check(FreeDeviceMemory(8 * GB, 5 * GB) == 3 * GB, "a malformed hook is ignored");
    setEnv("PRISM_GPU_FREE_MEMORY_MIB", nullptr);

    // The total counts every part.
    AccelerationMemory need;
    need.storage = 3 * GB;
    need.scratch = 1500000000ull;
    need.instances = 68 * 1000000ull;
    check(need.total() == 3 * GB + 1500000000ull + 68000000ull, "the total is the sum of the parts");

    // It fits exactly, and one byte more does not.
    check(AccelerationMemoryError(need, need.total()).empty(), "a build that fits exactly passes");
    const std::string error = AccelerationMemoryError(need, need.total() - 1);
    check(!error.empty(), "one byte short fails");
    check(contains(error, "out of device memory"), "the error maps to OutOfMemory: " + error);
    check(contains(error, "4.57 GB"), "the error gives the total needed: " + error);
    check(contains(error, "3.00 GB of structures"), "the error gives the structures: " + error);
    check(contains(error, "1.50 GB of build scratch"), "the error gives the scratch: " + error);
    check(contains(error, "68 MB of instances"), "the error gives the instances: " + error);
    check(contains(error, "--gpu-texture-budget-mib") && contains(error, "--device cpu"),
          "the error names the workarounds: " + error);
    const std::string none = AccelerationMemoryError(need, 0);
    check(contains(none, "0 MB is free"), "nothing free: " + none);

    // Sizes for messages.
    check(MemorySize(999999999ull) == "1000 MB", "just under 1 GB in MB: " + MemorySize(999999999ull));
    check(MemorySize(GB) == "1.00 GB", "1 GB");
    // 64-bit sizes do not wrap.
    AccelerationMemory huge;
    huge.storage = 6ull << 32;
    check(!AccelerationMemoryError(huge, 5ull << 32).empty(), "sizes past 32 bits compare correctly");

    // The scratch cap: 256 MiB, 10% of a smaller budget, the hook.
    setEnv("PRISM_GPU_AS_SCRATCH_MIB", nullptr);
    check(ScratchCap(0) == 256 * MiB, "no budget: 256 MiB");
    check(ScratchCap(12ull << 30) == 256 * MiB, "a 12 GiB budget: 256 MiB");
    check(ScratchCap(1ull << 30) == (1ull << 30) / 10, "a 1 GiB budget: a tenth of it");
    setEnv("PRISM_GPU_AS_SCRATCH_MIB", "1");
    check(ScratchCap(12ull << 30) == MiB, "the hook sets the cap");
    setEnv("PRISM_GPU_AS_SCRATCH_MIB", nullptr);

    // Chunks: consecutive, covering every build once, within the caps.
    auto covers = [](std::vector<BuildChunk> const& chunks, size_t builds) {
        size_t next = 0;
        for (BuildChunk const& chunk : chunks) {
            if (chunk.begin != next || chunk.end <= chunk.begin) return false;
            next = chunk.end;
        }
        return next == builds;
    };
    check(ChunkBuilds({}, {}, 100).empty(), "no builds, no chunks");
    {
        const std::vector<uint64_t> scratch{40, 40, 40, 10, 50};
        const auto chunks = ChunkBuilds(scratch, {1, 1, 1, 1, 1}, 100);
        check(covers(chunks, scratch.size()), "the chunks cover every build in order");
        check(chunks.size() == 2 && chunks[0].end == 2 && chunks[0].scratch == 80 && chunks[1].scratch == 100,
              "builds fill a chunk up to the cap exactly");
        check(SharedScratch(chunks, 30) == 100, "the shared scratch is the largest chunk's");
        check(SharedScratch(chunks, 300) == 300, "or the top level's when larger");
    }
    {
        // A build over the cap is a chunk of its own, between the others.
        const std::vector<uint64_t> scratch{10, 500, 10, 10};
        const auto chunks = ChunkBuilds(scratch, {1, 1, 1, 1}, 100);
        check(covers(chunks, scratch.size()) && chunks.size() == 3, "an oversize build stands alone");
        check(chunks[1].begin == 1 && chunks[1].end == 2 && chunks[1].scratch == 500, "the oversize chunk");
        check(SharedScratch(chunks, 0) == 500, "the buffer holds the oversize build");
    }
    {
        // The primitive cap splits builds that fit the scratch cap.
        const auto chunks = ChunkBuilds({1, 1, 1}, {6, 6, 6}, 1000, 12);
        check(chunks.size() == 2 && chunks[0].primitives == 12 && chunks[1].primitives == 6,
              "the primitive cap splits chunks");
        const auto big = ChunkBuilds({1, 1}, {kChunkPrimitives + 1, 5}, 1000);
        check(big.size() == 2 && big[0].end == 1, "a build over the primitive cap stands alone");
    }
    {
        // A zero cap: every build alone.
        const auto chunks = ChunkBuilds({1, 2, 3}, {1, 1, 1}, 0);
        check(chunks.size() == 3 && covers(chunks, 3), "a zero cap gives one chunk per build");
    }

    // Device limits.
    check(TopLevelLimitError(kMaxIndexedEntries, 0).empty(), "2^24 entries fit the 24-bit index");
    const std::string index = TopLevelLimitError(kMaxIndexedEntries + 1, 0);
    check(contains(index, "16777217") && contains(index, "24-bit"), "one entry more does not: " + index);
    check(TopLevelLimitError(1000, 1000).empty(), "entries up to maxInstanceCount fit");
    const std::string instances = TopLevelLimitError(1001, 1000);
    check(contains(instances, "maxInstanceCount") && contains(instances, "--device cpu"),
          "entries over maxInstanceCount: " + instances);
    check(contains(TopLevelLimitError(kMaxIndexedEntries + 1, 1ull << 32), "24-bit"),
          "a device limit above 2^24 leaves the index limit");
    check(BottomLevelLimitError(500, 500).empty() && BottomLevelLimitError(501, 0).empty(),
          "primitives within maxPrimitiveCount, or no limit known");
    check(contains(BottomLevelLimitError(501, 500), "maxPrimitiveCount"), "primitives over maxPrimitiveCount");
    check(SceneBufferLimitError("vertex positions", 4294967295ull, 4294967295ull).empty(), "a slot at the range fits");
    const std::string slot = SceneBufferLimitError("vertex positions", 4294967296ull, 4294967295ull);
    check(contains(slot, "vertex positions") && contains(slot, "4294967296") && contains(slot, "maxStorageBufferRange"),
          "a slot over the range: " + slot);
    check(SceneBufferLimitError("x", 1ull << 40, 0).empty(), "no range known");

    // A failed allocation.
    const std::string failed = AllocationError("cannot allocate the buffers", 2500000000ull);
    check(contains(failed, "out of device memory: cannot allocate the buffers (an allocation of 2.50 GB failed); "),
          "the error maps to OutOfMemory and names the step and the size: " + failed);
    check(contains(AllocationError("x", 48), "(an allocation of 48 bytes failed)"), "a small size in bytes");
    check(contains(AllocationError("x", 0), "out of device memory: x; "), "no size known");
    setEnv("PRISM_GPU_SIMULATE_ALLOCATION_FAILURE", nullptr);
    check(!SimulateAllocationFailure() && !SimulateAllocationFailure(), "without the hook no allocation fails");
    setEnv("PRISM_GPU_SIMULATE_ALLOCATION_FAILURE", "3");
    check(!SimulateAllocationFailure() && !SimulateAllocationFailure(), "the allocations before the third are made");
    check(SimulateAllocationFailure() && SimulateAllocationFailure(), "the third and every later one fail");
    setEnv("PRISM_GPU_SIMULATE_ALLOCATION_FAILURE", nullptr);
    check(!SimulateAllocationFailure(), "without the hook allocations are made again");
    setEnv("PRISM_GPU_SIMULATE_ALLOCATION_FAILURE", "2");
    check(!SimulateAllocationFailure() && SimulateAllocationFailure(), "and the count starts again");
    setEnv("PRISM_GPU_SIMULATE_ALLOCATION_FAILURE", nullptr);
    check(!SimulateAllocationFailure(), "the count starts again");
    setEnv("PRISM_GPU_SIMULATE_ALLOCATION_FAILURE", "2-3");
    check(!SimulateAllocationFailure() && SimulateAllocationFailure() && SimulateAllocationFailure() &&
          !SimulateAllocationFailure() && !SimulateAllocationFailure(), "only the second and the third fail");
    setEnv("PRISM_GPU_SIMULATE_ALLOCATION_FAILURE", nullptr);

    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "acceleration budget checks passed\n";
    return 0;
}
