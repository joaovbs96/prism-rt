// The memory arithmetic of the Vulkan acceleration structure build
// (src/device/gpu/acceleration_budget.h). No GPU needed.

#include "device/gpu/acceleration_budget.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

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

    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "acceleration budget checks passed\n";
    return 0;
}
