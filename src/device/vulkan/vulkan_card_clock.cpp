#include "vulkan_card_clock.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace prism::device::vulkan {
namespace {

#if defined(_WIN32)
constexpr VkTimeDomainEXT kHostDomain = VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_EXT;
#else
constexpr VkTimeDomainEXT kHostDomain = VK_TIME_DOMAIN_CLOCK_MONOTONIC_EXT;
#endif
// The two clocks drift apart: a calibration serves this long, and its error
// grows by this fraction of its age.
constexpr int64_t kCalibrationNanoseconds = 50'000'000;
constexpr double kDrift = 1e-4;

} // namespace

const char* CalibratedTimestampsExtension(std::vector<VkExtensionProperties> const& offered)
{
    for (const char* name : {"VK_KHR_calibrated_timestamps", VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME})
        for (VkExtensionProperties const& extension : offered)
            if (std::strcmp(extension.extensionName, name) == 0) return name;
    return nullptr;
}

CardClock::CardClock(VkInstance instance, VkPhysicalDevice physical, VkDevice device, uint32_t queueFamily,
                     const char* extension)
    : m_device(device)
{
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    m_period = properties.limits.timestampPeriod;
    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
    if (queueFamily < count && families[queueFamily].timestampValidBits < 64)
        m_mask = (uint64_t(1) << families[queueFamily].timestampValidBits) - 1;
    if (!extension) return;
    const bool khr = std::strstr(extension, "KHR") != nullptr;
    auto getDomains = reinterpret_cast<PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsEXT>(vkGetInstanceProcAddr(
        instance, khr ? "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR"
                      : "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT"));
    if (!getDomains) return;
    count = 0;
    getDomains(physical, &count, nullptr);
    std::vector<VkTimeDomainEXT> domains(count);
    getDomains(physical, &count, domains.data());
    auto offers = [&](VkTimeDomainEXT domain) {
        return std::find(domains.begin(), domains.end(), domain) != domains.end();
    };
    if (offers(VK_TIME_DOMAIN_DEVICE_EXT) && offers(kHostDomain))
        m_getTimestamps = reinterpret_cast<PFN_vkGetCalibratedTimestampsEXT>(vkGetDeviceProcAddr(
            device, khr ? "vkGetCalibratedTimestampsKHR" : "vkGetCalibratedTimestampsEXT"));
}

bool CardClock::Calibrate(int64_t now)
{
    if (!m_getTimestamps) return false;
    if (m_calibrated && now - m_hostTime < kCalibrationNanoseconds) return true;
    m_calibrated = false;
    VkCalibratedTimestampInfoEXT infos[2] = {{VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT},
                                             {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT}};
    infos[0].timeDomain = VK_TIME_DOMAIN_DEVICE_EXT;
    infos[1].timeDomain = kHostDomain;
    // The best of a few: an interrupted one has a large deviation.
    for (int attempt = 0; attempt < 4; ++attempt) {
        uint64_t times[2] = {}, deviation = 0;
        if (m_getTimestamps(m_device, 2, infos, times, &deviation) != VK_SUCCESS) break;
        if (m_calibrated && deviation >= m_deviation) continue;
        m_cardTicks = times[0];
        m_hostTime = frame_timeline::FromTicks(times[1]);
        m_deviation = deviation;
        m_calibrated = true;
    }
    return m_calibrated;
}

void CardClock::Record(frame_timeline::Event event, uint64_t const ticks[2], int64_t submitted, int64_t finished)
{
    const auto duration = int64_t(double((ticks[1] - ticks[0]) & m_mask) * m_period);
    // Without a calibration the stage ends at most this long before `finished`.
    int64_t start = finished - duration, error = std::max<int64_t>(0, start - submitted);
    std::lock_guard lock(m_mutex);
    if (Calibrate(finished)) {
        // The signed distance on a counter of the valid bits.
        const uint64_t distance = (ticks[0] - m_cardTicks) & m_mask;
        const double age = distance > m_mask / 2 ? -double((m_cardTicks - ticks[0]) & m_mask) : double(distance);
        const int64_t placed = m_hostTime + int64_t(age * m_period);
        const int64_t bound = int64_t(m_deviation) + int64_t(std::abs(age) * m_period * kDrift);
        // A stage lies inside its submission: a calibration that says otherwise is wrong.
        if (placed >= submitted - bound && placed + duration <= finished + bound) {
            start = placed;
            error = bound;
        }
    }
    frame_timeline::RecordCard(event, start, duration, error);
}

} // namespace prism::device::vulkan
