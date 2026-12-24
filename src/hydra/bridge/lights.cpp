// Lights: domes (sampling tables, composite environment, the application's default dome),
// light shaping, and the UsdLux analytic lights of the snapshot's light table.
#include "hydra/bridge/snapshot.h"
#include "hydra/backdrop_scene_index.h"
#include "color/color_management.h"
#include "core/utf8_path.h"
#include "device/light_table.h"
#include "material/materialx/light_texture_file.h"
#include "material/materialx/resolved_resource.h"
#include "renderer/logger.h"
#include "scene/scene_lights.h"
#include "usd/gf_convert.h"
#include "usd/light_color_space.h"
#include "usd/light_instances.h"

#include "pxr/usd/ar/resolver.h"
#include "pxr/usd/ar/resolverContextBinder.h"
#include "pxr/usd/sdf/assetPath.h"
#include "pxr/usd/usdLux/blackbody.h"
#include "pxr/imaging/hd/collectionsSchema.h"
#include "pxr/imaging/hd/instancedBySchema.h"
#include "pxr/imaging/hd/light.h"
#include "pxr/imaging/hd/lightSchema.h"
#include "pxr/imaging/hd/tokens.h"

#include <algorithm>
#include <array>
#include <exception>
#include <filesystem>
#include <functional>

