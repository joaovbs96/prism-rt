// Snapshot bookkeeping: prim ids, material users, placement enable state and transforms,
// placement dependencies, and the hidden-geometry residency budget across banks.
#include "hydra/bridge/snapshot.h"
#include "usd/gf_convert.h"

#include "pxr/imaging/hd/geomSubsetSchema.h"
#include "pxr/imaging/hd/meshSchema.h"
#include "pxr/imaging/hd/primvarSchema.h"

#include <algorithm>

namespace prism::hydra::bridge {

// The paths of an unordered set in path order. SdfPath hashes come from the
// path pool's handles, so a set lists its paths in an order that changes from
// process to process; work that attaches placements (their Embree ids order
// the light table's emitters) walks the paths in this order instead.
std::vector<SdfPath> _SortedPaths(std::unordered_set<SdfPath, SdfPath::Hash> const &paths)
{
    std::vector<SdfPath> result(paths.begin(), paths.end());
    std::sort(result.begin(), result.end());
    return result;
}

PlacementKey _PlacementKey(SdfPath const &path, std::vector<InstanceLevel> const &chain) {
    PlacementKey key{path, {}};
    for (auto const &level : chain)
        key.chain.push_back({level.instancerPath, level.sourceIndex, level.duplicateRank});
    return key;
}

PrimvarData _Primvar(HdPrimvarsSchema const &primvars, TfToken const &name, float time)
{
    PrimvarData result;
    HdPrimvarSchema p = primvars.GetPrimvar(name);
    if (!p) return result;
    if (auto i = p.GetInterpolation()) result.interpolation = i->GetTypedValue(0.0f);
    if (auto v = p.GetFlattenedPrimvarValue()) result.value = v->GetValue(time);
    if (auto c = p.GetColorSpace()) result.colorSpace = c->GetTypedValue(0.0f);
    if (auto r = p.GetRole()) result.role = r->GetTypedValue(0.0f);
    return result;
}

_SubdivisionSettings _SubdivisionSettingsFrom(RenderSettings const &settings)
{
    _SubdivisionSettings result;
    result.level = prism::defaults::ClampSubdivisionLevel(settings.subdivisionLevel);
    result.maxFaces = size_t(prism::defaults::ClampFaces(settings.subdivisionMaxFaces));
    result.displacementLevel = prism::defaults::ClampSubdivisionLevel(settings.displacementLevel);
    result.displacementMaxFaces = size_t(prism::defaults::ClampFaces(settings.displacementMaxFaces));
    result.budgetFaces = size_t(prism::defaults::ClampFaces(settings.subdivisionBudgetFaces));
    result.sharedTangents = settings.sharedTangents;
    result.bvhQuality = prism::ResolveBvhQuality(settings.bvhQuality, true, false);
    return result;
}

int _EnsurePrimId(Snapshot *snapshot, PrimKey const &key)
{
    auto existing = snapshot->primIds.find(key);
    int id = existing == snapshot->primIds.end() ? -1 : existing->second;
    if (existing != snapshot->primIds.end()) return id;
    snapshot->primIdentityDirty = true;
    if (id < 0 && snapshot->canonicalIds) {
        auto canonical = snapshot->canonicalIds->find(key);
        if (canonical != snapshot->canonicalIds->end()) id = canonical->second;
    }
    if (id < 0) id = static_cast<int>(snapshot->primPaths.size());
    const size_t slots = std::max(snapshot->primPaths.size(), static_cast<size_t>(id + 1));
    snapshot->primPaths.resize(slots); snapshot->instancerPaths.resize(slots);
    snapshot->primPaths[id] = key.path; snapshot->instancerPaths[id] = key.instancerPath;
    snapshot->primIds[key] = id;
    snapshot->livePrimCount = snapshot->primIds.size();
    snapshot->primPathSlotCount = snapshot->primPaths.size();
    return id;
}

void _RefreshCachedCounts(Snapshot *snapshot)
{
    if (!snapshot) return;
    AccumulateMilliseconds timing{snapshot->lastCountsMilliseconds};
    snapshot->lastCountRecordsVisited += snapshot->geometries.size() + snapshot->primPaths.size();
    snapshot->meshCount = 0;
    snapshot->triangleCount = 0;
    snapshot->vertexCount = 0;
    for (auto const &geometry : snapshot->geometries) {
        if (Mesh const *mesh = dynamic_cast<Mesh *>(geometry.get())) {
            ++snapshot->meshCount;
            snapshot->vertexCount += static_cast<int64_t>(mesh->vertices.size());
            snapshot->triangleCount += static_cast<int64_t>(
                mesh->indices.size() / 3);
        }
    }
    snapshot->livePrimCount = static_cast<size_t>(std::count_if(
        snapshot->primPaths.begin(), snapshot->primPaths.end(),
        [](SdfPath const &path) { return !path.IsEmpty(); }));
    snapshot->primPathSlotCount = snapshot->primPaths.size();
}

bool _CanonicalizePrimIds(Snapshot *snapshot, CanonicalPrimIds *registry,
    std::shared_ptr<const CanonicalPrimIds> const &registryView)
{
    if (!snapshot) return false;
    // Registry IDs are append-only. A bank whose identities did not change
    // already uses those IDs, even when another generation reserved more slots.
    if (!snapshot->primIdentityDirty && snapshot->canonicalIds &&
        snapshot->canonicalIds->size() == registry->size()) {
        snapshot->primPathSlotCount = snapshot->primPaths.size();
        return false;
    }
    AccumulateMilliseconds timing{snapshot->lastCanonicalMilliseconds};
    snapshot->lastCanonicalRecordsVisited += snapshot->primIds.size() +
        snapshot->geomToPrimId.size();
    if (registry->empty()) {
        *registry = snapshot->primIds;
    } else {
        std::vector<PrimKey> missing;
        for (auto const &[key, id] : snapshot->primIds)
            if (!registry->contains(key)) missing.push_back(key);
        std::sort(missing.begin(), missing.end(), [](PrimKey const &a, PrimKey const &b) {
            return a.path != b.path ? a.path < b.path : a.instancerPath < b.instancerPath;
        });
        for (auto const &key : missing) registry->emplace(key, static_cast<int>(registry->size()));
    }
    std::vector<int> remap(snapshot->primPaths.size(), -1);
    std::vector<SdfPath> paths(registry->size()), instancers(registry->size());
    for (auto &[key, id] : snapshot->primIds) {
        const int canonical = registry->at(key);
        if (id >= 0 && static_cast<size_t>(id) < remap.size()) remap[id] = canonical;
        id = canonical; paths[id] = key.path; instancers[id] = key.instancerPath;
    }
    auto mapId = [&](int id) { return id >= 0 && static_cast<size_t>(id) < remap.size() ? remap[id] : -1; };
    for (auto &[geom, id] : snapshot->geomToPrimId) id = mapId(id);
    for (auto &[geom, ids] : snapshot->sphereBatchPrimIds) for (int &id : ids) id = mapId(id);
    for (auto &batch : snapshot->sphereBatches) for (int &id : batch.primIds) id = mapId(id);
    for (auto &entry : snapshot->pendingSpheres) entry.primId = mapId(entry.primId);
    const bool changed = paths != snapshot->primPaths || instancers != snapshot->instancerPaths;
    snapshot->primPaths = std::move(paths); snapshot->instancerPaths = std::move(instancers);
    snapshot->canonicalIds = registryView && registryView->size() == registry->size()
        ? registryView : std::make_shared<const CanonicalPrimIds>(*registry);
    snapshot->primIdentityDirty = false;
    snapshot->livePrimCount = snapshot->primIds.size();
    snapshot->primPathSlotCount = snapshot->primPaths.size();
    return changed;
}

void _RecordMaterialUser(Snapshot *snapshot, SdfPath const &material,
                         SdfPath const &prototype)
{
    if (!snapshot || material.IsEmpty() || prototype.IsEmpty()) return;
    snapshot->materialUsers[material].insert(prototype);
    snapshot->prototypeMaterials[prototype].insert(material);
}

void _RemovePrototypeMaterialUsers(Snapshot *snapshot,
                                   SdfPath const &prototype)
{
    auto reverse = snapshot->prototypeMaterials.find(prototype);
    if (reverse == snapshot->prototypeMaterials.end()) return;
    for (SdfPath const &material : reverse->second) {
        auto users = snapshot->materialUsers.find(material);
        if (users == snapshot->materialUsers.end()) continue;
        users->second.erase(prototype);
        if (users->second.empty()) snapshot->materialUsers.erase(users);
    }
    snapshot->prototypeMaterials.erase(reverse);
}

bool _IsSampled(HdSampledDataSourceHandle const &source)
{
    if (!source) return false;
    std::vector<HdSampledDataSource::Time> samples;
    return source->GetContributingSampleTimesForInterval(
        -1.0f, 1.0f, &samples) && samples.size() > 1;
}

bool _ShadesBackFaces(HdContainerDataSourceHandle const &mesh)
{
    HdMeshSchema const schema = HdMeshSchema::GetFromParent(mesh);
    if (!schema) return false;
    HdBoolDataSourceHandle const doubleSided = schema.GetDoubleSided();
    return doubleSided && doubleSided->GetTypedValue(0.0f);
}

std::shared_ptr<Material> _ResolveMaterial(
    HdSceneIndexBaseRefPtr const &sceneIndex, SdfPath const &materialPath,
    MaterialService *materials, Snapshot *snapshot, bool backFaces)
{
    if (materialPath.IsEmpty() ||
        (!materials && !snapshot->materialsSeeded)) return {};
    if (backFaces) {
        // Recorded under the variant's path, also where the material needs
        // none (then the material itself), so each binding decides once.
        const SdfPath variantPath = MaterialService::BackSurfaceVariantPath(materialPath);
        if (variantPath.IsEmpty()) return _ResolveMaterial(sceneIndex, materialPath, materials, snapshot);
        auto const found = snapshot->resolvedMaterials.find(variantPath);
        if (found != snapshot->resolvedMaterials.end()) return found->second;
        if (!materials) {
            snapshot->materialSeedMissed = true;
            return {};
        }
        HdSceneIndexPrim const materialPrim = sceneIndex->GetPrim(materialPath);
        std::shared_ptr<Material> resolved;
        if (auto variant = MaterialService::BackSurfaceVariant(materialPrim.dataSource, materialPath)) {
            resolved = materials->Resolve(variant, variantPath);
            std::lock_guard lock(snapshot->prototypePool->resolutionMutex);
            ++snapshot->prototypePool->materialResolutions[variantPath];
        } else {
            resolved = _ResolveMaterial(sceneIndex, materialPath, materials, snapshot);
        }
        snapshot->resolvedMaterials.emplace(variantPath, resolved);
        return resolved;
    }
    auto const found = snapshot->resolvedMaterials.find(materialPath);
    if (found != snapshot->resolvedMaterials.end()) return found->second;
    if (!materials) {
        // A seeded build must never differ from the snapshot it copies.
        snapshot->materialSeedMissed = true;
        return {};
    }
    HdSceneIndexPrim const materialPrim = sceneIndex->GetPrim(materialPath);
    std::shared_ptr<Material> resolved = materials->Resolve(
        materialPrim.dataSource, materialPath);
    {
        std::lock_guard lock(snapshot->prototypePool->resolutionMutex);
        ++snapshot->prototypePool->materialResolutions[materialPath];
    }
    snapshot->resolvedMaterials.emplace(materialPath, resolved);
    snapshot->displacementDigests[materialPath] =
        MaterialService::DisplacementDigest(materialPrim.dataSource, materialPath);
    return resolved;
}

std::vector<MaterialFaceSet> _MaterialFaceSets(HdSceneIndexBaseRefPtr const &sceneIndex, SdfPath const &mesh,
                                               TfTokenVector const &purposes)
{
    std::vector<MaterialFaceSet> result;
    for (SdfPath const &childPath : sceneIndex->GetChildPrimPaths(mesh)) {
        HdSceneIndexPrim const child = sceneIndex->GetPrim(childPath);
        HdGeomSubsetSchema const subset = HdGeomSubsetSchema::GetFromParent(child.dataSource);
        if (!subset) continue;
        if (auto type = subset.GetType())
            if (type->GetTypedValue(0.0f) != HdGeomSubsetSchemaTokens->typeFaceSet) continue;
        MaterialFaceSet set{_MaterialPath(child.dataSource, purposes), {}};
        if (!set.material.IsEmpty() && _ReadArray(subset.GetIndices(), &set.faces)) result.push_back(std::move(set));
    }
    return result;
}

// The materials that displace a mesh (the geometry then depends on them): the
// one bound to it and, on their faces, its subsets'. Serial: resolution fills
// the snapshot's material table.
MeshDisplacers _Displacers(HdSceneIndexBaseRefPtr const &sceneIndex, SdfPath const &path,
                           HdContainerDataSourceHandle const &ds,
                           MaterialService *materials, Snapshot *snapshot)
{
    MeshDisplacers result;
    auto add = [&](std::shared_ptr<Material> const &material) {
        if (material && material->hasDisplacement()) result.owners.push_back(material);
    };
    std::shared_ptr<Material> const own =
        _ResolveMaterial(sceneIndex, _MaterialPath(ds, snapshot->bindingPurposes), materials, snapshot);
    const bool ownDisplaces = own && own->hasDisplacement();
    add(own);
    std::vector<Material const *> faceMaterials;  // per face, once a subset matters
    for (auto const &[materialPath, faces] : _MaterialFaceSets(sceneIndex, path, snapshot->bindingPurposes)) {
        if (!ownDisplaces && faceMaterials.empty() &&
            !MaterialService::MayDisplace(sceneIndex->GetPrim(materialPath).dataSource)) continue;
        std::shared_ptr<Material> const material = _ResolveMaterial(sceneIndex, materialPath, materials, snapshot);
        if (!material) continue;
        add(material);
        if (faceMaterials.empty()) {
            VtIntArray counts;
            if (auto topology = HdMeshSchema::GetFromParent(ds).GetTopology())
                _ReadArray(topology.GetFaceVertexCounts(), &counts);
            faceMaterials.assign(counts.size(), own.get());
        }
        for (int const face : std::as_const(faces))
            if (face >= 0 && static_cast<size_t>(face) < faceMaterials.size()) faceMaterials[face] = material.get();
    }
    static_cast<prism::mesh::Displacers &>(result) =
        faceMaterials.empty() ? prism::mesh::Displacers(own.get()) : prism::mesh::Displacers(faceMaterials);
    return result;
}

// What displaces a mesh, as a number: the displacement networks of the materials bound to it and
// to its subsets, and the subsets' faces (0: no such network). Two scenes that agree on it displace the
// mesh alike. `materials` holds the networks' digests; the missing ones are read from the scene.
size_t _DisplacementDigest(HdSceneIndexBaseRefPtr const &sceneIndex, SdfPath const &path,
                           HdContainerDataSourceHandle const &ds, TfTokenVector const &purposes,
                           _DisplacementDigests *materials)
{
    auto network = [&](SdfPath const &material) {
        if (material.IsEmpty()) return size_t(0);
        auto const [found, missing] = materials->try_emplace(material);
        if (missing)
            found->second = MaterialService::DisplacementDigest(sceneIndex->GetPrim(material).dataSource, material);
        return found->second;
    };
    size_t digest = network(_MaterialPath(ds, purposes));
    bool displaces = digest != 0;
    for (auto const &[material, faces] : _MaterialFaceSets(sceneIndex, path, purposes)) {
        const size_t own = network(material);
        displaces |= own != 0;
        digest = TfHash::Combine(digest, own, faces);
    }
    return displaces ? digest : 0;
}

Float3 _ToFloat3(GfVec3f const &v) { return {v[0], v[1], v[2]}; }

// The object space of placement `id` (SceneManager::placement_objects): the
// prim's world transform.
void _SetObjectSpace(Snapshot *snapshot, unsigned int id, prism::Matrix4d const &world)
{
    if (world == prism::Matrix4d()) snapshot->scene->placement_objects.erase(int(id));
    else snapshot->scene->placement_objects[int(id)] = prism::ObjectTransformOf(world);
}

unsigned int _AttachPrototype(Snapshot *snapshot, SdfPath const &path,
                              Snapshot::Prototype const &prototype,
                              GfMatrix4d const &world)
{
    const auto commitStart = std::chrono::steady_clock::now();
    // As the public scene places its instances (src/scene/revision_parts.h);
    // Embree numbers the delegate's placements.
    const prism::Matrix4d matrix = prism::usd::ToMatrix4d(world);
    const unsigned int id = prism::revision::AttachInstance(
        snapshot->device, snapshot->scene->scene, prototype.scene, matrix);
    snapshot->scene->geometry.emplace(id, prototype.geometry);
    snapshot->scene->intersection_geometry.emplace(id, prototype.geometry->geom);
    snapshot->scene->placement_transforms.emplace(id, prism::revision::PlacementTransformOf(
        matrix, prototype.geometry->type == RTC_GEOMETRY_TYPE_TRIANGLE));
    snapshot->scene->placement_materials.emplace(id, prototype.binding);
    _SetObjectSpace(snapshot, id, matrix);
    snapshot->scene->disabled_placements.erase(id);
    snapshot->placementEnabled[id] = true;
    snapshot->placementMatrices[id] = world;
    for (SdfPath ancestor = path; !ancestor.IsEmpty() && ancestor != SdfPath::AbsoluteRootPath();
         ancestor = ancestor.GetParentPath()) snapshot->placementDependencies[ancestor].insert(id);
    ++snapshot->enabledPlacementCount;
    ++snapshot->enabledPrototypePlacements[path];
    snapshot->embreeGeometryCommitSeconds += std::chrono::duration<double>(
        std::chrono::steady_clock::now() - commitStart).count();
    return id;
}

void _SetInstanceTransform(Snapshot *snapshot, unsigned int id,
                           GfMatrix4d const &world,
                           Snapshot::Prototype const &prototype)
{
    auto const previous = snapshot->placementMatrices.find(id);
    if (previous != snapshot->placementMatrices.end() && previous->second == world) return;
    const prism::Matrix4d matrix = prism::usd::ToMatrix4d(world);
    if (!prism::revision::MoveInstance(snapshot->scene->scene, id, matrix)) return;
    snapshot->scene->placement_transforms[id] = prism::revision::PlacementTransformOf(
        matrix, prototype.geometry->type == RTC_GEOMETRY_TYPE_TRIANGLE);
    _SetObjectSpace(snapshot, id, matrix);
    snapshot->placementMatrices[id] = world;
    ++snapshot->lastPlacementTransformsUpdated;
}

void _TrackPrototypeEnabled(Snapshot *snapshot, unsigned int id, bool enabled)
{
    auto prim = snapshot->geomToPrimId.find(id);
    if (prim == snapshot->geomToPrimId.end() || prim->second < 0 ||
        static_cast<size_t>(prim->second) >= snapshot->primPaths.size()) return;
    SdfPath const &path = snapshot->primPaths[prim->second];
    if (enabled) ++snapshot->enabledPrototypePlacements[path];
    else if (auto count = snapshot->enabledPrototypePlacements.find(path);
             count != snapshot->enabledPrototypePlacements.end()) {
        if (--count->second == 0) snapshot->enabledPrototypePlacements.erase(count);
    }
}

void _SetInstanceEnabled(Snapshot *snapshot, unsigned int id, bool enabled)
{
    auto state = snapshot->placementEnabled.find(id);
    const bool changed = state == snapshot->placementEnabled.end() ||
        state->second != enabled;
    if (!changed) return;
    RTCGeometry instance = rtcGetGeometry(snapshot->scene->scene, id);
    if (!instance) return;
    if (enabled) rtcEnableGeometry(instance);
    else rtcDisableGeometry(instance);
    rtcCommitGeometry(instance);
    if (enabled) snapshot->scene->disabled_placements.erase(id);
    else snapshot->scene->disabled_placements.insert(id);
    if (enabled) {
        ++snapshot->enabledPlacementCount;
        _TrackPrototypeEnabled(snapshot, id, true);
    } else if (state != snapshot->placementEnabled.end() && state->second) {
        --snapshot->enabledPlacementCount;
        _TrackPrototypeEnabled(snapshot, id, false);
    }
    snapshot->placementEnabled[id] = enabled;
    if (changed) ++snapshot->lastVisibilityPlacementsUpdated;
}

// Update only one placement's memberships, using its old maps before removal.
void _IndexPlacementDependency(Snapshot *snapshot, unsigned int id, bool attach)
{
    auto prim = snapshot->geomToPrimId.find(id);
    if (prim == snapshot->geomToPrimId.end() || prim->second < 0 ||
        static_cast<size_t>(prim->second) >= snapshot->primPaths.size()) return;
    AccumulateMilliseconds timing{snapshot->lastDependencyMilliseconds};
    ++snapshot->lastDependencyPlacementsVisited;
    const int primId = prim->second;
    auto ancestors = [&](SdfPath path) {
        while (!path.IsEmpty() && path != SdfPath::AbsoluteRootPath()) {
            if (attach) snapshot->placementDependencies[path].insert(id);
            else if (auto it = snapshot->placementDependencies.find(path);
                     it != snapshot->placementDependencies.end()) {
                it->second.erase(id);
                if (it->second.empty()) snapshot->placementDependencies.erase(it);
            }
            path = path.GetParentPath();
        }
    };
    ancestors(snapshot->primPaths[primId]);
    ancestors(snapshot->instancerPaths[primId]);
    auto chain = snapshot->geomToInstanceChain.find(id);
    auto key = _PlacementKey(snapshot->primPaths[primId],
        chain == snapshot->geomToInstanceChain.end() ? std::vector<InstanceLevel>{} : chain->second);
    if (attach) snapshot->placementIds[key] = id;
    else snapshot->placementIds.erase(key);
    if (chain != snapshot->geomToInstanceChain.end())
        for (InstanceLevel const &level : chain->second) {
            ancestors(level.instancerPath);
            if (attach)
                snapshot->instanceSourcePlacements[level.instancerPath][level.sourceIndex].insert(id);
            else if (auto instancer = snapshot->instanceSourcePlacements.find(level.instancerPath);
                     instancer != snapshot->instanceSourcePlacements.end()) {
                auto source = instancer->second.find(level.sourceIndex);
                if (source != instancer->second.end()) {
                    source->second.erase(id);
                    if (source->second.empty()) instancer->second.erase(source);
                }
                if (instancer->second.empty()) snapshot->instanceSourcePlacements.erase(instancer);
            }
        }
}

void _IndexPlacementDependencies(Snapshot *snapshot)
{
    snapshot->placementDependencies.clear();
    snapshot->placementIds.clear();
    snapshot->instanceSourcePlacements.clear();
    snapshot->instancerInputs.clear();
    snapshot->prototypeDependencies.clear();
    for (auto const &[id, primId] : snapshot->geomToPrimId)
        _IndexPlacementDependency(snapshot, id, true);
}

size_t _RetainedGeometryBytes(Geometry const *geometry)
{
    if (auto const *mesh = dynamic_cast<Mesh const *>(geometry))
        return mesh->vertices.size() * sizeof(Float3) +
            mesh->normals.size() * sizeof(Float3) +
            mesh->texcoords.size() * sizeof(Float2) +
            mesh->indices.size() * sizeof(unsigned int) +
            mesh->tangents.size() * sizeof(float);
    return dynamic_cast<Sphere const *>(geometry) ? 4 * sizeof(float) : 0;
}

PrototypePool::ResidencyManifest _ResidencyManifest(Snapshot const &snapshot)
{
    PrototypePool::ResidencyManifest result;
    for (auto const &[path, prototype] : snapshot.prototypes) {
        auto &entry = result[prototype.storage.get()];
        entry.storage = prototype.storage;
        entry.bytes = _RetainedGeometryBytes(prototype.geometry);
        entry.paths.push_back(path);
        entry.enabled |= snapshot.enabledPrototypePlacements.contains(path);
    }
    return result;
}

std::unordered_set<PrototypeStorage *> _EnabledPrototypeStorage(Snapshot const &snapshot)
{
    std::unordered_set<PrototypeStorage *> result;
    for (auto const &[path, prototype] : snapshot.prototypes)
        if (snapshot.enabledPrototypePlacements.contains(path))
            result.insert(prototype.storage.get());
    return result;
}

void _SetCurrentResidency(Snapshot const &snapshot)
{
    auto enabled = _EnabledPrototypeStorage(snapshot);
    std::lock_guard lock(snapshot.prototypePool->mutex);
    snapshot.prototypePool->currentEnabledStorage = std::move(enabled);
    ++snapshot.prototypePool->residencyClock;
}

// Caller holds the pool mutex. Weak entries do not extend any geometry lifetime.
PrototypePool::ResidencyManifest _CombinedResidency(PrototypePool const &pool,
    std::unordered_set<PrototypeStorage *> const &enabledStorage)
{
    PrototypePool::ResidencyManifest result;
    for (auto const &[owner, manifest] : pool.residencyManifests)
        for (auto const &[storage, entry] : manifest) {
            if (entry.storage.expired()) continue;
            auto &combined = result[storage];
            combined.storage = entry.storage;
            combined.bytes = entry.bytes;
            combined.enabled = enabledStorage.contains(storage);
            combined.paths.insert(combined.paths.end(), entry.paths.begin(), entry.paths.end());
        }
    return result;
}

HiddenGeometryUsage _HiddenGeometryUsage(PrototypePool const &pool)
{
    const uint64_t revision = pool.residencyClock.load();
    if (pool.usageRevision == revision)
        return {pool.cachedHiddenResidentBytes, pool.cachedHiddenPinnedBytes};
    HiddenGeometryUsage usage;
    for (auto const &[storage, entry] : _CombinedResidency(pool, pool.currentEnabledStorage)) {
        if (entry.enabled) continue;
        usage.residentBytes += entry.bytes;
        auto selected = pool.selectedEvictions.find(storage);
        if (selected != pool.selectedEvictions.end() && !selected->second.expired())
            usage.pinnedBytes += entry.bytes;
    }
    pool.cachedHiddenResidentBytes = usage.residentBytes;
    pool.cachedHiddenPinnedBytes = usage.pinnedBytes;
    pool.usageRevision = revision;
    return usage;
}

// Only call on an unpublished bank. Detachment releases Embree's instance
// ownership before removing the last C++ aliases to a prototype scene.
bool _ApplyHiddenGeometryBudget(Snapshot *snapshot, bool useCurrentEligibility)
{
    if (!snapshot || !snapshot->scene) return false;
    auto manifest = _ResidencyManifest(*snapshot);
    auto enabledStorage = _EnabledPrototypeStorage(*snapshot);
    PrototypePool &pool = *snapshot->prototypePool;
    std::unordered_set<PrototypeStorage *> evictions;
    std::vector<std::shared_ptr<PrototypeStorage>> evictionOwners;
    {
        std::lock_guard lock(pool.mutex);
        if (useCurrentEligibility) enabledStorage = pool.currentEnabledStorage;
        const uint64_t tick = ++pool.residencyClock;
        pool.residencyManifests[snapshot] = manifest;
        auto combined = _CombinedResidency(pool, enabledStorage);
        for (auto const &[storage, entry] : manifest)
            if (combined.at(storage).enabled)
                storage->lastEnabled.store(tick, std::memory_order_relaxed);
        const uint64_t budget = pool.hiddenGeometryBudgetBytes.load();
        if (!budget) return false;
        uint64_t hiddenBytes = 0;
        for (auto const &[storage, entry] : combined)
            if (!entry.enabled) hiddenBytes += entry.bytes;
        struct Candidate {
            PrototypeStorage *storage;
            size_t bytes;
            uint64_t lastEnabled;
            SdfPath path;
            bool alreadyEvicted;
        };
        std::vector<Candidate> candidates;
        for (auto const &[storage, entry] : manifest) {
            if (combined.at(storage).enabled) continue;
            auto const path = *std::min_element(entry.paths.begin(), entry.paths.end());
            const bool alreadyEvicted = std::any_of(entry.paths.begin(), entry.paths.end(),
                [&](SdfPath const &p) { return pool.evictedPaths.contains(p); });
            candidates.push_back({storage, entry.bytes,
                storage->lastEnabled.load(std::memory_order_relaxed), path, alreadyEvicted});
        }
        std::sort(candidates.begin(), candidates.end(), [](auto const &a, auto const &b) {
            if (a.alreadyEvicted != b.alreadyEvicted) return a.alreadyEvicted;
            return a.lastEnabled != b.lastEnabled ? a.lastEnabled < b.lastEnabled : a.path < b.path;
        });
        for (auto const &candidate : candidates) {
            if (hiddenBytes <= budget && !candidate.alreadyEvicted) continue;
            evictions.insert(candidate.storage);
            evictionOwners.push_back(manifest.at(candidate.storage).storage.lock());
            pool.selectedEvictions[candidate.storage] = manifest.at(candidate.storage).storage;
            hiddenBytes -= std::min<uint64_t>(hiddenBytes, candidate.bytes);
            for (auto const &path : manifest.at(candidate.storage).paths)
                pool.evictedPaths.insert(path);
        }
    }
    if (evictions.empty()) return false;
    std::unordered_set<SdfPath, SdfPath::Hash> paths;
    for (auto *storage : evictions)
        for (auto const &path : manifest.at(storage).paths) paths.insert(path);
    std::vector<unsigned int> detach;
    for (auto const &[id, primId] : snapshot->geomToPrimId)
        if (primId >= 0 && static_cast<size_t>(primId) < snapshot->primPaths.size() &&
            paths.contains(snapshot->primPaths[primId])) detach.push_back(id);
    for (unsigned int id : detach) {
        rtcDetachGeometry(snapshot->scene->scene, id);
        if (auto enabled = snapshot->placementEnabled.find(id);
            enabled != snapshot->placementEnabled.end() && enabled->second) {
            --snapshot->enabledPlacementCount;
            _TrackPrototypeEnabled(snapshot, id, false);
        }
        snapshot->scene->geometry.erase(id);
        snapshot->scene->intersection_geometry.erase(id);
        snapshot->scene->placement_materials.erase(id);
        snapshot->scene->placement_transforms.erase(id);
        snapshot->scene->placement_objects.erase(id);
        auto instance = snapshot->geomToInstanceId.find(id);
        if (instance != snapshot->geomToInstanceId.end() && instance->second >= 0)
            --snapshot->instanceCount;
        snapshot->geomToPrimId.erase(id);
        snapshot->geomToCoarseFaces.erase(id);
        snapshot->geomToInstanceId.erase(id);
        snapshot->geomToInstanceChain.erase(id);
        snapshot->placementEnabled.erase(id);
        snapshot->placementMatrices.erase(id);
    }
    for (SdfPath const &path : paths) {
        auto prototype = snapshot->prototypes.find(path);
        auto bucket = snapshot->prototypeHashBuckets.find(prototype->second.geometryHash);
        if (bucket != snapshot->prototypeHashBuckets.end()) {
            std::erase(bucket->second, path);
            if (bucket->second.empty()) snapshot->prototypeHashBuckets.erase(bucket);
        }
        snapshot->prototypes.erase(prototype);
        snapshot->evictedPrototypes.insert(path);
        snapshot->displayMaterialsByPath.erase(path);
    }
    for (auto *storage : evictions) {
        Geometry const *const retainedGeometry = storage->geometry.get();
        snapshot->estimatedGeometryBytes -= std::min(snapshot->estimatedGeometryBytes,
            manifest.at(storage).bytes);
        std::erase_if(snapshot->geometries, [retainedGeometry](auto const &geometry) {
            return geometry.get() == retainedGeometry;
        });
    }
    pool.hiddenGeometryEvictions.fetch_add(paths.size());
    _IndexPlacementDependencies(snapshot);
    _RefreshCachedCounts(snapshot);
    {
        std::lock_guard lock(pool.mutex);
        std::erase_if(pool.conversions, [&](auto const &entry) {
            auto storage = entry.second.storage.lock();
            return !storage || evictions.contains(storage.get());
        });
        std::erase_if(pool.editConversions, [&](auto const &entry) {
            auto storage = entry.second.storage.lock();
            return !storage || evictions.contains(storage.get());
        });
        std::erase_if(pool.selectedEvictions, [](auto const &entry) {
            return entry.second.expired();
        });
        pool.residencyManifests[snapshot] = _ResidencyManifest(*snapshot);
    }
    return !detach.empty();
}

} // namespace prism::hydra::bridge
