#pragma once

// USD stages into a public prism::Scene (module prism_usd). The only public
// header with pxr types (docs/sdk.md).

#include "backdrop.h"
#include "scene.h"
#include "usd_render_settings.h"

#include <pxr/base/gf/camera.h>
#include <pxr/base/tf/token.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace prism::usd {

struct LoadOptions {
    // Material bindings resolve for the first of these purposes that has one
    // (UsdRenderSettings materialBindingPurposes; empty: full, then
    // allPurpose).
    std::vector<pxr::TfToken> bindingPurposes;
    // Purposes rendered besides default (UsdRenderSettings includedPurposes);
    // empty: render.
    std::vector<pxr::TfToken> includedPurposes;
    // The time code attributes, transforms and skinning are read at.
    pxr::UsdTimeCode time = pxr::UsdTimeCode::Default();
    // Motion blur (docs/motion_blur.md): with an open shutter and a numeric
    // time, gprim transforms, points (time samples, velocities and
    // accelerations with motion:blurScale, UsdSkel skinning) and
    // PointInstancer instances (velocities and angular velocities) are also
    // read at uniform times over the shutter, as Sampled<> values. Closed
    // (the default): the cameras' shutters below, else the one instant at
    // `time`.
    Shutter shutter;
    // With a closed `shutter` and a numeric time, motion is read over the
    // union of the stage's cameras' authored shutters (shutter:open and
    // shutter:close), as the CLI reads it over its camera's; false: the one
    // instant. Pass the same shutter to LoadCamera for a moving camera.
    bool cameraShutters = true;
    // Dome lights become environments (off when the front end lights the
    // scene itself, as the CLI's --env).
    bool domes = true;
    // Materials of the scene that replace the bound material of the gprims
    // at or under a prim path (all of their face subsets too; the longest
    // matching path wins). The material preview binds its material this way.
    std::vector<std::pair<pxr::SdfPath, MaterialId>> materialOverrides;
    // The gprims at or under these prim paths are shadow catchers
    // (InstanceDesc::shadowCatcher), as primvars:prism:shadowCatcher = true
    // makes them. Error(NotFound) for a path without a prim.
    std::vector<pxr::SdfPath> shadowCatchers;
    // The stage's cameras are added to the scene, each as LoadCamera reads it
    // (with the motion shutter, else its own authored one when
    // cameraShutters allows), and returned by prim path in
    // LoadResult::cameras. Off: none are added (LoadCamera reads one).
    bool cameras = true;
};

struct LoadResult {
    size_t meshPlacements = 0, spheres = 0;  // placements that render (curves count as meshes)
    size_t volumes = 0;                      // volumes that render
    size_t lights = 0, domes = 0;            // a light counts once per instance
    size_t materials = 0;                    // compiled MaterialX materials
    // The cameras added to the scene (LoadOptions::cameras), by prim path.
    std::map<std::string, CameraId> cameras;
    size_t renderablePlacements() const { return meshPlacements + spheres + volumes; }
};

// Lets prism::gltf::Load and prism::obj::Load open files through OpenUSD's file format plugins, as the
// command line does (docs/gltf.md, "Loaders"). Every program that includes this header calls it.
PRISM_USD_API bool EnableSceneFilePlugins();
inline const bool kSceneFilePluginsEnabled = EnableSceneFilePlugins();

// Adds the stage's gprims (meshes, implicit surfaces, analytic spheres; with
// native and point instancing, UsdSkel skinning, GeomSubset materials,
// primvars), its UsdShade materials (compiled here, through the material
// service shared with the Hydra delegate), its UsdLux lights with light and
// shadow linking, and its domes. Meshes convert at the scene's commit
// (subdivision and displacement by the scene's options). Load never reads
// the stage's UsdRenderSettings (camera, resolution, purposes, prism:*
// settings): only `options` and the scene's options apply. To render with
// the file's settings, as the command line does, resolve them with
// ResolveRenderSettings and apply them to the options (ApplyTo).
PRISM_USD_API LoadResult Load(Scene& scene, pxr::UsdStageRefPtr const& stage, LoadOptions const& options = {});

// The stage's RenderSettings prim (options.settingsPrim, else the stage's
// renderSettingsPrimPath) as the command line applies it: its view and
// raster products, purposes, renderingColorSpace and prism:* settings
// (prism/usd_render_settings.h). A stage without one gives an empty
// settingsPrim and nothing set. Throws Error(InvalidArgument) for a
// settingsPrim that is not a RenderSettings prim and for an unusable value
// of a setting, and Error(NotFound) for a file that cannot be opened.
// `path` is UTF-8.
PRISM_USD_API ResolvedRenderSettings ResolveRenderSettings(pxr::UsdStageRefPtr const& stage,
                                                           ResolveRenderSettingsOptions const& options = {});
