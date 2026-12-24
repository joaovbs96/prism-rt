#include "usd/plugin_scene_files.h"

#include "core/scene_file_loader.h"
#include "core/utf8_path.h"
#include "renderer/logger.h"
#include "renderer/renderer_context.h"
#include "scene/loaded_meshes.h"
#include "scene/scene_internal.h"

#include <pxr/base/plug/plugin.h>
#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/diagnosticMgr.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/base/tf/unicodeUtils.h>
#include <pxr/usd/sdf/fileFormat.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/variantSetSpec.h>
#include <pxr/usd/sdf/variantSpec.h>
#include <pxr/usd/usd/editContext.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/pointBased.h>
#include <pxr/usd/usdGeom/points.h>
#include <pxr/usd/usdLux/lightAPI.h>
#include <pxr/usd/usdShade/material.h>

#include <algorithm>
#include <atomic>
#include <iostream>
#include <iterator>
#include <mutex>
#include <set>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::usd {

namespace {

// The glTF plugin's variant set of KHR_materials_variants, and its variant of
// the primitives' own materials.
constexpr char kVariantSet[] = "materialVariant";
constexpr char kDefaultVariant[] = "__default__";

// What the plugins' warnings about dropped or replaced data have in their text.
// The others are notes, or about material networks that are not rendered.
constexpr const char* kLostData[] = {
    // Textures.
    "could not be loaded and is ignored", "is missing and ignored", "Failed to load image file", "Skipping unsafe",
    "Rejected unsafe", "Invalid texture", "Invalid image index", "has no image and is ignored",
    // Accessors and buffers.
    "does not fit its buffer view", "invalid buffer", "exceeds destination capacity", "accessor index",
    "has invalid type", "has invalid component type", "has invalid count", "sparse data outside", "does not match",
    "COLOR_0", "converting to float arrays", "had invalid values",
    // Primitives.
    "Skipping the primitive", "Creating empty mesh", "out-of-range", "primitive has", "with unsupported mode",
    "invalid UV coordinates", "Mismatch number of joint", "no vertices exist in the file",
    // Indices between the file's objects.
    "out of bounds (", "out of bounds material index", "out of bounds variant index", "variant mapping",
    "references invalid", "has invalid translation", "has invalid rotation", "has invalid scale",
    "has invalid matrix", "is already traversed",
    // Materials.
    "MTL parsing error", "Failed to open material file", "skipping its gltf_pbr network",
    "Cannot copy the UV transform",
};

bool LosesData(std::string const& warning)
{
    // An option that MTL does not have is not the file's data.
    if (warning.find("unrecognized map option") != std::string::npos) return false;
    return std::any_of(std::begin(kLostData), std::end(kLostData),
                       [&](const char* text) { return warning.find(text) != std::string::npos; });
}

// How the plugins' warnings about files that they refuse to open begin.
constexpr const char* kRefusedFile[] = {"Skipping unsafe", "Rejected unsafe"};

// Reports the plugin's messages of its scope, from any thread, to the logger of
// the thread that made it, and keeps the errors and the warnings about lost data.
class PluginMessages final : public TfDiagnosticMgr::Delegate {
public:
    PluginMessages() : m_logger(logging::Current()) { TfDiagnosticMgr::GetInstance().AddDelegate(this); }
    ~PluginMessages() override { TfDiagnosticMgr::GetInstance().RemoveDelegate(this); }

    void IssueWarning(TfWarning const& warning) override
    {
        m_logger.warning("usd", TfStringTrimRight(warning.GetCommentary()));
        if (LosesData(warning.GetCommentary())) keep(warning.GetCommentary());
        for (const char* text : kRefusedFile)
            if (warning.GetCommentary().starts_with(text)) m_refusedFiles = true;
    }
    void IssueError(TfError const& error) override
    {
        m_logger.warning("usd", TfStringTrimRight(error.GetCommentary()));
        keep(error.GetCommentary());
    }
    void IssueStatus(TfStatus const& status) override
    {
        m_logger.log(LogLevel::Info, "usd", TfStringTrimRight(status.GetCommentary()));
    }
    void IssueFatalError(TfCallContext const&, std::string const& message) override
    {
        std::cerr << "PrismRT: " << message << '\n';
        _UnhandledAbort();
    }

