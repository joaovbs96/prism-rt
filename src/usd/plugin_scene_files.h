#pragma once

// glTF and OBJ files through OpenUSD's file format plugins for them
// (docs/gltf.md, docs/obj.md): the choice between a plugin and the built-in
// loader, and the built-in loaders' options, errors and results on the stage.

#include "core/internal_export.h"

#include <prism/gltf.h>
#include <prism/usd.h>

#include <pxr/usd/sdf/path.h>

#include <filesystem>
#include <string>
#include <vector>

namespace prism::usd {

// Whether a .gltf, .glb or .obj file opens through OpenUSD's file format plugin
// for it or through the built-in loader, for every front end that has both
// (core/scene_file_loader.h). `extension` is in lower case, with its dot. Throws
// Error(InvalidArgument) for another PRISM_SCENE_LOADER, and for usd without a plugin.
PRISM_USD_INTERNAL_API bool UsesSceneFilePlugin(std::string const& extension);

// Opens the file, with a glTF `variant` (its name in the file) selected in the
// session layer, and prints the plugin's name and path. Throws the errors of
// prism::gltf::Load and prism::obj::Load; with `strict`, also
// Error(InvalidArgument) listing the plugin's errors and what it dropped or
// replaced of the file.
PRISM_USD_INTERNAL_API pxr::UsdStageRefPtr OpenSceneFile(std::filesystem::path const& path,
                                                         std::string const& variant, bool strict);

// Multiplies the intensity of the stage's lights that a glTF file defines, in
// the session layer.
PRISM_USD_INTERNAL_API void ScaleGltfLights(pxr::UsdStageRefPtr const& stage, float scale);

struct GltfStageCamera {
    gltf::CameraInfo info; // as prism::gltf::Load lists it
    pxr::SdfPath path;
};

// The cameras of a stage opened from a glTF file, in stage order.
PRISM_USD_INTERNAL_API std::vector<GltfStageCamera> GltfStageCameras(pxr::UsdStageRefPtr const& stage);

// Adds a glTF or OBJ file to the scene, with the result prism::gltf::Load has:
// with `merge`, its meshes placed once are one mesh in world space.
PRISM_USD_INTERNAL_API gltf::LoadResult LoadSceneFile(Scene& scene, std::filesystem::path const& path,
                                                      gltf::LoadOptions const& options, bool merge);

} // namespace prism::usd
