// Full snapshot builds: the scene walk over the captured prims, restoring evicted
// prototypes, and the material requests compiled beside the mesh preparation.
#include "hydra/bridge/snapshot.h"
#include "core/load_profile.h"
#include "core/progress.h"

#include "pxr/usd/ar/resolver.h"
#include "pxr/usd/ar/resolverContextBinder.h"
#include "pxr/imaging/hd/geomSubsetSchema.h"
#include "pxr/imaging/hd/instancedBySchema.h"
#include "pxr/imaging/hd/instancerTopologySchema.h"
#include "pxr/imaging/hd/light.h"
#include "pxr/imaging/hd/lightSchema.h"
#include "pxr/imaging/hd/tokens.h"

#include <tbb/task_arena.h>
#include <tbb/task_group.h>

#include <algorithm>
#include <exception>
#include <functional>
#include <future>
#include <optional>

namespace prism::hydra::bridge {

namespace {

// The children of a prim in the scene index's order, except native instancing prototypes
// (/UsdNiPropagatedPrototypes/<bindings>/__Prototype_<n>): the stage numbers those in the order
// its parallel composition finds them, which changes from one load to the next, and the prim
// ids, and so the materials' and the GPU kernel's program order, would follow it. They go in
// the order of their instances' first location (their instancer's instanceLocations).
SdfPathVector _ChildrenInStableOrder(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path)
{
    SdfPathVector children = scene->GetChildPrimPaths(path);
    if (children.size() < 2) return children;
    std::vector<std::pair<std::string, SdfPath>> keyed;
    for (SdfPath const &child : children) {
        if (!TfStringStartsWith(child.GetName(), "__Prototype_")) return children;
        std::string key;
        bool found = false;
        for (SdfPath const &inner : scene->GetChildPrimPaths(child)) {
            HdSceneIndexPrim const prim = scene->GetPrim(inner);
            if (prim.primType != HdPrimTypeTokens->instancer) continue;
            HdPathArrayDataSourceHandle const locations =
                HdInstancerTopologySchema::GetFromParent(prim.dataSource).GetInstanceLocations();
            if (!locations) continue;
            for (SdfPath const &location : locations->GetTypedValue(0.0f)) {
                std::string const text = location.GetString();
                if (!found || text < key) key = text;
                found = true;
            }
        }
        if (!found) return children;
        keyed.emplace_back(std::move(key), child);
    }
    std::sort(keyed.begin(), keyed.end(), [](auto const &a, auto const &b) { return a.first < b.first; });
    for (size_t i = 0; i < keyed.size(); ++i) children[i] = keyed[i].second;
    return children;
}

} // namespace

void _Walk(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path,
           MaterialService *materials, Snapshot *snapshot,
           TfTokenVector const &renderTags,
           std::function<bool()> const &cancelled,
           MeshPreparation *preparation, bool traverseChildren)
{
    if (cancelled && cancelled()) return;
    HdSceneIndexPrim prim = scene->GetPrim(path);
    if (prim.primType == HdPrimTypeTokens->mesh ||
        prim.primType == HdPrimTypeTokens->sphere ||
        prim.primType == HdPrimTypeTokens->basisCurves) {
        // Spheres and curves: one prototype per prim.
        auto const appendOther = prim.primType == HdPrimTypeTokens->sphere ? _AppendSphere : _AppendCurves;
        const GfMatrix4d world = _WorldTransform(scene, path);
        const bool isInstanced = bool(
            HdInstancedBySchema::GetFromParent(prim.dataSource));
        std::vector<InstancePlacement> placements;
        bool placementsPrepared = false;
        PreparedMesh const *prepared = nullptr;
        if (preparation && prim.primType == HdPrimTypeTokens->mesh) {
            auto const storedPlacements = preparation->placements.find(path);
            if (storedPlacements != preparation->placements.end()) {
                placements = std::move(storedPlacements->second);
                placementsPrepared = true;
            }
            auto const storedMesh = preparation->meshes.find(path);
            if (storedMesh != preparation->meshes.end())
                prepared = &storedMesh->second;
        }
        if (!placementsPrepared)
            placements = _InstancePlacements(scene, path, prim.dataSource);
        if (snapshot->evictedPrototypes.contains(path)) {
            const bool enabled = placements.empty()
                ? !isInstanced && _PlacementEligible(scene, path, prim.dataSource, {}, renderTags)
                : std::any_of(placements.begin(), placements.end(), [&](auto const &placement) {
                    return _PlacementEligible(scene, path, prim.dataSource, placement.chain, renderTags);
                });
            if (!enabled) {
                if (!isInstanced) _EnsurePrimId(snapshot, {path, {}});
                for (auto const &placement : placements)
                    _EnsurePrimId(snapshot, {path, placement.instancerPath});
                if (traverseChildren)
                    for (SdfPath const &child : scene->GetChildPrimPaths(path))
                        _Walk(scene, child, materials, snapshot, renderTags, cancelled,
                              preparation);
                return;
            }
            snapshot->evictedPrototypes.erase(path);
            {
                std::lock_guard lock(snapshot->prototypePool->mutex);
                snapshot->prototypePool->evictedPaths.erase(path);
            }
            ++snapshot->prototypePool->hiddenGeometryRestorations;
        }
        if (placements.empty() && !isInstanced) {
            if (prim.primType == HdPrimTypeTokens->mesh)
                _AppendMesh(scene, path, prim, materials, snapshot,
                            world, SdfPath(), -1, {}, renderTags, prepared);
            else
                appendOther(scene, path, prim, materials, snapshot,
                            world, SdfPath(), -1, {}, renderTags, true);
        } else if (placements.empty()) {
            if (prim.primType == HdPrimTypeTokens->mesh)
                _AppendMesh(scene, path, prim, materials, snapshot,
                    world, {}, -1, {}, renderTags, prepared, false);
            else
                appendOther(scene, path, prim, materials, snapshot,
                    world, {}, -1, {}, renderTags, false);
        } else {
            for (InstancePlacement const &placement : placements) {
                if (cancelled && cancelled()) return;
                if (prim.primType == HdPrimTypeTokens->mesh)
                    _AppendMesh(scene, path, prim, materials, snapshot,
                                placement.transform, placement.instancerPath,
                                placement.instanceId, placement.chain, renderTags,
                                prepared);
                else
                    appendOther(scene, path, prim, materials, snapshot,
                                placement.transform, placement.instancerPath,
                                placement.instanceId, placement.chain, renderTags, true);
            }
        }
    }
    if (prim.primType == HdPrimTypeTokens->volume)
        _AppendVolume(scene, path, prim, materials, snapshot, _WorldTransform(scene, path), renderTags);
    if (prim.primType == HdPrimTypeTokens->domeLight && _IsEngineLightPath(path))
        snapshot->defaultDomePath = path;
    else if (prim.primType == HdPrimTypeTokens->domeLight)
        _SetDomeEnvironment(scene, path, prim, snapshot);
    else if (HdPrimTypeIsLight(prim.primType) && HdLightSchema::GetFromParent(prim.dataSource))
        _AddLight(scene, path, prim, snapshot);
    static const std::unordered_set<std::string> unsupportedPrimTypes{
        "nurbsCurves", "points", "tetMesh"};
    std::string const type = prim.primType.GetString();
    if (unsupportedPrimTypes.count(type) &&
        snapshot->warnedFeatures.insert("primType:" + type).second) {
        TF_WARN("PrismRT: prim type '%s' is not supported and will be skipped",
                type.c_str());
    }
    if (traverseChildren)
        for (SdfPath const &child : _ChildrenInStableOrder(scene, path))
            _Walk(scene, child, materials, snapshot, renderTags, cancelled,
                  preparation);
}

bool _RestoreEvictedPrototypes(HdSceneIndexBaseRefPtr const &scene,
    MaterialService *materials, Snapshot *snapshot, TfTokenVector const &tags,
    std::function<bool()> const &cancelled)
{
    std::vector<SdfPath> paths(snapshot->evictedPrototypes.begin(),
                               snapshot->evictedPrototypes.end());
    std::sort(paths.begin(), paths.end());
    bool restored = false;
    for (SdfPath const &path : paths) {
        if (cancelled && cancelled()) return restored;
        auto const prim = scene->GetPrim(path);
        if ((prim.primType != HdPrimTypeTokens->mesh &&
             prim.primType != HdPrimTypeTokens->sphere &&
             prim.primType != HdPrimTypeTokens->basisCurves) ||
            !_HasEligiblePlacement(scene, path, prim, tags)) continue;
        snapshot->displayMaterialsByPath.erase(path);
        _Walk(scene, path, materials, snapshot, tags, cancelled, nullptr, false);
        restored = true;
    }
    if (restored) {
        _FlushSphereBatches(snapshot);
        _IndexPlacementDependencies(snapshot);
        _CachePlacementInputs(scene, snapshot);
        _RefreshCachedCounts(snapshot);
    }
    return restored;
}

void _CollectMaterialRequests(HdSceneIndexBaseRefPtr const &scene,
                              SdfPath const &path,
                              std::unordered_set<SdfPath, SdfPath::Hash> *seen,
                              std::vector<MaterialService::Request> *requests,
                              TfTokenVector const &renderTags,
                              TfTokenVector const &purposes,
                              std::function<bool()> const& cancelled)
{
    if (cancelled && cancelled()) return;
    HdSceneIndexPrim const prim = scene->GetPrim(path);
    // Double-sided meshes (and their subsets) also bind the back-surface
    // variant of a material that has one (_ResolveMaterial).
    const bool backFaces = prim.primType == HdPrimTypeTokens->mesh && _ShadesBackFaces(prim.dataSource);
    auto add = [&](HdContainerDataSourceHandle const& source) {
        const SdfPath materialPath = _MaterialPath(source, purposes);
        if (materialPath.IsEmpty()) return;
        HdContainerDataSourceHandle materialSource;
        if (seen->insert(materialPath).second) {
            materialSource = scene->GetPrim(materialPath).dataSource;
            requests->push_back({materialSource, materialPath});
        }
        const SdfPath variantPath = MaterialService::BackSurfaceVariantPath(materialPath);
        if (!backFaces || variantPath.IsEmpty() || !seen->insert(variantPath).second) return;
        if (!materialSource) materialSource = scene->GetPrim(materialPath).dataSource;
        if (auto variant = MaterialService::BackSurfaceVariant(materialSource, materialPath))
            requests->push_back({variant, variantPath});
    };
    // Retained supported geometry needs materials before its first visibility-on.
    if (prim.primType == HdPrimTypeTokens->mesh || prim.primType == HdPrimTypeTokens->sphere ||
        prim.primType == HdPrimTypeTokens->basisCurves) {
        add(prim.dataSource);
        if (prim.primType == HdPrimTypeTokens->mesh) {
            for (auto const& childPath : scene->GetChildPrimPaths(path)) {
                auto child = scene->GetPrim(childPath);
                auto subset = HdGeomSubsetSchema::GetFromParent(child.dataSource);
                if (!subset) continue;
                if (auto type = subset.GetType())
                    if (type->GetTypedValue(0.0f) != HdGeomSubsetSchemaTokens->typeFaceSet) continue;
                VtIntArray faces;
                if (_ReadArray(subset.GetIndices(), &faces) && !faces.empty()) add(child.dataSource);
            }
        }
    }
    for (SdfPath const &child : scene->GetChildPrimPaths(path))
        _CollectMaterialRequests(scene, child, seen, requests, renderTags, purposes, cancelled);
}

std::shared_ptr<Snapshot> _BuildSnapshot(HdSceneIndexBaseRefPtr const &scene,
                                         MaterialService *materials,
                                         RenderSettings const &settings,
                                         prism::MaterialSettings const &materialSettings,
                                         TfTokenVector const &renderTags,
                                         RTCDevice sharedDevice,
                                         std::shared_ptr<PrototypePool> const& pool,
                                         std::function<bool()> cancelled,
                                         decltype(Snapshot::resolvedMaterials) const
                                             *seedMaterials)
{
    auto result = std::make_shared<Snapshot>();
    result->device = sharedDevice;
    if (pool) result->prototypePool = pool;
    {
        std::lock_guard lock(result->prototypePool->mutex);
        result->evictedPrototypes = result->prototypePool->evictedPaths;
    }
    std::erase_if(result->evictedPrototypes, [&](SdfPath const &path) {
        auto const type = scene->GetPrim(path).primType;
        return type != HdPrimTypeTokens->mesh && type != HdPrimTypeTokens->sphere &&
               type != HdPrimTypeTokens->basisCurves;
    });
    if (seedMaterials) {
        result->resolvedMaterials = *seedMaterials;
        result->materialsSeeded = true;
    }
    if (!result->device) return {};
    result->scene = std::make_unique<SceneManager>(result->device, materialSettings.color);
    result->scene->setBvhQuality(prism::ResolveBvhQuality(settings.bvhQuality, true, false));
    result->materialIdentity = materialSettings.Identity();
    result->materialSettings = materialSettings;
    result->untaggedColors = materialSettings.untaggedColors;
    result->bindingPurposes = settings.materialBindingPurposes;
    result->backdropLighting = settings.backdrop != prism::BackdropStyle::None;
    ++result->prototypePool->topLevelSceneBuilds;
    result->scene->max_depth = settings.maxDepth;
    result->scene->rr_min_depth = settings.rouletteDepth;
    result->scene->max_volume_depth = settings.maxVolumeDepth;
    result->scene->emissiveSphereNee = settings.emissiveSphereNee;
    result->scene->separateDome = settings.separateDome;
    result->scene->rouletteMode = settings.rouletteMode;
    result->scene->sobolGroups = settings.sobolGroups;
    result->scene->domeFolding = settings.domeFolding;
    result->scene->mneeMode = settings.mnee;
    result->scene->causticPassMode = settings.causticPass;
    result->scene->noEnvironment = true; // until a dome comes
    result->scene->setBackgroundView({settings.transparentGlass, settings.domeLightCameraVisibility,
                                      settings.backdrop != prism::BackdropStyle::None});
    result->scene->neutralBackdrop = settings.backdropLightBounce == prism::BackdropLightBounce::Neutral;
    result->scene->environmentSampling =
        settings.environmentSampling == RenderSettings::EnvironmentSampling::Mis;
    result->scene->textureFiltering = settings.textureFiltering;
    result->scene->honorDoubleSided = settings.honorDoubleSided;
    result->scene->metersPerUnit = MediaScale(settings);
    result->scene->textureStreaming = settings.textureStreaming;
    result->scene->gpuTextureBudgetMiB = settings.gpuTextureBudgetMiB;
    result->scene->gpuTexturePrecision = settings.gpuTexturePrecision;
    result->scene->gpuTextureFilter = settings.gpuTextureFilter;
    result->sphereBatching = settings.sphereBatching;
    result->defaultCurveWidth = settings.defaultCurveWidth;
    result->curveAcceleration = settings.curveAcceleration;
    result->subdivision = _SubdivisionSettingsFrom(settings);
    result->fallbackTexture = std::make_unique<ColorTexture>(Color3(0.5f));
    result->fallbackMaterial = std::make_unique<Diffuse>(result->fallbackTexture.get());
    auto blackEnvironment = std::make_unique<ColorTexture>(Color3(0.0f));
    result->environment = std::make_unique<ConstantColorBackground>(
        blackEnvironment.get());
    result->environmentTexture = std::move(blackEnvironment);
    result->scene->environment = result->environment.get();
    // Materials are prepared on this thread while a TBB task prepares the
    // meshes, which wait for the materials only where one may displace them.
    std::promise<void> materialsPrepared;
    std::shared_future<void> materialsReady = materialsPrepared.get_future().share();
    std::exception_ptr materialError;
    tbb::task_group meshJob;
    struct JoinMeshJob {
        tbb::task_group &job;
        ~JoinMeshJob() { try { job.wait(); } catch (...) {} }
    } joinMeshJob{meshJob};
    MeshPreparation preparation;
    const auto traversalStart = std::chrono::steady_clock::now();
    // The domes' sampling tables, built while the materials are prepared
    // (declared before the task so that it ends first).
    std::vector<std::shared_ptr<const LocalEnvironment>> preparedDomes;
    tbb::task_group domeJob;
    struct JoinDomeJob {
        tbb::task_group &job;
        ~JoinDomeJob() { try { job.wait(); } catch (...) {} }
    } joinDomeJob{domeJob};
    domeJob.run([&, resolverContext = ArGetResolver().GetCurrentContext()] {
        ArResolverContextBinder binder(resolverContext);
        prism::load_profile::Scope profile("snapshot.domes");
        _PrepareDomes(scene, SdfPath::AbsoluteRootPath(), result.get(), cancelled, &preparedDomes);
    });
    // The task runs on whichever TBB thread picks it up, and the progress
    // model and logger are bound per thread: carry the build thread's over.
    auto prepareMeshes = [&, resolverContext = ArGetResolver().GetCurrentContext(),
                          progressModel = prism::Progress::Current(),
                          logger = &prism::logging::Current()] {
        prism::progress::Bind progressBinding(progressModel);
        prism::logging::Bind logBinding(logger);
        ArResolverContextBinder binder(resolverContext);
        prism::load_profile::Scope meshProfile("snapshot.meshes");
        std::function<bool()> awaitMaterials;
        if (materials) awaitMaterials = [&] {
            materialsReady.wait();
            return !materialError && !(cancelled && cancelled());
        };
        preparation = _PrepareMeshes(scene, materials, result.get(), renderTags,
                                     cancelled, awaitMaterials);
        if (prism::load_profile::Enabled())
            meshProfile.detail("conversions=" + std::to_string(result->prototypeConversions) +
                " cached=" + std::to_string(result->prototypeConversionCacheHits) +
                " retries=" + std::to_string(result->speculativeMeshRetries) +
                " convert_s=" + std::to_string(result->meshConversionSeconds) +
                " embree_prototypes_s=" + std::to_string(result->embreeGeometryCommitSeconds));
    };
    if (materials) {
        meshJob.run(prepareMeshes);
        try {
            prism::load_profile::Scope profile("snapshot.materials");
            std::unordered_set<SdfPath, SdfPath::Hash> seen;
            std::vector<MaterialService::Request> requests;
            _CollectMaterialRequests(scene, SdfPath::AbsoluteRootPath(),
                                     &seen, &requests, renderTags,
                                     settings.materialBindingPurposes, cancelled);
            // Isolated: meshJob waits for this thread, so no loop in here may take it.
            tbb::this_task_arena::isolate([&] { materials->Prefetch(requests, cancelled); });
        } catch (...) {
            materialError = std::current_exception();
        }
        materialsPrepared.set_value();
        meshJob.wait();
        if (materialError) std::rethrow_exception(materialError);
    } else {
        materialsPrepared.set_value();
        prepareMeshes();
    }
    if (cancelled && cancelled()) return {};
    domeJob.wait();
    std::optional<prism::load_profile::Scope> walkProfile(std::in_place, "snapshot.walk");
    _Walk(scene, SdfPath::AbsoluteRootPath(), materials, result.get(),
          renderTags, cancelled, &preparation);
    walkProfile.reset();
    if (cancelled && cancelled()) return {};
    _ApplyDefaultDome(scene, result.get());
    if (!result->volumes.empty()) {
        auto set = std::make_shared<prism::volume::VolumeSet>();
        set->volumes = std::move(result->volumes);
        result->scene->volumes = std::move(set);
    }
    _FlushSphereBatches(result.get());
    _ApplyLinkMasks(scene, result.get());
    _ApplyShadowCatchers(scene, result.get(), renderTags);
    _ApplyInstancePrimvars(scene, result.get());
    _IndexPlacementDependencies(result.get());
    _ApplyHiddenGeometryBudget(result.get());
    _CachePlacementInputs(scene, result.get());
    result->sceneTraversalSeconds += std::chrono::duration<double>(
        std::chrono::steady_clock::now() - traversalStart).count();
    const auto sceneCommitStart = std::chrono::steady_clock::now();
    if (cancelled && cancelled()) return {};
    prism::load_profile::Scope commitProfile("snapshot.embree_commit");
    result->scene->commitScene();
    ++result->prototypePool->topLevelSceneCommits;
    result->embreeSceneCommitSeconds += std::chrono::duration<double>(
        std::chrono::steady_clock::now() - sceneCommitStart).count();
    // Later refreshes of this bank resolve through their job's service.
    result->materialsSeeded = false;
    _RefreshCachedCounts(result.get());
    // Auto media units convert media values and volume densities with the
    // metres per unit: one warning per value (the logger's once) when the
    // scene has media or volumes and is not in metres, and one when the host
    // passed no metres per unit (the scene index does not carry the stage's).
    const float metersPerUnit = result->scene->metersPerUnit;
    const bool media = std::any_of(result->resolvedMaterials.begin(), result->resolvedMaterials.end(),
                                   [](auto const &entry) { return entry.second && entry.second->hasMedium(); });
    const bool volumes = prism::volume::HasVolumes(result->scene->volumes);
    if (settings.mediaUnits == prism::materials::MediaUnits::Auto && (media || volumes)) {
        if (metersPerUnit != 1.0f && media)
            prism::logging::Current().warnOnce("material", "metersPerUnit|" + std::to_string(metersPerUnit),
                                               MetersPerUnitNote(metersPerUnit));
        if (metersPerUnit != 1.0f && volumes)
            prism::logging::Current().warnOnce("volume", "metersPerUnit|" + std::to_string(metersPerUnit),
                                               VolumeMetersPerUnitNote(metersPerUnit));
        if (!(settings.metersPerUnit > 0.0f))
            prism::logging::Current().warnOnce(
                "material", "metersPerUnit|fallback",
                "auto media units: the host passed no prism:materials:metersPerUnit, so the stage is taken in "
                "centimetres (USD's metersPerUnit for a stage that authors none); a stage in other units renders "
                "its media and volumes at another density (docs/site/media_units.md)");
    }
    return result;
}

} // namespace prism::hydra::bridge