    std::vector<std::string> takeProblems()
    {
        const std::lock_guard lock(m_mutex);
        return std::move(m_problems);
    }
    bool refusedFiles() const { return m_refusedFiles; }

private:
    void keep(std::string const& text)
    {
        const std::lock_guard lock(m_mutex);
        m_problems.push_back(TfStringTrimRight(text));
    }

    Logger const& m_logger;
    std::mutex m_mutex;
    std::vector<std::string> m_problems;
    std::atomic<bool> m_refusedFiles = false;
};

// The identifier the plugin names a variant with: characters an identifier
// cannot have become '_', and '_' goes before a first one that cannot start it.
std::string VariantIdentifier(std::string const& name)
{
    std::string result;
    const TfUtf8CodePointView view(name);
    const auto underscore = TfUtf8CodePointFromAscii('_');
    for (auto it = view.begin(); it != view.end(); ++it) {
        const bool keep = *it == underscore || TfIsUtf8CodePointXidContinue(*it);
        if (it == view.begin() && *it != underscore && !TfIsUtf8CodePointXidStart(*it)) {
            result += '_';
            if (!keep) continue;
        }
        result += keep ? TfStringify(*it) : std::string("_");
    }
    return result;
}

void SelectVariant(SdfLayerHandle const& layer, SdfLayerHandle const& session, std::string const& path,
                   std::string const& name)
{
    std::vector<std::string> names;
    const SdfPrimSpecHandle root = layer->GetPrimAtPath(layer->GetDefaultPrimAsPath());
    if (root) {
        const SdfVariantSetsProxy sets = root->GetVariantSets();
        if (const auto found = sets.find(kVariantSet); found != sets.end())
            for (auto const& variant : SdfVariantSetSpecHandle(found->second)->GetVariantList())
                if (variant->GetName() != kDefaultVariant) names.push_back(variant->GetName());
    }
    for (std::string const& candidate : {name, VariantIdentifier(name)})
        if (std::find(names.begin(), names.end(), candidate) != names.end()) {
            SdfCreatePrimInLayer(session, root->GetPath())->SetVariantSelection(kVariantSet, candidate);
            return;
        }
    // As prism::gltf::Load reports it.
    std::string message = "glTF variant '" + name + "' not found in " + path + "; ";
    if (names.empty()) throw Error(ErrorCode::InvalidArgument, message + "the file has no material variants");
    message += "available variants: ";
    for (size_t i = 0; i < names.size(); ++i) message += (i ? ", '" : "'") + names[i] + "'";
    throw Error(ErrorCode::InvalidArgument, message);
}

// Whether the stage has a mesh with faces or curves: a plugin writes an empty
// mesh for a primitive that it cannot read.
bool HasGeometry(UsdStageRefPtr const& stage)
{
    for (UsdPrim const& prim : stage->Traverse(UsdTraverseInstanceProxies())) {
        VtVec3fArray points;
        const UsdGeomPointBased geometry(prim);
        if (!geometry || prim.IsA<UsdGeomPoints>() ||
            !geometry.GetPointsAttr().Get(&points, UsdTimeCode::EarliestTime()) || points.empty()) continue;
        VtIntArray faces;
        const UsdGeomMesh mesh(prim);
        if (!mesh || (mesh.GetFaceVertexCountsAttr().Get(&faces, UsdTimeCode::EarliestTime()) && !faces.empty()))
            return true;
    }
    return false;
}

// Names the plugin that opens a file: of several for one extension OpenUSD
// takes the first that it finds.
void ReportPlugin(std::string const& extension)
{
    const SdfFileFormatConstPtr format = SdfFileFormat::FindByExtension(extension.substr(1));
    const PlugPluginPtr plugin =
        format ? PlugRegistry::GetInstance().GetPluginForType(TfType::Find(*format)) : PlugPluginPtr();
    if (plugin)
        std::cout << (extension == ".obj" ? "OBJ" : "glTF") << ": opened with OpenUSD's plugin " << plugin->GetName()
                  << " (" << plugin->GetPath() << ")\n";
}

// Says once per extension that OpenUSD lists a plugin for it but cannot load it. OpenUSD has
// printed the reason.
void WarnBrokenPlugin(std::string const& extension)
{
    static std::mutex mutex;
    static std::set<std::string> warned;
    const std::lock_guard lock(mutex);
    if (warned.insert(extension).second)
        logging::Current().warning("usd", "OpenUSD cannot load its file format plugin for " + extension +
                                   "; the built-in loader opens the file");
}

// The ids of `now` that `before` does not have.
template <class Id>
std::vector<Id> Added(std::vector<Id> now, std::vector<Id> const& before)
{
    const std::set<Id> known(before.begin(), before.end());
    std::erase_if(now, [&](Id const& id) { return known.count(id) != 0; });
    return now;
}

} // namespace

