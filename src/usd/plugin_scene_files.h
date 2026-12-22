#pragma once

// glTF and OBJ files as USD stages, through OpenUSD's file format plugins for
// them (docs/gltf.md, docs/obj.md), and the front ends' options on those stages.

#include "core/internal_export.h"

#include <prism/gltf.h>
#include <prism/usd.h>

#include <pxr/usd/sdf/path.h>

#include <string>
#include <vector>

namespace prism::usd {

struct PluginSceneStage {
    pxr::UsdStageRefPtr stage; // null: the plugin could not read the file
    // The plugin's errors, and its warnings about data of the file that it
    // dropped or replaced: what strict mode counts.
    std::vector<std::string> problems;
};

// Opens the file, and writes the plugin's messages to standard error. Selects a
// glTF `variant` (its name in the file) in the session layer, and throws
// Error(InvalidArgument) listing the file's variants for an unknown one.
PRISM_USD_INTERNAL_API PluginSceneStage OpenPluginScene(std::string const& path, std::string const& variant = {});

// Whether the stage has a mesh with faces, points or curves: a plugin writes an
// empty mesh for a primitive that it cannot read.
PRISM_USD_INTERNAL_API bool HasGeometry(pxr::UsdStageRefPtr const& stage);

// Multiplies the intensity of the stage's lights that a glTF file defines, in
// the session layer.
PRISM_USD_INTERNAL_API void ScaleGltfLights(pxr::UsdStageRefPtr const& stage, float scale);

struct GltfStageCamera {
    gltf::CameraInfo info; // the name and the index in the glTF file
    std::string node;      // the name of the camera's node
    pxr::SdfPath path;
};

// The cameras of a stage opened from a glTF file, in stage order.
PRISM_USD_INTERNAL_API std::vector<GltfStageCamera> GltfStageCameras(pxr::UsdStageRefPtr const& stage);

} // namespace prism::usd
