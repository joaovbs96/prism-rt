// Sphere prims: batched spheres (one Embree geometry per batch), their incremental
// refresh, standalone sphere prototypes, and the picking topologies of instances.
#include "hydra/bridge/snapshot.h"
#include "scene/bvh_build_memory.h"
#include "usd/gf_convert.h"

#include "pxr/imaging/hd/instancedBySchema.h"
#include "pxr/imaging/hd/sphereSchema.h"
#include "pxr/imaging/hd/tokens.h"

#include <algorithm>
#include <cmath>

namespace prism::hydra::bridge {

bool _BatchableSphereTransform(GfMatrix4d const &world, Float3 *center,
                               float *scale)
{
    const double s = world[0][0];
    if (!(s > 0.0) || !std::isfinite(s)) return false;
    constexpr double tolerance = 1.0e-9;
    for (int row = 0; row < 3; ++row)
        for (int column = 0; column < 3; ++column) {
            if (!std::isfinite(world[row][column])) return false;
            const double expected = row == column ? s : 0.0;
            if (std::abs(world[row][column] - expected) > tolerance)
                return false;
        }
    if (std::abs(world[0][3]) > tolerance ||
        std::abs(world[1][3]) > tolerance ||
        std::abs(world[2][3]) > tolerance ||
        std::abs(world[3][3] - 1.0) > tolerance) return false;
    GfVec3d const p = world.Transform(GfVec3d(0.0));
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) ||
        !std::isfinite(p[2])) return false;
    *center = Float3(static_cast<float>(p[0]), static_cast<float>(p[1]),
                     static_cast<float>(p[2]));
    *scale = static_cast<float>(s);
    return *scale > 0.0f && std::isfinite(*scale) &&
        std::isfinite(center->x()) && std::isfinite(center->y()) &&
        std::isfinite(center->z());
}

void _IndexSphereBatchDependency(Snapshot *snapshot, SdfPath path,
                                 size_t batch)
{
    while (!path.IsEmpty() && path != SdfPath::AbsoluteRootPath()) {
        snapshot->sphereBatchDependencies[path].insert(batch);
        path = path.GetParentPath();
    }
}

void _BindSphereBatch(Snapshot *snapshot, Snapshot::SphereBatch const &batch)
{
    std::vector<Material *> table;
    table.reserve(batch.geometry->entries.size());
    for (auto const &entry : batch.geometry->entries) table.push_back(entry.material);
    snapshot->sphereBatchMaterialBytes += table.size() * sizeof(Material *);
    snapshot->scene->bind(int(batch.geomId), {nullptr, TriangleMaterials(std::move(table))});
}

void _FlushSphereBatches(Snapshot *snapshot)
{
    constexpr size_t maxBatchSize = 1024;
    for (size_t begin = 0; begin < snapshot->pendingSpheres.size();
         begin += maxBatchSize) {
        const size_t end = std::min(begin + maxBatchSize,
                                    snapshot->pendingSpheres.size());
        auto batch = std::shared_ptr<BatchedSpheres>(
            new BatchedSpheres(), [](BatchedSpheres *geometry) {
                if (geometry->geom) rtcReleaseGeometry(geometry->geom);
                delete geometry->transform;
                geometry->transform = nullptr;
                delete geometry;
            });
        Snapshot::SphereBatch record;
        record.geometry = batch;
        for (size_t i = begin; i < end; ++i) {
            Snapshot::PendingSphere const &entry = snapshot->pendingSpheres[i];
            batch->entries.push_back({entry.center, entry.radius, entry.material});
            record.paths.push_back(entry.path);
            record.primIds.push_back(entry.primId);
        }
        record.geomId = batch->setupEmbree(
            *snapshot->scene->device, snapshot->scene->scene);
        const size_t batchIndex = snapshot->sphereBatches.size();
        snapshot->scene->place(int(record.geomId), batch.get(), false);
        snapshot->sphereBatchPrimIds.emplace(record.geomId, record.primIds);
        for (size_t entry = 0; entry < batch->entries.size(); ++entry) {
            snapshot->sphereBatchLocations[record.paths[entry]] =
                {batchIndex, entry};
            _IndexSphereBatchDependency(snapshot, record.paths[entry], batchIndex);
        }
        _BindSphereBatch(snapshot, record);
        snapshot->estimatedGeometryBytes +=
            batch->entries.size() * 4 * sizeof(float);
        snapshot->geometries.emplace_back(batch);
        snapshot->sphereBatches.push_back(std::move(record));
    }
    snapshot->pendingSpheres.clear();
}

