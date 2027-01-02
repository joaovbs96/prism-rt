// The heap and memory type the Vulkan device picks from the property tables
// (src/device/vulkan/vulkan_memory_heaps.h). No GPU needed.

#include "device/vulkan/vulkan_memory_heaps.h"

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>

using namespace prism::device::vulkan;

namespace {

int failures = 0;

void check(bool condition, std::string const& what)
{
    if (condition) return;
    std::cerr << "FAILED: " << what << '\n';
    ++failures;
}

VkPhysicalDeviceMemoryProperties table(std::initializer_list<VkMemoryHeap> heaps,
                                       std::initializer_list<VkMemoryType> types)
{
    VkPhysicalDeviceMemoryProperties memory{};
    for (VkMemoryHeap const& heap : heaps) memory.memoryHeaps[memory.memoryHeapCount++] = heap;
    for (VkMemoryType const& type : types) memory.memoryTypes[memory.memoryTypeCount++] = type;
    return memory;
}

} // namespace

int main()
{
    constexpr VkDeviceSize MiB = 1ull << 20, GiB = 1ull << 30;
    constexpr VkMemoryHeapFlags system = 0, video = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    constexpr VkMemoryPropertyFlags local = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    constexpr VkMemoryPropertyFlags host =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    constexpr VkMemoryPropertyFlags cached = host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

    // RADV with full resizable BAR: system memory is heap 0 and larger than
    // the video memory.
    const auto radv = table({{32 * GiB, system}, {16 * GiB, video}},
                            {{local, 1}, {host, 0}, {local | host, 1}, {cached, 0}});
    check(LargestDeviceLocalHeap(radv) == 1, "RADV: the video memory, not the larger system memory");
    check(MappedDeviceLocalType(radv) == 2, "RADV: the mapped type of the video memory");

    // NVIDIA without full resizable BAR: the only mappable device-local type
    // is on the 256 MiB heap.
    const auto window = table({{8 * GiB, video}, {24 * GiB, system}, {256 * MiB, video}},
                              {{0, 1}, {local, 0}, {local, 0}, {host, 1}, {cached, 1}, {local | host, 2}});
    check(LargestDeviceLocalHeap(window) == 0, "BAR window: the video memory");
    check(MappedDeviceLocalType(window) == ~0u, "BAR window: no mapped type");

    // NVIDIA with full resizable BAR.
    const auto resizable = table({{24 * GiB, video}, {32 * GiB, system}},
                                 {{0, 1}, {local, 0}, {host, 1}, {cached, 1}, {local | host, 0}});
    check(LargestDeviceLocalHeap(resizable) == 0, "resizable BAR: the video memory");
    check(MappedDeviceLocalType(resizable) == 4, "resizable BAR: the mapped type");

    // An integrated GPU: one heap, device-local and host-visible.
    const auto unified = table({{16 * GiB, video}}, {{local, 0}, {local | host, 0}, {local | cached, 0}});
    check(LargestDeviceLocalHeap(unified) == 0, "unified memory: the only heap");
    check(MappedDeviceLocalType(unified) == 1, "unified memory: the first mapped type");

    // Equal device-local heaps: the first.
    const auto equal = table({{8 * GiB, video}, {8 * GiB, video}}, {{local | host, 1}, {local | host, 0}});
    check(LargestDeviceLocalHeap(equal) == 0, "equal heaps: the first");
    check(MappedDeviceLocalType(equal) == 1, "equal heaps: the type on the first");

    // No device-local heap: the largest heap, and no mapped type.
    const auto none = table({{1 * GiB, system}, {4 * GiB, system}}, {{host, 0}, {host, 1}});
    check(LargestDeviceLocalHeap(none) == 1, "no device-local heap: the largest heap");
    check(MappedDeviceLocalType(none) == ~0u, "no device-local heap: no mapped type");
    const auto empty = table({}, {});
    check(LargestDeviceLocalHeap(empty) == 0, "no heap: index 0");
    check(MappedDeviceLocalType(empty) == ~0u, "no heap: no mapped type");

    return failures == 0 ? 0 : 1;
}
