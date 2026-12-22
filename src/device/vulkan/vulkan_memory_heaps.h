#pragma once

// Which of a device's memory heaps and types the Vulkan device budgets and
// maps. Only the property tables are read, so no device or loader is needed.
// Heap 0 is not necessarily device-local: with resizable BAR, RADV lists
// system memory first, and it can be larger than the video memory.

#include <vulkan/vulkan.h>

#include <cstdint>

namespace prism::device::vulkan {

// The largest device-local heap, the first of equal ones. A table without a
// device-local heap, which the specification rules out, gives its largest
// heap, so the index and the budgets taken from it stay usable.
inline uint32_t LargestDeviceLocalHeap(VkPhysicalDeviceMemoryProperties const& memory)
{
    uint32_t best = 0;
    bool bestLocal = false;
    for (uint32_t h = 0; h < memory.memoryHeapCount; ++h) {
        const bool local = (memory.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
        if ((local && !bestLocal) ||
            (local == bestLocal && memory.memoryHeaps[h].size > memory.memoryHeaps[best].size)) {
            best = h;
            bestLocal = local;
        }
    }
    return best;
}

// The first DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT type on the largest
// device-local heap (resizable BAR, or unified memory); ~0u when there is
// none. A smaller heap's window, such as a 256 MiB BAR, does not count.
inline uint32_t MappedDeviceLocalType(VkPhysicalDeviceMemoryProperties const& memory)
{
    const uint32_t heap = LargestDeviceLocalHeap(memory);
    const VkMemoryPropertyFlags needed = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if ((memory.memoryTypes[i].propertyFlags & needed) == needed && memory.memoryTypes[i].heapIndex == heap &&
            (memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT))
            return i;
    return ~0u;
}

} // namespace prism::device::vulkan
