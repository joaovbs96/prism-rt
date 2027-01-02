#pragma once

// Device limits a scene's GPU resources are checked against: how many images
// the bindless image array holds, and how many device memory allocations the
// driver allows at once. Pure arithmetic and counting, so the checks can be
// tested without a device.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <string>

namespace prism::device::gpu {

// The largest image array a device gets, whatever its limits say: drivers
// report up to 2^32 - 1, and the layout's upper bound is not free on all of
// them.
inline constexpr uint32_t kImageCapacityCap = 1u << 20;

// The descriptor limits that bound the image array of one descriptor set.
struct ImageLimits {
    // The set is created with update-after-bind (the larger limits apply).
    bool updateAfterBind = false;
    // Sampled images per stage and per set (the update-after-bind ones when
    // updateAfterBind is set).
    uint32_t perStageSampledImages = 0;
    uint32_t perSetSampledImages = 0;
    // Resources per stage (all types), and how many of them the set's other
    // bindings (buffers, samplers, the acceleration structure) take.
    uint32_t perStageResources = 0;
    uint32_t otherResources = 0;
};

// The images the image array is declared with: the smallest limit, capped.
inline uint32_t ImageCapacity(ImageLimits const& limits)
{
    uint32_t capacity = std::min(limits.perStageSampledImages, limits.perSetSampledImages);
    const uint32_t resources = limits.perStageResources > limits.otherResources
        ? limits.perStageResources - limits.otherResources : 0u;
    capacity = std::min(capacity, resources);
    return std::min(capacity, kImageCapacityCap);
}

// A whole number from an environment variable (test hooks); `fallback` when
// it is unset or not a number.
inline uint64_t LimitFromEnvironment(const char* name, uint64_t fallback)
{
    const char* value = std::getenv(name);
    if (!value || !*value) return fallback;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(value, &end, 10);
    if (end == value || *end != 0) return fallback;
    return parsed;
}

// The image limit scenes are checked against: `capacity`, or a lower
// PRISM_VULKAN_MAX_IMAGES (a test hook that makes a small scene exceed it).
inline uint32_t EffectiveImageLimit(uint32_t capacity)
{
    return uint32_t(std::min<uint64_t>(capacity, LimitFromEnvironment("PRISM_VULKAN_MAX_IMAGES", capacity)));
}

// Empty when `images` fit `limit`, else the error with the counts. With
// `more`, the images of the MDL materials are still to come (the count is a
// lower bound).
inline std::string ImageLimitError(size_t images, uint32_t limit, uint32_t capacity, bool more)
{
    if (images <= limit) return {};
    return std::format("too many images for the Vulkan device: {}{} images, the limit is {}{}", images,
                       more ? " or more" : "", limit,
                       limit < capacity ? " (PRISM_VULKAN_MAX_IMAGES)" : " (the device's descriptor limit)");
}

// Live device memory allocations against the driver's limit
// (maxMemoryAllocationCount). Every allocation the device makes goes through
// acquire() and every free through release(); acquire() refuses at the limit,
// so the device fails with a clear error instead of the driver's
// VK_ERROR_TOO_MANY_OBJECTS or an out-of-memory. `reserved` allocations are
// left for those the device cannot count (libraries on the same device, the
// driver's own). Thread safe.
class AllocationCount {
public:
    void setLimit(uint32_t limit, uint32_t reserved)
    {
        m_limit = limit;
        m_reserved = std::min(reserved, limit);
    }
    // The allocations the device may hold at once (0: no limit known).
    uint32_t usable() const { return m_limit ? m_limit - m_reserved : 0u; }
    uint32_t limit() const { return m_limit; }
    uint32_t live() const { return m_live.load(); }
    // Counts one allocation; false (and counts nothing) at the limit.
    bool acquire()
    {
        uint32_t current = m_live.load();
        do {
            if (m_limit && current >= usable()) {
                m_refused.store(true);
                return false;
            }
        } while (!m_live.compare_exchange_weak(current, current + 1));
        return true;
    }
    void release()
    {
        uint32_t current = m_live.load();
        while (current > 0 && !m_live.compare_exchange_weak(current, current - 1)) {}
    }
    // An acquire() was refused since the last call (and clears it).
    bool takeRefused() { return m_refused.exchange(false); }
    // The bytes of the last allocation that failed for lack of memory, since
    // it was set to 0.
    uint64_t failed() const { return m_failed.load(); }
    void setFailed(uint64_t bytes) { m_failed.store(bytes); }
    // The error of a refused allocation.
    std::string limitError() const
    {
        return std::format("too many GPU memory allocations for the Vulkan device: {} are in use and the "
                           "driver allows {} ({} kept for other users of the device){}",
                           live(), m_limit, m_reserved, Hooked() ? " (PRISM_VULKAN_MAX_ALLOCATIONS)" : "");
    }

    // The driver's limit, or a lower PRISM_VULKAN_MAX_ALLOCATIONS (a test hook).
    static uint32_t EffectiveLimit(uint32_t deviceLimit)
    {
        return uint32_t(std::min<uint64_t>(deviceLimit, LimitFromEnvironment("PRISM_VULKAN_MAX_ALLOCATIONS", deviceLimit)));
    }
    static bool Hooked()
    {
        const char* value = std::getenv("PRISM_VULKAN_MAX_ALLOCATIONS");
        return value && *value;
    }

private:
    uint32_t m_limit = 0, m_reserved = 0;
    std::atomic<uint32_t> m_live{0};
    std::atomic<bool> m_refused{false};
    std::atomic<uint64_t> m_failed{0};
};

// The allocations a scene's preparation needs at least: one per image, one
// per bottom-level structure (one per prototype, and one per split
// instance's part) and its top level, and one per scene buffer.
struct SceneAllocations {
    uint64_t images = 0;
    uint64_t structures = 0;
    uint64_t buffers = 0;
    uint64_t total() const { return images + structures + buffers; }
};

// Empty when `need` fits the `usable` allocations (0: no limit known), else
// the error with the counts, before anything of the scene is uploaded.
inline std::string SceneAllocationError(SceneAllocations const& need, uint32_t usable, uint32_t limit)
{
    if (usable == 0 || need.total() <= usable) return {};
    return std::format("too many GPU memory allocations for the Vulkan device: the scene needs {} or more ({} images, "
                       "{} acceleration structures, {} buffers) and the driver allows {}{}",
                       need.total(), need.images, need.structures, need.buffers, limit,
                       AllocationCount::Hooked() ? " (PRISM_VULKAN_MAX_ALLOCATIONS)" : "");
}

} // namespace prism::device::gpu
