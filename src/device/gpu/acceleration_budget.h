#pragma once

// Memory checks of the Vulkan acceleration structure build: the
// device-local memory a build allocates against what the heap has free.
// Pure arithmetic, so the checks can be tested without a device.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <string>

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
// (VK_EXT_memory_budget). PRISM_GPU_FREE_MEMORY_MIB lowers it (a test hook:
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

} // namespace prism::device::gpu
