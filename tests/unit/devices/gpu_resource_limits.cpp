// The device limits of the Vulkan scene checks (src/device/gpu/resource_limits.h):
// - the image array's capacity from the descriptor limits (update-after-bind
//   or not), less the set's other descriptors, capped;
// - PRISM_VULKAN_MAX_IMAGES lowers the limit, and the error names the counts;
// - the allocation count refuses at the limit (less the reserved ones),
//   counts frees, stays exact across threads, and names the counts;
// - a scene's allocation estimate fails before any upload when it alone
//   exceeds the limit.
// No GPU needed.

#include "device/gpu/resource_limits.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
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
    setEnv("PRISM_VULKAN_MAX_IMAGES", nullptr);
    setEnv("PRISM_VULKAN_MAX_ALLOCATIONS", nullptr);

    // Capacity: the smallest of the per-stage and per-set image limits and
    // of the resources left after the other bindings, at most the cap.
    {
        ImageLimits nvidia;
        nvidia.updateAfterBind = true;
        nvidia.perStageSampledImages = 1048576;
        nvidia.perSetSampledImages = 1048576;
        nvidia.perStageResources = 4294967295u;
        nvidia.otherResources = 42;
        check(ImageCapacity(nvidia) == kImageCapacityCap, "large limits give the cap");
        ImageLimits small = nvidia;
        small.updateAfterBind = false;
        small.perStageSampledImages = 16384;
        small.perSetSampledImages = 65536;
        check(ImageCapacity(small) == 16384, "the per-stage limit bounds the capacity");
        small.perSetSampledImages = 8192;
        check(ImageCapacity(small) == 8192, "the per-set limit bounds the capacity");
        small.perStageResources = 4096;
        check(ImageCapacity(small) == 4096 - 42, "the other bindings' resources are taken from the per-stage resources");
        small.perStageResources = 10;
        check(ImageCapacity(small) == 0, "no resources left: no images");
        ImageLimits huge = nvidia;
        huge.perStageSampledImages = huge.perSetSampledImages = 4294967295u;
        check(ImageCapacity(huge) == kImageCapacityCap, "a driver reporting 2^32 - 1 gets the cap");
        check(kImageCapacityCap > 4096, "the cap is above the former fixed array of 4096 images");
    }

    // The limit and its error.
    {
        check(EffectiveImageLimit(1048576) == 1048576, "without the hook the limit is the capacity");
        check(ImageLimitError(6834, 1048576, 1048576, false).empty(), "a scene under the limit passes");
        check(ImageLimitError(4096, 4096, 4096, false).empty(), "a scene at the limit passes");
        const std::string over = ImageLimitError(5000, 4096, 4096, false);
        check(contains(over, "too many images for the Vulkan device: 5000 images, the limit is 4096"),
              "the error names the counts: " + over);
        check(contains(over, "descriptor limit"), "the error names the device's limit: " + over);
        check(contains(ImageLimitError(5000, 4096, 4096, true), "5000 or more images"),
              "before the MDL images the count is a lower bound");
        setEnv("PRISM_VULKAN_MAX_IMAGES", "0");
        check(EffectiveImageLimit(1048576) == 0, "PRISM_VULKAN_MAX_IMAGES=0 lowers the limit to 0");
        const std::string hooked = ImageLimitError(1, 0, 1048576, false);
        check(contains(hooked, "1 images, the limit is 0 (PRISM_VULKAN_MAX_IMAGES)"),
              "the error names the hook: " + hooked);
        setEnv("PRISM_VULKAN_MAX_IMAGES", "999999999");
        check(EffectiveImageLimit(4096) == 4096, "the hook never raises the limit");
        setEnv("PRISM_VULKAN_MAX_IMAGES", "many");
        check(EffectiveImageLimit(4096) == 4096, "a hook that is not a number is ignored");
        setEnv("PRISM_VULKAN_MAX_IMAGES", nullptr);
    }

    // Allocation counting.
    {
        AllocationCount count;
        count.setLimit(8, 3);
        check(count.limit() == 8 && count.usable() == 5, "the reserved allocations are left out");
        int acquired = 0;
        while (count.acquire()) ++acquired;
        check(acquired == 5 && count.live() == 5, "acquire stops at the usable count");
        check(count.takeRefused() && !count.takeRefused(), "the refusal is reported once");
        const std::string error = count.limitError();
        check(contains(error, "too many GPU memory allocations for the Vulkan device: 5 are in use and the driver "
                              "allows 8 (3 kept for other users of the device)"),
              "the error names the counts: " + error);
        count.release();
        check(count.live() == 4 && count.acquire(), "a release makes room for one more");
        for (int i = 0; i < 10; ++i) count.release();
        check(count.live() == 0, "releases never go below zero");
        count.setFailed(4096);
        check(count.failed() == 4096 && count.failed() == 4096, "a failed allocation is noted until it is cleared");
        count.setFailed(0);
        check(count.failed() == 0, "and no longer after that");

        AllocationCount unlimited;
        for (int i = 0; i < 10000; ++i) check(unlimited.acquire(), "without a known limit nothing is refused");
        check(unlimited.live() == 10000, "without a limit allocations are still counted");

        AllocationCount shared;
        shared.setLimit(4096, 256);
        std::vector<std::thread> threads;
        std::vector<int> taken(8, 0);
        for (int t = 0; t < 8; ++t)
            threads.emplace_back([&, t] {
                for (int i = 0; i < 1000; ++i)
                    if (shared.acquire()) ++taken[size_t(t)];
            });
        for (auto& thread : threads) thread.join();
        int sum = 0;
        for (int n : taken) sum += n;
        check(sum == 3840 && shared.live() == 3840, "threads together take exactly the usable count (took " +
                                                        std::to_string(sum) + ")");

        check(AllocationCount::EffectiveLimit(4096) == 4096 && !AllocationCount::Hooked(), "no hook: the driver's limit");
        setEnv("PRISM_VULKAN_MAX_ALLOCATIONS", "40");
        check(AllocationCount::EffectiveLimit(4096) == 40 && AllocationCount::Hooked(),
              "PRISM_VULKAN_MAX_ALLOCATIONS lowers the limit");
        check(contains(shared.limitError(), "(PRISM_VULKAN_MAX_ALLOCATIONS)"), "the error names the hook");
        setEnv("PRISM_VULKAN_MAX_ALLOCATIONS", nullptr);
    }

    // A scene's estimate against the limit.
    {
        SceneAllocations udimScene;
        udimScene.images = 6834;
        udimScene.structures = 3393;
        udimScene.buffers = 32;
        check(udimScene.total() == 10259, "the estimate adds images, structures and buffers");
        const std::string error = SceneAllocationError(udimScene, 4096 - 256, 4096);
        check(contains(error, "the scene needs 10259 or more (6834 images, 3393 acceleration structures, 32 buffers) "
                              "and the driver allows 4096"),
              "the error names the counts: " + error);
        check(SceneAllocationError(udimScene, 0, 0).empty(), "no known limit: no error");
        SceneAllocations small{100, 20, 32};
        check(SceneAllocationError(small, 3840, 4096).empty(), "a small scene fits");
    }

    if (failures) return 1;
    std::cout << "gpu resource limit checks passed\n";
    return 0;
}
