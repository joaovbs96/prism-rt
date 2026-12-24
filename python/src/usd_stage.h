#pragma once

// prismrt._prism_usd's use of prism_usd, without pxr types. OpenUSD's headers
// include its boost.python headers when OpenUSD is built with Python, and
// those need the full Python API: the extension module is built for the
// stable ABI (Py_LIMITED_API), so the pxr code is in usd_stage.cpp, compiled
// apart from the module and without Python calls of its own.

#include <prism/gltf.h>
#include <prism/scene.h>
#include <prism/usd_render_settings.h>

#include <array>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace prism::python::usdstage {

// prism::usd::LoadResult's counts.
struct LoadCounts {
    size_t meshPlacements = 0, spheres = 0, volumes = 0;
    size_t lights = 0, domes = 0;
    size_t materials = 0;
    size_t renderablePlacements() const { return meshPlacements + spheres + volumes; }
};

// The stage a call reads: a USD file, a stage of UsdUtils.StageCache, or a
// second stage over open layers (their unsaved edits included).
struct StageSource {
    enum class Kind { File, Cached, Layers };
    Kind kind = Kind::File;
    std::string path;         // File
    long id = 0;              // Cached
    std::string root, session; // Layers (layer identifiers; session may be empty)
};

// prism::usd::LoadOptions' settings that prismrt.usd exposes.
struct LoadArgs {
    std::optional<double> time;
    std::vector<std::string> bindingPurposes, includedPurposes;
    bool domes = true;
    std::optional<prism::Shutter> shutter;
    bool cameras = true, cameraShutters = true;
    // prism::usd::LoadOptions::materialOverrides: a prim path and its material.
    std::vector<std::pair<std::string, MaterialId>> materialOverrides;
    // prism::usd::LoadOptions::shadowCatchers.
    std::vector<std::string> shadowCatchers;
};

struct LoadOutput {
    LoadCounts counts;
    // The stage's cameras, added to the scene, by prim path.
    std::map<std::string, CameraId> cameras;
};

// Loads the stage into the scene (prism::usd::Load); args.cameras adds the stage's cameras.
LoadOutput Load(prism::Scene& scene, StageSource const& source, LoadArgs const& args);

// Whether glTF and OBJ files of this extension (with its dot) load through
// OpenUSD's plugin for it, as in the command line, or through the built-in loader.
bool UsesSceneFilePlugin(std::string const& extension);
// Such a file through the plugin, with the result of the built-in loader (`merge`:
// its meshes placed once are one mesh in world space).
gltf::LoadResult LoadSceneFile(prism::Scene& scene, std::string const& path, gltf::LoadOptions const& options,
                               bool merge);

// The stage's camera at `path` (prism::usd::LoadCamera).
CameraDesc LoadCamera(StageSource const& source, std::string const& path, std::optional<double> time,
                      std::optional<prism::Shutter> shutter);

// The stage's RenderSettings prim (prism::usd::ResolveRenderSettings).
prism::usd::ResolvedRenderSettings ResolveRenderSettings(StageSource const& source,
                                                         prism::usd::ResolveRenderSettingsOptions const& options);

// The stage's upAxis, "y" or "z" (USD's fallback y when unauthored).
std::string StageUpAxis(StageSource const& source);

// prism::usd::LoadMaterialPreview, with its camera added to the scene.
struct MaterialPreviewOutput {
    LoadCounts counts;
    MaterialId material;
    CameraId camera;
    CameraDesc cameraDesc;
    std::string materialName;
    std::vector<std::string> documentMaterials;
};
MaterialPreviewOutput LoadMaterialPreview(prism::Scene& scene, MaterialDesc const& material,
                                          std::string const& sceneFile, std::optional<double> time);

std::string MaterialPreviewScene();
void WaitForBackgroundWork();
// The OpenUSD version prism_usd was built with (major, minor, patch).
std::array<int, 3> PxrVersion();
// Installs, once, a diagnostic delegate that drops OpenUSD's warnings that
// its Python bindings (pxr) are missing.
void FilterMissingPxrWarnings();

} // namespace prism::python::usdstage
