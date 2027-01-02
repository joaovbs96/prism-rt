#pragma once

// UsdGeomBasisCurves as both USD loaders read them (from Hydra data sources or
// from the stage), and the prism::CurvesDesc both convert them to.

#include "usd/usd_mesh_source.h"

#include <prism/scene.h>

#include <string>
#include <utility>
#include <vector>

namespace prism::usd {

struct UsdCurvesSource {
    pxr::VtIntArray curveVertexCounts, curveIndices;
    pxr::TfToken type, basis, wrap;  // empty: USD's fallbacks (cubic, bezier, nonperiodic)
    UsdPrimvarData points;           // VtVec3fArray or VtVec3dArray
    UsdPrimvarData widths;           // primvars:widths over widths
    UsdPrimvarData normals;          // primvars:normals over normals
    // The other primvars (inherited constant ones included); points, widths,
    // normals and namespaced names are skipped.
    std::vector<std::pair<pxr::TfToken, UsdPrimvarData>> primvars;
};

// The curves' description, viewing the source's arrays. False (with a warning)
// when they cannot render; `warnings` also names, with the prim's `path`, what
// renders differently (normals, unauthored widths).
PRISM_USD_INTERNAL_API bool CurvesDescOf(UsdCurvesSource const& source, std::string const& path,
                                         prism::CurvesDesc* desc, std::vector<std::string>* warnings);

} // namespace prism::usd
