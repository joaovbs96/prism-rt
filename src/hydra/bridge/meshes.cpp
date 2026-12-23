// Mesh prims: conversion to prototype storage (subdivision, displacement, shared tangents),
// geometry subsets and their materials, and the parallel preparation ahead of the walk.
#include "hydra/bridge/snapshot.h"
#include "hydra/fallback_material.h"
#include "core/progress.h"
#include "mesh/mesh_conversion.h"
#include "usd/gf_convert.h"

#include "pxr/imaging/hd/geomSubsetSchema.h"
#include "pxr/imaging/hd/instancedBySchema.h"
#include "pxr/imaging/hd/meshSchema.h"
#include "pxr/imaging/hd/primvarSchema.h"
#include "pxr/imaging/hd/subdivisionTagsSchema.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/hd/xformSchema.h"

#include <tbb/parallel_for.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <optional>
#include <span>

namespace prism::hydra::bridge {

using prism::mesh::BudgetSubdivisionLevels;

// The mesh prim as the shared conversion reads it (src/mesh/mesh_conversion.h),
// or nothing when its topology is unreadable.
// `pointsTime`: the shutter offset the points are read at (a deforming
// mesh's motion steps); the rest is the frame time's.
std::optional<MeshSource> _MeshSource(HdContainerDataSourceHandle const &dataSource, bool *motionBlur,
                                      float pointsTime)
{
    HdMeshSchema meshSchema = HdMeshSchema::GetFromParent(dataSource);
    HdMeshTopologySchema topology = meshSchema.GetTopology();
    HdPrimvarsSchema primvars = HdPrimvarsSchema::GetFromParent(dataSource);
    if (!meshSchema || !topology || !primvars) return std::nullopt;

    MeshSource source;
    HdXformSchema const xform = HdXformSchema::GetFromParent(dataSource);
    HdPrimvarSchema const pointsPrimvar =
        primvars.GetPrimvar(HdPrimvarsSchemaTokens->points);
    source.motionBlur = (xform && _IsSampled(xform.GetMatrix())) ||
        (pointsPrimvar && _IsSampled(pointsPrimvar.GetPrimvarValue()));
    // Points captured with motion samples: a refined surface keeps its
    // refinement for its motion steps (MeshConversionInfo::reevaluation).
    source.deforms = pointsPrimvar && _IsSampled(pointsPrimvar.GetPrimvarValue());
    *motionBlur = source.motionBlur;

    if (!_ReadArray(topology.GetFaceVertexCounts(), &source.faceVertexCounts) ||
        !_ReadArray(topology.GetFaceVertexIndices(), &source.faceVertexIndices)) return std::nullopt;
    _ReadArray(topology.GetHoleIndices(), &source.holeIndices);
    source.points = _Primvar(primvars, HdPrimvarsSchemaTokens->points, pointsTime);
    if (pointsTime != 0.0f) source.cutPoints = _Primvar(primvars, HdPrimvarsSchemaTokens->points);
    source.normals = _Primvar(primvars, HdPrimvarsSchemaTokens->normals);
    source.uvs = _Primvar(primvars, TfToken("st"));
    PrimvarData const alternateUvs = _Primvar(primvars, TfToken("uv"));
    source.multipleUvSets = !source.uvs.value.IsEmpty() && !alternateUvs.value.IsEmpty();
    if (source.uvs.value.IsEmpty()) source.uvs = alternateUvs;
    static const std::unordered_set<std::string> geometryPrimvars = {
        "points", "normals", "widths", "velocities", "accelerations", "angularVelocities"};
    for (TfToken const &name : primvars.GetPrimvarNames()) {
        const std::string &text = name.GetString();
        if (geometryPrimvars.count(text) || text.find(':') != std::string::npos) continue;
        source.primvars.emplace_back(name, _Primvar(primvars, name));
    }
    if (auto authored = meshSchema.GetSubdivisionScheme()) {
        TfToken const value = authored->GetTypedValue(0.0f);
        if (!value.IsEmpty()) source.subdivisionScheme = value;
    }
    if (auto o = topology.GetOrientation()) source.orientation = o->GetTypedValue(0.0f);
    if (auto doubleSided = meshSchema.GetDoubleSided()) source.doubleSided = doubleSided->GetTypedValue(0.0f);
    if (HdSubdivisionTagsSchema const tags = meshSchema.GetSubdivisionTags()) {
        _ReadArray(tags.GetCreaseIndices(), &source.creaseIndices);
        _ReadArray(tags.GetCreaseLengths(), &source.creaseLengths);
        _ReadArray(tags.GetCreaseSharpnesses(), &source.creaseSharpnesses);
        _ReadArray(tags.GetCornerIndices(), &source.cornerIndices);
        _ReadArray(tags.GetCornerSharpnesses(), &source.cornerSharpnesses);
        if (auto boundary = tags.GetInterpolateBoundary())
            source.interpolateBoundary = boundary->GetTypedValue(0.0f);
        if (auto rule = tags.GetFaceVaryingLinearInterpolation())
            source.faceVaryingLinearInterpolation = rule->GetTypedValue(0.0f);
        if (auto rule = tags.GetTriangleSubdivisionRule())
            source.triangleSubdivisionRule = rule->GetTypedValue(0.0f);
    }
    return source;
}

// The faces a mesh refines to at each subdivision level (RefinementFaces).
// Reads only the topology.
std::vector<size_t> _RefinementFaces(HdContainerDataSourceHandle const &dataSource,
                                     bool displaced, _SubdivisionSettings const &subdivision,
                                     std::vector<int> const &faceDisplacers)
{
    HdMeshSchema meshSchema = HdMeshSchema::GetFromParent(dataSource);
    HdMeshTopologySchema topology = meshSchema.GetTopology();
    VtIntArray counts;
    if (!meshSchema || !topology || !_ReadArray(topology.GetFaceVertexCounts(), &counts))
        return {};
    TfToken scheme;
    if (auto authored = meshSchema.GetSubdivisionScheme()) scheme = authored->GetTypedValue(0.0f);
    return prism::mesh::RefinementFaces(std::span<const int>(counts.cdata(), counts.size()), scheme.GetString(),
                                        displaced, subdivision, faceDisplacers);
}

// Pure: reads only the prim's data source and touches no Snapshot, pool,
// Embree or material state, so snapshot builds run it on TBB workers. The
// caller emits the warnings recorded in MeshConversionInfo. levelCap, when
// not negative, limits the subdivision level (see BudgetSubdivisionLevels).
MeshConversion _ConvertMesh(HdContainerDataSourceHandle const &dataSource,
                            _SubdivisionSettings const &subdivision,
                            prism::mesh::Displacers const &displacers, int levelCap,
                            float pointsTime, bool tangentIndependent)
{
    bool motionBlur = false;
    std::optional<MeshSource> source = _MeshSource(dataSource, &motionBlur, pointsTime);
    if (!source) {
        MeshConversion result;
        result.info.motionBlur = motionBlur;
        return result;
    }
    return prism::usd::ConvertMesh(*source, subdivision, displacers, levelCap, tangentIndependent);
}

// The first step of _ConvertMesh for a mesh that will be displaced (see
// prism::mesh::PrepareMesh); prism::mesh::FinishMesh completes it once its
// material is known. Pure as _ConvertMesh is.
MeshConversion _PrepareMesh(HdContainerDataSourceHandle const &dataSource,
                            _SubdivisionSettings const &subdivision, int levelCap, bool tangentIndependent)
{
    bool motionBlur = false;
    std::optional<MeshSource> source = _MeshSource(dataSource, &motionBlur, 0.0f);
    if (!source) {
        MeshConversion result;
        result.info.motionBlur = motionBlur;
        return result;
    }
    return prism::usd::PrepareMesh(*source, subdivision, true, levelCap, tangentIndependent);
}

// Whether two mesh sources convert alike: every field the conversion reads,
// compared by value (array contents, not handles).
bool _SameMeshSource(MeshSource const &a, MeshSource const &b)
{
    auto same = [](prism::usd::UsdPrimvarData const &x, prism::usd::UsdPrimvarData const &y) {
        return x.interpolation == y.interpolation && x.colorSpace == y.colorSpace && x.role == y.role &&
            x.value == y.value;
    };
    // What edits change most often first: a miss usually stops at the points.
    if (a.motionBlur != b.motionBlur || a.deforms != b.deforms || a.primvars.size() != b.primvars.size() ||
        !same(a.points, b.points) || !same(a.cutPoints, b.cutPoints) || a.faceVertexCounts != b.faceVertexCounts ||
        a.faceVertexIndices != b.faceVertexIndices || a.holeIndices != b.holeIndices)
        return false;
    for (size_t i = 0; i < a.primvars.size(); ++i)
        if (a.primvars[i].first != b.primvars[i].first || !same(a.primvars[i].second, b.primvars[i].second))
            return false;
    return same(a.normals, b.normals) && same(a.uvs, b.uvs) && a.multipleUvSets == b.multipleUvSets &&
        a.subdivisionScheme == b.subdivisionScheme && a.orientation == b.orientation &&
        a.doubleSided == b.doubleSided && a.creaseIndices == b.creaseIndices &&
        a.creaseLengths == b.creaseLengths && a.cornerIndices == b.cornerIndices &&
        a.creaseSharpnesses == b.creaseSharpnesses && a.cornerSharpnesses == b.cornerSharpnesses &&
        a.interpolateBoundary == b.interpolateBoundary &&
        a.faceVaryingLinearInterpolation == b.faceVaryingLinearInterpolation &&
        a.triangleSubdivisionRule == b.triangleSubdivisionRule;
}

bool _EqualMeshGeometry(Mesh const &mesh, Mesh const *other)
{
    if (!other || mesh.single_sided_all != other->single_sided_all ||
        mesh.vertices.size() != other->vertices.size() ||
        mesh.normals.size() != other->normals.size() ||
        mesh.texcoords.size() != other->texcoords.size() ||
        mesh.tangents != other->tangents ||
        mesh.indices != other->indices) return false;
    auto same3 = [](Float3 const &a, Float3 const &b) {
        return a.x()==b.x() && a.y()==b.y() && a.z()==b.z(); };
    for (size_t i=0;i<mesh.vertices.size();++i)
        if (!same3(mesh.vertices[i], other->vertices[i])) return false;
    for (size_t i=0;i<mesh.normals.size();++i)
        if (!same3(mesh.normals[i], other->normals[i])) return false;
    for (size_t i=0;i<mesh.texcoords.size();++i)
        if (mesh.texcoords[i].u()!=other->texcoords[i].u() ||
            mesh.texcoords[i].v()!=other->texcoords[i].v()) return false;
    return true;
}

std::shared_ptr<PrototypeStorage> _FindPooledStorage(
    PrototypePool &pool, size_t geometryHash, Mesh const &mesh)
{
    std::lock_guard lock(pool.mutex);
    auto& entries = pool.buckets[geometryHash];
    for (auto it=entries.begin();it!=entries.end();) {
        auto candidate=it->lock();
        if (!candidate) { it=entries.erase(it); continue; }
        if (_EqualMeshGeometry(mesh, dynamic_cast<Mesh*>(candidate->geometry.get()))) return candidate;
        ++it;
    }
    return {};
}

// Owns one prototype scene from creation to commit, so distinct prototypes
// can be built concurrently without a lock.
void _BuildPrototypeScene(RTCDevice device, PrototypeStorage &storage,
                          MeshConversion &conversion, prism::BvhQuality quality)
{
    storage.scene = rtcNewScene(device);
    prism::SetSceneBvhQuality(storage.scene, quality);
    conversion.mesh->bvhQuality = quality;
    conversion.mesh->setupEmbree(device, storage.scene);
    rtcCommitScene(storage.scene);
    storage.geometry.reset(conversion.mesh.release());
}

bool _PlacementEligible(HdSceneIndexBaseRefPtr const &index,
    SdfPath const &path, HdContainerDataSourceHandle const &data,
    std::vector<InstanceLevel> const &chain, TfTokenVector const &tags)
{
    if (!_WorldVisible(index, path) || !_PurposeMatches(data, tags)) return false;
    return std::all_of(chain.begin(), chain.end(), [&](InstanceLevel const &level) {
        return _WorldVisible(index, level.instancerPath);
    });
}

bool _AppendMesh(HdSceneIndexBaseRefPtr const &sceneIndex,
                 SdfPath const &path, HdSceneIndexPrim const &prim,
                 MaterialService *materials, Snapshot *snapshot,
                 GfMatrix4d const &world, SdfPath const &instancerPath,
                 int instanceId, std::vector<InstanceLevel> const &instanceChain,
                 TfTokenVector const &renderTags,
                 PreparedMesh const *prepared, bool attachPlacement)
{
    HdMeshSchema meshSchema = HdMeshSchema::GetFromParent(prim.dataSource);
    HdMeshTopologySchema topology = meshSchema.GetTopology();
    HdPrimvarsSchema primvars = HdPrimvarsSchema::GetFromParent(prim.dataSource);
    if (!meshSchema || !topology || !primvars) return false;

    if (instanceId >= 0) {
        auto const cached = snapshot->prototypes.find(path);
        if (cached != snapshot->prototypes.end()) {
            const unsigned int geomId = _AttachPrototype(
                snapshot, path, cached->second, world);
            PrimKey const primKey{path, instancerPath};
            const int primId = _EnsurePrimId(snapshot, primKey);
            snapshot->geomToPrimId.emplace(geomId, primId);
            snapshot->geomToCoarseFaces.emplace(
                geomId, cached->second.coarseFaces);
            snapshot->geomToInstanceId.emplace(geomId, instanceId);
            if (!instanceChain.empty())
                snapshot->geomToInstanceChain.emplace(geomId, instanceChain);
            _SetInstanceEnabled(snapshot, geomId, _PlacementEligible(
                sceneIndex, path, prim.dataSource, instanceChain, renderTags));
            ++snapshot->instanceCount;
            return true;
        }
    }

    PreparedMesh inlineMesh;
    if (!prepared) {
        // Prototype refreshes touch a few prims, so they convert inline.
        const auto conversionStart = std::chrono::steady_clock::now();
        // prism:geometry:sharedTangents auto: the decision of the mesh's group for the scene as it is now
        // (_UpdateTangentDecisions ran before the edit's conversions).
        if (snapshot->subdivision.sharedTangents == prism::SharedTangents::Auto &&
            !snapshot->tangentMeshes.contains(path))
            _UpdateTangentDecisions(sceneIndex, snapshot, {path}, true);
        auto const tangentState = snapshot->tangentMeshes.find(path);
        const bool tangentFree = tangentState != snapshot->tangentMeshes.end() && tangentState->second.wanted;
        inlineMesh.displacers = _Displacers(sceneIndex, path, prim.dataSource, materials, snapshot);
        MeshDisplacers const &displacers = inlineMesh.displacers;
        PrototypePool &pool = *snapshot->prototypePool;
        // The other bank's conversion of this mesh as it is now (see
        // PrototypePool::editConversions). Displaced meshes depend on their
        // material and moving ones on more than the frame's points: they
        // always convert.
        std::optional<MeshSource> source;
        if (displacers.empty()) {
            bool motionBlur = false;
            source = _MeshSource(prim.dataSource, &motionBlur);
            if (source && (source->motionBlur || source->deforms)) source.reset();
        }
        if (source) {
            std::lock_guard lock(pool.mutex);
            auto const entry = pool.editConversions.find(path);
            if (entry != pool.editConversions.end() && entry->second.subdivision == snapshot->subdivision &&
                entry->second.tangentIndependent == tangentFree && _SameMeshSource(entry->second.source, *source)) {
                inlineMesh.storage = entry->second.storage.lock();
                if (inlineMesh.storage) inlineMesh.info = entry->second.info;
            }
        }
        if (inlineMesh.storage) {
            pool.editConversionReuses.fetch_add(1, std::memory_order_relaxed);
            if (tangentState != snapshot->tangentMeshes.end()) tangentState->second.applied = tangentFree;
        }
        MeshConversion conversion;
        if (!inlineMesh.storage) {
            conversion = _ConvertMesh(prim.dataSource, snapshot->subdivision, displacers, -1, 0.0f, tangentFree);
            if (tangentState != snapshot->tangentMeshes.end()) tangentState->second.applied = tangentFree;
            snapshot->meshConversionSeconds += std::chrono::duration<double>(
                std::chrono::steady_clock::now() - conversionStart).count();
            inlineMesh.info = conversion.info;
        }
        if (conversion.mesh) {
            inlineMesh.storage = _FindPooledStorage(
                *snapshot->prototypePool, conversion.info.geometryHash,
                *conversion.mesh);
            if (!inlineMesh.storage) {
                const auto prototypeCommitStart = std::chrono::steady_clock::now();
                inlineMesh.storage = std::make_shared<PrototypeStorage>();
                _BuildPrototypeScene(snapshot->device, *inlineMesh.storage,
                                     conversion, snapshot->subdivision.bvhQuality);
                inlineMesh.builtStorage = true;
                snapshot->embreeGeometryCommitSeconds += std::chrono::duration<double>(
                    std::chrono::steady_clock::now() - prototypeCommitStart).count();
                std::lock_guard lock(snapshot->prototypePool->mutex);
                snapshot->prototypePool->buckets[conversion.info.geometryHash]
                    .push_back(inlineMesh.storage);
            }
            if (source) {
                std::lock_guard lock(pool.mutex);
                std::erase_if(pool.editConversions, [](auto const &entry) { return entry.second.storage.expired(); });
                pool.editConversions[path] = {std::move(*source), snapshot->subdivision, tangentFree,
                                              inlineMesh.storage, inlineMesh.info};
            }
        }
        prepared = &inlineMesh;
    }
    MeshConversionInfo const &info = prepared->info;

    if (info.missingPoints || info.unsupportedPoints) {
        bool shouldWarn = false;
        {
            std::lock_guard lock(snapshot->prototypePool->mutex);
            shouldWarn = snapshot->prototypePool->warnedPointPaths.insert(path).second;
        }
        if (shouldWarn) {
            TF_WARN("PrismRT: mesh <%s> skipped because points are %s",
                path.GetText(), info.missingPoints ? "missing" : "an unsupported type");
        }
        return false;
    }
    if (!info.topologyRead) return false;
    if (info.multipleUvSets &&
        snapshot->warnedFeatures.insert("multipleUvSets").second) {
        TF_WARN("PrismRT: multiple UV sets are not supported; using primvar 'st'");
    }
    if (info.subdivisionControlHull &&
        snapshot->warnedFeatures.insert("subdivisionControlHull").second)
        TF_WARN("PrismRT: some subdivision surfaces are rendered as control hulls "
                "(PRISM_SUBDIVISION_LEVEL 0, over PRISM_SUBDIVISION_MAX_FACES, or invalid topology; "
                "first seen at <%s>)", path.GetText());
    // A prim's topology warnings once per render delegate, not at each sync
    // that converts it again or reuses its cached conversion.
    if (info.invalidSubdivisionTopology || info.malformedFaceCount || info.degenerateFaceCount) {
        bool shouldWarn = false;
        {
            std::lock_guard lock(snapshot->prototypePool->mutex);
            shouldWarn = snapshot->prototypePool->warnedTopologyPaths.insert(path).second;
        }
        if (shouldWarn) {
            if (info.invalidSubdivisionTopology)
                TF_WARN("%s", prism::mesh::InvalidSubdivisionTopologyWarning(path.GetString()).c_str());
            if (info.malformedFaceCount)
                TF_WARN("%s", prism::mesh::MalformedFacesWarning(path.GetString(), info.malformedFaceCount).c_str());
            if (info.degenerateFaceCount)
                TF_WARN("PrismRT: mesh <%s> skipped %zu degenerate or non-triangulable faces",
                        path.GetText(), info.degenerateFaceCount);
        }
    }
    if (!prepared->storage) return false;

    // displayColor / displayOpacity of any interpolation: constant values
    // become the material's; others are mesh primvars (_ExtraPrimvars) the
    // material reads at each hit, their first value standing in where the
    // mesh could not keep them (an unexpected size).
    Material *material = _DisplayMaterial(primvars, path, snapshot);
    const SdfPath materialPath = _MaterialPath(prim.dataSource, snapshot->bindingPurposes);
    if (!materialPath.IsEmpty())
        _RecordMaterialUser(snapshot, materialPath, path);
    const bool backFaces = _ShadesBackFaces(prim.dataSource);
    if (std::shared_ptr<Material> resolved = _ResolveMaterial(
            sceneIndex, materialPath, materials, snapshot, backFaces))
        material = resolved.get();

    // Hydra 2 represents authored material subsets as geomSubset children of
    // the mesh. Bindings index the Embree triangle id, so expand each coarse
    // face assignment to every triangle emitted by triangulation. Faces
    // outside an authored subset retain the mesh's base material.
    std::unordered_map<int, Material *> faceMaterials;
    for (auto const &[subsetMaterialPath, faces] : _MaterialFaceSets(sceneIndex, path, snapshot->bindingPurposes)) {
        if (!materials && !snapshot->materialsSeeded) continue;
        _RecordMaterialUser(snapshot, subsetMaterialPath, path);
        std::shared_ptr<Material> resolved = _ResolveMaterial(
            sceneIndex, subsetMaterialPath, materials, snapshot, backFaces);
        if (!resolved) continue;
        Material *const subsetMaterial = resolved.get();
        for (int const face : std::as_const(faces)) {
            if (face >= 0 && static_cast<size_t>(face) < info.faceCount)
                faceMaterials[face] = subsetMaterial;
        }
    }
    SceneManager::PlacementMaterialBinding placementBinding;
    placementBinding.fallback = material;
    // Storage may be shared with other snapshots, so materials live only in
    // this placement binding, never on the mesh.
    // Triangles outside the subsets keep the fallback (a null entry).
    if (!faceMaterials.empty()) {
        std::vector<Material *> table(info.coarseFaces.size(), nullptr);
        for (size_t triangle = 0; triangle < info.coarseFaces.size(); ++triangle) {
            auto const found = faceMaterials.find(info.coarseFaces[triangle]);
            if (found != faceMaterials.end()) table[triangle] = found->second;
        }
        placementBinding.triangles = TriangleMaterials(std::move(table));
    }

    std::shared_ptr<PrototypeStorage> storage = prepared->storage;
    Snapshot::Prototype const *shared = nullptr;
    auto& bucket = snapshot->prototypeHashBuckets[info.geometryHash];
    for (auto const& candidatePath : bucket) {
        const auto found = snapshot->prototypes.find(candidatePath);
        if (found != snapshot->prototypes.end() &&
            found->second.geometryHash == info.geometryHash &&
            (found->second.storage == storage || _EqualMeshGeometry(
                *static_cast<Mesh *>(storage->geometry.get()),
                dynamic_cast<Mesh *>(found->second.geometry)))) {
            shared = &found->second;
            break;
        }
    }
    if (shared) storage = shared->storage;
    RTCScene prototypeScene = storage->scene;
    Mesh* prototypeMesh = static_cast<Mesh*>(storage->geometry.get());
    Snapshot::Prototype prototype{prototypeScene, prototypeMesh, info.coarseFaces,
                                  placementBinding, info.geometryHash, storage, prepared->displacers};
    if (!prototype.displacers.empty())
        prototype.displacementDigest = _DisplacementDigest(sceneIndex, path, prim.dataSource,
                                                           snapshot->bindingPurposes, &snapshot->displacementDigests);
    snapshot->prototypes.emplace(path, prototype);
    if (std::find(bucket.begin(), bucket.end(), path) == bucket.end()) bucket.push_back(path);
    if (attachPlacement) {
        const unsigned int geomId = _AttachPrototype(snapshot, path, prototype, world);
        PrimKey const primKey{path, instancerPath};
        const int primId = _EnsurePrimId(snapshot, primKey);
        snapshot->geomToPrimId.emplace(geomId, primId);
        snapshot->geomToCoarseFaces.emplace(geomId, prototype.coarseFaces);
        snapshot->geomToInstanceId.emplace(geomId, instanceId);
        if (!instanceChain.empty())
            snapshot->geomToInstanceChain.emplace(geomId, instanceChain);
        if (instanceId >= 0) ++snapshot->instanceCount;
        _SetInstanceEnabled(snapshot, geomId, _PlacementEligible(
            sceneIndex, path, prim.dataSource, instanceChain, renderTags));
    }
    if (!shared) {
        snapshot->estimatedGeometryBytes +=
            prototypeMesh->vertices.size() * sizeof(Float3) +
            prototypeMesh->normals.size() * sizeof(Float3) +
            prototypeMesh->texcoords.size() * sizeof(Float2) +
            prototypeMesh->indices.size() * sizeof(unsigned int) +
            prototypeMesh->tangents.size() * sizeof(float);
        if (prepared->builtStorage) ++snapshot->prototypeBuildCount;
        snapshot->geometries.emplace_back(storage, prototypeMesh);
    }
    return true;
}

// displayColor / displayOpacity of any interpolation: constant values become
// the material's; others are primvars the material reads at each hit, their
// first value standing in where the geometry could not keep them.
Material *_DisplayMaterial(HdPrimvarsSchema const &primvars, SdfPath const &path, Snapshot *snapshot)
{
    Material *material = snapshot->fallbackMaterial.get();
    PrimvarData opacityPv = _Primvar(primvars, TfToken("displayOpacity"));
    float opacity = 1.0f;
    bool primvarOpacity = false;
    if (opacityPv.value.IsHolding<VtFloatArray>()) {
        auto const &values = opacityPv.value.UncheckedGet<VtFloatArray>();
        if (!values.empty()) {
            opacity = values.front();
            primvarOpacity = opacityPv.interpolation != HdPrimvarSchemaTokens->constant;
        }
    }
    PrimvarData displayColor = _Primvar(primvars, TfToken("displayColor"));
    if (displayColor.value.IsHolding<VtVec3fArray>()) {
        VtVec3fArray const &colors =
            displayColor.value.UncheckedGet<VtVec3fArray>();
        if (!colors.empty()) {
            auto const existing = snapshot->displayMaterialsByPath.find(path);
            if (existing != snapshot->displayMaterialsByPath.end()) {
                material = existing->second;
            } else {
                GfVec3f const &value = colors.front();
                const prism::hydra::DisplayColorConversion conversion(snapshot->scene->colorManagement.get(),
                    displayColor.colorSpace.GetString(), snapshot->untaggedColors);
                const bool varying = displayColor.interpolation != HdPrimvarSchemaTokens->constant;
                auto texture = std::make_unique<ColorTexture>(conversion(Color3(value[0], value[1], value[2])));
                auto displayMaterial = std::make_unique<FallbackMaterial>(texture.get(), opacity, varying,
                    primvarOpacity, varying ? conversion.matrix() : prism::color::kIdentity);
                material = displayMaterial.get();
                snapshot->displayColorTextures.push_back(std::move(texture));
                snapshot->displayColorMaterials.push_back(std::move(displayMaterial));
                snapshot->displayMaterialsByPath.emplace(path, material);
            }
        }
    }
    if (material == snapshot->fallbackMaterial.get() &&
        (primvarOpacity || NormalizeFallbackOpacity(opacity) < 1.0f)) {
        auto const existing = snapshot->displayMaterialsByPath.find(path);
        if (existing != snapshot->displayMaterialsByPath.end()) {
            material = existing->second;
        } else {
            auto displayMaterial = std::make_unique<FallbackMaterial>(
                snapshot->fallbackTexture.get(), opacity, false, primvarOpacity);
            material = displayMaterial.get();
            snapshot->displayColorMaterials.push_back(std::move(displayMaterial));
            snapshot->displayMaterialsByPath.emplace(path, material);
        }
    }
    return material;
}

Material *_BaseMaterial(HdSceneIndexBaseRefPtr const &sceneIndex,
                        SdfPath const &path,
                        HdSceneIndexPrim const &prim,
                        MaterialService *materials, Snapshot *snapshot)
{
    Material *material = snapshot->fallbackMaterial.get();
    HdPrimvarsSchema primvars =
        HdPrimvarsSchema::GetFromParent(prim.dataSource);
    PrimvarData opacityPv = _Primvar(primvars, TfToken("displayOpacity"));
    float opacity = 1.0f;
    if (opacityPv.interpolation == HdPrimvarSchemaTokens->constant &&
        opacityPv.value.IsHolding<VtFloatArray>()) {
        auto const &values = opacityPv.value.UncheckedGet<VtFloatArray>();
        if (!values.empty()) opacity = values.front();
    }
    PrimvarData displayColor = _Primvar(primvars, TfToken("displayColor"));
    if (displayColor.value.IsHolding<VtVec3fArray>()) {
        VtVec3fArray const &colors =
            displayColor.value.UncheckedGet<VtVec3fArray>();
        if (!colors.empty()) {
            auto const existing = snapshot->displayMaterialsByPath.find(path);
            if (existing != snapshot->displayMaterialsByPath.end()) {
                material = existing->second;
            } else {
                GfVec3f const &value = colors.front();
                const prism::hydra::DisplayColorConversion conversion(snapshot->scene->colorManagement.get(),
                    displayColor.colorSpace.GetString(), snapshot->untaggedColors);
                auto texture = std::make_unique<ColorTexture>(conversion(Color3(value[0], value[1], value[2])));
                auto displayMaterial = std::make_unique<FallbackMaterial>(texture.get(), opacity);
                material = displayMaterial.get();
                snapshot->displayColorTextures.push_back(std::move(texture));
                snapshot->displayColorMaterials.push_back(
                    std::move(displayMaterial));
                snapshot->displayMaterialsByPath.emplace(path, material);
            }
        }
    }
    if (material == snapshot->fallbackMaterial.get() &&
        NormalizeFallbackOpacity(opacity) < 1.0f) {
        auto const existing = snapshot->displayMaterialsByPath.find(path);
        if (existing != snapshot->displayMaterialsByPath.end()) {
            material = existing->second;
        } else {
            auto displayMaterial = std::make_unique<FallbackMaterial>(
                snapshot->fallbackTexture.get(), opacity);
            material = displayMaterial.get();
            snapshot->displayColorMaterials.push_back(std::move(displayMaterial));
            snapshot->displayMaterialsByPath.emplace(path, material);
        }
    }
    if (std::shared_ptr<Material> resolved = _ResolveMaterial(
            sceneIndex, _MaterialPath(prim.dataSource, snapshot->bindingPurposes), materials, snapshot))
        material = resolved.get();
    return material;
}

bool _HasEligiblePlacement(HdSceneIndexBaseRefPtr const &scene,
    SdfPath const &path, HdSceneIndexPrim const &prim, TfTokenVector const &tags)
{
    if (!_PlacementEligible(scene, path, prim.dataSource, {}, tags)) return false;
    if (!HdInstancedBySchema::GetFromParent(prim.dataSource)) return true;
    auto const placements = _InstancePlacements(scene, path, prim.dataSource);
    return std::any_of(placements.begin(), placements.end(), [&](auto const &placement) {
        return _PlacementEligible(scene, path, prim.dataSource, placement.chain, tags);
    });
}

void _CollectMeshes(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path,
                    TfTokenVector const &renderTags,
                    std::function<bool()> const &cancelled,
                    MeshPreparation *preparation,
                    std::vector<std::pair<SdfPath, HdContainerDataSourceHandle>>
                        *candidates, Snapshot *snapshot,
                    std::vector<std::pair<SdfPath, HdContainerDataSourceHandle>>
                        *evictedMeshes)
{
    if (cancelled && cancelled()) return;
    HdSceneIndexPrim const prim = scene->GetPrim(path);
    if (prim.primType == HdPrimTypeTokens->mesh) {
        if (snapshot->evictedPrototypes.contains(path) &&
            !_HasEligiblePlacement(scene, path, prim, renderTags)) {
            // Not converted, but still a member of its group for
            // prism:geometry:sharedTangents auto (see _PrepareMeshes).
            HdMeshSchema const evictedSchema = HdMeshSchema::GetFromParent(prim.dataSource);
            if (evictedSchema && evictedSchema.GetTopology() &&
                HdPrimvarsSchema::GetFromParent(prim.dataSource))
                evictedMeshes->emplace_back(path, prim.dataSource);
            for (SdfPath const &child : scene->GetChildPrimPaths(path))
                _CollectMeshes(scene, child, renderTags, cancelled, preparation,
                               candidates, snapshot, evictedMeshes);
            return;
        }
        // Preparation owns supported prototypes even without enabled placements.
        if (HdInstancedBySchema::GetFromParent(prim.dataSource))
            preparation->placements.emplace(path,
                _InstancePlacements(scene, path, prim.dataSource));
        HdMeshSchema const meshSchema =
            HdMeshSchema::GetFromParent(prim.dataSource);
        if (meshSchema && meshSchema.GetTopology() &&
            HdPrimvarsSchema::GetFromParent(prim.dataSource))
            candidates->emplace_back(path, prim.dataSource);
    }
    for (SdfPath const &child : scene->GetChildPrimPaths(path))
        _CollectMeshes(scene, child, renderTags, cancelled, preparation,
                       candidates, snapshot, evictedMeshes);
}

// Whether a material bound to a mesh or its subsets can displace it: only a network with
// a connected displacement terminal can. Reads the networks, compiles nothing.
bool _MaterialMayDisplace(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path,
                          HdContainerDataSourceHandle const &ds, TfTokenVector const &purposes)
{
    auto mayDisplace = [&](SdfPath const &materialPath) {
        return !materialPath.IsEmpty() && MaterialService::MayDisplace(scene->GetPrim(materialPath).dataSource);
    };
    if (mayDisplace(_MaterialPath(ds, purposes))) return true;
    for (MaterialFaceSet const &set : _MaterialFaceSets(scene, path, purposes))
        if (mayDisplace(set.material)) return true;
    return false;
}

// prism:geometry:sharedTangents auto: whether every material bound to a mesh (its own
// and its geometry subsets') is free of the tangent frame. Reads the
// networks only (MaterialService::TangentFrameFree), so it does not wait for
// the compile. Unbound faces use the display-colour material, which never
// reads the frame; a bound material that cannot be read counts as reading it.
bool _MeshTangentFree(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path,
                      HdContainerDataSourceHandle const &ds, TfTokenVector const &purposes,
                      std::unordered_map<SdfPath, bool, SdfPath::Hash> &memo)
{
    auto materialFree = [&](SdfPath const &materialPath) {
        if (materialPath.IsEmpty()) return true;
        auto [found, added] = memo.emplace(materialPath, false);
        if (added)
            found->second = MaterialService::TangentFrameFree(scene->GetPrim(materialPath).dataSource, materialPath);
        return found->second;
    };
    if (!materialFree(_MaterialPath(ds, purposes))) return false;
    for (SdfPath const &childPath : scene->GetChildPrimPaths(path)) {
        HdSceneIndexPrim const child = scene->GetPrim(childPath);
        if (!HdGeomSubsetSchema::GetFromParent(child.dataSource)) continue;
        if (!materialFree(_MaterialPath(child.dataSource, purposes))) return false;
    }
    return true;
}

// A hash of a mesh's points and topology (face counts, indices): prims that the
// unmerged conversion shares a prototype between have equal keys, so
// prism:geometry:sharedTangents auto can decide for all of them together. Coarser than
// that sharing on purpose (uvs, normals and primvars are left out): a coarser
// group can only merge less. 0 when the source cannot be read.
uint64_t _MeshGeometryKey(HdContainerDataSourceHandle const &ds)
{
    bool motionBlur = false;
    std::optional<MeshSource> source = _MeshSource(ds, &motionBlur);
    if (!source) return 0;
    uint64_t hash = 1469598103934665603ull;
    auto mix = [&hash](void const *data, size_t bytes) {
        auto const *p = static_cast<unsigned char const *>(data);
        size_t i = 0;
        for (; i + 8 <= bytes; i += 8) {
            uint64_t word;
            std::memcpy(&word, p + i, 8);
            hash = (hash ^ word) * 1099511628211ull;
            hash ^= hash >> 29;
        }
        for (; i < bytes; ++i) hash = (hash ^ p[i]) * 1099511628211ull;
        hash ^= bytes;
    };
    mix(source->faceVertexCounts.cdata(), source->faceVertexCounts.size() * sizeof(int));
    mix(source->faceVertexIndices.cdata(), source->faceVertexIndices.size() * sizeof(int));
    const prism::mesh::PrimvarView points = prism::usd::View(source->points);
    if (points.data)
        mix(points.data, points.size * size_t(points.components) *
                             (points.type == prism::mesh::PrimvarView::Type::Double ? sizeof(double) : sizeof(float)));
    return hash ? hash : 1;
}

// Prims with the same points and topology that the unmerged conversion would share one
// prototype between must decide alike, or auto would split a shared prototype in two: a
// mesh merges only if every prim with its geometry is free. `free` holds each prim's own
// answer on entry and its decision on exit; keys are _MeshGeometryKey's.
void _ApplyGeometryGroups(std::vector<uint8_t> &free, std::vector<uint64_t> const &keys)
{
    std::unordered_set<uint64_t> blocked;
    for (size_t i = 0; i < free.size(); ++i)
        if (!free[i]) blocked.insert(keys[i]);
    for (size_t i = 0; i < free.size(); ++i)
        if (free[i] && blocked.count(keys[i])) free[i] = 0;
}

// prism:geometry:sharedTangents auto after an edit: derives again the decisions a full build would
// make for the scene as it is now, from the prims in `dirty` (all the prims when `all`):
// their materials, and their geometry key when `geometryChanged`, are read again, and the
// group rule of _PrepareMeshes is applied over every mesh prim. Returns the prims with a
// prototype whose conversion no longer matches its decision (members of a group that the
// edit flipped, besides the edited prims themselves); the caller converts them again.
// Prims that are no longer meshes leave the table.
std::vector<SdfPath> _UpdateTangentDecisions(HdSceneIndexBaseRefPtr const &index, Snapshot *snapshot,
    std::unordered_set<SdfPath, SdfPath::Hash> const &dirty, bool geometryChanged, bool all)
{
    std::vector<SdfPath> flips;
    if (!snapshot || snapshot->subdivision.sharedTangents != prism::SharedTangents::Auto) return flips;
    auto &table = snapshot->tangentMeshes;
    std::vector<SdfPath> targets;
    if (all) for (auto const &[path, state] : table) targets.push_back(path);
    else targets.assign(dirty.begin(), dirty.end());
    std::unordered_map<SdfPath, bool, SdfPath::Hash> memo;
    for (SdfPath const &path : targets) {
        HdSceneIndexPrim const prim = index->GetPrim(path);
        HdMeshSchema const meshSchema = HdMeshSchema::GetFromParent(prim.dataSource);
        if (prim.primType != HdPrimTypeTokens->mesh || !meshSchema || !meshSchema.GetTopology() ||
            !HdPrimvarsSchema::GetFromParent(prim.dataSource)) {
            table.erase(path);
            continue;
        }
        auto [found, added] = table.try_emplace(path);
        found->second.free = _MeshTangentFree(index, path, prim.dataSource, snapshot->bindingPurposes, memo);
        if (added || geometryChanged) found->second.keyKnown = false;
    }
    std::vector<std::pair<SdfPath const, Snapshot::TangentMesh> *> entries;
    entries.reserve(table.size());
    std::vector<uint8_t> free;
    for (auto &entry : table) {
        entries.push_back(&entry);
        free.push_back(entry.second.free);
    }
    size_t freeCount = 0;
    for (uint8_t f : free) freeCount += f;
    if (freeCount > 0 && freeCount < free.size()) {
        std::vector<size_t> missing;
        std::vector<HdContainerDataSourceHandle> sources;
        for (size_t i = 0; i < entries.size(); ++i)
            if (!entries[i]->second.keyKnown) {
                missing.push_back(i);
                sources.push_back(index->GetPrim(entries[i]->first).dataSource);
            }
        tbb::parallel_for(size_t(0), missing.size(), [&](size_t k) {
            entries[missing[k]]->second.key = _MeshGeometryKey(sources[k]);
        });
        for (size_t i : missing) entries[i]->second.keyKnown = true;
        std::vector<uint64_t> keys(entries.size());
        for (size_t i = 0; i < entries.size(); ++i) keys[i] = entries[i]->second.key;
        _ApplyGeometryGroups(free, keys);
    }
    snapshot->tangentCheckedMeshes = int64_t(entries.size());
    snapshot->tangentFreeMeshes = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        Snapshot::TangentMesh &state = entries[i]->second;
        state.wanted = free[i] != 0;
        snapshot->tangentFreeMeshes += state.wanted;
        if (state.wanted != state.applied && snapshot->prototypes.contains(entries[i]->first))
            flips.push_back(entries[i]->first);
    }
    std::sort(flips.begin(), flips.end());
    return flips;
}

