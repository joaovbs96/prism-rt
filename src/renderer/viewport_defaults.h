#pragma once

// Defaults of the interactive viewport (the Hydra delegate) that depend on
// what the installation provides.

#include "core/internal_export.h"

namespace prism::defaults {

// prism:denoise:enabled in the viewport: defaults::kViewportDenoise when the
// denoiser library loads, else false.
PRISM_INTERNAL_API bool ViewportDenoise();

// prism:preview:denoise (direct-light previews in the viewport):
// kViewportPreviewDenoise when the denoiser library loads, else false.
inline constexpr bool kViewportPreviewDenoise = false;
PRISM_INTERNAL_API bool ViewportPreviewDenoise();

} // namespace prism::defaults