PRISM_USD_API ResolvedRenderSettings ResolveRenderSettings(std::string const& path,
                                                           ResolveRenderSettingsOptions const& options = {});
// The shutter Load reads motion over: options.shutter when open, else (with
// cameraShutters and a numeric time) the union of the cameras' authored
// shutters; closed when there is none.
PRISM_USD_API Shutter MotionShutter(pxr::UsdStageRefPtr const& stage, LoadOptions const& options);

// A GfCamera as a CameraDesc (the same float lens values; sessions frame it
// as CameraUtil does). exposureScale stays 1.
PRISM_USD_API CameraDesc CameraFromGf(pxr::GfCamera const& camera);
// A USD camera at `time`, with its exposure (UsdGeomCamera::
// ComputeLinearExposureScale; 1 when not finite) and its authored shutter
// (shutter:open and shutter:close; unauthored: no CameraDesc::shutter).
// With an open `motion` shutter and a numeric time, a moving camera's
// cameraToWorld is sampled at uniform times over it. Throws
// Error(NotFound) when `path` is not a camera.
PRISM_USD_API CameraDesc LoadCamera(pxr::UsdStageRefPtr const& stage, pxr::SdfPath const& path,
                                    pxr::UsdTimeCode time = pxr::UsdTimeCode::Default(),
                                    Shutter const& motion = {});
// The uniform times (offsets from `time`) over an open shutter that the USD
// loader samples motion at: enough steps for the authored time samples of
// the stage's transforms, points, PointInstancers and skeletal animation
// inside it, all 8 when accelerations or angular velocities are authored;
// empty when nothing in the stage may move or the shutter is closed.
PRISM_USD_API std::vector<double> MotionSampleTimes(pxr::UsdStageRefPtr const& stage, pxr::UsdTimeCode time,
                                                    Shutter const& shutter);

// The built-in material preview (docs/material_preview.md): the USD-WG
// StandardShaderBall (its subdivision-surface variant) in the asset's own
// lit box, with one material bound to the ball's material surface. The stand,
// the box and the lights keep the asset's materials and lights.
struct MaterialPreviewOptions {
    // The preview stage; empty: MaterialPreviewScene().
    std::string scene;
    pxr::UsdTimeCode time = pxr::UsdTimeCode::Default();
};

struct MaterialPreview {
    LoadResult load;              // the stage's placements, lights and materials
    MaterialId material;          // the previewed material (added to the scene)
    // The document's material that is previewed (MaterialX documents: the
    // named one, else the first), and all of the document's materials.
    std::string materialName;
    std::vector<std::string> documentMaterials;
    CameraDesc camera;            // the asset's camera (not added to the scene)
};

// The shipped preview stage: $PRISM_MATERIAL_PREVIEW_SCENE when set, else
// resources/material_preview.usda (the shaderball asset with its
// standard_surface variant selected) beside the prism_usd library (or one
// directory up). Throws Error(NotFound) when there is none.
PRISM_USD_API std::string MaterialPreviewScene();

// Adds the preview stage to `scene` with `material` bound to the shaderball's
// material surface; the caller commits and renders from `camera`. A MaterialX
// document is checked first: a missing file throws Error(NotFound), an
// unreadable document or one without materials Error(InvalidArgument), and a
// materialName the document does not have Error(NotFound) (the message lists
// its materials). Without a materialName the document's first material is
// previewed (MaterialDesc's rule), also when it has several.
PRISM_USD_API MaterialPreview LoadMaterialPreview(Scene& scene, MaterialDesc material,
                                                  MaterialPreviewOptions const& options = {});

// A USD scene on the studio backdrop (prism/backdrop.h, docs/sdk.md): loads
// the stage (any format OpenUSD reads, its default render purposes at `time`,
// without its domes) into `scene`, then adds the backdrop with
// options.upAxis taken from the stage's upAxis unless `upAxis` is set. The
// caller commits and renders from the returned Backdrop::camera. glTF and OBJ
// scenes: prism::gltf::Load or prism::obj::Load, then AddBackdrop (Y up).
// Throws Error(NotFound) for a missing file, Error(InvalidArgument) for one
// that cannot be read or has no geometry. `path` is UTF-8.
struct BackdropLoadOptions {
    BackdropOptions backdrop;            // its upAxis is replaced by the file's unless upAxis is set
    std::optional<UpAxis> upAxis;
    pxr::UsdTimeCode time = pxr::UsdTimeCode::Default();
};
PRISM_USD_API Backdrop LoadWithBackdrop(Scene& scene, std::string const& path,
                                        BackdropLoadOptions const& options = {});

// Waits for the material work loading leaves running in the background. Hosts
// call it before they exit: on macOS and Linux exit() destroys the MDL SDK
// under that work.
PRISM_USD_API void WaitForBackgroundWork();

} // namespace prism::usd
