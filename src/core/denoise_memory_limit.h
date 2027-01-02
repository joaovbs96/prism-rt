#pragma once

// The range of the denoiser's memory limit (prism:denoise:memoryBudgetMiB).
// Both the settings and the device's denoisers read it, so it stands below
// both layers.

#include <algorithm>
#include <climits>

namespace prism::defaults {

// The denoiser's working memory is 0 (no limit) or at least this: OIDN's
// smallest tiles need nearly as much, so a lower limit would not be kept.
inline constexpr int kMinDenoiseMemoryBudgetMiB = 512;
inline int ClampDenoiseMemoryBudgetMiB(long long mib)
{
    return mib <= 0 ? 0 : int(std::clamp(mib, (long long)kMinDenoiseMemoryBudgetMiB, (long long)INT_MAX));
}

} // namespace prism::defaults
