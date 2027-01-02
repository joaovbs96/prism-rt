#pragma once

// Hair materials on geometry other than curves, for every device's scene
// preparation.

#include "core/internal_export.h"

class SceneManager;

namespace prism::device {

// Warns once per logger that an enabled placement other than curves has a
// material with a hair BSDF: the BSDF scatters at curve hits only, so the
// surface is empty and renders black (as MDL defines it).
PRISM_INTERNAL_API void WarnHairOnSurfaces(SceneManager& scene);

} // namespace prism::device
