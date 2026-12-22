#pragma once

// The volume material bound to a UsdVol volume, for both front ends: the
// material prim's volume terminal as a MaterialX document, which the scene
// (CLI) or MaterialService::ResolveVolume (Hydra) compiles into a
// VolumeShader (material/volume_shader.h).

#include "core/internal_export.h"

#include <pxr/imaging/hd/dataSourceTypeDefs.h>
#include <pxr/usd/sdf/path.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace prism::material { class VolumeShader; }

namespace prism::materials {

struct VolumeMaterialDocument {
    std::string document;             // MaterialX XML; empty: `problem` says why
    std::vector<std::string> fields;  // the fields its network reads (geompropvalue names)
    std::string problem;
};

// What the volume output of `primDataSource` (a material prim's) reads as:
// the mtlx render context's network, else the universal one's. Nothing when
// the material has no volume output.
PRISM_USD_INTERNAL_API std::optional<VolumeMaterialDocument> ReadVolumeMaterial(
    pxr::HdContainerDataSourceHandle const& primDataSource, pxr::SdfPath const& materialPath,
    std::string const& libraries);

// The problem of a network node that no MaterialX library defines.
PRISM_USD_INTERNAL_API std::string UnknownVolumeNode(std::string const& node, std::string const& type);

// The problem of a volume output of another render context only.
PRISM_USD_INTERNAL_API std::string OtherVolumeContext(std::string const& context);

struct VolumeMaterial {
    std::shared_ptr<const material::VolumeShader> shader;  // null: `problem`
    std::vector<std::string> fields;
    std::string problem;
};

} // namespace prism::materials
