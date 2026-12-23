#pragma once

// What a loader added to a scene, as gltf::LoadResult lists it (prism/gltf.h).

#include "core/internal_export.h"

#include <prism/scene.h>

#include <string>
#include <vector>

namespace prism::detail {

struct LoadedGeometry {
    std::vector<MeshId> meshes;         // the merged mesh first, when there is one
    std::vector<InstanceId> instances;  // its identity instance first
    size_t triangles = 0;               // of the distinct meshes, before refinement
    size_t materials = 0, failedMaterials = 0;
};

// Lists the meshes of `instances`. `merge` first makes those that the commit
// would bake into world space one triangle list, of the vertices the commit
// would make of each, so the image stays the same. Kept as they are: meshes
// placed more than once or as prototypes, displaced, refined or moving ones,
// curves, and placements with values of their own (primvars, a constant display
// colour, light links). The merged instance has a slot per material: geometry
// without one first, then by name as `materialNames` lists them.
PRISM_INTERNAL_API LoadedGeometry ListLoadedMeshes(Scene& scene, std::vector<InstanceId> const& instances,
                                                   std::vector<std::string> const& materialNames, bool merge);

} // namespace prism::detail