bool UsesSceneFilePlugin(std::string const& extension)
{
    const SceneFileLoader loader = ChosenSceneFileLoader();
    if (loader == SceneFileLoader::Native) return false;
    const std::string name = extension.substr(1);
    if (SdfFileFormat::FindByExtension(name)) return true;
    const bool broken = SdfFileFormat::FindAllFileFormatExtensions().count(name) != 0;
    if (loader == SceneFileLoader::Plugin)
        throw Error(ErrorCode::InvalidArgument, std::string("PRISM_SCENE_LOADER is usd, but OpenUSD ") +
                    (broken ? "cannot load its" : "has no") + " file format plugin for " + extension);
    if (broken) WarnBrokenPlugin(extension);
    return false;
}

bool EnableSceneFilePlugins()
{
    static constexpr SceneFilePlugins plugins{&UsesSceneFilePlugin, &LoadSceneFile};
    SetSceneFilePlugins(plugins);
    return true;
}

UsdStageRefPtr OpenSceneFile(std::filesystem::path const& path, std::string const& variant, bool strict)
{
    const std::string extension = SceneFileExtension(path);
    const bool obj = extension == ".obj";
    if (!std::filesystem::exists(path))
        throw Error(ErrorCode::NotFound, (obj ? "OBJ file not found: " : "glTF file not found: ") + Utf8(path));
    ReportPlugin(extension);
    UsdStageRefPtr stage;
    std::vector<std::string> problems;
    {
        PluginMessages messages;
        const std::u8string name = path.u8string();
        if (const SdfLayerRefPtr layer = SdfLayer::FindOrOpen(std::string(name.begin(), name.end()))) {
            const SdfLayerRefPtr session = SdfLayer::CreateAnonymous("session.usda");
            if (!obj && !variant.empty()) SelectVariant(layer, session, Utf8(path), variant);
            stage = UsdStage::Open(layer, session);
        }
        problems = messages.takeProblems();
        if (messages.refusedFiles())
            logging::Current().warning("usd", "OpenUSD's plugin skips such files as a protection against unsafe scenes. "
                                       "If you trust this one, PRISM_SCENE_LOADER=native opens it with PrismRT's own "
                                       "loader, which skips fewer files.");
    }
    if (!stage)
        throw Error(ErrorCode::InvalidArgument, obj ? "Scene contains no renderable geometry"
                                                    : "Failed to parse glTF file: " + Utf8(path));
    if (strict && !problems.empty()) {
        std::string message = "strict mode: " + std::to_string(problems.size()) + " problem" +
            (problems.size() == 1 ? "" : "s") + " in the file";
        for (std::string const& problem : problems) message += "\n  " + problem;
        throw Error(ErrorCode::InvalidArgument, message);
    }
    if (!HasGeometry(stage)) throw Error(ErrorCode::InvalidArgument, "Scene contains no renderable geometry");
    // OBJ files have no unit: metres, as SceneOptions::metersPerUnit documents.
    if (obj && !UsdGeomStageHasAuthoredMetersPerUnit(stage)) {
        const UsdEditContext edit(stage, stage->GetSessionLayer());
        UsdGeomSetStageMetersPerUnit(stage, 1.0);
    }
    return stage;
}

