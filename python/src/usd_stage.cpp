// The pxr side of prismrt._prism_usd (usd_stage.h): built without
// Py_LIMITED_API, apart from the stable-ABI extension module.
#include "usd_stage.h"

#include "usd/plugin_scene_files.h"

#include <prism/usd.h>

#include "usd/open_stage.h"

#include <pxr/base/tf/diagnosticMgr.h>
#include <pxr/base/tf/error.h>
#include <pxr/base/tf/status.h>
#include <pxr/base/tf/warning.h>
#include <pxr/pxr.h>
#ifdef PXR_PYTHON_SUPPORT_ENABLED
#include <pxr/base/tf/pyExceptionState.h>
#endif
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdUtils/stageCache.h>

#include <cstdio>

namespace prism::python::usdstage {
namespace {

LoadCounts Counts(usd::LoadResult const& result)
{
    LoadCounts counts;
    counts.meshPlacements = result.meshPlacements;
    counts.spheres = result.spheres;
    counts.volumes = result.volumes;
    counts.lights = result.lights;
    counts.domes = result.domes;
    counts.materials = result.materials;
    return counts;
}

pxr::UsdTimeCode TimeOf(std::optional<double> time)
{
    return time ? pxr::UsdTimeCode(*time) : pxr::UsdTimeCode::Default();
}

usd::LoadOptions Options(LoadArgs const& args)
{
    usd::LoadOptions options;
    options.shutter = args.shutter.value_or(prism::Shutter{});
    for (auto const& purpose : args.bindingPurposes) options.bindingPurposes.emplace_back(purpose);
    for (auto const& purpose : args.includedPurposes) options.includedPurposes.emplace_back(purpose);
    options.time = TimeOf(args.time);
    options.domes = args.domes;
    options.cameras = args.cameras;
    options.cameraShutters = args.cameraShutters;
    for (auto const& [path, material] : args.materialOverrides)
        options.materialOverrides.emplace_back(pxr::SdfPath(path), material);
    for (auto const& path : args.shadowCatchers) options.shadowCatchers.emplace_back(path);
    return options;
}

pxr::UsdStageRefPtr OpenStage(std::string const& path)
{
    pxr::UsdStageRefPtr stage = usd::OpenStage(path);
    if (!stage) throw prism::Error(ErrorCode::NotFound, "cannot open USD stage: " + path);
    return stage;
}

pxr::UsdStageRefPtr CachedStage(long id)
{
    pxr::UsdStageRefPtr stage = pxr::UsdUtilsStageCache::Get().Find(pxr::UsdStageCache::Id::FromLongInt(id));
    if (!stage)
        throw prism::Error(ErrorCode::NotFound, "no stage with id " + std::to_string(id) + " in UsdUtils.StageCache");
    return stage;
}

// A second stage over the layers of a stage the caller holds open (found in
// the layer registry with their unsaved edits): a pxr stage that is not in
// UsdUtilsStageCache. Inserting it there instead would hand its ownership to
// the cache (USD's Python bindings), and erasing it again would close it.
pxr::UsdStageRefPtr StageOverLayers(std::string const& root, std::string const& session)
{
    pxr::SdfLayerRefPtr rootLayer = pxr::SdfLayer::Find(root);
    if (!rootLayer) throw prism::Error(ErrorCode::NotFound, "no open layer " + root);
    pxr::SdfLayerRefPtr sessionLayer;
    if (!session.empty()) sessionLayer = pxr::SdfLayer::Find(session);
    pxr::UsdStageRefPtr stage = usd::OpenStage(rootLayer, sessionLayer);
    if (!stage) throw prism::Error(ErrorCode::NotFound, "cannot open a stage over layer " + root);
    return stage;
}

pxr::UsdStageRefPtr Stage(StageSource const& source)
{
    switch (source.kind) {
    case StageSource::Kind::Cached: return CachedStage(source.id);
    case StageSource::Kind::Layers: return StageOverLayers(source.root, source.session);
    case StageSource::Kind::File: break;
    }
    return OpenStage(source.path);
}

// Reports OpenUSD's diagnostics as it does without a delegate, except the
// warnings of its script module loader that the pxr package is missing.
// OpenUSD built with Python imports each loaded library's bindings (pxr.Tf,
// pxr.Usd, ...) whenever a library loads in a process running Python; a
// wheel that ships USD without pxr then gets one warning per library. Only
// those are dropped: a pxr that is present but fails to import still warns.
class MissingPxrFilter final : public pxr::TfDiagnosticMgr::Delegate {
public:
    void IssueError(pxr::TfError const& error) override { Print(error); }
    // OpenUSD prints fatal errors itself, delegates or not.
    void IssueFatalError(pxr::TfCallContext const&, std::string const&) override {}
    void IssueStatus(pxr::TfStatus const& status) override { Print(status); }
    void IssueWarning(pxr::TfWarning const& warning) override
    {
        if (!MissingPxr(warning.GetCommentary())) Print(warning);
    }

private:
    static bool MissingPxr(std::string const& text)
    {
        return text.rfind("Error loading lib ", 0) == 0 && text.find("'s module 'pxr.") != std::string::npos &&
               text.find("No module named 'pxr'") != std::string::npos;
    }
    static void Print(pxr::TfDiagnosticBase const& diagnostic)
    {
        if (diagnostic.GetQuiet()) return;
        pxr::TfDiagnosticInfo info;
#ifdef PXR_PYTHON_SUPPORT_ENABLED
        if (auto const* exception = diagnostic.GetInfo<pxr::TfPyExceptionState>()) info = *exception;
#endif
        std::fputs(pxr::TfDiagnosticMgr::FormatDiagnostic(diagnostic.GetDiagnosticCode(), diagnostic.GetContext(),
                                                          diagnostic.GetCommentary(), info)
                       .c_str(),
                   stderr);
    }
};

} // namespace

LoadOutput Load(prism::Scene& scene, StageSource const& source, LoadArgs const& args)
{
    const usd::LoadOptions options = Options(args);
    const pxr::UsdStageRefPtr stage = Stage(source);
    const usd::LoadResult loaded = usd::Load(scene, stage, options);
    LoadOutput result;
    result.counts = Counts(loaded);
    result.cameras = loaded.cameras;
    return result;
}

bool UsesSceneFilePlugin(std::string const& extension) { return usd::UsesSceneFilePlugin(extension); }

gltf::LoadResult LoadSceneFile(prism::Scene& scene, std::string const& path, gltf::LoadOptions const& options,
                               bool merge)
{
    return usd::LoadSceneFile(scene, std::u8string(path.begin(), path.end()), options, merge);
}

CameraDesc LoadCamera(StageSource const& source, std::string const& path, std::optional<double> time,
                      std::optional<prism::Shutter> shutter)
{
    return usd::LoadCamera(Stage(source), pxr::SdfPath(path), TimeOf(time), shutter.value_or(prism::Shutter{}));
}

prism::usd::ResolvedRenderSettings ResolveRenderSettings(StageSource const& source,
                                                         prism::usd::ResolveRenderSettingsOptions const& options)
{
    return usd::ResolveRenderSettings(Stage(source), options);
}

std::string StageUpAxis(StageSource const& source)
{
    return pxr::UsdGeomGetStageUpAxis(Stage(source)) == pxr::UsdGeomTokens->z ? "z" : "y";
}

MaterialPreviewOutput LoadMaterialPreview(prism::Scene& scene, MaterialDesc const& material,
                                          std::string const& sceneFile, std::optional<double> time)
{
    usd::MaterialPreviewOptions options;
    options.scene = sceneFile;
    options.time = TimeOf(time);
    const usd::MaterialPreview preview = usd::LoadMaterialPreview(scene, material, options);
    MaterialPreviewOutput result;
    result.counts = Counts(preview.load);
    result.material = preview.material;
    result.cameraDesc = preview.camera;
    result.camera = scene.addCamera(preview.camera);
    result.materialName = preview.materialName;
    result.documentMaterials = preview.documentMaterials;
    return result;
}

std::string MaterialPreviewScene() { return usd::MaterialPreviewScene(); }

void WaitForBackgroundWork() { usd::WaitForBackgroundWork(); }

std::array<int, 3> PxrVersion() { return {PXR_MAJOR_VERSION, PXR_MINOR_VERSION, PXR_PATCH_VERSION}; }

void FilterMissingPxrWarnings()
{
    // Installed once and never removed: OpenUSD's diagnostics outlive the
    // module (static destruction at exit).
    static MissingPxrFilter* filter = [] {
        auto* delegate = new MissingPxrFilter;
        pxr::TfDiagnosticMgr::GetInstance().AddDelegate(delegate);
        return delegate;
    }();
    (void)filter;
}

} // namespace prism::python::usdstage
