#pragma once

// MDL's adapt_normal hook (backend option use_renderer_adapt_normal): which compiled materials need it.

#include "core/internal_export.h"

#include <mi/mdl_sdk.h>

namespace mdl {

// Whether a distribution function or the material's geometry takes a normal other than the state's own, normalised
// again or not (a
// normal map, bump, a parameter). Materials without one compile without the hook, so their code is the one
// without it. Anything the walk does not recognise counts as a set normal.
bool SetsNormals(mi::neuraylib::ICompiled_material const* material);

// transmissionCrossesTriangle (shaders/integrator/shading_normal.h) for the CPU's shading state.
PRISM_INTERNAL_API bool TransmissionCrossesTriangle(mi::Float32_3 const& n, mi::Float32_3 const& ng,
                                                    mi::Float32_3 const& k1, mi::Float32_3 const& k2);

} // namespace mdl