void _BuildPickingInstanceTopologies(Snapshot *snapshot,
                                     PickingTable *picking,
                                     std::unordered_set<int> const *affected)
{
    AccumulateMilliseconds timing{snapshot->lastPickingMilliseconds};
    std::vector<unsigned int> geometryIds;
    if (affected) {
        picking->instanceTopologies.resize(picking->primPaths.size());
        picking->logicalPlacementCountsByPrim.resize(picking->primPaths.size(), 0);
        for (int primId : *affected) {
            if (primId < 0 || static_cast<size_t>(primId) >= picking->primPaths.size()) continue;
            picking->instanceTopologies[primId].clear();
            picking->logicalPlacementCountsByPrim[primId] = 0;
            auto dependencies = snapshot->placementDependencies.find(picking->primPaths[primId]);
            if (dependencies == snapshot->placementDependencies.end()) continue;
            for (unsigned int id : dependencies->second) {
                auto prim = snapshot->geomToPrimId.find(id);
                if (prim != snapshot->geomToPrimId.end() && prim->second == primId)
                    geometryIds.push_back(id);
            }
        }
    } else {
        picking->instanceTopologies.resize(picking->primPaths.size());
        picking->logicalPlacementCountsByPrim.assign(picking->primPaths.size(), 0);
        for (auto const &[id, prim] : snapshot->geomToPrimId) geometryIds.push_back(id);
    }
    snapshot->lastPickingRecordsVisited += geometryIds.size() +
        (affected ? affected->size() : snapshot->primPaths.size());
    for (unsigned int geomId : geometryIds) {
        const int primId = snapshot->geomToPrimId.at(geomId);
        if (primId >= 0 && static_cast<size_t>(primId) <
                picking->logicalPlacementCountsByPrim.size())
            ++picking->logicalPlacementCountsByPrim[primId];
    }
    if (!affected) for (auto const &[geomId, primIds] : snapshot->sphereBatchPrimIds) {
        (void)geomId;
        for (int primId : primIds)
            if (primId >= 0 && static_cast<size_t>(primId) <
                    picking->logicalPlacementCountsByPrim.size())
                ++picking->logicalPlacementCountsByPrim[primId];
    }
    std::vector<bool> incompatible(picking->primPaths.size(), false);
    for (unsigned int geomId : geometryIds) {
        auto chainIt = snapshot->geomToInstanceChain.find(geomId);
        if (chainIt == snapshot->geomToInstanceChain.end()) continue;
        auto const &chain = chainIt->second;
        auto prim = snapshot->geomToPrimId.find(geomId);
        if (prim == snapshot->geomToPrimId.end() || prim->second < 0 ||
            static_cast<size_t>(prim->second) >=
                picking->instanceTopologies.size()) continue;
        const size_t primId = static_cast<size_t>(prim->second);
        auto &owned = picking->instanceTopologies[primId];
        if (owned.empty()) {
            owned.resize(chain.size());
            for (size_t level = 0; level < chain.size(); ++level) {
                if (chain[level].radix <= 0) {
                    incompatible[primId] = true;
                    break;
                }
                owned[level].instancerPath = chain[level].instancerPath;
                owned[level].sourceIndicesByOrdinal.assign(
                    static_cast<size_t>(chain[level].radix), -1);
            }
        }
        if (owned.size() != chain.size()) {
            incompatible[primId] = true;
            continue;
        }
        for (size_t level = 0; level < chain.size(); ++level) {
            InstanceLevel const &value = chain[level];
            auto &destination = owned[level];
            if (destination.instancerPath != value.instancerPath ||
                value.ordinal < 0 || value.radix <= 0 ||
                destination.sourceIndicesByOrdinal.size() !=
                    static_cast<size_t>(value.radix) ||
                static_cast<size_t>(value.ordinal) >=
                    destination.sourceIndicesByOrdinal.size()) {
                incompatible[primId] = true;
                continue;
            }
            int &source = destination.sourceIndicesByOrdinal[value.ordinal];
            if (source >= 0 && source != value.sourceIndex)
                incompatible[primId] = true;
            else
                source = value.sourceIndex;
        }
    }
    for (size_t primId = 0; primId < picking->instanceTopologies.size(); ++primId) {
        auto &levels = picking->instanceTopologies[primId];
        if (!incompatible[primId]) continue;
        TF_WARN("PrismRT: incompatible instance selection mapping for <%s>; "
                "instance highlighting is disabled for this published frame",
                picking->primPaths[primId].GetText());
        levels.clear();
        snapshot->pickingTopologyFailures++;
    }
}

