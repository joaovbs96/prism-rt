#pragma once

// What both front ends (src/usd/usd_loader.cpp, src/hydra/bridge/lights.cpp)
// share about UsdLux lights and instancing: a light in a prototype shines from
// every visible instance, a dome lights the scene once.

#include "renderer/logger.h"

#include <pxr/base/gf/matrix3d.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/prim.h>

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

// Whether an instance has scale 0, a common way to hide it: a normalized light would keep its
// power there.
inline bool HiddenByScale(PXR_NS::GfMatrix4d const& world)
{
    return world.ExtractRotationMatrix() == PXR_NS::GfMatrix3d(0.0);
}

// The native prototype (/__Prototype_<n>) a prim lies in; empty: none.
inline PXR_NS::SdfPath NativePrototype(PXR_NS::SdfPath const& path)
{
    return PXR_NS::UsdPrim::IsPathInPrototype(path) ? path.GetPrefixes().front() : PXR_NS::SdfPath();
}

// A drawn prim in one namespace (a native prototype or the scene): its path, then the
// PointInstancers that draw it from a prototype elsewhere, innermost first.
using LinkPaths = std::vector<PXR_NS::SdfPath>;

// The namespace to match a prim with a light's link collection in: a light in a native
// prototype names the prims there (of every instance), other lights the scene's. `scopes`: the
// prim in the native prototypes it lies in, innermost first, then in the scene.
inline LinkPaths const& LinkScope(std::vector<LinkPaths> const& scopes, PXR_NS::SdfPath const& lightPrototype)
{
    if (!lightPrototype.IsEmpty())
        for (LinkPaths const& paths : scopes)
            if (paths.back().HasPrefix(lightPrototype)) return paths;
    return scopes.back();
}

// Whether a link collection, which `match` evaluates on a path, includes a prim. A collection
// that names a PointInstancer (its answer there isn't that of the parent it shares with the
// prototype) names its instances.
template <class Match>
bool LinkIncludes(Match const& match, LinkPaths const& paths)
{
    bool included = match(paths.front());
    for (size_t i = 1; i < paths.size(); ++i)
        if (match(paths[i]) != included && match(paths[i - 1].GetCommonPrefix(paths[i])) == included)
            included = !included;
    return included;
}

} // namespace prism::usd
