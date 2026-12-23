// The machine as the self-test's report describes it. No user or host name.
#pragma once

#include "selftest/report.h"

namespace prism::selftest {

// Operating system, processor and memory.
Section SystemSection();

// The graphics cards a GPU device could use, as the system lists them.
struct GpuList {
    std::vector<Section> sections;  // one per device, or a note
    int cards = 0;                  // hardware GPUs listed
    int usable = 0;                 // of those, with what the device needs
    std::string why;      // why no card is listed or usable
    bool broken = false;  // the system failed to list them
};

// Every Vulkan physical device with the driver, limits and features PrismRT uses.
GpuList VulkanDevices(bool disabled);
#ifdef PRISM_HAS_METAL
GpuList MetalDevices(bool disabled);
#endif

} // namespace prism::selftest
