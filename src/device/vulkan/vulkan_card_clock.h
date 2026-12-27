#pragma once

// Places the card's timestamps on the clock of core/frame_timeline.h. A device has one only while
// the timeline is recorded.

#include "core/frame_timeline.h"
#include "vulkan_api.h"

#include <cstdint>
#include <mutex>
#include <vector>

namespace prism::device::vulkan {

// The calibrated timestamps extension the device offers, to enable at its
// creation; null without one.
const char* CalibratedTimestampsExtension(std::vector<VkExtensionProperties> const& offered);

class CardClock {
public:
    // `extension`: CalibratedTimestampsExtension, enabled on `device`; null:
    // a stage is placed by the end of its submission, with a larger error.
    CardClock(VkInstance instance, VkPhysicalDevice physical, VkDevice device, uint32_t queueFamily,
              const char* extension);
    // Records a stage that ran from ticks[0] to ticks[1], in a submission made
    // at `submitted` and found finished at `finished` (frame_timeline::Now).
    void Record(frame_timeline::Event event, uint64_t const ticks[2], int64_t submitted, int64_t finished);

private:
    bool Calibrate(int64_t now);

    VkDevice m_device;
    double m_period = 1.0; // nanoseconds per tick
    uint64_t m_mask = ~uint64_t(0);
    PFN_vkGetCalibratedTimestampsEXT m_getTimestamps = nullptr;
    std::mutex m_mutex;
    // One moment on both clocks, with its error.
    uint64_t m_cardTicks = 0;
    int64_t m_hostTime = 0;
    uint64_t m_deviation = 0;
    bool m_calibrated = false;
};

} // namespace prism::device::vulkan
