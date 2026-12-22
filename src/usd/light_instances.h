#pragma once

// What both front ends (src/usd/usd_loader.cpp, src/hydra/bridge/lights.cpp)
// share about UsdLux lights and instancing: a light in a prototype shines from
// every visible instance, a dome lights the scene once.

#include "renderer/logger.h"

#include <pxr/usd/sdf/path.h>

#include <string>
#include <vector>

namespace prism::usd {

// `path`: the dome, in the instance that places it.
inline void WarnInstancedDome(PXR_NS::SdfPath const& path)
{
    const std::string name = path.GetString();
    prism::logging::Current().warnOnce("lights", "instancedDome|" + name,
        "dome light <" + name + "> lies in a prototype with several instances; it lights the scene once, as placed here");
}

// Whether a light's link collection, which `match` evaluates on a path,
// includes a prim. `paths`: the prim in the native prototypes it lies in,
// innermost first, then in the scene. A collection of a light inside a
// prototype names that prototype's prims (/__Prototype_<n>/...): of every instance.
template <class Match>
bool LinkIncludes(Match const& match, std::vector<PXR_NS::SdfPath> const& paths)
{
    if (paths.size() > 1) {
        const bool elsewhere = match(PXR_NS::SdfPath("/__Prototype_"));
        for (size_t i = 0; i + 1 < paths.size(); ++i)
            if (match(paths[i]) != elsewhere) return !elsewhere;
    }
    return match(paths.back());
}

} // namespace prism::usd
