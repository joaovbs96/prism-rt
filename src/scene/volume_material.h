#pragma once

// A volume under a MaterialX volume material (material/volume_shader.h) as
// placed volumes: the extinction, and the emission of its own field.

#include "core/internal_export.h"
#include "scene/volume_grid.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace prism::material { class VolumeShader; }

namespace prism::volume {

struct MaterialFields {
    // The volume's field of a name, or null: it has none.
    std::function<std::shared_ptr<const Grid>(std::string const& name)> find;
    // The grid whose active voxels' box constant coefficients fill.
    std::shared_ptr<const Grid> domain;
};

struct MaterialVolumes {
    // False: the material's extinction cannot be rendered (the notes say
    // why) and the default volume stands in for it.
    bool supported = false;
    // Untransformed (Placed::worldToIndex is unset); `unit` converts media units.
    std::vector<Placed> placed;
    std::vector<std::string> notes;
};

PRISM_INTERNAL_API MaterialVolumes ApplyMaterial(material::VolumeShader const& shader, MaterialFields const& fields,
                                                 float unit);

} // namespace prism::volume
