// Incremental snapshot updates: placements, structural changes (renames, added and removed
// leaves), prototype refreshes, light-link masks, instance primvars, environment, materials.
#include "hydra/bridge/snapshot.h"
#include "hydra/backdrop_scene_index.h"
#include "scene/bvh_build_memory.h"
#include "scene/curve_geometry.h"
#include "usd/gf_convert.h"
#include "usd/light_instances.h"
#include "usd/shadow_catcher.h"

#include "pxr/imaging/hd/categoriesSchema.h"
#include "pxr/imaging/hd/collectionExpressionEvaluator.h"
#include "pxr/imaging/hd/geomSubsetSchema.h"
#include "pxr/imaging/hd/instancedBySchema.h"
#include "pxr/imaging/hd/light.h"
#include "pxr/imaging/hd/lightSchema.h"
#include "pxr/imaging/hd/primvarSchema.h"
#include "pxr/imaging/hd/tokens.h"

#include <algorithm>
#include <functional>

namespace prism::hydra::bridge {

bool _UpdatePlacements(HdSceneIndexBaseRefPtr const &index, Snapshot *snapshot,
                       TfTokenVector const &renderTags,
                       std::unordered_set<SdfPath, SdfPath::Hash> const &dirtyPaths,
                       std::function<bool()> const &cancelled,
                       bool *rebuiltAll,
                       bool *needsFullSnapshot,
                       bool *topologyChanged,
                       bool forceRebuild, bool deferCommit,
                       std::string *fallbackReason)
{
    if (!snapshot || !snapshot->scene) return false;
    AccumulateMilliseconds timing{snapshot->lastPlacementReconcileMilliseconds};
    if (rebuiltAll) *rebuiltAll = false;
    if (needsFullSnapshot) *needsFullSnapshot = false;
    if (topologyChanged) *topologyChanged = false;
    auto fail = [&](char const *reason) {
        if (needsFullSnapshot) *needsFullSnapshot = true;
        if (rebuiltAll) *rebuiltAll = true;
        if (fallbackReason) *fallbackReason = reason;
        return false;
    };
    if (forceRebuild) return fail("placement topology requires coherent rebuild");
    // A volume is placed once, at the build: its edit or an ancestor's rebuilds.
    auto edited = [&](SdfPath path) {
        if (dirtyPaths.empty()) return true; // any prim
        for (; !path.IsEmpty(); path = path.GetParentPath())
            if (dirtyPaths.contains(path)) return true;
        return false;
    };
    if (std::any_of(snapshot->volumePaths.begin(), snapshot->volumePaths.end(), edited))
        return fail("a volume follows its ancestors");
    auto commit = [&] {
        if (cancelled && cancelled()) return false;
        if (!deferCommit) {
            auto const start = std::chrono::steady_clock::now();
            prism::CommitLargeScene(snapshot->scene->scene);
            ++snapshot->prototypePool->topLevelSceneCommits;
            snapshot->embreeSceneCommitSeconds += std::chrono::duration<double>(
                std::chrono::steady_clock::now() - start).count();
        }
        return true;
    };

    // Hydra array notices carry no element ranges. Compare captured values once,
    // then compose matrices only for changed source indices and their dependents.
    bool arrayOnly = !dirtyPaths.empty();
    std::unordered_set<unsigned int> changedIds;
    for (auto const &path : dirtyPaths) {
        auto old = snapshot->instancerInputs.find(path);
        auto current = index->GetPrim(path);
        std::unordered_set<int> sources;
        if (old == snapshot->instancerInputs.end() ||
            current.primType != HdPrimTypeTokens->instancer ||
            ![&] {
                AccumulateMilliseconds comparison{snapshot->lastInputComparisonMilliseconds};
                return _ChangedInstanceInputs(old->second, current.dataSource, &sources,
                    &snapshot->lastInstanceArrayElementsScanned);
            }()) {
            arrayOnly = false; break;
        }
        auto dependencies = snapshot->instanceSourcePlacements.find(path);
        if (dependencies == snapshot->instanceSourcePlacements.end()) continue;
        for (int source : sources)
            if (auto ids = dependencies->second.find(source); ids != dependencies->second.end())
                changedIds.insert(ids->second.begin(), ids->second.end());
    }
    if (arrayOnly) {
        std::vector<std::pair<unsigned int, GfMatrix4d>> matrices;
        matrices.reserve(changedIds.size());
        for (unsigned int id : changedIds) {
            if (cancelled && cancelled()) return false;
            auto const prim = snapshot->geomToPrimId.find(id);
            auto const chain = snapshot->geomToInstanceChain.find(id);
            if (prim == snapshot->geomToPrimId.end() || prim->second < 0 ||
                static_cast<size_t>(prim->second) >= snapshot->primPaths.size() ||
                chain == snapshot->geomToInstanceChain.end()) return fail("placement cache identity missing");
            GfMatrix4d matrix(1.0);
            if (!_PlacementTransformFromChain(index, snapshot->primPaths[prim->second], chain->second, &matrix))
                return fail("placement cache hierarchy changed");
            matrices.emplace_back(id, matrix);
        }
        for (auto const &[id, matrix] : matrices) {
            auto prototype = snapshot->prototypes.find(snapshot->primPaths[snapshot->geomToPrimId.at(id)]);
            if (prototype == snapshot->prototypes.end() || !rtcGetGeometry(snapshot->scene->scene, id))
                return fail("placement cache geometry missing");
            ++snapshot->lastPlacementRecordsVisited;
            _SetInstanceTransform(snapshot, id, matrix, prototype->second);
        }
        for (auto const &path : dirtyPaths)
            snapshot->instancerInputs[path] = index->GetPrim(path).dataSource;
        return commit();
    }

    if (snapshot->prototypeDependencies.empty()) _CachePlacementInputs(index, snapshot);
    std::unordered_set<SdfPath, SdfPath::Hash> prototypes;
    if (dirtyPaths.empty()) {
        for (auto const &[path, prototype] : snapshot->prototypes) prototypes.insert(path);
    } else {
        for (auto const &path : dirtyPaths) {
            auto dependencies = snapshot->prototypeDependencies.find(path);
            if (dependencies != snapshot->prototypeDependencies.end())
                prototypes.insert(dependencies->second.begin(), dependencies->second.end());
            if (snapshot->prototypes.contains(path)) prototypes.insert(path);
            auto affected = snapshot->placementDependencies.find(path);
            if (affected != snapshot->placementDependencies.end())
                for (unsigned int id : affected->second) {
                    auto prim = snapshot->geomToPrimId.find(id);
                    if (prim != snapshot->geomToPrimId.end() && prim->second >= 0 &&
                        static_cast<size_t>(prim->second) < snapshot->primPaths.size())
                        prototypes.insert(snapshot->primPaths[prim->second]);
                }
        }
    }

    bool changedTopology = false;
    for (auto const &path : _SortedPaths(prototypes)) {
        if (cancelled && cancelled()) return false;
        auto prototype = snapshot->prototypes.find(path);
        // Evicted prototypes have logical records but no physical placements;
        // the residency pass restores them before updates when they become visible.
        if (prototype == snapshot->prototypes.end()) continue;
        auto const prim = index->GetPrim(path);
        auto placements = _InstancePlacements(index, path, prim.dataSource);
        if (placements.empty() && !HdInstancedBySchema::GetFromParent(prim.dataSource))
            placements.push_back({_WorldTransform(index, path), {}, -1, {}});
        std::unordered_set<unsigned int> oldIds, surviving;
        if (auto dependencies = snapshot->placementDependencies.find(path);
            dependencies != snapshot->placementDependencies.end())
            for (unsigned int id : dependencies->second) {
                auto existing = snapshot->geomToPrimId.find(id);
                if (existing != snapshot->geomToPrimId.end() && existing->second >= 0 &&
                    static_cast<size_t>(existing->second) < snapshot->primPaths.size() &&
                    snapshot->primPaths[existing->second] == path) oldIds.insert(id);
            }
        std::unordered_set<PlacementKey, PlacementKeyHash> desired;
        for (auto const &placement : placements)
            if (!desired.insert(_PlacementKey(path, placement.chain)).second)
                return fail("ambiguous duplicate placement identity");

        for (auto const &placement : placements) {
            if (cancelled && cancelled()) return false;
            auto key = _PlacementKey(path, placement.chain);
            auto match = snapshot->placementIds.find(key);
            unsigned int id;
            if (match != snapshot->placementIds.end() && oldIds.contains(match->second)) {
                id = match->second;
                if (!rtcGetGeometry(snapshot->scene->scene, id))
                    return fail("placement instance geometry missing");
                surviving.insert(id);
            } else {
                id = _AttachPrototype(snapshot, path, prototype->second, placement.transform);
                snapshot->geomToCoarseFaces[id] = prototype->second.coarseFaces;
                snapshot->placementIds[std::move(key)] = id;
                if (placement.instanceId >= 0) ++snapshot->instanceCount;
                ++snapshot->lastPlacementTopologyAttached;
                changedTopology = true;
            }
            ++snapshot->lastPlacementRecordsVisited;
            const int primId = _EnsurePrimId(snapshot, {path, placement.instancerPath});
            auto oldInstance = snapshot->geomToInstanceId.find(id);
            auto oldChain = snapshot->geomToInstanceChain.find(id);
            const bool membershipChanged = oldInstance == snapshot->geomToInstanceId.end() ||
                oldInstance->second != placement.instanceId ||
                oldChain == snapshot->geomToInstanceChain.end() || oldChain->second != placement.chain;
            const bool dependencyChanged = oldChain == snapshot->geomToInstanceChain.end() ||
                _PlacementKey(path, oldChain->second) != _PlacementKey(path, placement.chain);
            if (membershipChanged) {
                if (auto old = snapshot->geomToPrimId.find(id); old != snapshot->geomToPrimId.end())
                    snapshot->changedPickingPrims.insert(old->second);
                snapshot->changedPickingPrims.insert(primId);
                if (dependencyChanged) _IndexPlacementDependency(snapshot, id, false);
                changedTopology = true;
            }
            snapshot->geomToPrimId[id] = primId;
            snapshot->geomToInstanceId[id] = placement.instanceId;
            snapshot->geomToInstanceChain[id] = placement.chain;
            if (dependencyChanged) _IndexPlacementDependency(snapshot, id, true);
            _SetInstanceEnabled(snapshot, id, _PlacementEligible(
                index, path, prim.dataSource, placement.chain, renderTags));
            _SetInstanceTransform(snapshot, id, placement.transform, prototype->second);
        }
        for (unsigned int id : oldIds) {
            if (surviving.contains(id)) continue;
            if (snapshot->placementEnabled[id]) {
                --snapshot->enabledPlacementCount;
                _TrackPrototypeEnabled(snapshot, id, false);
            }
            if (snapshot->geomToInstanceId[id] >= 0) --snapshot->instanceCount;
            snapshot->changedPickingPrims.insert(snapshot->geomToPrimId.at(id));
            _IndexPlacementDependency(snapshot, id, false);
            rtcDetachGeometry(snapshot->scene->scene, id);
            snapshot->scene->removePlacement(int(id));
            snapshot->geomToPrimId.erase(id);
            snapshot->geomToCoarseFaces.erase(id);
            snapshot->geomToInstanceId.erase(id);
            snapshot->geomToInstanceChain.erase(id);
            snapshot->placementEnabled.erase(id);
            snapshot->placementMatrices.erase(id);
            ++snapshot->lastPlacementTopologyDetached;
            changedTopology = true;
        }
    }
    if (changedTopology) {
        if (topologyChanged) *topologyChanged = true;
        _CachePlacementInputs(index, snapshot, &prototypes);
    } else {
        // Topology and dependency membership are unchanged. Retain the bank's
        // metadata and refresh only the captured inputs of the updated instancers.
        auto refresh = [&](SdfPath const &path) {
            if (snapshot->instancerPrototypeUsers.contains(path))
                snapshot->instancerInputs[path] = index->GetPrim(path).dataSource;
        };
        for (auto const &path : dirtyPaths) refresh(path);
        if (dirtyPaths.empty())
            for (auto const &[path, users] : snapshot->instancerPrototypeUsers) refresh(path);
    }
    return commit();
}

bool _GeometryLeafType(TfToken const &type) {
    return type == HdPrimTypeTokens->mesh || type == HdPrimTypeTokens->sphere;
}

bool _StructuralType(TfToken const &type)
{
    return type.IsEmpty() || type == TfToken("scope") || type == TfToken("xform") ||
        type == HdPrimTypeTokens->instancer || type == HdPrimTypeTokens->geomSubset ||
        _GeometryLeafType(type);
}

bool _EligibleStructuralChanges(HdSceneIndexBaseRefPtr const &oldScene,
    HdSceneIndexBaseRefPtr const &newScene, std::vector<StructuralChange> const &changes,
    bool sphereBatching, std::string *reason,
    std::unordered_set<SdfPath,SdfPath::Hash> const *nativeRoots)
{
    (void)nativeRoots;
    auto fail = [&](char const *why) { if (reason) *reason = why; return false; };
    if (changes.empty()) return fail("untyped structural notice");
    for (auto const &change : changes) {
        if (change.operation == StructuralChange::Operation::Unknown)
            return fail("structural unknown operation");
        if (change.operation == StructuralChange::Operation::Rename &&
            (change.newPath.IsEmpty() || change.newPath == SdfPath::AbsoluteRootPath() ||
             change.newPath.HasPrefix(change.path) || change.path.HasPrefix(change.newPath)))
            return fail("structural rename lacks a valid old/new path pair");
        if ((change.operation == StructuralChange::Operation::Remove ||
             change.operation == StructuralChange::Operation::Replace) &&
            change.previousType.IsEmpty() && !change.previousHadChildren)
            return fail("structural previous type is unknown");
        if (change.path.IsEmpty() || change.path == SdfPath::AbsoluteRootPath())
            return fail("structural root edit");
        if (!_StructuralType(change.previousType) || !_StructuralType(change.newType))
            return fail("structural unsupported prim type");
        if (!change.previousType.IsEmpty() && !change.newType.IsEmpty() &&
            change.previousType != change.newType &&
            !(_GeometryLeafType(change.previousType) && _GeometryLeafType(change.newType)))
            return fail("structural unsupported primitive transition");
        for (auto const &scene : {oldScene, newScene}) {
            if (!scene) continue;
            std::vector<SdfPath> pending{change.path};
            if (change.operation == StructuralChange::Operation::Rename) pending.push_back(change.newPath);
            while (!pending.empty()) {
                const auto path = pending.back(); pending.pop_back();
                const auto prim = scene->GetPrim(path);
                if (!_StructuralType(prim.primType))
                    return fail("structural subtree contains unsupported prim type");
                if (sphereBatching && prim.primType == HdPrimTypeTokens->sphere &&
                    _WorldVisible(scene,path)) {
                    Float3 center; float scale;
                    if (_BatchableSphereTransform(_WorldTransform(scene,path),&center,&scale))
                        return fail("structural sphere batch membership requires full rebuild");
                }
                const auto children = scene->GetChildPrimPaths(path);
                pending.insert(pending.end(),children.begin(),children.end());
            }
        }
        if (change.previousType == HdPrimTypeTokens->geomSubset ||
            change.newType == HdPrimTypeTokens->geomSubset) {
            const auto parent = change.path.GetParentPath();
            const bool parentTransaction = std::any_of(changes.begin(),changes.end(),
                [&](auto const &other) { return parent.HasPrefix(other.path) && other.path != change.path; });
            const auto parentType = newScene->GetPrim(parent).primType;
            if (parentType != HdPrimTypeTokens->mesh && (!parentTransaction || !parentType.IsEmpty()))
                return fail("structural subset parent missing or unsupported");
        }
    }
    return true;
}

bool _RekeyStructuralRenames(HdSceneIndexBaseRefPtr const &index,
    std::vector<StructuralChange> const &changes, Snapshot *snapshot,
    MaterialService *materials, TfTokenVector const &tags,
    std::vector<std::shared_ptr<PrototypeStorage>> *retired,
    std::function<bool()> const &cancel, bool preflightOnly)
{
    if (std::none_of(changes.begin(),changes.end(),[](auto const &change) {
            return change.operation == StructuralChange::Operation::Rename;
        })) return true;
    auto remapPath = [&](SdfPath path) {
        for (auto const &change : changes)
            if (change.operation == StructuralChange::Operation::Rename && path.HasPrefix(change.path))
                path = path.ReplacePrefix(change.path,change.newPath);
        return path;
    };
    struct IdentityMove { PrimKey oldKey, newKey; int oldId; };
    std::vector<IdentityMove> moves;
    std::unordered_set<PrimKey,PrimKeyHash> destinations;
    std::unordered_set<SdfPath,SdfPath::Hash> movedPrototypes, affected;
    // Preflight every identity and destination before changing the inactive bank.
    for (auto const &[key,id] : snapshot->primIds) {
        PrimKey destination{remapPath(key.path),remapPath(key.instancerPath)};
        if (!destinations.insert(destination).second) return false;
        if (destination != key) moves.push_back({key,destination,id});
    }
    std::unordered_set<SdfPath,SdfPath::Hash> prototypeDestinations;
    for (auto const &[path,prototype] : snapshot->prototypes) {
        const auto destination = remapPath(path);
        if (!prototypeDestinations.insert(destination).second) return false;
        if (destination == path) continue;
        if (!_GeometryLeafType(index->GetPrim(destination).primType)) return false;
        movedPrototypes.insert(destination);
    }
    if (preflightOnly || (moves.empty() && movedPrototypes.empty())) return true;
    if (cancel && cancel()) return false;
    for (auto const &move : moves) {
        snapshot->primIds.erase(move.oldKey);
        snapshot->primPaths[move.oldId] = {};
        snapshot->instancerPaths[move.oldId] = {};
        affected.insert(move.newKey.path);
    }
    snapshot->primIdentityDirty = true;
    std::unordered_map<int,int> remapIds;
    for (auto const &move : moves)
        remapIds.emplace(move.oldId,_EnsurePrimId(snapshot,move.newKey));
    for (auto &[id,primId] : snapshot->geomToPrimId)
        if (auto found = remapIds.find(primId); found != remapIds.end()) primId = found->second;
    for (auto &[id,chain] : snapshot->geomToInstanceChain)
        for (auto &level : chain) {
            const auto destination = remapPath(level.instancerPath);
            if (destination != level.instancerPath) {
                level.instancerPath = destination;
                affected.insert(snapshot->primPaths[snapshot->geomToPrimId.at(id)]);
            }
        }
    auto rekeyMap = [&](auto &map) {
        auto previous = std::move(map);
        map.clear();
        for (auto &[path,value] : previous) map.emplace(remapPath(path),std::move(value));
    };
    rekeyMap(snapshot->prototypes);
    rekeyMap(snapshot->enabledPrototypePlacements);
    rekeyMap(snapshot->displayMaterialsByPath);
    rekeyMap(snapshot->resolvedMaterials);
    rekeyMap(snapshot->materialRequests);
    rekeyMap(snapshot->displacementDigests);
    rekeyMap(snapshot->prototypeMaterials);
    rekeyMap(snapshot->materialUsers);
    rekeyMap(snapshot->tangentMeshes);
    auto rekeySet = [&](auto &paths) {
        auto previous = std::move(paths); paths.clear();
        for (auto const &path : previous) paths.insert(remapPath(path));
    };
    for (auto &[path,users] : snapshot->materialUsers) rekeySet(users);
    for (auto &[path,materials] : snapshot->prototypeMaterials) rekeySet(materials);
    rekeySet(snapshot->evictedPrototypes);
    {
        std::lock_guard lock(snapshot->prototypePool->mutex);
        rekeySet(snapshot->prototypePool->evictedPaths);
        for (auto const &path : snapshot->evictedPrototypes)
            snapshot->prototypePool->evictedPaths.insert(path);
    }
    for (auto &[hash,paths] : snapshot->prototypeHashBuckets)
        for (auto &path : paths) path = remapPath(path);
    _IndexPlacementDependencies(snapshot);
    _CachePlacementInputs(index,snapshot);
    // Conversion compatibility uses the existing pool's exact geometry check;
    // compatible storage and Embree placement handles survive the path move.
    if (!movedPrototypes.empty() && !_RefreshPrototypes(index,movedPrototypes,
            materials,snapshot,tags,retired)) return false;
    affected.insert(movedPrototypes.begin(),movedPrototypes.end());
    if (!affected.empty()) {
        _RefreshMaterials(index,materials,snapshot,affected);
        if (!_UpdatePlacements(index,snapshot,tags,affected,cancel,
                nullptr,nullptr,nullptr,false,true)) return false;
    }
    snapshot->lastStructuralPathsUpdated += moves.size();
    return true;
}

// The meshes among `paths` (none given: all) that the scene as it is now does not displace as their
// last conversion did.
static std::vector<SdfPath> _DisplacedOtherwise(HdSceneIndexBaseRefPtr const &index, MaterialService *materials,
                                                Snapshot *snapshot,
                                                std::unordered_set<SdfPath, SdfPath::Hash> const &paths)
{
    std::vector<SdfPath> result;
    _DisplacementDigests digests;  // as the scene has them now
    auto check = [&](SdfPath const &path, Snapshot::Prototype const &prototype) {
        HdSceneIndexPrim const prim = index->GetPrim(path);
        if (prim.primType != HdPrimTypeTokens->mesh) return;
        // A reload of every material: the files the networks read may have changed.
        const bool reloaded = paths.empty() && !prototype.displacers.empty();
        if (!reloaded && _DisplacementDigest(index, path, prim.dataSource, snapshot->bindingPurposes, &digests) ==
                             prototype.displacementDigest) return;
        // A displacement network may displace nothing: a preview surface's, or the constant 0.
        if (prototype.displacers.empty() && _Displacers(index, path, prim.dataSource, materials, snapshot).empty())
            return;
        result.push_back(path);
    };
    if (paths.empty())
        for (auto const &[path, prototype] : snapshot->prototypes) check(path, prototype);
    for (SdfPath const &path : paths)
        if (auto const found = snapshot->prototypes.find(path); found != snapshot->prototypes.end())
            check(path, found->second);
    return result;
}

bool _UpdateStructuralLeaves(HdSceneIndexBaseRefPtr const &retained,
    std::vector<StructuralChange> const &changes, MaterialService *materials,
    Snapshot *snapshot, TfTokenVector const &tags,
    std::vector<std::shared_ptr<PrototypeStorage>> *retired, std::function<bool()> const &cancel)
{
    std::unordered_set<SdfPath, SdfPath::Hash> paths;
    std::unordered_set<SdfPath, SdfPath::Hash> subsetParents;
    std::unordered_set<SdfPath, SdfPath::Hash> externalPrototypes;
    const bool hasRenames = std::any_of(changes.begin(),changes.end(),[](auto const &change) {
        return change.operation == StructuralChange::Operation::Rename;
    });
    if (hasRenames) {
        if (!_RekeyStructuralRenames(retained,changes,snapshot,materials,tags,retired,cancel)) return false;
        // Bank replay can combine a cold rename with a later visibility edit.
        // The pre-transaction restore saw the old path; resolve eligibility
        // again after rekeying, against the final captured destination.
        _RestoreEvictedPrototypes(retained,materials,snapshot,tags,cancel);
        if (cancel && cancel()) return false;
    }
    for (auto const &change : changes) {
        const bool rename = change.operation == StructuralChange::Operation::Rename;
        auto root = rename ? change.newPath : change.path;
        if (rename) for (auto const &later : changes)
            if (later.operation == StructuralChange::Operation::Rename && root.HasPrefix(later.path))
                root = root.ReplacePrefix(later.path,later.newPath);
        if (!rename) {
            if (auto deps = snapshot->prototypeDependencies.find(root);
                deps != snapshot->prototypeDependencies.end())
                externalPrototypes.insert(deps->second.begin(),deps->second.end());
        }
        // Removed descendants no longer exist in the captured index. Their
        // retained identity records are the authoritative removal inventory.
        if (!rename) {
            for (auto const &[key,id] : snapshot->primIds)
                if (key.path.HasPrefix(root)) paths.insert(key.path);
            for (auto const &[path,prototype] : snapshot->prototypes)
                if (path.HasPrefix(root)) paths.insert(path);
            for (auto const &path : snapshot->evictedPrototypes)
                if (path.HasPrefix(root)) paths.insert(path);
        }
        std::vector<SdfPath> pending{root};
        while (!pending.empty()) {
            const auto path = pending.back(); pending.pop_back();
            const auto prim = retained->GetPrim(path);
            if (_GeometryLeafType(prim.primType) && (!rename ||
                (!snapshot->prototypes.contains(path) && !snapshot->evictedPrototypes.contains(path))))
                paths.insert(path);
            if (prim.primType == HdPrimTypeTokens->geomSubset)
                subsetParents.insert(path.GetParentPath());
            const auto children = retained->GetChildPrimPaths(path);
            pending.insert(pending.end(),children.begin(),children.end());
        }
        if (change.previousType == HdPrimTypeTokens->geomSubset ||
            change.newType == HdPrimTypeTokens->geomSubset)
        {
            subsetParents.insert(root.GetParentPath());
            ++snapshot->lastStructuralPathsUpdated;
        }
    }
    for (auto const &path : paths) externalPrototypes.erase(path);
    // prism:geometry:sharedTangents auto: the added, removed and re-bound prims decide as a full build
    // would; the meshes outside the edit whose group decision flips convert again at the end.
    std::vector<SdfPath> reconvert;
    if (snapshot->subdivision.sharedTangents == prism::SharedTangents::Auto) {
        std::unordered_set<SdfPath, SdfPath::Hash> edited = paths;
        edited.insert(subsetParents.begin(), subsetParents.end());
        for (SdfPath const &flipped : _UpdateTangentDecisions(retained, snapshot, edited, true))
            if (!paths.contains(flipped)) reconvert.push_back(flipped);
    }
    for (auto const &path : _SortedPaths(paths)) {
        if (cancel && cancel()) return false;
        ++snapshot->lastStructuralPathsUpdated;
        snapshot->evictedPrototypes.erase(path);
        {
            std::lock_guard lock(snapshot->prototypePool->mutex);
            snapshot->prototypePool->evictedPaths.erase(path);
        }
        std::vector<PrimKey> removedKeys;
        for (auto const &[key, id] : snapshot->primIds)
            if (key.path == path) removedKeys.push_back(key);
        std::vector<unsigned int> ids;
        if (auto deps = snapshot->placementDependencies.find(path); deps != snapshot->placementDependencies.end())
            for (unsigned int id : deps->second) {
                auto found = snapshot->geomToPrimId.find(id);
                if (found != snapshot->geomToPrimId.end() && found->second >= 0 &&
                    snapshot->primPaths[found->second] == path) ids.push_back(id);
            }
        if (snapshot->sphereBatchLocations.contains(path)) return false;
        for (unsigned int id : ids) {
            _IndexPlacementDependency(snapshot, id, false);
            if (snapshot->geomToInstanceId[id] >= 0) --snapshot->instanceCount;
            rtcDetachGeometry(snapshot->scene->scene, id);
            if (snapshot->placementEnabled.contains(id) && snapshot->placementEnabled[id]) {
                --snapshot->enabledPlacementCount;
                _TrackPrototypeEnabled(snapshot, id, false);
            }
            snapshot->scene->removePlacement(int(id));
            snapshot->geomToPrimId.erase(id); snapshot->geomToCoarseFaces.erase(id);
            snapshot->geomToInstanceId.erase(id); snapshot->geomToInstanceChain.erase(id);
            snapshot->placementEnabled.erase(id); snapshot->placementMatrices.erase(id);
            for (SdfPath ancestor = path; !ancestor.IsEmpty() && ancestor != SdfPath::AbsoluteRootPath();
                 ancestor = ancestor.GetParentPath()) {
                auto dep = snapshot->placementDependencies.find(ancestor);
                if (dep != snapshot->placementDependencies.end()) {
                    dep->second.erase(id);
                    if (dep->second.empty()) snapshot->placementDependencies.erase(dep);
                }
            }
            ++snapshot->lastStructuralPlacementsDetached;
            ++snapshot->prototypePool->structuralPlacementDetachCalls;
        }
        for (auto const &key : removedKeys) {
            const int primId = snapshot->primIds.at(key);
            snapshot->primPaths[primId] = {}; snapshot->instancerPaths[primId] = {};
            snapshot->primIds.erase(key);
            snapshot->primIdentityDirty = true;
        }
        auto prototype = snapshot->prototypes.find(path);
        if (prototype != snapshot->prototypes.end()) {
            auto storage = prototype->second.storage;
            const auto hash = prototype->second.geometryHash;
            retired->push_back(storage);
            snapshot->prototypes.erase(prototype);
            auto bucket = snapshot->prototypeHashBuckets.find(hash);
            if (bucket != snapshot->prototypeHashBuckets.end()) {
                std::erase(bucket->second,path);
                if (bucket->second.empty()) snapshot->prototypeHashBuckets.erase(bucket);
            }
            const bool shared = std::any_of(snapshot->prototypes.begin(),snapshot->prototypes.end(),
                [&](auto const &item) { return item.second.storage == storage; });
            if (!shared) {
                std::erase_if(snapshot->geometries,[&](auto const &geometry) { return geometry.get() == storage->geometry.get(); });
                size_t bytes = 4*sizeof(float);
                if (auto mesh = dynamic_cast<Mesh *>(storage->geometry.get()))
                    bytes = mesh->vertices.size()*sizeof(Float3)+mesh->normals.size()*sizeof(Float3)+
                        mesh->texcoords.size()*sizeof(Float2)+mesh->indices.size()*sizeof(unsigned int)+
                        mesh->tangents.size()*sizeof(float);
                else if (auto curves = dynamic_cast<CurveGeometry *>(storage->geometry.get()))
                    bytes = curves->bytes();
                snapshot->estimatedGeometryBytes -= std::min(snapshot->estimatedGeometryBytes,bytes);
            }
        }
        if (auto users = snapshot->prototypeMaterials.find(path); users != snapshot->prototypeMaterials.end()) {
            for (auto const &material : users->second) {
                auto reverse = snapshot->materialUsers.find(material);
                if (reverse != snapshot->materialUsers.end()) {
                    reverse->second.erase(path);
                    if (reverse->second.empty()) snapshot->materialUsers.erase(reverse);
                }
            }
            snapshot->prototypeMaterials.erase(users);
        }
        snapshot->displayMaterialsByPath.erase(path);
        const auto prim = retained->GetPrim(path);
        const size_t before = snapshot->geomToPrimId.size();
        if (_GeometryLeafType(prim.primType))
            _Walk(retained, path, materials, snapshot, tags, cancel, nullptr, false);
        const size_t attached = snapshot->geomToPrimId.size()-before;
        snapshot->lastStructuralPlacementsAttached += attached;

    }
    if (!subsetParents.empty()) {
        _RefreshMaterials(retained, materials, snapshot, subsetParents);
        // A subset that came or went may displace its faces.
        for (SdfPath const &path : _DisplacedOtherwise(retained, materials, snapshot, subsetParents))
            reconvert.push_back(path);
    }
    _IndexPlacementDependencies(snapshot);
    _CachePlacementInputs(retained, snapshot);
    if (!reconvert.empty() && !_ReconvertPrototypes(retained, {reconvert.begin(), reconvert.end()},
            materials, snapshot, tags, retired)) return false;
    if (!externalPrototypes.empty() && !_UpdatePlacements(retained,snapshot,tags,
            externalPrototypes,cancel,nullptr,nullptr,nullptr,false,true)) return false;
    return true;
}

// Converts the prototypes of `paths` again from the retained scene and repoints their
// placements. The prims' tangent decisions must be up to date (_UpdateTangentDecisions).
bool _ReconvertPrototypes(HdSceneIndexBaseRefPtr const &index,
                          std::unordered_set<SdfPath, SdfPath::Hash> const &paths,
                          MaterialService *materials, Snapshot *snapshot,
                          TfTokenVector const &renderTags,
                          std::vector<std::shared_ptr<PrototypeStorage>> *displacedStorage)
{
    if (!snapshot || !snapshot->scene || paths.empty()) return false;
    for (SdfPath const &path : paths) {
        // The retained source has already been recaptured. Keep cold geometry
        // cold until its first eligible placement, then convert the latest data.
        if (snapshot->evictedPrototypes.contains(path)) continue;
        std::vector<unsigned int> dependentIds;
        if (auto dependencies = snapshot->placementDependencies.find(path);
            dependencies != snapshot->placementDependencies.end())
            for (unsigned int id : dependencies->second) {
                auto prim = snapshot->geomToPrimId.find(id);
                if (prim != snapshot->geomToPrimId.end() && prim->second >= 0 &&
                    static_cast<size_t>(prim->second) < snapshot->primPaths.size() &&
                    snapshot->primPaths[prim->second] == path) dependentIds.push_back(id);
            }
        RTCGeometryType oldType = RTC_GEOMETRY_TYPE_INSTANCE;
        // displayColor is a material input carried by a geometry primvar.  A
        // prototype refresh must recapture its value instead of reusing the
        // path cache populated by the previous data source.
        snapshot->displayMaterialsByPath.erase(path);
        _RemovePrototypeMaterialUsers(snapshot, path);
        auto found = snapshot->prototypes.find(path);
        if (found != snapshot->prototypes.end()) {
            Geometry *const oldGeometry = found->second.geometry;
            oldType = oldGeometry->type;
            displacedStorage->push_back(found->second.storage);
            RTCScene const oldPrototypeScene = found->second.scene;
            auto bucketIt = snapshot->prototypeHashBuckets.find(
                found->second.geometryHash);
            if (bucketIt != snapshot->prototypeHashBuckets.end()) {
                auto &bucket = bucketIt->second;
                bucket.erase(std::remove(bucket.begin(), bucket.end(), path),
                             bucket.end());
                if (bucket.empty())
                    snapshot->prototypeHashBuckets.erase(bucketIt);
            }
            snapshot->prototypes.erase(found);
            const bool stillShared = std::any_of(
                snapshot->prototypes.begin(), snapshot->prototypes.end(),
                [&](auto const &entry) {
                    return entry.second.geometry == oldGeometry; });
            auto geometryIt = std::find_if(
                snapshot->geometries.begin(), snapshot->geometries.end(),
                [&](std::shared_ptr<Geometry> const &geometry) {
                    return geometry.get() == oldGeometry; });
            if (!stillShared && geometryIt != snapshot->geometries.end()) {
                if (Mesh const *mesh = dynamic_cast<Mesh *>((*geometryIt).get()))
                    snapshot->estimatedGeometryBytes -=
                        mesh->vertices.size() * sizeof(Float3) +
                        mesh->normals.size() * sizeof(Float3) +
                        mesh->texcoords.size() * sizeof(Float2) +
                        mesh->indices.size() * sizeof(unsigned int) +
                        mesh->tangents.size() * sizeof(float);
                else if (dynamic_cast<Sphere *>((*geometryIt).get()))
                    snapshot->estimatedGeometryBytes -= 4 * sizeof(float);
                else if (auto const *curves = dynamic_cast<CurveGeometry *>((*geometryIt).get()))
                    snapshot->estimatedGeometryBytes -= curves->bytes();
                snapshot->geometries.erase(geometryIt);
            }
            // PrototypeStorage releases Embree resources after both scene
            // versions and their in-flight readers have released ownership.
        }

        HdSceneIndexPrim const prim = index->GetPrim(path);
        if (prim.primType == HdPrimTypeTokens->basisCurves)
            _AppendCurves(index, path, prim, materials, snapshot,
                _WorldTransform(index, path), {}, -1, {}, renderTags, false);
        // Other prims and curves without geometry have no prototype.
        if (prim.primType != HdPrimTypeTokens->mesh &&
            prim.primType != HdPrimTypeTokens->sphere && !snapshot->prototypes.contains(path)) {
            if (oldType != RTC_GEOMETRY_TYPE_INSTANCE || !dependentIds.empty()) return false;
            continue;
        }
        if (prim.primType == HdPrimTypeTokens->mesh)
            _AppendMesh(index, path, prim, materials, snapshot,
                _WorldTransform(index, path), {}, -1, {}, renderTags, nullptr, false);
        else if (prim.primType == HdPrimTypeTokens->sphere)
            _AppendSphere(index, path, prim, materials, snapshot,
                _WorldTransform(index, path), {}, -1, {}, renderTags, false);
        auto replacement = snapshot->prototypes.find(path);
        if (replacement == snapshot->prototypes.end() ||
            oldType == RTC_GEOMETRY_TYPE_INSTANCE ||
            (oldType != RTC_GEOMETRY_TYPE_INSTANCE && oldType != replacement->second.geometry->type))
            return false;
        ++snapshot->lastPrototypePathsUpdated;
        for (unsigned int id : dependentIds) {
            RTCGeometry instance = rtcGetGeometry(snapshot->scene->scene, id);
            if (!instance) return false;
            rtcSetGeometryInstancedScene(instance, replacement->second.scene);
            rtcCommitGeometry(instance);
            snapshot->scene->place(int(id), replacement->second.geometry, true);
            snapshot->scene->bind(int(id), replacement->second.binding);
            snapshot->geomToCoarseFaces[id] = replacement->second.coarseFaces;
            ++snapshot->lastPrototypePlacementsRepointed;
        }
    }
    return true;
}

// A prototype edit (geometry, topology, primvars): the edited prims convert again, with
// prism:geometry:sharedTangents auto decided as a full build of the scene as it is now would, and
// so do the members of a geometry group whose decision the edit flipped.
bool _RefreshPrototypes(HdSceneIndexBaseRefPtr const &index,
                        std::unordered_set<SdfPath, SdfPath::Hash> const &paths,
                        MaterialService *materials, Snapshot *snapshot,
                        TfTokenVector const &renderTags,
                        std::vector<std::shared_ptr<PrototypeStorage>> *displacedStorage)
{
    if (snapshot && snapshot->subdivision.sharedTangents == prism::SharedTangents::Auto) {
        std::unordered_set<SdfPath, SdfPath::Hash> all = paths;
        for (SdfPath const &flipped : _UpdateTangentDecisions(index, snapshot, paths, true))
            all.insert(flipped);
        return _ReconvertPrototypes(index, all, materials, snapshot, renderTags, displacedStorage);
    }
    return _ReconvertPrototypes(index, paths, materials, snapshot, renderTags, displacedStorage);
}

// A material edit (a network, a binding, a geomSubset's binding): the meshes it displaces otherwise
// convert again. With prism:geometry:sharedTangents auto, the prims that read the material (or whose
// binding changed) decide again, and the meshes whose decision changed convert again too.
// `converted` tells whether any did. False: a conversion could not be applied in place (the
// caller rebuilds).
bool _ReconvertAfterMaterials(HdSceneIndexBaseRefPtr const &index, MaterialService *materials,
    Snapshot *snapshot, TfTokenVector const &renderTags,
    std::unordered_set<SdfPath, SdfPath::Hash> const &materialPaths,
    std::vector<std::shared_ptr<PrototypeStorage>> *displacedStorage, bool *converted)
{
    if (!snapshot) return true;
    std::unordered_set<SdfPath, SdfPath::Hash> dirty;
    for (SdfPath const &path : materialPaths) {
        dirty.insert(path);
        if (auto users = snapshot->materialUsers.find(path); users != snapshot->materialUsers.end())
            dirty.insert(users->second.begin(), users->second.end());
    }
    std::vector<SdfPath> changed = _DisplacedOtherwise(index, materials, snapshot, dirty);
    if (snapshot->subdivision.sharedTangents == prism::SharedTangents::Auto)
        for (SdfPath const &flipped : _UpdateTangentDecisions(index, snapshot, dirty, false, materialPaths.empty()))
            changed.push_back(flipped);
    if (changed.empty()) return true;
    *converted = true;
    return _ReconvertPrototypes(index, {changed.begin(), changed.end()}, materials, snapshot, renderTags,
                                displacedStorage);
}

// The light/shadow-link categories of every placement: the categories
// HdsiLightLinkingSceneIndex gives geometry. It leaves out instanced prims, and
// UsdImaging changes the collections of instanced lights: those are matched here.
void _ApplyLinkMasks(HdSceneIndexBaseRefPtr const &index, Snapshot *snapshot)
{
    SceneManager &scene = *snapshot->scene;
    scene.clearLinkMasks();
    scene.lightLinking = !snapshot->lightLinkBits.empty() || !snapshot->shadowLinkBits.empty();
    if (!scene.lightLinking) return;
    struct Collection {
        HdCollectionExpressionEvaluator evaluator;
        bool instancedLight = false;
    };
    std::unordered_map<Snapshot::LinkCategory, Collection, TfHash> collections;
    for (auto const &[category, collection] : snapshot->linkCollections)
        collections.try_emplace(category, Collection{{index, collection.expression}, collection.instancedLight});
    struct Masks {
        uint32_t light = 0, shadow = 0;
        bool perInstance = false;  // native instances: a collection can name one of them
    };
    std::unordered_map<SdfPath, Masks, SdfPath::Hash> byPath;
    for (auto const &[id, primId] : snapshot->geomToPrimId) {
        if (primId < 0 || size_t(primId) >= snapshot->primPaths.size()) continue;
        SdfPath const &path = snapshot->primPaths[primId];
        auto cached = byPath.find(path);
        if (cached == byPath.end() || cached->second.perInstance) {
            Masks masks;
            HdCategoriesSchema categories = HdCategoriesSchema::GetFromParent(index->GetPrim(path).dataSource);
            auto const chain = snapshot->geomToInstanceChain.find(id);
            const bool instanced = chain != snapshot->geomToInstanceChain.end() && !chain->second.empty();
            const bool backdrop = PrismBackdropSceneIndex::IsBackdropPath(path);
            auto const scopes = instanced ? _InstancePaths(index, path, chain->second, &masks.perInstance)
                                          : std::vector<SdfPathVector>{SdfPathVector{path}};
            auto included = [&](Snapshot::LinkCategory const &category) {
                auto const collection = collections.find(category);
                if (collection == collections.end() || backdrop || (!instanced && !collection->second.instancedLight))
                    return categories && categories.IsIncludedInCategory(category.first);
                return prism::usd::LinkIncludes(
                    [&](SdfPath const &p) { return bool(collection->second.evaluator.Match(p)); },
                    prism::usd::LinkScope(scopes, category.second));
            };
            masks.light = snapshot->lightLinkBits.mask(included);
            masks.shadow = snapshot->shadowLinkBits.mask(included);
            cached = byPath.insert_or_assign(path, masks).first;
        }
        scene.setLinkMasks(int(id), {cached->second.light, cached->second.shadow});
    }
}

bool _IsShadowCatcher(HdSceneIndexBaseRefPtr const &index, SdfPath const &path,
                      std::vector<InstanceLevel> const &chain, ShadowCatcherValues *values)
{
    auto valueOf = [&](SdfPath const &owner, size_t instance) {
        auto [it, added] = values->try_emplace(owner);
        if (added)
            if (HdPrimvarsSchema primvars = HdPrimvarsSchema::GetFromParent(index->GetPrim(owner).dataSource))
                it->second = _Primvar(primvars, prism::usd::ShadowCatcherPrimvar()).value;
        return prism::usd::ShadowCatcherValue(it->second, instance);
    };
    if (const std::optional<bool> own = valueOf(path, 0)) {
        if (prism::usd::HasUnusedShadowCatcherValues((*values)[path])) {
            static std::once_flag warned;
            std::call_once(warned, [&] {
                // The array of a prototype is mostly its instancer's.
                SdfPath owner = path;
                if (!chain.empty() && valueOf(chain.back().instancerPath, 0) &&
                    (*values)[chain.back().instancerPath] == (*values)[path])
                    owner = chain.back().instancerPath;
                TF_WARN("PrismRT: %s", prism::usd::ShadowCatcherArrayWarning(_PrototypePrimPath(owner)).c_str());
            });
        }
        return *own;
    }
    for (auto level = chain.rbegin(); level != chain.rend(); ++level)
        if (const std::optional<bool> value = valueOf(level->instancerPath, size_t(std::max(level->sourceIndex, 0))))
            return *value;
    return false;
}

// The shadow catchers of the scene. With a studio backdrop, which takes their
// place, they do not render.
void _ApplyShadowCatchers(HdSceneIndexBaseRefPtr const &index, Snapshot *snapshot, TfTokenVector const &renderTags,
                          std::unordered_set<SdfPath, SdfPath::Hash> const *edited)
{
    SceneManager &scene = *snapshot->scene;
    // A scene without the primvar has no catchers while no edited prim gets it.
    if (edited && !snapshot->shadowCatcherPrimvars &&
        std::none_of(edited->begin(), edited->end(), [&](SdfPath const &path) {
            HdPrimvarsSchema const primvars = HdPrimvarsSchema::GetFromParent(index->GetPrim(path).dataSource);
            return primvars && !_Primvar(primvars, prism::usd::ShadowCatcherPrimvar()).value.IsEmpty();
        }))
        return;
    scene.shadowCatchers = false;
    ShadowCatcherValues values;
    static const std::vector<InstanceLevel> none;
    for (auto const &[id, primId] : snapshot->geomToPrimId) {
        if (primId < 0 || size_t(primId) >= snapshot->primPaths.size()) continue;
        SdfPath const &path = snapshot->primPaths[primId];
        auto const found = snapshot->geomToInstanceChain.find(id);
        auto const &chain = found != snapshot->geomToInstanceChain.end() ? found->second : none;
        const bool catcher = _IsShadowCatcher(index, path, chain, &values);
        const bool changed = scene.setShadowCatcher(int(id), catcher);
        if (!snapshot->backdropLighting) {
            scene.shadowCatchers |= catcher;
        } else if (catcher || changed) {
            _SetInstanceEnabled(snapshot, id, !catcher && _PlacementEligible(
                index, path, index->GetPrim(path).dataSource, chain, renderTags));
        }
    }
    snapshot->shadowCatcherPrimvars = std::any_of(values.begin(), values.end(),
                                                  [](auto const &value) { return !value.second.IsEmpty(); });
}

// Instance-rate primvars of instanced placements (PointInstancer primvars,
// and the inherited primvars UsdImaging gives native instancers) for MDL
// scene data lookups: every level of a placement's chain contributes its
// instancer's value at the placement's source index, inner levels over outer
// ones. Instancer transforms and namespaced primvars are not primvars here.
// Mesh placements also carry their mesh's constant displayColor and
// displayOpacity where the chain has none of that name: the mesh conversion
// leaves those to the fallback material (NamedPrimvars), and materials that
// read them (primvar readers, geompropvalue) find them here.
void _ApplyInstancePrimvars(HdSceneIndexBaseRefPtr const &index, Snapshot *snapshot)
{
    SceneManager &scene = *snapshot->scene;
    scene.clearInstancePrimvars();
    // The constant display primvars of each mesh prim, shared by its
    // placements (null: none).
    std::unordered_map<SdfPath, std::shared_ptr<const InstancePrimvars>, SdfPath::Hash> display;
    auto displayOf = [&](unsigned int geomId) -> std::shared_ptr<const InstancePrimvars> {
        auto prim = snapshot->geomToPrimId.find(geomId);
        if (prim == snapshot->geomToPrimId.end() || prim->second < 0 ||
            static_cast<size_t>(prim->second) >= snapshot->primPaths.size()) return nullptr;
        SdfPath const &path = snapshot->primPaths[prim->second];
        auto [it, added] = display.try_emplace(path);
        if (!added) return it->second;
        HdSceneIndexPrim const meshPrim = index->GetPrim(path);
        if (meshPrim.primType != HdPrimTypeTokens->mesh) return nullptr;
        HdPrimvarsSchema primvars = HdPrimvarsSchema::GetFromParent(meshPrim.dataSource);
        if (!primvars) return nullptr;
        std::shared_ptr<InstancePrimvars> values;
        for (TfToken const &name : {TfToken("displayColor"), TfToken("displayOpacity")}) {
            PrimvarData data = _Primvar(primvars, name);
            if (data.interpolation != HdPrimvarSchemaTokens->constant) continue;
            std::vector<float> floats;
            InstancePrimvars::Value value;
            value.name = name.GetString();
            if (!PrimvarFloats(data.value, &floats, &value.components) ||
                value.components < 1 || value.components > 4 ||
                floats.size() < size_t(value.components)) continue;
            std::copy_n(floats.begin(), value.components, value.value.begin());
            if (!values) values = std::make_shared<InstancePrimvars>();
            values->values.push_back(std::move(value));
        }
        it->second = std::move(values);
        return it->second;
    };
    for (auto const &[geomId, primId] : snapshot->geomToPrimId) {
        if (snapshot->geomToInstanceChain.contains(geomId)) continue;
        if (auto values = displayOf(geomId)) scene.setInstancePrimvars(int(geomId), std::move(values));
    }
    if (snapshot->geomToInstanceChain.empty()) return;
    struct Column {
        std::string name;
        int components = 0;
        std::vector<float> values;
    };
    std::unordered_map<SdfPath, std::vector<Column>, SdfPath::Hash> columns;
    auto columnsOf = [&](SdfPath const &path) -> std::vector<Column> const & {
        auto [it, added] = columns.try_emplace(path);
        if (!added) return it->second;
        HdPrimvarsSchema primvars = HdPrimvarsSchema::GetFromParent(index->GetPrim(path).dataSource);
        if (!primvars) return it->second;
        for (TfToken const &name : primvars.GetPrimvarNames()) {
            if (_InstanceTransformToken(name) || name.GetString().find(':') != std::string::npos) continue;
            PrimvarData data = _Primvar(primvars, name);
            if (data.interpolation != HdPrimvarSchemaTokens->instance) continue;
            Column column;
            column.name = name.GetString();
            if (!PrimvarFloats(data.value, &column.values, &column.components) ||
                column.components < 1 || column.components > 4) continue;
            it->second.push_back(std::move(column));
        }
        return it->second;
    };
    for (auto const &[geomId, chain] : snapshot->geomToInstanceChain) {
        auto values = std::make_shared<InstancePrimvars>();
        for (auto const &level : chain) {
            for (auto const &column : columnsOf(level.instancerPath)) {
                const size_t n = column.values.size() / size_t(column.components);
                if (level.sourceIndex < 0 || size_t(level.sourceIndex) >= n) continue;
                InstancePrimvars::Value value;
                value.name = column.name;
                value.components = column.components;
                std::copy_n(column.values.begin() + size_t(level.sourceIndex) * size_t(column.components),
                            column.components, value.value.begin());
                auto existing = std::find_if(values->values.begin(), values->values.end(),
                    [&](auto const &v) { return v.name == value.name; });
                if (existing != values->values.end()) *existing = value;
                else values->values.push_back(std::move(value));
            }
        }
        if (auto own = displayOf(geomId)) {
            if (values->values.empty()) {
                scene.setInstancePrimvars(int(geomId), std::move(own));
                continue;
            }
            for (auto const &value : own->values)
                if (std::none_of(values->values.begin(), values->values.end(),
                                 [&](auto const &v) { return v.name == value.name; }))
                    values->values.push_back(value);
        }
        if (!values->values.empty()) scene.setInstancePrimvars(int(geomId), std::move(values));
    }
}

void _RefreshEnvironment(HdSceneIndexBaseRefPtr const &index,
                         SdfPath const &path, Snapshot *snapshot)
{
    HdSceneIndexPrim const prim = index->GetPrim(path);
    if (prim.primType == HdPrimTypeTokens->domeLight && _IsEngineLightPath(path))
        snapshot->defaultDomePath = path;
    else if (prim.primType == HdPrimTypeTokens->domeLight)
        _SetDomeEnvironment(index, path, prim, snapshot);
    else if (HdPrimTypeIsLight(prim.primType) && HdLightSchema::GetFromParent(prim.dataSource))
        _AddLight(index, path, prim, snapshot);
    for (SdfPath const &child : index->GetChildPrimPaths(path))
        _RefreshEnvironment(index, child, snapshot);
}

void _RefreshMaterials(HdSceneIndexBaseRefPtr const &index,
                       MaterialService *materials, Snapshot *snapshot,
                       std::unordered_set<SdfPath, SdfPath::Hash> const &paths)
{
    if (!snapshot) return;
    std::unordered_set<SdfPath, SdfPath::Hash> affectedPrototypes;
    std::unordered_set<SdfPath, SdfPath::Hash> affectedBatchedSpheres;
    if (paths.empty()) {
        snapshot->resolvedMaterials.clear();
        snapshot->materialRequests.clear();
    } else {
        for (SdfPath const &dirty : paths) {
            // A material's back-surface variant (a property path of it, as
            // the service's promoted materials name it) refreshes with it.
            const SdfPath dirtyPath = dirty.GetPrimPath();
            snapshot->resolvedMaterials.erase(dirtyPath);
            snapshot->resolvedMaterials.erase(MaterialService::BackSurfaceVariantPath(dirtyPath));
            snapshot->materialRequests.erase(dirtyPath);
            snapshot->materialRequests.erase(MaterialService::BackSurfaceVariantPath(dirtyPath));
            if (snapshot->prototypes.count(dirtyPath))
                affectedPrototypes.insert(dirtyPath);
            auto users = snapshot->materialUsers.find(dirtyPath);
            if (users != snapshot->materialUsers.end()) {
                affectedPrototypes.insert(
                    users->second.begin(), users->second.end());
                for (SdfPath const &path : users->second)
                    if (snapshot->sphereBatchLocations.count(path))
                        affectedBatchedSpheres.insert(path);
            }
            if (snapshot->sphereBatchLocations.count(dirtyPath))
                affectedBatchedSpheres.insert(dirtyPath);
        }
        for (SdfPath const &prototypePath : affectedPrototypes)
            _RemovePrototypeMaterialUsers(snapshot, prototypePath);
    }
    std::set<size_t> reboundBatches;
    auto refreshBatchedSphere = [&](SdfPath const &path) {
        auto location = snapshot->sphereBatchLocations.find(path);
        if (location == snapshot->sphereBatchLocations.end() ||
            location->second.batch >= snapshot->sphereBatches.size()) return;
        Snapshot::SphereBatch &batch =
            snapshot->sphereBatches[location->second.batch];
        if (!batch.geometry ||
            location->second.entry >= batch.geometry->entries.size()) return;
        _RemovePrototypeMaterialUsers(snapshot, path);
        snapshot->displayMaterialsByPath.erase(path);
        HdSceneIndexPrim const prim = index->GetPrim(path);
        const SdfPath materialPath = _MaterialPath(prim.dataSource, snapshot->bindingPurposes);
        if (!materialPath.IsEmpty())
            _RecordMaterialUser(snapshot, materialPath, path);
        Material *material = _BaseMaterial(index, path, prim, materials, snapshot);
        batch.geometry->entries[location->second.entry].material = material;
        reboundBatches.insert(location->second.batch);
        ++snapshot->materialBindingsUpdated;
        ++snapshot->sphereBatchEntriesUpdated;
    };
    if (paths.empty()) {
        for (auto const &[path, location] : snapshot->sphereBatchLocations)
            refreshBatchedSphere(path);
    } else {
        for (SdfPath const &path : affectedBatchedSpheres)
            refreshBatchedSphere(path);
    }
    for (size_t batch : reboundBatches) _BindSphereBatch(snapshot, snapshot->sphereBatches[batch]);
    auto refreshPrototype = [&](SdfPath const &path,
                                Snapshot::Prototype &prototype) {
        ++snapshot->materialPrototypesVisited;
        HdSceneIndexPrim const prim = index->GetPrim(path);
        snapshot->displayMaterialsByPath.erase(path);
        // As the prototypes are built: only spheres take the first value of a varying primvar.
        Material *base = prim.primType == HdPrimTypeTokens->sphere
            ? _BaseMaterial(index, path, prim, materials, snapshot)
            : _DisplayMaterial(HdPrimvarsSchema::GetFromParent(prim.dataSource), path, snapshot);
        const SdfPath materialPath = _MaterialPath(prim.dataSource, snapshot->bindingPurposes);
        if (!materialPath.IsEmpty())
            _RecordMaterialUser(snapshot, materialPath, path);
        const bool backFaces = _ShadesBackFaces(prim.dataSource);
        // Mesh conversions of the second snapshot look for the material at its own path (displacement).
        if (backFaces) _ResolveMaterial(index, materialPath, materials, snapshot);
        if (auto resolved = _ResolveMaterial(
                index, materialPath, materials, snapshot, backFaces))
            base = resolved.get();
        std::unordered_map<int, Material *> faceMaterials;
        for (SdfPath const &childPath : index->GetChildPrimPaths(path)) {
            HdSceneIndexPrim const child = index->GetPrim(childPath);
            HdGeomSubsetSchema const subset =
                HdGeomSubsetSchema::GetFromParent(child.dataSource);
            if (!subset) continue;
            VtIntArray faces;
            if (!_ReadArray(subset.GetIndices(), &faces)) continue;
            const SdfPath subsetMaterialPath = _MaterialPath(child.dataSource, snapshot->bindingPurposes);
            if (!subsetMaterialPath.IsEmpty())
                _RecordMaterialUser(snapshot, subsetMaterialPath, path);
            if (backFaces) _ResolveMaterial(index, subsetMaterialPath, materials, snapshot);
            if (auto resolved = _ResolveMaterial(
                    index, subsetMaterialPath, materials, snapshot, backFaces))
                for (int face : faces) if (face >= 0)
                    faceMaterials[face] = resolved.get();
        }
        prototype.binding = {};
        prototype.binding.fallback = base;
        if (faceMaterials.empty()) {
            return;
        }
        std::vector<Material *> table(prototype.coarseFaces.size(), nullptr);
        for (size_t triangle = 0; triangle < prototype.coarseFaces.size(); ++triangle) {
            auto material = faceMaterials.find(prototype.coarseFaces[triangle]);
            if (material != faceMaterials.end()) table[triangle] = material->second;
        }
        prototype.binding.triangles = TriangleMaterials(std::move(table));
    };
    if (paths.empty()) {
        for (auto &[path, prototype] : snapshot->prototypes)
            refreshPrototype(path, prototype);
    } else {
        for (SdfPath const &path : affectedPrototypes) {
            auto prototype = snapshot->prototypes.find(path);
            if (prototype != snapshot->prototypes.end())
                refreshPrototype(path, prototype->second);
        }
    }
    if (paths.empty()) {
        for (auto const &[geomId, primId] : snapshot->geomToPrimId) {
            if (primId < 0 || static_cast<size_t>(primId) >=
                    snapshot->primPaths.size()) continue;
            auto prototype = snapshot->prototypes.find(
                snapshot->primPaths[primId]);
            if (prototype != snapshot->prototypes.end()) {
                snapshot->scene->bind(int(geomId), prototype->second.binding);
                ++snapshot->materialBindingsUpdated;
            }
        }
    } else {
        for (SdfPath const &path : affectedPrototypes) {
            auto prototype = snapshot->prototypes.find(path);
            auto placements = snapshot->placementDependencies.find(path);
            if (prototype == snapshot->prototypes.end() ||
                placements == snapshot->placementDependencies.end()) continue;
            for (unsigned int geomId : placements->second) {
                auto prim = snapshot->geomToPrimId.find(geomId);
                if (prim == snapshot->geomToPrimId.end() || prim->second < 0 ||
                    static_cast<size_t>(prim->second) >=
                        snapshot->primPaths.size() ||
                    snapshot->primPaths[prim->second] != path) continue;
                snapshot->scene->bind(int(geomId), prototype->second.binding);
                ++snapshot->materialBindingsUpdated;
            }
        }
    }
}

} // namespace prism::hydra::bridge
