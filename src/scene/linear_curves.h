#pragma once

// Linear curves (curve_conversion.h) as Embree round linear curves.

#include "core/internal_export.h"

#include <embree4/rtcore.h>

namespace prism::curves {

// The filter of a round linear curve geometry with ConvertedCurves as its user
// data. Curves are thin: a ray that starts inside a tube, or on it and goes into
// it (a transmission through a fibre, a shadow ray to a light behind it), leaves
// it without a hit. Embree reports the exits, with the outward normal along the ray.
//
// Embree's distances are too rough for long pieces, so the hits it finds are taken from
// round_cone.h, as on the GPU: their u and normal, and in `v`, which these curves do not
// use, what to add to the distance (a filter may not make it longer itself).
PRISM_INTERNAL_API void LeavingFilter(RTCFilterFunctionNArguments const* args);

} // namespace prism::curves