namespace prism::hydra::bridge {

namespace {
// The space a light's colour or texture is read in: its tag (colorSpace
// metadata or UsdColorSpaceAPI, which hdPrismImaging's API schema adapter publishes
// on the light prim; src/usd/light_color_space.h) when the colour management
// knows it, else the space of untagged UsdLux colours.
std::string _LightColorSpace(Snapshot const *snapshot, TfToken const &tag, prism::color::UntaggedColorInput input)
{
    if (tag.IsEmpty()) return prism::color::UntaggedColorSpaceName(input);
    return prism::color::TaggedOrUntaggedColorSpace(snapshot->scene->colorManagement.get(), tag.GetString(), input,
                                                    prism::color::kDefaultUntaggedColorPolicy);
}
} // namespace

// What a dome's sampling tables are built from (EnvironmentCache's key): its
// resolved texture, the space of its texels and the colour that multiplies it.
// False: no dome here. `source` (optional): the texture's path as the
// resolver gives it, which ReloadResource matches.
bool _DomeSource(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path, HdSceneIndexPrim const &prim,
                 Snapshot const *snapshot, std::string *resolved, std::string *textureSpace, Color3 *multiplier,
                 std::string *source = nullptr)
{
    if (!_WorldVisible(scene, path)) return false;
    HdContainerDataSourceHandle light = HdLightSchema::GetFromParent(prim.dataSource).GetContainer();
    if (!light) return false;
    GfVec3f color = _ContainerValue(light, HdLightTokens->color, GfVec3f(1.0f));
    if (_ContainerValue(light, HdLightTokens->enableColorTemperature, false))
        color = GfCompMult(color, UsdLuxBlackbodyTemperatureAsRgb(
            _ContainerValue(light, HdLightTokens->colorTemperature, 6500.0f)));
    const float scale = _ContainerValue(light, HdLightTokens->intensity, 1.0f) *
                        std::exp2(_ContainerValue(light, HdLightTokens->exposure, 0.0f));
    const prism::usd::LightColorSpaces tags = prism::usd::LightColorSpacesFrom(prim.dataSource);
    *multiplier = prism::color::ColorToWorkingSpace(
        snapshot->scene->color(), Color3(color[0], color[1], color[2]),
        _LightColorSpace(snapshot, tags.color, prism::color::UntaggedColorInput::LightColor)) * scale;
    *textureSpace = _LightColorSpace(snapshot, tags.texture, prism::color::UntaggedColorInput::LightTexture);
    const SdfAssetPath asset = _ContainerValue(light, HdLightTokens->textureFile, SdfAssetPath());
    // A file on disk, or the bytes of a packaged or resolver-served texture
    // materialized in the cache; the resolver context is the caller's.
    *resolved = prism::materialx::ResolveLightTextureFile(asset, ArGetResolver().GetCurrentContext(), source);
    return true;
}

bool _IsEngineLightPath(SdfPath const &path);

// Builds the sampling tables of the scene's textured domes (hundreds of
// milliseconds for a large sky) into the environment cache and returns them,
// to be held until the walk has taken them: run beside the material
// preparation, the walk's _SetDomeEnvironment then finds them built.
// While the backdrop is on, the scene's own lights and domes (and the
// application's) do not light it: the CLI's commit skips them the same way
// (Scene::Impl::backdrop).
static bool _BackdropSkips(Snapshot const *snapshot, SdfPath const &path)
{
    return snapshot->backdropLighting && !PrismBackdropSceneIndex::IsBackdropPath(path);
}

void _PrepareDomes(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path, Snapshot *snapshot,
                   std::function<bool()> const &cancelled,
                   std::vector<std::shared_ptr<const LocalEnvironment>> *prepared)
{
    if (cancelled && cancelled()) return;
    const HdSceneIndexPrim prim = scene->GetPrim(path);
    if (prim.primType == HdPrimTypeTokens->domeLight && !_IsEngineLightPath(path) &&
        !_BackdropSkips(snapshot, path)) {
        std::string resolved, textureSpace;
        Color3 multiplier;
        try {
            if (_DomeSource(scene, path, prim, snapshot, &resolved, &textureSpace, &multiplier) && !resolved.empty())
                prepared->push_back(snapshot->prototypePool->environmentCache.Get(
                    std::make_shared<ImageTexture<Color3>>(prism::Utf8Path(resolved), textureSpace,
                                                           snapshot->scene->colorManagement),
                    multiplier, snapshot->scene->color()));
        } catch (std::exception const &) {
            // The walk reports what fails to load.
        }
    }
    for (SdfPath const &child : scene->GetChildPrimPaths(path))
        _PrepareDomes(scene, child, snapshot, cancelled, prepared);
}

// Where a light prim shines from: its own place, or each visible instance of
// the prototype it lies in. Notes the instancers of every level (_MovesLights).
static std::vector<InstancePlacement> _LightPlacements(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path,
                                                       HdSceneIndexPrim const &prim, Snapshot *snapshot)
{
    std::function<void(HdContainerDataSourceHandle const &)> note = [&](HdContainerDataSourceHandle const &data) {
        auto const by = HdInstancedBySchema::GetFromParent(data);
        if (!by || !by.GetPaths()) return;
        for (SdfPath const &instancer : by.GetPaths()->GetTypedValue(0.0f))
            if (snapshot->lightInstancers.insert(instancer).second) note(scene->GetPrim(instancer).dataSource);
    };
    note(prim.dataSource);
    if (!_WorldVisible(scene, path)) return {};
    if (!HdInstancedBySchema::GetFromParent(prim.dataSource)) return {{_WorldTransform(scene, path), {}, -1, {}}};
    std::vector<InstancePlacement> placements = _InstancePlacements(scene, path, prim.dataSource);
    std::erase_if(placements, [&](InstancePlacement const &placement) {
        return prism::usd::HiddenByScale(placement.transform) ||
            std::any_of(placement.chain.begin(), placement.chain.end(), [&](InstanceLevel const &level) {
                return !_WorldVisible(scene, level.instancerPath);
            });
    });
    return placements;
}

bool _MovesLights(Snapshot const &snapshot, std::unordered_set<SdfPath, SdfPath::Hash> const &paths)
{
    return std::any_of(snapshot.lightInstancers.begin(), snapshot.lightInstancers.end(), [&](SdfPath path) {
        if (paths.empty()) return true;
        for (; !path.IsEmpty() && path != SdfPath::AbsoluteRootPath(); path = path.GetParentPath())
            if (paths.contains(path)) return true;
        return false;
    });
}

void _SetDomeEnvironment(HdSceneIndexBaseRefPtr const &scene,
                         SdfPath const &path, HdSceneIndexPrim const &prim,
                         Snapshot *snapshot)
{
    if (_BackdropSkips(snapshot, path)) return;
    std::vector<InstancePlacement> const placements = _LightPlacements(scene, path, prim, snapshot);
    if (placements.empty()) return;
    if (!placements.front().chain.empty()) {
        // One dome per USD prim: the authored one when it is drawn too, else
        // the first visible instance's.
        SdfPath const authored = _PrototypePrimPath(path);
        const bool drawn = scene->GetPrim(authored).primType == HdPrimTypeTokens->domeLight ||
            !snapshot->instancedDomes.insert(authored).second;
        if (drawn || placements.size() > 1)
            prism::usd::WarnInstancedDome(_InstancePaths(scene, path, placements.front().chain).back().front());
        if (drawn) return;
    }
    HdLightSchema schema = HdLightSchema::GetFromParent(prim.dataSource);
    HdContainerDataSourceHandle light = schema.GetContainer();
    if (!light) return;
    const TfToken format = _ContainerValue(light, HdLightTokens->textureFormat, TfToken());
    if (!format.IsEmpty() && format != TfToken("automatic") && format != TfToken("latlong") &&
        snapshot->warnedFeatures.insert("domeTextureFormat").second)
        TF_WARN("PrismRT: dome texture format '%s' is not supported; reading it as lat-long",
                format.GetText());
    // UsdLux colours are linear Rec.709 unless tagged (the blackbody colour
    // tints them, as for the other lights); the texture converts on
    // preparation.
    std::string resolved, textureSpace, source;
    Color3 multiplier;
    if (!_DomeSource(scene, path, prim, snapshot, &resolved, &textureSpace, &multiplier, &source)) return;
    const SdfAssetPath asset = _ContainerValue(
        light, HdLightTokens->textureFile, SdfAssetPath());
    // Keyed by the asset's own path: a texture served by a resolver is read
    // from a copy in the material cache, which no host names.
    if (!resolved.empty()) {
        snapshot->lightTextureFiles[MaterialService::ResourceKey(source.empty() ? resolved : source)]
            .push_back(path);
        if (prism::materialx::ServedFromMemory(source)) snapshot->lightMemoryTextures.insert(source);
    }
    // A texture that does not resolve or cannot be read leaves a white dome
    // (as the CLI's unresolved texture), warned once per renderer: the
    // snapshot is rebuilt on every scene edit.
    snapshot->environmentTexture.reset();
    if (!resolved.empty()) {
        try {
            snapshot->environmentTexture =
                std::make_unique<ImageTexture<Color3>>(prism::Utf8Path(resolved), textureSpace,
                                                       snapshot->scene->colorManagement);
        } catch (std::exception const &e) {
            prism::logging::Current().warnOnce("lights", "domeTexture|" + resolved,
                "could not read dome texture '" + resolved + "' (" + e.what() + "); the dome is white");
        }
    } else if (!asset.GetAssetPath().empty()) {
        prism::logging::Current().warnOnce("lights", "domeTexture|" + asset.GetAssetPath(),
            "could not resolve dome texture '" + asset.GetAssetPath() + "'; the dome is white");
    }
    if (!snapshot->environmentTexture)
        snapshot->environmentTexture = std::make_unique<ColorTexture>(Color3(1.0f));
    try {
        const GfMatrix4d worldToDome = placements.front().transform.GetInverse();
        std::array<float, 9> linear{};
        for (int row = 0; row < 3; ++row)
            for (int column = 0; column < 3; ++column)
                linear[row * 3 + column] = static_cast<float>(
                    worldToDome[column][row]);
        std::shared_ptr<Texture<Color3>> texture = snapshot->prototypePool->whiteEnvironmentTexture;
        if (auto* image = dynamic_cast<ImageTexture<Color3>*>(snapshot->environmentTexture.get()))
            texture = std::make_shared<ImageTexture<Color3>>(*image);
        auto local = snapshot->prototypePool->environmentCache.Get(std::move(texture), multiplier,
                                                                   snapshot->scene->color());
        auto dome = std::make_unique<CachedTransformedEnvironment>(std::move(local), linear);
        if (dome->singularTransform())
            TF_WARN("PrismRT: invalid or singular dome transform; using identity");
        dome->diffuseFactor = _ContainerValue(light, HdLightTokens->diffuse, 1.0f);
        dome->specularFactor = _ContainerValue(light, HdLightTokens->specular, 1.0f);
        // Several domes light the scene together (CompositeEnvironment).
        snapshot->scene->noEnvironment = false;
        if (++snapshot->domeCount == 1) {
            snapshot->environment = std::move(dome);
        } else {
            if (snapshot->domeCount == 2)
                snapshot->domeEnvironments.push_back(std::move(snapshot->environment));
            snapshot->domeEnvironments.push_back(std::move(dome));
            std::vector<const Environment *> parts;
            for (auto const &part : snapshot->domeEnvironments) parts.push_back(part.get());
            snapshot->environment = std::make_unique<CompositeEnvironment>(std::move(parts),
                                                                           snapshot->scene->color());
        }
        snapshot->scene->environment = snapshot->environment.get();
    } catch (std::exception const &e) {
        TF_WARN("PrismRT: failed to load dome environment: %s", e.what());
    }
}

// usdview's default dome light is a prim of the engine's task controller:
// /<delegate>/_UsdImaging_<renderer>_<engine>/lights/light_<n>.
bool _IsEngineLightPath(SdfPath const &path)
{
    if (path.GetPathElementCount() < 3) return false;
    SdfPath const scope = path.GetParentPath();
    return path.GetName().rfind("light_", 0) == 0 &&
           scope.GetName() == "lights" &&
           scope.GetParentPath().GetName().rfind("_UsdImaging_", 0) == 0;
}

// usdview adds its default dome only when the user turned it on, and its task
// controller does no check of the scene's lights, so a dome that is present is
// applied whatever the stage holds: it adds to the stage's lights and domes.
// The CLI adds its default dome without being asked, so it keeps it away from lit
// scenes and emissive geometry (scene commit).
void _ApplyDefaultDome(HdSceneIndexBaseRefPtr const &scene, Snapshot *snapshot)
{
    SdfPath const path = std::move(snapshot->defaultDomePath);
    snapshot->defaultDomePath = SdfPath();
    if (path.IsEmpty()) return;
    _SetDomeEnvironment(scene, path, scene->GetPrim(path), snapshot);
}

// UsdLuxShapingAPI inputs (HdLightTokens->shaping*). The light is shaped when
// one of them has a value; the others take the schema's fallbacks. The CLI
// reads the same (src/usd/usd_loader.cpp ShapingParameters).
prism::LightShapingParameters _ShapingParameters(HdContainerDataSourceHandle const &light)
{
    prism::LightShapingParameters s;
    auto read = [&](TfToken const &name, auto *value) {
        using T = std::remove_pointer_t<decltype(value)>;
        if (HdSampledDataSourceHandle source = HdSampledDataSource::Cast(light->Get(name))) {
            const VtValue v = source->GetValue(0.0f);
            if (v.IsHolding<T>()) {
                *value = v.UncheckedGet<T>();
                s.active = true;
            }
        }
    };
    GfVec3f tint(0.0f);
    SdfAssetPath ies;
    read(HdLightTokens->shapingFocus, &s.focus);
    read(HdLightTokens->shapingFocusTint, &tint);
    read(HdLightTokens->shapingConeAngle, &s.coneAngle);
    read(HdLightTokens->shapingConeSoftness, &s.coneSoftness);
    read(HdLightTokens->shapingIesFile, &ies);
    read(HdLightTokens->shapingIesAngleScale, &s.iesAngleScale);
    read(HdLightTokens->shapingIesNormalize, &s.iesNormalize);
    s.focusTint = Color3(tint[0], tint[1], tint[2]);
    if (s.active && !ies.GetAssetPath().empty()) {
        std::string resolved = ies.GetResolvedPath();
        if (resolved.empty()) resolved = ArGetResolver().Resolve(ies.GetAssetPath()).GetPathString();
        if (const auto file = prism::Utf8Path(resolved); !resolved.empty() && std::filesystem::exists(file))
            s.ies = prism::LoadIesProfile(file);
        else prism::WarnUnresolvedIesProfile(ies.GetAssetPath());
    }
    return s;
}

// UsdLux sphere, rect, disk, cylinder and distant lights.
void _AddAnalyticLight(HdSceneIndexBaseRefPtr const &scene,
                       SdfPath const &path, HdSceneIndexPrim const &prim,
                       Snapshot *snapshot)
{
    prism::LightParameters params;
    TfToken const &type = prim.primType;
    if (type == HdPrimTypeTokens->sphereLight) params.shape = prism::LightShape::Sphere;
    else if (type == HdPrimTypeTokens->rectLight) params.shape = prism::LightShape::Rect;
    else if (type == HdPrimTypeTokens->diskLight) params.shape = prism::LightShape::Disk;
    else if (type == HdPrimTypeTokens->cylinderLight) params.shape = prism::LightShape::Cylinder;
    else if (type == HdPrimTypeTokens->distantLight) params.shape = prism::LightShape::Distant;
    else {
        if (snapshot->warnedFeatures.insert("lightType:" + type.GetString()).second)
            TF_WARN("PrismRT: light type '%s' is not supported and will be skipped", type.GetText());
        return;
    }
    std::vector<InstancePlacement> const placements = _LightPlacements(scene, path, prim, snapshot);
    if (placements.empty()) return;
    HdContainerDataSourceHandle light =
        HdLightSchema::GetFromParent(prim.dataSource).GetContainer();
    if (!light) return;
    GfVec3f color = _ContainerValue(light, HdLightTokens->color, GfVec3f(1.0f));
    if (_ContainerValue(light, HdLightTokens->enableColorTemperature, false)) {
        const GfVec3f temperature = UsdLuxBlackbodyTemperatureAsRgb(
            _ContainerValue(light, HdLightTokens->colorTemperature, 6500.0f));
        color = GfCompMult(color, temperature);
    }
    const prism::usd::LightColorSpaces tags = prism::usd::LightColorSpacesFrom(prim.dataSource);
    params.color = Color3(color[0], color[1], color[2]);
    params.colorSpace = _LightColorSpace(snapshot, tags.color, prism::color::UntaggedColorInput::LightColor);
    params.intensity = _ContainerValue(light, HdLightTokens->intensity,
        params.shape == prism::LightShape::Distant ? 50000.0f : 1.0f);
    params.exposure = _ContainerValue(light, HdLightTokens->exposure, 0.0f);
    params.normalize = _ContainerValue(light, HdLightTokens->normalize, false);
    params.radius = _ContainerValue(light, HdLightTokens->radius, 0.5f);
    params.width = _ContainerValue(light, HdLightTokens->width, 1.0f);
    params.height = _ContainerValue(light, HdLightTokens->height, 1.0f);
    params.length = _ContainerValue(light, HdLightTokens->length, 1.0f);
    params.angle = _ContainerValue(light, HdLightTokens->angle, 0.53f);
    params.treatAsPoint = _ContainerValue(light, _LightTokens().treatAsPoint, false);
    params.cameraVisible = _ContainerValue(light, _LightTokens().cameraVisibility, false);
    params.diffuse = _ContainerValue(light, HdLightTokens->diffuse, 1.0f);
    params.specular = _ContainerValue(light, HdLightTokens->specular, 1.0f);
    params.shaping = _ShapingParameters(light);
    params.shaping.focusTintColorSpace =
        _LightColorSpace(snapshot, tags.focusTint, prism::color::UntaggedColorInput::LightColor);
    // Light linking (HdsiLightLinkingSceneIndex): a category per non-trivial
    // collection, at most 32 of each kind. The copies of an instanced light
    // share one: its name is their collection.
    SdfPath const prototype = prism::usd::NativePrototype(_PrototypePrimPath(path));
    auto categoryBit = [&](TfToken const &link, auto &bits) -> uint32_t {
        Snapshot::LinkCategory category{_ContainerValue(light, link, TfToken()), prototype};
        if (category.first.IsEmpty()) return 0u;
        Snapshot::LinkCollection linked;
        auto const collection = HdCollectionsSchema::GetFromParent(prim.dataSource).GetCollection(link).GetMembershipExpression();
        if (collection) {
            linked = {_PrototypeExpression(path, collection->GetTypedValue(0.0f)), !placements.front().chain.empty()};
            if (linked.instancedLight) category.first = TfToken(linked.expression.GetText());
        }
        const uint32_t bit = bits.bit(category, true);
        if (bits.overflowed && snapshot->warnedFeatures.insert("linkCategories").second)
            TF_WARN("PrismRT: more than 32 light or shadow link collections; further ones are ignored");
        if (bit != 0 && collection) snapshot->linkCollections.try_emplace(category, std::move(linked));
        return bit;
    };
    const uint32_t lightLinkBit = categoryBit(HdTokens->lightLink, snapshot->lightLinkBits);
    const uint32_t shadowLinkBit = categoryBit(HdTokens->shadowLink, snapshot->shadowLinkBits);
    std::shared_ptr<Texture<Color3>> texture;
    if (params.shape == prism::LightShape::Rect) {
        const SdfAssetPath asset = _ContainerValue(light, HdLightTokens->textureFile, SdfAssetPath());
        std::string source;
        const std::string resolved =
            prism::materialx::ResolveLightTextureFile(asset, ArGetResolver().GetCurrentContext(), &source);
        if (!resolved.empty()) {
            snapshot->lightTextureFiles[MaterialService::ResourceKey(source.empty() ? resolved : source)]
                .push_back(path);
            if (prism::materialx::ServedFromMemory(source)) snapshot->lightMemoryTextures.insert(source);
            try {
                texture = std::make_shared<ImageTexture<Color3>>(
                    prism::Utf8Path(resolved),
                    _LightColorSpace(snapshot, tags.texture, prism::color::UntaggedColorInput::LightTexture),
                    snapshot->scene->colorManagement);
            } catch (std::exception const &e) {
                TF_WARN("PrismRT: failed to load light texture '%s': %s", resolved.c_str(), e.what());
            }
        } else if (!asset.GetAssetPath().empty()) {
            TF_WARN("PrismRT: could not resolve light texture '%s'", asset.GetAssetPath().c_str());
        }
    }
    for (InstancePlacement const &placement : placements) {
        std::array<double, 16> matrix{};
        for (int row = 0; row < 4; ++row)
            for (int column = 0; column < 4; ++column) matrix[row * 4 + column] = placement.transform[row][column];
        prism::SceneLight result = prism::MakeSceneLight(params, matrix, snapshot->scene->color());
        result.lightLinkBit = lightLinkBit;
        result.shadowLinkBit = shadowLinkBit;
        result.texture = texture;
        snapshot->scene->lights.push_back(std::move(result));
        snapshot->lightPlacements.resize(snapshot->scene->lights.size() - 1);
        snapshot->lightPlacements.push_back({path, placement.chain});
    }
}

// A light prim: the application's own (usdview's camera light) lights the
// scene without making it a lit stage.
void _AddLight(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path,
               HdSceneIndexPrim const &prim, Snapshot *snapshot)
{
    if (_BackdropSkips(snapshot, path)) return;
    _AddAnalyticLight(scene, path, prim, snapshot);
}

} // namespace prism::hydra::bridge