bool _RefreshSphereBatches(
    HdSceneIndexBaseRefPtr const &index,
    std::unordered_set<SdfPath, SdfPath::Hash> const &dirtyPaths,
    MaterialService *materials, Snapshot *snapshot,
    TfTokenVector const &renderTags,
    std::unordered_set<SdfPath, SdfPath::Hash> *handledPaths, bool deferCommit)
{
    if (!snapshot->sphereBatching || dirtyPaths.empty()) return true;
    std::unordered_set<size_t> affected;
    ShadowCatcherValues catchers;
    for (SdfPath const &path : dirtyPaths) {
        auto found = snapshot->sphereBatchDependencies.find(path);
        if (found == snapshot->sphereBatchDependencies.end()) continue;
        affected.insert(found->second.begin(), found->second.end());
        if (handledPaths && snapshot->sphereBatchLocations.count(path))
            handledPaths->insert(path);
    }
    for (size_t batchIndex : affected) {
        if (batchIndex >= snapshot->sphereBatches.size()) return false;
        Snapshot::SphereBatch &record = snapshot->sphereBatches[batchIndex];
        if (!record.geometry || record.paths.size() != record.geometry->entries.size())
            return false;
        for (size_t entry = 0; entry < record.paths.size(); ++entry) {
            SdfPath const &path = record.paths[entry];
            HdSceneIndexPrim const prim = index->GetPrim(path);
            if (prim.primType != HdPrimTypeTokens->sphere ||
                !_WorldVisible(index, path) ||
                !_PurposeMatches(prim.dataSource, renderTags) ||
                HdInstancedBySchema::GetFromParent(prim.dataSource))
                return false;
            HdSphereSchema schema = HdSphereSchema::GetFromParent(prim.dataSource);
            if (!schema) return false;
            double radius = schema.GetRadius()
                ? schema.GetRadius()->GetTypedValue(0.0f) : 1.0;
            Float3 center;
            float scale = 1.0f;
            if (!(radius > 0.0) || !std::isfinite(radius) ||
                !_BatchableSphereTransform(
                    _WorldTransform(index, path), &center, &scale))
                return false;
            const float worldRadius = static_cast<float>(radius) * scale;
            if (!(worldRadius > 0.0f) || !std::isfinite(worldRadius))
                return false;
            snapshot->displayMaterialsByPath.erase(path);
            Material *material = _BaseMaterial(
                index, path, prim, materials, snapshot);
            // Now bound to a material that reads object space: placed on its
            // own by a full build (see _AppendSphere).
            if (material && material->readsObjectSpace()) return false;
            if (_IsShadowCatcher(index, path, {}, &catchers)) return false;
            record.geometry->entries[entry] = {center, worldRadius, material};
            ++snapshot->sphereBatchEntriesUpdated;
        }
        _BindSphereBatch(snapshot, record);
        float *vertices = static_cast<float *>(rtcGetGeometryBufferData(
            record.geometry->geom, RTC_BUFFER_TYPE_VERTEX, 0));
        if (!vertices) return false;
        for (size_t entry = 0; entry < record.geometry->entries.size(); ++entry) {
            auto const &sphere = record.geometry->entries[entry];
            vertices[4 * entry] = sphere.center.x();
            vertices[4 * entry + 1] = sphere.center.y();
            vertices[4 * entry + 2] = sphere.center.z();
            vertices[4 * entry + 3] = sphere.radius;
        }
        rtcUpdateGeometryBuffer(record.geometry->geom,
                                RTC_BUFFER_TYPE_VERTEX, 0);
        rtcCommitGeometry(record.geometry->geom);
        record.geometry->updateAABB();
        record.geometry->touch();
        ++snapshot->sphereBatchRebuilds;
    }
    if (!affected.empty() && !deferCommit) {
        prism::CommitLargeScene(snapshot->scene->scene);
        ++snapshot->prototypePool->topLevelSceneCommits;
    }
    return true;
}

