// The viewport defaults (viewport_defaults.h).

#include "renderer/viewport_defaults.h"

#include "device/denoiser.h"

#include <prism/defaults.h>

namespace prism::defaults {

bool ViewportDenoise() { return kViewportDenoise && device::DenoisingAvailable(); }

bool ViewportPreviewDenoise() { return kViewportPreviewDenoise && device::DenoisingAvailable(); }

} // namespace prism::defaults
