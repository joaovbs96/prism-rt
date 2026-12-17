#pragma once

// The Metal device's and denoiser's memory budget and allocation failures.
// Metal on unified memory pages allocations beyond the device's working set
// instead of failing them, and returns nil only past its limits: the device
// checks its large allocations against the budget first, and turns a nil
// allocation into an error instead of using it.

#include <cstdint>
#include <cstdlib>
#include <format>
#include <stdexcept>
#include <string>
#include <string_view>

namespace prism::device::metal {

// An allocation that failed or does not fit the budget. The text names "out
// of device memory", which a failed render reports as
// prism::ErrorCode::OutOfMemory.
struct OutOfDeviceMemory : std::runtime_error {
    explicit OutOfDeviceMemory(std::string const& what)
        : std::runtime_error("PrismRT Metal: out of device memory: " + what)
    {
    }
};

// What an allocation holds, for the allocation-failure test hook.
enum class Allocation { Scene, Structure, Denoise };

// Test hook (PRISM_TEST_GPU_ALLOCATION_FAILURE=scene|structure|denoise): the
// allocations of that kind fail as Metal fails them (nil).
inline bool TestAllocationFails(Allocation kind)
{
    const char* value = std::getenv("PRISM_TEST_GPU_ALLOCATION_FAILURE");
    if (!value || !*value) return false;
    const std::string_view name = kind == Allocation::Scene ? "scene"
        : kind == Allocation::Structure                    ? "structure"
                                                            : "denoise";
    return name == value;
}

// The bytes the device may hold: its recommended working set, or less
// with the test hook PRISM_TEST_GPU_MEMORY_BUDGET_MIB.
inline uint64_t MemoryBudget(uint64_t recommendedWorkingSet)
{
    if (const char* value = std::getenv("PRISM_TEST_GPU_MEMORY_BUDGET_MIB"); value && *value) {
        char* end = nullptr;
        const unsigned long long mib = std::strtoull(value, &end, 10);
        if (end != value && *end == '\0') return uint64_t(mib) << 20;
    }
    return recommendedWorkingSet;
}

// Throws OutOfDeviceMemory when `needed` more bytes, with `released` of the
// allocated ones freed first, would take the device past its budget.
inline void RequireBudget(std::string_view what, uint64_t needed, uint64_t released, uint64_t allocated,
                          uint64_t budget)
{
    const uint64_t held = allocated > released ? allocated - released : 0;
    if (held + needed <= budget) return;
    throw OutOfDeviceMemory(std::format("{}: {} MiB needed, {} MiB free of the device's {} MiB budget", what,
                                        (needed + (1u << 20) - 1) >> 20, held < budget ? (budget - held) >> 20 : 0,
                                        budget >> 20));
}

} // namespace prism::device::metal