bool _BatchedSphereReadsObjectSpace(Snapshot const &snapshot)
{
    for (auto const &batch : snapshot.sphereBatches) {
        if (!batch.geometry) continue;
        for (auto const &entry : batch.geometry->entries)
            if (entry.material && entry.material->readsObjectSpace()) return true;
    }
    return false;
}

void _AttachSphereBatches(Snapshot *snapshot)
{
    snapshot->sphereBatchPrimIds.clear();
    for (Snapshot::SphereBatch &record : snapshot->sphereBatches) {
        if (!record.geometry || !record.geometry->geom) continue;
        record.geomId = rtcAttachGeometry(
            snapshot->scene->scene, record.geometry->geom);
        snapshot->scene->place(int(record.geomId), record.geometry.get(), false);
        snapshot->sphereBatchPrimIds[record.geomId] = record.primIds;
        _BindSphereBatch(snapshot, record);
    }
}

bool _AppendSphere(HdSceneIndexBaseRefPtr const &sceneIndex,
                   SdfPath const &path, HdSceneIndexPrim const &prim,
                   MaterialService *materials, Snapshot *snapshot,
                   GfMatrix4d const &world, SdfPath const &instancerPath,
                   int instanceId,
                   std::vector<InstanceLevel> const &instanceChain,
                   TfTokenVector const &renderTags, bool attachPlacement)
{

    if (instanceId >= 0) {
        auto const cached = snapshot->prototypes.find(path);
        if (cached != snapshot->prototypes.end()) {
            const unsigned int geomId = _AttachPrototype(
                snapshot, path, cached->second, world);
            PrimKey const key{path, instancerPath};
            const int primId = _EnsurePrimId(snapshot, key);
            snapshot->geomToPrimId.emplace(geomId, primId);
            snapshot->geomToCoarseFaces.emplace(geomId, std::vector<int>{});
            snapshot->geomToInstanceId.emplace(geomId, instanceId);
            if (!instanceChain.empty())
                snapshot->geomToInstanceChain.emplace(geomId, instanceChain);
            _SetInstanceEnabled(snapshot, geomId, _PlacementEligible(
                sceneIndex, path, prim.dataSource, instanceChain, renderTags));
            ++snapshot->instanceCount;
            return true;
        }
    }

    HdSphereSchema schema = HdSphereSchema::GetFromParent(prim.dataSource);
    if (!schema) return false;
    double radius = 1.0;
    if (auto source = schema.GetRadius()) radius = source->GetTypedValue(0.0f);
    if (!(radius > 0.0) || !std::isfinite(radius)) {
        TF_WARN("PrismRT: sphere <%s> has invalid radius %g and will be skipped",
                path.GetText(), radius);
        return false;
    }
    const float sphereRadius = static_cast<float>(radius);
    if (!(sphereRadius > 0.0f) || !std::isfinite(sphereRadius)) {
        TF_WARN("PrismRT: sphere <%s> radius is outside renderer range",
                path.GetText());
        return false;
    }
    const SdfPath sphereMaterialPath = _MaterialPath(prim.dataSource, snapshot->bindingPurposes);
    if (!sphereMaterialPath.IsEmpty())
        _RecordMaterialUser(snapshot, sphereMaterialPath, path);
    Material *material = _BaseMaterial(
        sceneIndex, path, prim, materials, snapshot);
    // A batched sphere has no placement of its own: a material that reads
    // object space would see world space there, and shadow catchers are marked
    // per placement.
    ShadowCatcherValues catchers;
    if (attachPlacement && snapshot->sphereBatching && instanceId < 0 &&
        !(material && material->readsObjectSpace()) &&
        !_IsShadowCatcher(sceneIndex, path, instanceChain, &catchers) &&
        _PlacementEligible(sceneIndex, path, prim.dataSource, instanceChain, renderTags)) {
        Float3 center;
        float scale = 1.0f;
        if (_BatchableSphereTransform(world, &center, &scale)) {
            const float worldRadius = sphereRadius * scale;
            if (worldRadius > 0.0f && std::isfinite(worldRadius)) {
                PrimKey const key{path, {}};
                const int primId = _EnsurePrimId(snapshot, key);
                snapshot->pendingSpheres.push_back(
                    {path, primId, center, worldRadius, material});
                return true;
            }
        }
    }
    size_t geometryHash = std::hash<int>{}(
        static_cast<int>(RTC_GEOMETRY_TYPE_SPHERE_POINT));
    geometryHash ^= std::hash<float>{}(sphereRadius) + size_t{0x9e3779b9} +
        (geometryHash << 6) + (geometryHash >> 2);

    Snapshot::Prototype const *shared = nullptr;
    auto& sphereBucket = snapshot->prototypeHashBuckets[geometryHash];
    for (auto const& otherPath : sphereBucket) {
        const auto otherIt = snapshot->prototypes.find(otherPath);
        if (otherIt == snapshot->prototypes.end()) continue;
        const auto& other = otherIt->second;
        Sphere const *otherSphere = dynamic_cast<Sphere *>(other.geometry);
        if (other.geometryHash == geometryHash && otherSphere &&
            otherSphere->r == sphereRadius) {
            shared = &other;
            break;
        }
    }
    std::shared_ptr<PrototypeStorage> storage = shared ? shared->storage : nullptr;
    if (!storage) {
        std::lock_guard lock(snapshot->prototypePool->mutex);
        auto& entries=snapshot->prototypePool->buckets[geometryHash];
        for(auto it=entries.begin();it!=entries.end();) {
            auto candidate=it->lock();
            if(!candidate) { it=entries.erase(it); continue; }
            auto sphere=dynamic_cast<Sphere*>(candidate->geometry.get());
            if(sphere && sphere->r==sphereRadius) { storage=std::move(candidate); break; }
            ++it;
        }
    }
    if (!storage) {
        storage=std::make_shared<PrototypeStorage>();
        // Pooled storage outlives this bank (later banks reuse it), so the
        // sphere keeps no material: each bank's placements bind theirs
        // (binding.fallback below).
        auto sphere=std::make_unique<Sphere>(Float3(0.0f),sphereRadius,nullptr);
        storage->scene=rtcNewScene(snapshot->device);
        prism::SetSceneBvhQuality(storage->scene,snapshot->subdivision.bvhQuality);
        sphere->setupEmbree(*snapshot->scene->device,storage->scene);
        rtcCommitScene(storage->scene);
        storage->geometry=std::move(sphere);
        ++snapshot->prototypeBuildCount;
        std::lock_guard lock(snapshot->prototypePool->mutex);
        snapshot->prototypePool->buckets[geometryHash].push_back(storage);
    }
    RTCScene prototypeScene=storage->scene;
    auto* prototypeSphere=static_cast<Sphere*>(storage->geometry.get());
    if (!shared) snapshot->estimatedGeometryBytes += 4*sizeof(float);
    SceneManager::PlacementMaterialBinding binding;
    binding.fallback = material;
    Snapshot::Prototype prototype{prototypeScene, prototypeSphere, {},
                                  binding, geometryHash, storage};
    snapshot->prototypes.emplace(path, prototype);
    if (std::find(sphereBucket.begin(), sphereBucket.end(), path) == sphereBucket.end()) sphereBucket.push_back(path);
    if (attachPlacement) {
        const unsigned int geomId = _AttachPrototype(
            snapshot, path, prototype, world);
        PrimKey const key{path, instancerPath};
        const int primId = _EnsurePrimId(snapshot, key);
        snapshot->geomToPrimId.emplace(geomId, primId);
        snapshot->geomToCoarseFaces.emplace(geomId, std::vector<int>{});
        snapshot->geomToInstanceId.emplace(geomId, instanceId);
        if (!instanceChain.empty())
            snapshot->geomToInstanceChain.emplace(geomId, instanceChain);
        if (instanceId >= 0) ++snapshot->instanceCount;
        _SetInstanceEnabled(snapshot, geomId, _PlacementEligible(
            sceneIndex, path, prim.dataSource, instanceChain, renderTags));
    }
    if (!shared) {
        snapshot->geometries.emplace_back(storage, prototypeSphere);
    }
    return true;
}

} // namespace prism::hydra::bridge