// Conversion and Embree prototype builds are independent per prim, so they
// run on TBB workers. Sharing is resolved serially in traversal order, which
// keeps storage choice, prim ids and statistics identical to a serial walk.
//
// With awaitMaterials, the batch's materials are still being prepared: when
// no mesh's material can displace, meshes convert meanwhile, and the
// displacers resolved afterwards must confirm that none displaces (otherwise
// the speculative work is discarded and the meshes convert again). It
// returns false when the build was cancelled.
MeshPreparation _PrepareMeshes(HdSceneIndexBaseRefPtr const &scene,
                               MaterialService *materials,
                               Snapshot *snapshot,
                               TfTokenVector const &renderTags,
                               std::function<bool()> const &cancelled,
                               std::function<bool()> const &awaitMaterials)
{
    MeshPreparation preparation;
    std::vector<std::pair<SdfPath, HdContainerDataSourceHandle>> candidates, evictedMeshes;
    _CollectMeshes(scene, SdfPath::AbsoluteRootPath(), renderTags, cancelled,
                   &preparation, &candidates, snapshot, &evictedMeshes);
    if (cancelled && cancelled()) return preparation;

    // Meshes whose material may displace wait for the materials; the others
    // convert meanwhile, against a refinement budget planned with those
    // displacing. Resolving the materials afterwards must reproduce that plan
    // for every converted mesh, or the meshes convert again.
    std::vector<uint8_t> deferred(candidates.size(), 0);
    bool speculative = bool(awaitMaterials);
    if (speculative) {
        size_t count = 0;
        for (size_t i = 0; i < candidates.size(); ++i)
            count += deferred[i] = _MaterialMayDisplace(scene, candidates[i].first, candidates[i].second,
                                                        snapshot->bindingPurposes);
        speculative = count < candidates.size();
        if (!speculative) std::fill(deferred.begin(), deferred.end(), 0);
    }
    if (awaitMaterials && !speculative && !awaitMaterials()) return preparation;

    PrototypePool &pool = *snapshot->prototypePool;
    // prism:geometry:sharedTangents auto: meshes whose materials are all free of the
    // tangent frame merge their corners. Read from the networks, so it is
    // known while the materials compile.
    std::vector<uint8_t> tangentFree(candidates.size(), 0);
    if (snapshot->subdivision.sharedTangents == prism::SharedTangents::Auto) {
        // The meshes evicted by the hidden-geometry budget are not converted here, but they
        // take part in the decisions (after the converted ones), so that this build and a
        // full load of the scene decide alike, and the decision a restore needs is known.
        std::vector<std::pair<SdfPath, HdContainerDataSourceHandle>> const &evicted = evictedMeshes;
        const size_t total = candidates.size() + evicted.size();
        auto member = [&](size_t i) -> std::pair<SdfPath, HdContainerDataSourceHandle> const & {
            return i < candidates.size() ? candidates[i] : evicted[i - candidates.size()];
        };
        std::unordered_map<SdfPath, bool, SdfPath::Hash> memo;
        std::vector<uint8_t> memberFree(total, 0);
        for (size_t i = 0; i < total; ++i)
            memberFree[i] = _MeshTangentFree(scene, member(i).first, member(i).second,
                                             snapshot->bindingPurposes, memo);
        // Geometry groups decide together (see _ApplyGeometryGroups).
        const std::vector<uint8_t> ownAnswer = memberFree;
        size_t freeCount = 0;
        for (uint8_t free : memberFree) freeCount += free;
        std::vector<uint64_t> keys(total, 0);
        const bool grouped = freeCount > 0 && freeCount < total;
        if (grouped) {
            tbb::parallel_for(size_t(0), total, [&](size_t i) {
                if (cancelled && cancelled()) return;
                keys[i] = _MeshGeometryKey(member(i).second);
            });
            _ApplyGeometryGroups(memberFree, keys);
        }
        for (uint8_t free : memberFree) snapshot->tangentFreeMeshes += free;
        snapshot->tangentCheckedMeshes += total;
        std::copy_n(memberFree.begin(), candidates.size(), tangentFree.begin());
        // What edits need to decide again the way this build did.
        snapshot->tangentMeshes.clear();
        for (size_t i = 0; i < total; ++i) {
            Snapshot::TangentMesh &state = snapshot->tangentMeshes[member(i).first];
            state.free = ownAnswer[i] != 0;
            state.wanted = state.applied = memberFree[i] != 0;
            state.key = keys[i];
            state.keyKnown = grouped;
        }
    }
    // Displacing materials, resolved before the parallel conversion.
    std::vector<MeshDisplacers> displacers(candidates.size());
    for (size_t i = 0; !speculative && i < candidates.size(); ++i)
        displacers[i] = _Displacers(scene, candidates[i].first, candidates[i].second, materials, snapshot);
    uint64_t build = 0;
    // Prototypes converted earlier with the same material are reused.
    auto lookUp = [&](size_t i) {
        auto const entry = pool.conversions.find(candidates[i].second.get());
        std::shared_ptr<PrototypeStorage> storage =
            entry != pool.conversions.end() && entry->second.displacers == displacers[i] &&
                entry->second.tangentIndependent == bool(tangentFree[i])
                ? entry->second.storage.lock() : nullptr;
        if (!storage) return false;
        entry->second.lastBuild = build;
        preparation.meshes[candidates[i].first] =
            {entry->second.info, std::move(storage), false};
        return true;
    };
    std::vector<size_t> misses;
    // Meshes waiting for their materials that no pooled conversion can stand
    // in for: everything of their conversion but the displacement is done
    // meanwhile (prism::mesh::PrepareMesh). Not of those with subsets: which
    // of their faces are displaced is known with the materials.
    std::vector<size_t> preparing;
    {
        std::lock_guard lock(pool.mutex);
        build = ++pool.conversionBuilds;
        for (size_t i = 0; i < candidates.size(); ++i) {
            if (!deferred[i]) {
                if (!lookUp(i)) misses.push_back(i);
                continue;
            }
            auto const entry = pool.conversions.find(candidates[i].second.get());
            if ((entry == pool.conversions.end() || entry->second.storage.expired()) &&
                _MaterialFaceSets(scene, candidates[i].first, snapshot->bindingPurposes).empty())
                preparing.push_back(i);
        }
    }

    // Refinement budget over every prototype of the build. Cache hits keep
    // the level they were converted at.
    std::vector<std::vector<size_t>> refinementFaces(candidates.size());
    std::vector<bool> fixedLevel(candidates.size(), true);
    for (size_t const i : misses) fixedLevel[i] = false;
    for (size_t i = 0; i < candidates.size(); ++i) if (deferred[i]) fixedLevel[i] = false;
    auto refine = [&](size_t i) {
        refinementFaces[i] = _RefinementFaces(candidates[i].second, (deferred[i] && speculative) ||
            !displacers[i].empty(), snapshot->subdivision, displacers[i].faces);
        if (fixedLevel[i]) {
            auto const found = preparation.meshes.find(candidates[i].first);
            const size_t level = found != preparation.meshes.end()
                ? size_t(std::max(0, found->second.info.subdivisionLevel)) : 0;
            if (refinementFaces[i].size() > level + 1) refinementFaces[i].resize(level + 1);
        }
    };
    tbb::parallel_for(size_t(0), candidates.size(), [&](size_t i) {
        if (cancelled && cancelled()) return;
        refine(i);
    });
    if (cancelled && cancelled()) return preparation;
    size_t requestedFaces = 0, plannedFaces = 0;
    std::vector<int> levelCaps = BudgetSubdivisionLevels(refinementFaces, fixedLevel,
        snapshot->subdivision.budgetFaces, &plannedFaces, &requestedFaces);

    std::vector<MeshConversion> conversions(misses.size());
    // The meshes prepared meanwhile (by candidate; levelCaps is what they
    // were prepared with, as plannedCaps once the budget is replanned).
    std::vector<MeshConversion> prepared(candidates.size());
    std::vector<uint8_t> isPrepared(candidates.size(), 0);
    std::vector<int> plannedCaps;
    // The job thread's model (the delegate binds it), also for the workers.
    prism::Progress *const progressModel = prism::Progress::Current();
    // Converts `indices` into `out`; `prepare` meshes are prepared in the same
    // parallel loop, first (they are the large ones).
    auto convert = [&](std::vector<size_t> const &indices, std::vector<MeshConversion> &out,
                       std::vector<size_t> const &prepare = {}) {
        if (progressModel) progressModel->AddTotal(prism::Phase::Loading, indices.size());
        const auto conversionStart = std::chrono::steady_clock::now();
        tbb::parallel_for(size_t(0), prepare.size() + indices.size(), [&](size_t k) {
            if (cancelled && cancelled()) return;
            if (k < prepare.size()) {
                const size_t i = prepare[k];
                prepared[i] = _PrepareMesh(candidates[i].second, snapshot->subdivision, levelCaps[i],
                                           tangentFree[i] != 0);
                isPrepared[i] = 1;
                return;
            }
            const size_t i = k - prepare.size();
            // A prepared mesh finishes with the displacement; one whose
            // displacer or level differs from the plan converts afresh.
            const size_t index = indices[i];
            if (isPrepared[index] && !displacers[index].empty() && levelCaps[index] == plannedCaps[index]) {
                out[i] = std::move(prepared[index]);
                prism::mesh::FinishMesh(out[i], displacers[index]);
            } else {
                out[i] = _ConvertMesh(candidates[index].second, snapshot->subdivision, displacers[index],
                                      levelCaps[index], 0.0f, tangentFree[index] != 0);
            }
            if (progressModel) progressModel->Add(prism::Phase::Loading);
        });
        // Wall time of the parallel phase, covering the whole pure conversion
        // including tangents, vertex de-duplication and hashing.
        snapshot->meshConversionSeconds += std::chrono::duration<double>(
            std::chrono::steady_clock::now() - conversionStart).count();
    };
    plannedCaps = levelCaps;
    convert(misses, conversions, speculative ? preparing : std::vector<size_t>());
    if (cancelled && cancelled()) return preparation;

    if (speculative) {
        if (!awaitMaterials()) return preparation;
        for (size_t i = 0; i < candidates.size(); ++i)
            displacers[i] = _Displacers(scene, candidates[i].first, candidates[i].second, materials, snapshot);
        bool confirmed = true;
        for (size_t i = 0; i < candidates.size(); ++i)
            confirmed &= deferred[i] || displacers[i].empty();
        std::vector<size_t> later;
        if (confirmed) {
            std::lock_guard lock(pool.mutex);
            for (size_t i = 0; i < candidates.size(); ++i)
                if (deferred[i] && lookUp(i)) fixedLevel[i] = true;
                else if (deferred[i]) later.push_back(i);
        }
        if (confirmed) {
            speculative = false;
            for (size_t i = 0; i < candidates.size(); ++i) if (deferred[i]) refine(i);
            plannedCaps = levelCaps;
            levelCaps = BudgetSubdivisionLevels(refinementFaces, fixedLevel,
                snapshot->subdivision.budgetFaces, &plannedFaces, &requestedFaces);
            for (size_t const i : misses) confirmed &= levelCaps[i] == plannedCaps[i];
        }
        if (!confirmed) {
            // Nothing of this batch has entered the pool yet.
            ++snapshot->speculativeMeshRetries;
            return _PrepareMeshes(scene, materials, snapshot, renderTags, cancelled);
        }
        std::vector<MeshConversion> laterConversions(later.size());
        convert(later, laterConversions);
        if (cancelled && cancelled()) return preparation;
        // Back into candidate order, as the walk below expects.
        std::vector<size_t> merged;
        std::vector<MeshConversion> mergedConversions;
        merged.reserve(misses.size() + later.size());
        mergedConversions.reserve(misses.size() + later.size());
        for (size_t a = 0, b = 0; a < misses.size() || b < later.size();) {
            if (b >= later.size() || (a < misses.size() && misses[a] < later[b])) {
                merged.push_back(misses[a]);
                mergedConversions.push_back(std::move(conversions[a++]));
            } else {
                merged.push_back(later[b]);
                mergedConversions.push_back(std::move(laterConversions[b++]));
            }
        }
        misses = std::move(merged);
        conversions = std::move(mergedConversions);
    }
    snapshot->prototypeConversions = misses.size();
    snapshot->prototypeConversionCacheHits = candidates.size() - misses.size();
    if (plannedFaces < requestedFaces) {
        // Once per renderer (the build job binds the delegate's logger).
        prism::logging::Current().warnOnce("hydra", "subdivision budget",
            "subdivision refines to " + std::to_string(requestedFaces) + " faces, over the " +
            std::to_string(snapshot->subdivision.budgetFaces) + "-face budget (prism:geometry:subdivisionBudgetFaces); "
            "the densest meshes use lower levels (" + std::to_string(plannedFaces) + " faces)");
    }

    // Identical geometry shares one storage, first within this batch (cache
    // hits included), then with the pool. Storage built by this batch keeps
    // builtStorage so whichever path attaches it first counts the build.
    struct BatchStorage {
        Mesh const *mesh = nullptr;
        std::shared_ptr<PrototypeStorage> storage;
        bool built = false;
    };
    std::unordered_map<size_t, std::vector<BatchStorage>> batch;
    std::vector<std::pair<std::shared_ptr<PrototypeStorage>, MeshConversion *>>
        builds;
    size_t nextMiss = 0;
    for (size_t i = 0; i < candidates.size(); ++i) {
        SdfPath const &path = candidates[i].first;
        if (nextMiss >= misses.size() || misses[nextMiss] != i) {
            PreparedMesh const &hit = preparation.meshes[path];
            batch[hit.info.geometryHash].push_back({
                static_cast<Mesh const *>(hit.storage->geometry.get()),
                hit.storage, false});
            continue;
        }
        MeshConversion &conversion = conversions[nextMiss++];
        PreparedMesh prepared{conversion.info};
        if (conversion.mesh) {
            auto &sameHash = batch[conversion.info.geometryHash];
            for (BatchStorage const &candidate : sameHash) {
                if (_EqualMeshGeometry(*conversion.mesh, candidate.mesh)) {
                    prepared.storage = candidate.storage;
                    prepared.builtStorage = candidate.built;
                    break;
                }
            }
            if (!prepared.storage) {
                prepared.storage = _FindPooledStorage(
                    pool, conversion.info.geometryHash, *conversion.mesh);
                if (prepared.storage) {
                    sameHash.push_back({static_cast<Mesh const *>(
                        prepared.storage->geometry.get()), prepared.storage, false});
                } else {
                    prepared.storage = std::make_shared<PrototypeStorage>();
                    prepared.builtStorage = true;
                    sameHash.push_back({conversion.mesh.get(), prepared.storage, true});
                    builds.emplace_back(prepared.storage, &conversion);
                }
            }
        }
        preparation.meshes[path] = std::move(prepared);
    }
    for (size_t i = 0; i < candidates.size(); ++i)
        if (!displacers[i].empty()) preparation.meshes[candidates[i].first].displacers = displacers[i];

    const RTCDevice device = snapshot->device;
    const auto commitStart = std::chrono::steady_clock::now();
    tbb::parallel_for(size_t(0), builds.size(), [&](size_t i) {
        if (cancelled && cancelled()) return;
        _BuildPrototypeScene(device, *builds[i].first, *builds[i].second,
                             snapshot->subdivision.bvhQuality);
    });
    // Wall time of the parallel prototype build phase.
    snapshot->embreeGeometryCommitSeconds += std::chrono::duration<double>(
        std::chrono::steady_clock::now() - commitStart).count();
    if (cancelled && cancelled()) return preparation;
    std::lock_guard lock(pool.mutex);
    for (auto const &[storage, conversion] : builds)
        pool.buckets[conversion->info.geometryHash].push_back(storage);
    for (size_t const i : misses) {
        auto const &[path, source] = candidates[i];
        PreparedMesh const &prepared = preparation.meshes[path];
        if (!prepared.storage) continue;
        pool.conversions[source.get()] =
            {source, prepared.storage, prepared.info, build, displacers[i], tangentFree[i] != 0};
    }
    // Keep only what this build used; a full re-capture creates new handles,
    // so older entries could never hit again.
    for (auto it = pool.conversions.begin(); it != pool.conversions.end();) {
        if (it->second.lastBuild != build || it->second.storage.expired())
            it = pool.conversions.erase(it);
        else
            ++it;
    }
    return preparation;
}

} // namespace prism::hydra::bridge
