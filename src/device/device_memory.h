#pragma once

// GPU devices out of memory: the error both GPU devices throw when an
// allocation fails or does not fit the device's budget, and the test hooks
// that make them fail. A render that fails with it reports
// prism::ErrorCode::OutOfMemory (GpuRenderDevice, by its text), --device auto
// renders on the CPU instead, and a GPU denoiser that throws it leaves the
// render to the CPU denoiser.

#include <cstdint>
#include <cstdlib>
#include <format>
#include <stdexcept>
#include <string>
#include <string_view>

namespace prism::device {

// The text reads "PrismRT <device>: out of device memory: <what>".
struct OutOfDeviceMemory : std::runtime_error {
    OutOfDeviceMemory(std::string_view device, std::string_view what)
        : std::runtime_error(std::format("PrismRT {}: out of device memory: {}", device, what))
    {
    }
};

// What an allocation holds, for the allocation-failure test hook.
enum class Allocation { Scene, Structure, Denoise };

// Test hook (PRISM_TEST_GPU_ALLOCATION_FAILURE=scene|structure|denoise): the
// device's allocations of that kind fail as the driver fails them.
inline bool TestAllocationFails(Allocation kind)
{
    const char* value = std::getenv("PRISM_TEST_GPU_ALLOCATION_FAILURE");
    if (!value || !*value) return false;
    const std::string_view name = kind == Allocation::Scene ? "scene"
        : kind == Allocation::Structure                    ? "structure"
                                                            : "denoise";
    return name == value;
}

// The bytes the device may hold: `deviceBudget`, or less with the test hook
// PRISM_TEST_GPU_MEMORY_BUDGET_MIB.
inline uint64_t MemoryBudget(uint64_t deviceBudget)
{
    if (const char* value = std::getenv("PRISM_TEST_GPU_MEMORY_BUDGET_MIB"); value && *value) {
        char* end = nullptr;
        const unsigned long long mib = std::strtoull(value, &end, 10);
        if (end != value && *end == '\0') return uint64_t(mib) << 20;
    }
    return deviceBudget;
}

// Throws OutOfDeviceMemory when `needed` more bytes, with `released` of the
// `allocated` ones freed first, would take the device past `budget`, or when
// `fails` (an allocation-failure test hook). The error names the memory
// needed and free.
inline void RequireBudget(std::string_view device, std::string_view what, uint64_t needed, uint64_t released,
                          uint64_t allocated, uint64_t budget, bool fails = false)
{
    const uint64_t held = allocated > released ? allocated - released : 0;
    if (!fails && held + needed <= budget) return;
    throw OutOfDeviceMemory(device, std::format("{}: {} MiB needed, {} MiB free of the device's {} MiB budget", what,
                                                (needed + (1u << 20) - 1) >> 20,
                                                held < budget ? (budget - held) >> 20 : 0, budget >> 20));
}

} // namespace prism::device
