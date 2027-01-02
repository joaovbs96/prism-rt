// prism::usd::Load (include/prism/usd.h): a USD stage into a public scene.
// The gprims and materials come from the standalone USD reader
// (src/usd/usd_stage_mesh.h); the UsdLux lights, domes and light linking are
// converted here for the CLI and the session alike.

// First: usd_stage_mesh.h includes Hydra's material schema before windows.h,
// which defines `interface`.
#include "usd/usd_stage_mesh.h"
#include "usd/light_color_space.h"
#include "usd/light_instances.h"
#include "usd/usd_load_deferred.h"
#include "usd/usd_volume.h"

#include <prism/usd.h>

#include "color/color_management.h"
#include "lights/ies.h"
#include "material/materialx/light_texture_file.h"
#include "usd/material_service/material_service.h"
#include "usd/material_service/volume_material.h"
#include "material/material_environment.h"
#include "material/materialx/shared_mdl_context.h"
#include "material/mdl/context.h"
#include "renderer/logger.h"
#include "renderer/renderer_context.h"
#include "scene/scene_internal.h"
#include "scene/scene_outlook.h"
#include "gf_convert.h"
#include "motion/motion.h"

#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/collectionMembershipQuery.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdLux/blackbody.h>
#include <pxr/usd/usdLux/cylinderLight.h>
#include <pxr/usd/usdLux/diskLight.h>
#include <pxr/usd/usdLux/distantLight.h>
#include <pxr/usd/usdLux/domeLight.h>
#include <pxr/usd/usdLux/domeLight_1.h>
#include <pxr/usd/usdLux/lightAPI.h>
#include <pxr/usd/usdLux/rectLight.h>
#include <pxr/usd/usdLux/shapingAPI.h>
#include <pxr/usd/usdLux/sphereLight.h>
#include <pxr/usd/usdLux/tokens.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdVol/openVDBAsset.h>
#include <pxr/usd/usdVol/volume.h>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <map>
#include <optional>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::usd {
namespace {

// A light's texture file, resolved as the Hydra delegate resolves it (the
// asset's resolved path, else the resolver on its authored path); empty when
// it does not exist.
std::string ResolvedLightTexture(SdfAssetPath const& asset, ArResolverContext const& context)
{
    return prism::materialx::ResolveLightTextureFile(asset, context);
}

// UsdLuxShapingAPI inputs, as the Hydra delegate reads them
// (hydra/bridge/lights.cpp _ShapingParameters): the light is shaped when one of
// them has a value (the API applied, which gives every input its fallback,
// or an input authored); unauthored ones take the schema's fallbacks.
LightDesc::Shaping ShapingParameters(UsdPrim const& prim, UsdTimeCode time)
{
    LightDesc::Shaping s;
    const UsdLuxShapingAPI shaping(prim);
    auto read = [&](UsdAttribute const& attribute, auto* value) {
        if (attribute && attribute.HasValue() && attribute.Get(value, time)) s.active = true;
    };
    GfVec3f tint(0.0f);
    SdfAssetPath ies;
    read(shaping.GetShapingFocusAttr(), &s.focus);
    read(shaping.GetShapingFocusTintAttr(), &tint);
    read(shaping.GetShapingConeAngleAttr(), &s.coneAngle);
    read(shaping.GetShapingConeSoftnessAttr(), &s.coneSoftness);
    read(shaping.GetShapingIesFileAttr(), &ies);
    read(shaping.GetShapingIesAngleScaleAttr(), &s.iesAngleScale);
    read(shaping.GetShapingIesNormalizeAttr(), &s.iesNormalize);
    s.focusTint = Color3(tint[0], tint[1], tint[2]);
    if (s.active && !ies.GetAssetPath().empty()) {
        std::string resolved = ies.GetResolvedPath();
        if (resolved.empty()) resolved = ArGetResolver().Resolve(ies.GetAssetPath()).GetPathString();
        if (!resolved.empty() && std::filesystem::exists(Utf8Path(resolved))) s.iesFile = resolved;
        else WarnUnresolvedIesProfile(ies.GetAssetPath());
    }
    return s;
}

// Light and shadow linking as the Hydra delegate gets it from
// HdsiLightLinkingSceneIndex: a category per distinct collection that does
// not include everything (at most 32 of each kind), named by its rules (and
// the native prototype its light lies in), and on each placement the
// categories of the collections that include its prim.
class LightLinks {
public:
    // The category of a light's lightLink or shadowLink collection (empty:
    // it links everything).
    std::string category(UsdCollectionAPI const& collection, bool shadow)
    {
        if (!collection) return {};
        UsdCollectionMembershipQuery query = collection.ComputeMembershipQuery();
        const SdfPath prototype = NativePrototype(collection.GetPrim().GetPath());
        std::string key = prototype.IsEmpty() ? std::string() : prototype.GetString() + ":";
        if (query.UsesPathExpansionRuleMap()) {
            auto const& rules = query.GetAsPathExpansionRuleMap();
            if (rules.size() == 1 && rules.begin()->first == SdfPath::AbsoluteRootPath() &&
                rules.begin()->second == UsdTokens->expandPrims) return {};
            for (auto const& [path, rule] : rules) key += path.GetString() + "=" + rule.GetString() + ";";
        } else {
            const SdfPathExpression expression = collection.ResolveCompleteMembershipExpression();
            if (expression == SdfPathExpression::Everything()) return {};
            key += "expression:" + expression.GetText();
        }
        auto& kind = shadow ? m_shadow : m_light;
        for (auto const& category : kind)
            if (category.key == key) return key;
        if (kind.size() >= 32) {
            if (!m_warned) std::cerr << "PrismRT: more than 32 light or shadow link collections; further ones are ignored\n";
            m_warned = true;
            return {};
        }
        kind.push_back({key, prototype, std::move(query)});
        m_inPrototypes = m_inPrototypes || !prototype.IsEmpty();
        return key;
    }
    bool active() const { return !m_light.empty() || !m_shadow.empty(); }
    // The light and shadow categories of a prim. `paths`: in the scene (instance proxies for
    // native instances).
    void categories(UsdStageRefPtr const& stage, LinkPaths const& paths, std::vector<std::string>* light,
                    std::vector<std::string>* shadow) const
    {
        std::vector<LinkPaths> scopes{paths};
        for (size_t count = m_inPrototypes ? paths.size() : 0; count > 0;) {
            // The outermost native instance that holds one of the first `count` paths.
            UsdPrim instance = stage->GetPrimAtPath(scopes.front()[count - 1]);
            if (!instance || !instance.IsInstanceProxy()) {
                --count;
                continue;
            }
            while (instance.IsInstanceProxy()) instance = instance.GetParent();
            LinkPaths inner(scopes.front().begin(), scopes.front().begin() + count);
            for (SdfPath& path : inner)
                path = path.ReplacePrefix(instance.GetPath(), instance.GetPrototype().GetPath());
            scopes.insert(scopes.begin(), std::move(inner));
        }
        auto add = [&](std::vector<Category> const& kind, std::vector<std::string>* keys) {
            for (auto const& category : kind) {
                // A rule map answers for prims only: the root's answer is that of an unnamed prim.
                auto match = [&](SdfPath const& path) {
                    const bool root = path.IsAbsoluteRootPath() && category.query.UsesPathExpansionRuleMap();
                    return category.query.IsPathIncluded(root ? SdfPath("/_") : path);
                };
                if (LinkIncludes(match, LinkScope(scopes, category.prototype))) keys->push_back(category.key);
            }
        };
        add(m_light, light);
        add(m_shadow, shadow);
    }

private:
    struct Category {
        std::string key;
        SdfPath prototype;
        UsdCollectionMembershipQuery query;
    };
    std::vector<Category> m_light, m_shadow;
    bool m_inPrototypes = false;  // a category of a light in a native prototype
    bool m_warned = false;
};

// What the lights and domes tell a device before the materials compile
// (varying_emitter_signal.h): the scene-level inputs of the GPU kernel
// features, as the light table and GPU scene derive them from the commit.
SceneOutlook LightOutlook(std::vector<LightDesc> const& lights, std::vector<EnvironmentDesc> const& domes,
                          bool motion)
{
    SceneOutlook outlook;
    outlook.motion = motion;
    for (auto const& dome : domes) AddEnvironmentOutlook(outlook, dome);
    for (auto const& light : lights) AddLightOutlook(outlook, light);
    return outlook;
}

// The volume material bound to `prim`, as a material of the scene, and the
// fields it reads. None, or one that cannot be used (a warning): invalid.
MaterialId BoundVolumeMaterial(Scene& scene, UsdPrim const& prim, LoadOptions const& options,
                               std::string const& libraries, std::map<SdfPath, MaterialId>& added,
                               std::vector<std::string>* fields)
{
    const UsdShadeMaterial material = ComputeBoundMaterialFor(prim, options.bindingPurposes);
    if (!material) return {};
    const std::string path = material.GetPath().GetString();
    std::optional<materials::VolumeMaterialDocument> document;
    if (auto source = UsdVolumeMaterialDataSource(material, options.time))
        document = materials::ReadVolumeMaterial(source, material.GetPath(), libraries);
    else if (const UsdShadeShader shader = material.ComputeVolumeSource({TfToken("mtlx")})) {
        // UsdImaging leaves out a terminal node that is not registered.
        TfToken id;
        shader.GetShaderId(&id);
        document.emplace();
        document->problem = materials::UnknownVolumeNode(shader.GetPath().GetString(), id.GetString());
    }
    if (!document)
        for (UsdShadeOutput const& output : material.GetVolumeOutputs())
            if (output.HasConnectedSource()) {
                document.emplace();
                document->problem = materials::OtherVolumeContext(
                    TfStringGetBeforeSuffix(output.GetBaseName().GetString(), ':'));
                break;
            }
    if (!document) return {};
    if (!document->problem.empty()) {
        prism::logging::Current().warnOnce("volume", prim.GetPath().GetString() + "|material",
                                           "volume " + prim.GetPath().GetString() + ": material " + path + ": " +
                                               document->problem + "; the default volume renders");
        return {};
    }
    *fields = document->fields;
    MaterialId& id = added[material.GetPath()];
    if (!id) {
        MaterialDesc desc;
        desc.kind = MaterialDesc::Kind::MaterialXString;
        desc.document = std::move(document->document);
        desc.name = path;
        id = scene.addMaterial(desc);
    }
    return id;
}

// The UsdVolVolume prims (visible, rendered purposes) as volumes of the
// scene: each one's field prims at the load time, its volume material and transform.
// Volumes in instances are not rendered (as in the Hydra delegate).
size_t AddVolumes(Scene& scene, UsdStageRefPtr const& stage, LoadOptions const& options, Shutter const& shutter,
                  std::string const& libraries)
{
    std::map<SdfPath, MaterialId> added;
    const UsdTimeCode time = options.time;
    UsdGeomXformCache transforms(time);
    std::optional<std::vector<UsdGeomXformCache>> motionTransforms;
    size_t count = 0;
    for (const UsdPrim& prim : UsdPrimRange(stage->GetPseudoRoot(), UsdTraverseInstanceProxies())) {
        if (!prim.IsA<UsdVolVolume>()) continue;
        const std::string path = prim.GetPath().GetString();
        const UsdGeomImageable imageable(prim);
        if (imageable.ComputeVisibility(time) == UsdGeomTokens->invisible) continue;
        const TfToken purpose = imageable.ComputePurpose();
        if (purpose != UsdGeomTokens->default_) {
            auto const& included = options.includedPurposes;
            const bool rendered = included.empty() ? purpose == UsdGeomTokens->render
                                                   : std::find(included.begin(), included.end(), purpose) != included.end();
            if (!rendered) continue;
        }
        bool instanced = prim.IsInstanceProxy();
        for (UsdPrim parent = prim.GetParent(); parent && !instanced; parent = parent.GetParent())
            instanced = parent.IsA<UsdGeomPointInstancer>();
        if (instanced) {
            prism::logging::Current().warnOnce("volume", path + "|instanced",
                                               "volume " + path + " is instanced; instanced volumes are not rendered");
            continue;
        }
        std::vector<std::string> materialFields;
        const MaterialId material = BoundVolumeMaterial(scene, prim, options, libraries, added, &materialFields);
        std::vector<volumes::VolumeFieldSource> fields;
        for (auto const& [name, fieldPath] : UsdVolVolume(prim).GetFieldPaths()) {
            const UsdPrim field = stage->GetPrimAtPath(fieldPath);
            volumes::VolumeFieldSource source;
            source.name = name.GetString();
            source.path = fieldPath.GetString();
            source.openVdb = field && field.IsA<UsdVolOpenVDBAsset>();
            if (field) {
                field.GetAttribute(TfToken("filePath")).Get(&source.file, time);
                TfToken token;
                if (field.GetAttribute(TfToken("fieldName")).Get(&token, time)) source.fieldName = token.GetString();
                if (field.GetAttribute(TfToken("fieldDataType")).Get(&token, time)) source.dataType = token.GetString();
                field.GetAttribute(TfToken("fieldIndex")).Get(&source.fieldIndex, time);
            }
            fields.push_back(std::move(source));
        }
        std::vector<std::string> missingFiles;
        const auto desc = volumes::MakeVolumeDesc(path, fields, stage->GetPathResolverContext(), materialFields, &missingFiles);
        for (std::string const& file : missingFiles) {
            // Strict mode only: the default renders without the field, with a warning.
            prism::logging::ProblemScope problemScope(path);
            prism::logging::ReportProblem("", "volume file '" + file + "' not found", true);
        }
        if (desc) {
            InstanceDesc instance;
            instance.prototype = scene.addVolume(*desc);
            const GfMatrix4d world = transforms.GetLocalToWorldTransform(prim);
            instance.transform = Constant(ToMatrix4d(world));
            if (material) instance.materials = {material};
            scene.addInstance(instance);
            ++count;
            if (!motionTransforms) {
                motionTransforms.emplace();
                for (double offset : MotionSampleTimes(stage, time, shutter))
                    motionTransforms->emplace_back(UsdTimeCode(time.GetValue() + offset));
            }
            if (std::any_of(motionTransforms->begin(), motionTransforms->end(),
                            [&](UsdGeomXformCache& at) { return at.GetLocalToWorldTransform(prim) != world; }))
                volumes::WarnMoving(path);
        }
    }
    return count;
}

} // namespace