void ScaleGltfLights(UsdStageRefPtr const& stage, float scale)
{
    if (scale == 1.0f) return;
    const UsdEditContext edit(stage, stage->GetSessionLayer());
    for (UsdPrim const& prim : stage->Traverse()) {
        if (!prim.HasAPI<UsdLuxLightAPI>()) continue;
        // The strongest layer that defines the light, not one that only overrides it.
        for (SdfPrimSpecHandle const& spec : prim.GetPrimStack()) {
            if (!SdfIsDefiningSpecifier(spec->GetSpecifier())) continue;
            if (spec->GetLayer()->GetFileFormat()->GetFormatId() == "gltf") {
                const UsdAttribute attribute = UsdLuxLightAPI(prim).GetIntensityAttr();
                float intensity = 1.0f;
                attribute.Get(&intensity);
                attribute.Set(intensity * scale);
            }
            break;
        }
    }
}

std::vector<GltfStageCamera> GltfStageCameras(UsdStageRefPtr const& stage)
{
    std::vector<GltfStageCamera> cameras;
    for (UsdPrim const& prim : stage->Traverse()) {
        if (!prim.IsA<UsdGeomCamera>()) continue;
        GltfStageCamera camera;
        camera.path = prim.GetPath();
        // The display name keeps a name that no prim can have. The plugin calls an unnamed
        // camera "Camera": it has the name of its node, the parent prim.
        camera.info.name = prim.GetDisplayName();
        if (camera.info.name.empty() && prim.GetName() != "Camera") camera.info.name = prim.GetName().GetString();
        if (camera.info.name.empty()) camera.info.name = prim.GetParent().GetDisplayName();
        if (camera.info.name.empty()) camera.info.name = prim.GetParent().GetName().GetString();
        // A plugin that does not write the index: the camera's place on the stage.
        const VtValue index = prim.GetCustomDataByKey(TfToken("gltf:cameraIndex"));
        camera.info.index = index.IsHolding<int>() ? index.UncheckedGet<int>() : int(cameras.size());
        camera.info.desc = LoadCamera(stage, camera.path);
        cameras.push_back(std::move(camera));
    }
    return cameras;
}

gltf::LoadResult LoadSceneFile(Scene& scene, std::filesystem::path const& path, gltf::LoadOptions const& options,
                               bool merge)
{
    const logging::Bind logBinding(&detail::SceneAccess::context(scene).logger());
    const UsdStageRefPtr stage = OpenSceneFile(path, options.variant, scene.options().strict);
    ScaleGltfLights(stage, options.lightScale);
    const std::vector<InstanceId> instances = detail::SceneAccess::instances(scene);
    const std::vector<LightId> lights = detail::SceneAccess::lights(scene);
    LoadOptions load;
    load.cameras = false;
    load.cameraShutters = false;
    if (Load(scene, stage, load).renderablePlacements() == 0)
        throw Error(ErrorCode::InvalidArgument, "Scene contains no renderable geometry");
    // The file's order: the scene names a material by its prim.
    std::vector<std::string> materials;
    for (UsdPrim const& prim : stage->Traverse())
        if (prim.IsA<UsdShadeMaterial>()) materials.push_back(prim.GetPath().GetString());
    detail::LoadedGeometry geometry = detail::ListLoadedMeshes(
        scene, Added(detail::SceneAccess::instances(scene), instances), materials, merge);

    gltf::LoadResult result;
    result.meshes = std::move(geometry.meshes);
    result.instances = std::move(geometry.instances);
    if (!result.meshes.empty()) result.mesh = result.meshes.front();
    if (!result.instances.empty()) result.instance = result.instances.front();
    result.lights = Added(detail::SceneAccess::lights(scene), lights);
    for (GltfStageCamera& camera : GltfStageCameras(stage)) result.cameras.push_back(std::move(camera.info));
    result.triangles = geometry.triangles;
    result.materials = geometry.materials;
    result.failedMaterials = geometry.failedMaterials;
    return result;
}

} // namespace prism::usd
