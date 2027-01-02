#pragma once

// Checks of the Vulkan acceleration structure build: the device-local memory
// a build allocates against what the heap has free (the Metal device makes
// the same check against its recommended working set), the grouping of
// bottom-level builds into submissions that share one capped scratch buffer,
// and the device limits a scene must fit. Pure arithmetic, so the checks can
// be tested without a device.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <string>
#include <vector>

namespace prism::device::gpu {

// What a build allocates in device-local memory.
struct AccelerationMemory {
    uint64_t storage = 0;   // the structures built (bottom levels, split parts, top level)
    uint64_t scratch = 0;   // the build scratch allocated (and a blurring render's update scratch)
    uint64_t instances = 0; // the top level's instance records
    uint64_t total() const { return storage + scratch + instances; }
};

// A size for messages: GB from 1 GB up, MB below.
inline std::string MemorySize(uint64_t bytes)
{
    if (bytes >= 1000000000ull) return std::format("{:.2f} GB", double(bytes) / 1e9);
    return std::format("{:.0f} MB", double(bytes) / 1e6);
}

// Free device-local memory: the heap's budget less its usage
// (VK_EXT_memory_budget; on Metal the recommended working set less the
// device's current allocations). PRISM_GPU_FREE_MEMORY_MIB lowers it (a test hook:
// a small scene then meets the checks that a large one meets).
inline uint64_t FreeDeviceMemory(uint64_t heapBudget, uint64_t heapUsage)
{
    uint64_t free = heapBudget - std::min(heapBudget, heapUsage);
    const char* hook = std::getenv("PRISM_GPU_FREE_MEMORY_MIB");
    if (hook && *hook) {
        char* end = nullptr;
        const unsigned long long mib = std::strtoull(hook, &end, 10);
        if (end != hook && *end == 0) free = std::min<uint64_t>(free, uint64_t(mib) << 20);
    }
    return free;
}

// Empty when a build of `need` fits in `available` bytes of free device-local
// memory, else the error. Drivers often let device-local allocations exceed
// the budget and page them out, and a submission that then cannot keep them
// resident loses the device; failing here keeps that a clear error. The
// message names "out of device memory" (prism::ErrorCode::OutOfMemory).
inline std::string AccelerationMemoryError(AccelerationMemory const& need, uint64_t available)
{
    if (need.total() <= available) return {};
    return std::format("out of device memory: the acceleration structures need {} of GPU memory ({} of "
                       "structures, {} of build scratch, {} of instances) and {} is free; lower the texture "
                       "budget (--gpu-texture-budget-mib), close other programs that use the GPU, or render "
                       "with --device cpu",
                       MemorySize(need.total()), MemorySize(need.storage), MemorySize(need.scratch),
                       MemorySize(need.instances), MemorySize(available));
}

// The error of a step whose allocation of `bytes` (0: not known) failed. It
// names "out of device memory", as AccelerationMemoryError does.
inline std::string AllocationError(std::string const& step, uint64_t bytes)
{
    const std::string size = bytes < 1000000ull ? std::format("{} bytes", bytes) : MemorySize(bytes);
    return std::format("out of device memory: {}{}; lower the texture budget (--gpu-texture-budget-mib), close "
                       "other programs that use the GPU, or render with --device cpu",
                       step, bytes ? " (an allocation of " + size + " failed)" : std::string());
}

// Test hook: with PRISM_GPU_SIMULATE_ALLOCATION_FAILURE=<n>, the n-th
// allocation of GPU memory (1 the first) and every later one fail: true for
// those, which are then not made. <n>-<m>: only the n-th to the m-th, as on a
// device that has memory again once some is freed. The count starts again when
// it is unset.
inline bool SimulateAllocationFailure()
{
    static std::atomic<unsigned long long> allocations{0};
    const char* hook = std::getenv("PRISM_GPU_SIMULATE_ALLOCATION_FAILURE");
    char* end = nullptr;
    const unsigned long long first = hook ? std::strtoull(hook, &end, 10) : 0;
    if (!first) {
        allocations = 0;
        return false;
    }
    const unsigned long long last = *end == '-' ? std::strtoull(end + 1, nullptr, 10) : ~0ull;
    const unsigned long long allocation = ++allocations;
    return allocation >= first && allocation <= last;
}

// Test hook: with PRISM_GPU_SIMULATE_SUBMISSION_FAILURE=<n>, the n-th
// submission of a render (1 the first; a kernel, or a copy of its random
// states or sums) fails without losing the device: true for it, with the
// error; it is then not made. The count starts again when it is unset.
inline bool SimulateSubmissionFailure(std::string* error)
{
    static std::atomic<unsigned long long> submissions{0};
    const char* hook = std::getenv("PRISM_GPU_SIMULATE_SUBMISSION_FAILURE");
    const unsigned long long failing = hook ? std::strtoull(hook, nullptr, 10) : 0;
    if (!failing) submissions = 0;
    if (!failing || ++submissions != failing) return false;
    if (error) *error = "simulated submission failure (PRISM_GPU_SIMULATE_SUBMISSION_FAILURE)";
    return true;
}

// A run of consecutive bottom-level builds [begin, end) recorded in one
// submission, and the scratch and primitives they take together.
struct BuildChunk {
    size_t begin = 0, end = 0;
    uint64_t scratch = 0, primitives = 0;
};

// The most primitives one submission builds: it bounds the submission's
// length (a long one can run past the driver's timeout).
constexpr uint64_t kChunkPrimitives = 1ull << 23;

// The most build scratch the builds of one submission share: 256 MiB, or 10%
// of the heap's budget when that is less (all 256 MiB without a known budget).
// PRISM_GPU_AS_SCRATCH_MIB sets it (a test hook: a small scene then builds in
// several submissions).
inline uint64_t ScratchCap(uint64_t heapBudget)
{
    uint64_t cap = 256ull << 20;
    if (heapBudget) cap = std::min(cap, heapBudget / 10);
    const char* hook = std::getenv("PRISM_GPU_AS_SCRATCH_MIB");
    if (hook && *hook) {
        char* end = nullptr;
        const unsigned long long mib = std::strtoull(hook, &end, 10);
        if (end != hook && *end == 0) cap = uint64_t(mib) << 20;
    }
    return cap;
}

// Groups builds, in order, into chunks whose scratch (`scratch[i]`, aligned)
// adds up to at most `scratchCap` and whose primitives to at most
// `primitiveCap`. A build over either cap is a chunk of its own; every build
// is in exactly one chunk.
inline std::vector<BuildChunk> ChunkBuilds(std::vector<uint64_t> const& scratch,
                                           std::vector<uint64_t> const& primitives, uint64_t scratchCap,
                                           uint64_t primitiveCap = kChunkPrimitives)
{
    std::vector<BuildChunk> chunks;
    for (size_t i = 0; i < scratch.size(); ++i) {
        const uint64_t count = i < primitives.size() ? primitives[i] : 0;
        if (chunks.empty() || chunks.back().scratch + scratch[i] > scratchCap ||
            chunks.back().primitives + count > primitiveCap)
            chunks.push_back({i, i, 0, 0});
        BuildChunk& chunk = chunks.back();
        chunk.end = i + 1;
        chunk.scratch += scratch[i];
        chunk.primitives += count;
    }
    return chunks;
}

// The one scratch buffer the chunks and then the top level reuse: the
// largest of their scratch sizes.
inline uint64_t SharedScratch(std::vector<BuildChunk> const& chunks, uint64_t topScratch)
{
    uint64_t size = topScratch;
    for (BuildChunk const& chunk : chunks) size = std::max(size, chunk.scratch);
    return size;
}

// The instance custom index holds a top-level entry's index in 24 bits.
constexpr uint64_t kMaxIndexedEntries = 1ull << 24;

// Empty when a top level of `entries` fits the device's maxInstanceCount (0:
// none known) and the 24-bit instance index, else the error.
inline std::string TopLevelLimitError(uint64_t entries, uint64_t maxInstanceCount)
{
    const bool device = maxInstanceCount && maxInstanceCount < kMaxIndexedEntries;
    const uint64_t limit = device ? maxInstanceCount : kMaxIndexedEntries;
    if (entries <= limit) return {};
    return std::format("the scene has {} top-level instances (instances and their split parts) and the Vulkan "
                       "device takes at most {} ({}); render with --device cpu",
                       entries, limit, device ? "maxInstanceCount" : "a 24-bit instance index");
}

// Empty when a bottom level of `primitives` fits the device's
// maxPrimitiveCount (0: none known), else the error.
inline std::string BottomLevelLimitError(uint64_t primitives, uint64_t maxPrimitiveCount)
{
    if (!maxPrimitiveCount || primitives <= maxPrimitiveCount) return {};
    return std::format("a mesh of {} primitives exceeds the {} that one Vulkan acceleration structure takes "
                       "(maxPrimitiveCount); split the mesh or render with --device cpu",
                       primitives, maxPrimitiveCount);
}

// Empty when a scene buffer of `bytes`, bound whole, fits the device's
// maxStorageBufferRange (0: none known), else the error naming the buffer.
inline std::string SceneBufferLimitError(const char* name, uint64_t bytes, uint64_t maxRange)
{
    if (!maxRange || bytes <= maxRange) return {};
    return std::format("the scene's {} take {} bytes and the Vulkan device binds at most {} bytes per buffer "
                       "(maxStorageBufferRange); render with --device cpu", name, bytes, maxRange);
}
} // namespace prism::device::gpu
