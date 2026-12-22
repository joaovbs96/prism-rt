#include "usd/plugin_scene_files.h"

#include <pxr/base/tf/diagnosticMgr.h>
#include <pxr/base/tf/unicodeUtils.h>
#include <pxr/usd/sdf/fileFormat.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/variantSetSpec.h>
#include <pxr/usd/sdf/variantSpec.h>
#include <pxr/usd/usd/editContext.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdLux/lightAPI.h>

#include <algorithm>
#include <iostream>
#include <mutex>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::usd {

namespace {

// The glTF plugin's variant set of KHR_materials_variants, and its variant of
// the primitives' own materials.
constexpr char kVariantSet[] = "materialVariant";
constexpr char kDefaultVariant[] = "__default__";

// Writes the messages of its scope to standard error without the source
// location Tf adds, and keeps the warnings about missing textures. The texts
// are the plugins' (prism_cli_plugin_strict_* fail when they change).
class PluginMessages final : public TfDiagnosticMgr::Delegate {
public:
    PluginMessages() { TfDiagnosticMgr::GetInstance().AddDelegate(this); }
    ~PluginMessages() override { TfDiagnosticMgr::GetInstance().RemoveDelegate(this); }

    void IssueWarning(TfWarning const& warning) override
    {
        const std::string& text = warning.GetCommentary();
        write(text);
        for (const char* problem : {"could not be loaded and is ignored", "is missing and ignored",
                                    "Invalid texture index", "Invalid image index"})
            if (text.find(problem) != std::string::npos) {
                const std::lock_guard lock(m_mutex);
                m_textureProblems.push_back(text);
                return;
            }
    }
    void IssueError(TfError const& error) override { write(error.GetCommentary()); }
    void IssueStatus(TfStatus const& status) override { write(status.GetCommentary()); }
    void IssueFatalError(TfCallContext const&, std::string const& message) override
    {
        write(message);
        _UnhandledAbort();
    }

    std::vector<std::string> takeTextureProblems()
    {
        const std::lock_guard lock(m_mutex);
        return std::move(m_textureProblems);
    }

private:
    void write(std::string const& text)
    {
        const std::lock_guard lock(m_mutex);
        std::cerr << "PrismRT: " << text << (text.empty() || text.back() != '\n' ? "\n" : "");
    }

    std::mutex m_mutex;
    std::vector<std::string> m_textureProblems;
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

std::string NameOf(UsdPrim const& prim)
{
    const std::string display = prim.GetDisplayName();
    return display.empty() ? prim.GetName().GetString() : display;
}

} // namespace

PluginSceneStage OpenPluginScene(std::string const& path, std::string const& variant)
{
    PluginSceneStage result;
    PluginMessages messages;
    if (const SdfLayerRefPtr layer = SdfLayer::FindOrOpen(path)) {
        const SdfLayerRefPtr session = SdfLayer::CreateAnonymous("session.usda");
        if (!variant.empty()) SelectVariant(layer, session, path, variant);
        result.stage = UsdStage::Open(layer, session);
    }
    result.textureProblems = messages.takeTextureProblems();
    return result;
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
        camera.info.name = NameOf(prim);
        camera.node = NameOf(prim.GetParent());
        // A plugin that does not write the index: the camera's place on the stage.
        const VtValue index = prim.GetCustomDataByKey(TfToken("gltf:cameraIndex"));
        camera.info.index = index.IsHolding<int>() ? index.UncheckedGet<int>() : int(cameras.size());
        camera.info.desc = LoadCamera(stage, camera.path);
        cameras.push_back(std::move(camera));
    }
    return cameras;
}

} // namespace prism::usd