Shutter MotionShutter(UsdStageRefPtr const& stage, LoadOptions const& options)
{
    if (motion::Open(options.shutter) || !options.cameraShutters || !options.time.IsNumeric() || !stage)
        return options.shutter;
    // The union of the cameras' authored shutters, as the CLI reads motion
    // over its camera's.
    Shutter result;
    for (const auto& prim : stage->Traverse()) {
        const UsdGeomCamera camera(prim);
        if (!camera) continue;
        if (!camera.GetShutterOpenAttr().HasAuthoredValue() && !camera.GetShutterCloseAttr().HasAuthoredValue())
            continue;
        Shutter authored;
        camera.GetShutterOpenAttr().Get(&authored.open, options.time);
        camera.GetShutterCloseAttr().Get(&authored.close, options.time);
        if (!motion::Open(authored)) continue;
        if (!motion::Open(result)) {
            result = authored;
        } else {
            result.open = std::min(result.open, authored.open);
            result.close = std::max(result.close, authored.close);
        }
    }
    return result;
}

namespace {

LoadResult LoadStage(Scene& scene, UsdStageRefPtr const& stage, LoadOptions const& options, bool deferMaterials)
{
    if (!stage) throw Error(ErrorCode::InvalidArgument, "no USD stage");
    RendererContext& renderer = detail::SceneAccess::context(scene);
    // Diagnostics of the material service and lights go to the scene's renderer.
    prism::logging::Bind logBinding(&renderer.logger());
    const UsdTimeCode time = options.time;
    const Shutter shutter = MotionShutter(stage, options);
    LoadResult result;
    // The stage's metres per unit (USD's 0.01 when unauthored), which auto
    // media units convert media values with (SceneOptions::metersPerUnit).
    detail::SceneAccess::setFileMetersPerUnit(scene, UsdGeomGetStageMetersPerUnit(stage));

    // ── Lights and domes (UsdLux), read first: placements need the link
    // categories.
    LightLinks links;
    std::vector<LightDesc> lights;
    std::vector<EnvironmentDesc> domes;
    bool motion = false;
    {
        prism::load_profile::Scope lightProfile("usd.lights");
        // Motion blur: lights move by their transforms at the motion sample
        // times (docs/motion_blur.md); domes do not.
        const std::vector<double> motionTimes = MotionSampleTimes(stage, time, shutter);
        motion = motionTimes.size() > 1;
        for (USDMesh::PlacedLight const& placed : USDMesh::placeLights(stage, time, motionTimes)) {
            UsdPrim const& prim = placed.prim;
            UsdLuxLightAPI light(prim);
            // The space of the colour and the texture: the tag when the colour
            // management knows it, else the untagged UsdLux space.
            const LightColorSpaces tags = ComputeLightColorSpaces(prim);
            auto spaceOf = [&](PXR_NS::TfToken const& tag, color::UntaggedColorInput input) {
                return tag.IsEmpty() ? color::UntaggedColorSpaceName(input)
                                     : color::TaggedOrUntaggedColorSpace(renderer.colorManagement().get(),
                                                                         tag.GetString(), input,
                                                                         color::kDefaultUntaggedColorPolicy);
            };
            GfVec3f color(1); float intensity = 1, exposure = 0;
            light.GetColorAttr().Get(&color, time); light.GetIntensityAttr().Get(&intensity, time);
            light.GetExposureAttr().Get(&exposure, time);
            bool enableTemperature = false; float temperature = 6500.0f;
            light.GetEnableColorTemperatureAttr().Get(&enableTemperature, time);
            light.GetColorTemperatureAttr().Get(&temperature, time);
            if (enableTemperature) color = GfCompMult(color, UsdLuxBlackbodyTemperatureAsRgb(temperature));
            const bool isDome = prim.IsA<UsdLuxDomeLight>() || prim.IsA<UsdLuxDomeLight_1>();
            if (isDome) {
                if (!options.domes) continue;
                EnvironmentDesc dome;
                dome.kind = EnvironmentDesc::Kind::Dome;
                dome.color = Color3(color[0], color[1], color[2]);
                dome.colorSpace = spaceOf(tags.color, color::UntaggedColorInput::LightColor);
                dome.intensity = intensity;
                dome.exposure = exposure;
                SdfAssetPath asset;
                const UsdAttribute file = prim.GetAttribute(UsdLuxTokens->inputsTextureFile);
                file.Get(&asset, time);
                dome.texture = ResolvedLightTexture(asset, stage->GetPathResolverContext());
                // As in the Hydra delegate: a white dome.
                if (!asset.GetAssetPath().empty() && dome.texture.empty()) {
                    std::cerr << "PrismRT: could not resolve dome texture '" << asset.GetAssetPath()
                              << "'; the dome is white\n";
                    // Strict mode only: the default has always rendered the white dome.
                    prism::logging::ProblemScope problemScope(placed.path.GetString());
                    prism::logging::ReportProblem(asset.GetAssetPath(),
                        "texture file not found; the dome is rendered white", true);
                }
                dome.textureColorSpace = spaceOf(tags.texture, color::UntaggedColorInput::LightTexture);
                if (placed.placements.size() > 1) WarnInstancedDome(placed.path);
                dome.transform = Constant(ToMatrix4d(placed.placements.front().world));
                light.GetDiffuseAttr().Get(&dome.diffuse, time);
                light.GetSpecularAttr().Get(&dome.specular, time);
                domes.push_back(std::move(dome));
                continue;
            }
            LightDesc params;
            if (prim.IsA<UsdLuxSphereLight>()) {
                params.shape = LightDesc::Shape::Sphere;
                UsdLuxSphereLight(prim).GetRadiusAttr().Get(&params.radius, time);
                UsdLuxSphereLight(prim).GetTreatAsPointAttr().Get(&params.treatAsPoint, time);
            } else if (prim.IsA<UsdLuxRectLight>()) {
                params.shape = LightDesc::Shape::Rect;
                UsdLuxRectLight(prim).GetWidthAttr().Get(&params.width, time);
                UsdLuxRectLight(prim).GetHeightAttr().Get(&params.height, time);
            } else if (prim.IsA<UsdLuxDiskLight>()) {
                params.shape = LightDesc::Shape::Disk;
                UsdLuxDiskLight(prim).GetRadiusAttr().Get(&params.radius, time);
            } else if (prim.IsA<UsdLuxCylinderLight>()) {
                params.shape = LightDesc::Shape::Cylinder;
                UsdLuxCylinderLight(prim).GetRadiusAttr().Get(&params.radius, time);
                UsdLuxCylinderLight(prim).GetLengthAttr().Get(&params.length, time);
            } else if (prim.IsA<UsdLuxDistantLight>()) {
                params.shape = LightDesc::Shape::Distant;
                UsdLuxDistantLight(prim).GetAngleAttr().Get(&params.angle, time);
            } else {
                std::cerr << "PrismRT: light type '" << prim.GetTypeName() << "' is not supported; skipped\n";
                continue;
            }
            params.color = Color3(color[0], color[1], color[2]);
            params.colorSpace = spaceOf(tags.color, color::UntaggedColorInput::LightColor);
            params.intensity = intensity;
            params.exposure = exposure;
            light.GetNormalizeAttr().Get(&params.normalize, time);
            light.GetDiffuseAttr().Get(&params.diffuse, time);
            light.GetSpecularAttr().Get(&params.specular, time);
            params.shaping = ShapingParameters(prim, time);
            params.shaping.focusTintColorSpace = spaceOf(tags.focusTint, color::UntaggedColorInput::LightColor);
            // Hydra's light:cameraVisibility, which UsdImaging reads from the
            // prim's `cameraVisibility` attribute.
            if (const UsdAttribute visibility = prim.GetAttribute(TfToken("cameraVisibility")))
                visibility.Get(&params.cameraVisible, time);
            params.lightLinkCategory = links.category(light.GetLightLinkCollectionAPI(), false);
            params.shadowLinkCategory = links.category(light.GetShadowLinkCollectionAPI(), true);
            if (params.shape == LightDesc::Shape::Rect) {
                SdfAssetPath asset;
                const UsdAttribute file = UsdLuxRectLight(prim).GetTextureFileAttr();
                file.Get(&asset, time);
                params.texture = ResolvedLightTexture(asset, stage->GetPathResolverContext());
                params.textureColorSpace = spaceOf(tags.texture, color::UntaggedColorInput::LightTexture);
                if (!asset.GetAssetPath().empty() && params.texture.empty()) {
                    std::cerr << "PrismRT: could not resolve the texture '" << asset.GetAssetPath() << "' of the light "
                              << placed.path << "; the light is rendered without it\n";
                    // Strict mode only: the default has always lit without the texture.
                    prism::logging::ProblemScope problemScope(placed.path.GetString());
                    prism::logging::ReportProblem(asset.GetAssetPath(),
                        "texture file not found; the light is rendered without it", true);
                }
            }
            for (USDMesh::LightPlacement const& placement : placed.placements) {
                params.transform = Constant(ToMatrix4d(placement.world));
                if (!motionTimes.empty()) {
                    Sampled<Matrix4d> samples;
                    bool moves = false;
                    for (size_t k = 0; k < motionTimes.size(); ++k) {
                        samples.push_back({motionTimes[k], ToMatrix4d(placement.worldSamples[k])});
                        moves = moves || samples.back().value != samples.front().value;
                    }
                    if (moves) params.transform = std::move(samples);
                }
                lights.push_back(params);
            }
        }
    }
    // The renderer's devices learn the scene's lights before its materials
    // compile below (the Vulkan device predicts its raygen shader variant).
    result.volumes = AddVolumes(scene, stage, options, shutter, renderer.options().materials.materialxLibraries);
    SceneOutlook outlook = LightOutlook(lights, domes, motion);
    outlook.volumes = result.volumes > 0;
    if (auto const& signal = renderer.varyingEmitters()) signal->NoteScene(outlook);

    // ── Materials and gprims.
    USDMesh::LoadOptions load;
    load.bindingPurposes = options.bindingPurposes;
    load.includedPurposes = options.includedPurposes;
    load.time = time;
    load.shutter = shutter;
    load.renderer = renderer.options();
    load.materials = renderer.materialSettings();
    load.materialOutputs = scene.options().materialOutputs;
    load.deferMaterials = deferMaterials;
    load.shadowCatchers = options.shadowCatchers;
    for (SdfPath const& path : options.shadowCatchers)
        if (!stage->GetPrimAtPath(path))
            throw Error(ErrorCode::NotFound, "shadow catcher: the scene has no prim <" + path.GetString() + ">");
    const std::string libraries = renderer.options().materials.materialxLibraries;
    const std::string mdlPath = renderer.options().materials.materialxMdlPath.empty()
        ? libraries + "/mdl" : renderer.options().materials.materialxMdlPath;
    // Without the MaterialX libraries or the MDL SDK no material compiles:
    // the reader gives the bound materials the error material.
    mdl::Context* context = nullptr;
    if (materials::CheckMaterialEnvironment(libraries, mdlPath).empty()) context = &materials::SharedMdlContext();
    auto reader = std::make_shared<USDMesh>(stage, context, libraries, mdlPath, std::move(load));
    // Curve placements count with the meshes: LoadResult keeps its layout.
    result.meshPlacements = reader->meshPlacementCount() + reader->curvePlacementCount();
    result.spheres = reader->sphereCount();
    result.materials = reader->materials.size();
    outlook.spheres = result.spheres > 0;
    outlook.curves = reader->curvePlacementCount() > 0;
    outlook.shadowCatchers = reader->hasShadowCatchers();
    if (auto const& signal = renderer.varyingEmitters()) signal->NoteScene(outlook);
    std::optional<prism::load_profile::Scope> emitProfile;
    emitProfile.emplace("usd.emit");
    reader->emit(scene, links.active() ? USDMesh::LinkCategories(
        [&](USDMesh::PlacementIds const& ids, std::vector<std::string>* light, std::vector<std::string>* shadow) {
            LinkPaths paths{ids.path};
            paths.insert(paths.end(), ids.instancers.begin(), ids.instancers.end());
            links.categories(stage, paths, light, shadow);
        }) : USDMesh::LinkCategories(), options.materialOverrides);
    emitProfile.reset();
    if (reader->materialsDeferred())
        detail::SceneAccess::setCommitBarrier(scene, [reader](Scene& committing) { reader->finishMaterials(committing); });

    for (auto const& light : lights) scene.addLight(light);
    for (auto const& dome : domes) scene.addEnvironment(dome);
    result.lights = lights.size();
    result.domes = domes.size();
    if (options.cameras)
        for (UsdPrim const& prim : stage->Traverse())
            if (prim.IsA<UsdGeomCamera>()) {
                // Each camera moves over the load's shutter, else over its
                // own authored one.
                CameraDesc camera = LoadCamera(stage, prim.GetPath(), time, options.shutter);
                if (!motion::Open(options.shutter) && options.cameraShutters && camera.shutter &&
                    motion::Open(*camera.shutter) && time.IsNumeric())
                    camera = LoadCamera(stage, prim.GetPath(), time, *camera.shutter);
                result.cameras[prim.GetPath().GetString()] = scene.addCamera(camera);
            }
    return result;
}

} // namespace

LoadResult Load(Scene& scene, UsdStageRefPtr const& stage, LoadOptions const& options)
{
    return LoadStage(scene, stage, options, false);
}

LoadResult LoadDeferringMaterials(Scene& scene, UsdStageRefPtr const& stage, LoadOptions const& options)
{
    return LoadStage(scene, stage, options, true);
}

void WaitForBackgroundWork() { prism::materials::WaitForPrewarms(); }

} // namespace prism::usd
