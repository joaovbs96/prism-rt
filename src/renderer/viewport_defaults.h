#pragma once

// Defaults of the interactive viewport (the Hydra delegate) that depend on
// what the installation provides.

#include "core/internal_export.h"

namespace prism::defaults {

// prism:denoise:enabled in the viewport: defaults::kViewportDenoise when the
// denoiser library loads, else false.
PRISM_INTERNAL_API bool ViewportDenoise();

} // namespace prism::defaults
