#pragma once

// What both front ends (src/usd/usd_loader.cpp, src/hydra/bridge/lights.cpp)
// share about UsdLux lights in instanced prototypes: a light shines from
// every visible instance, a dome lights the scene once.

#include "renderer/logger.h"

#include <pxr/usd/sdf/path.h>

#include <string>

namespace prism::usd {

// `path`: the dome, in the instance that places it.
inline void WarnInstancedDome(PXR_NS::SdfPath const& path)
{
    const std::string name = path.GetString();
    prism::logging::Current().warnOnce("lights", "instancedDome|" + name,
        "dome light <" + name + "> lies in a prototype with several instances; it lights the scene once, as placed here");
}

} // namespace prism::usd
