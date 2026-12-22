// The machine as the self-test's report describes it. No user or host name.
#pragma once

#include "selftest/report.h"

namespace prism::selftest {

// Operating system, processor and memory.
Section SystemSection();

// One section per Vulkan physical device (driver, limits and features PrismRT
// uses), or one with a note when there is none.
std::vector<Section> VulkanSections(bool disabled);

} // namespace prism::selftest
