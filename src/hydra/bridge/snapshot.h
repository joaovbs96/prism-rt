// The scene bridge's snapshot model (prim and placement keys, prototype storage, the
// snapshot a render reads) and the helpers its sources in src/hydra/bridge/ share.
#pragma once

#include "hydra/scene_bridge.h"
#include "hydra/render_buffer.h"
#include "scene/volume_grid.h"
#include "camera/camera_rays.h"
#include "core/ray.h"
#include "output/aov.h"
#include "usd/material_service/material_service.h"
#include "scene/environment_cache.h"
#include "scene/revision_parts.h"
#include "session/session_internal.h"
#include "mesh/mesh_conversion.h"
#include "usd/usd_mesh_source.h"
#include "mesh/subdivision.h"
#include "scene/environment.h"
#include "scene/batched_spheres.h"
#include "scene/geometry.h"
#include "material/builtin_materials.h"
#include "scene/scene_manager.h"
#include "texture/texture.h"

#include "pxr/imaging/hd/dataSource.h"
#include "pxr/imaging/hd/primvarsSchema.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::hydra {
using prism::materials::MaterialService;
using prism::materials::SharedMdlContext;
using prism::detail::SessionAccess;
using prism::revision::CachedTransformedEnvironment;
using prism::revision::EnvironmentCache;
using prism::revision::LocalEnvironment;
}

namespace prism::hydra::bridge {

using PrimvarData = prism::usd::UsdPrimvarData;
using MeshSource = prism::usd::UsdMeshSource;

struct PrimKey {
    SdfPath path;
    SdfPath instancerPath;
    bool operator==(PrimKey const &) const = default;
};

struct PrimKeyHash {
    size_t operator()(PrimKey const &key) const
    {
        size_t const a = SdfPath::Hash{}(key.path);
        size_t const b = SdfPath::Hash{}(key.instancerPath);
        return a ^ (b + 0x9e3779b9u + (a << 6) + (a >> 2));
    }
};

using CanonicalPrimIds = std::unordered_map<PrimKey, int, PrimKeyHash>;

struct InstanceLevel {
    SdfPath instancerPath;
    int sourceIndex = -1;
    int ordinal = -1;
    int radix = 0;
    int duplicateRank = 0;
    bool operator==(InstanceLevel const &) const = default;
};

struct PlacementIdentityLevel {
    SdfPath instancerPath;
    int sourceIndex, duplicateRank;
    bool operator==(PlacementIdentityLevel const &) const = default;
};
struct PlacementKey {
    SdfPath prototypePath;
    std::vector<PlacementIdentityLevel> chain;
    bool operator==(PlacementKey const &) const = default;
};
struct PlacementKeyHash {
    size_t operator()(PlacementKey const &key) const {
        size_t value = SdfPath::Hash{}(key.prototypePath);
        auto combine = [&](size_t part) {
            value ^= part + size_t{0x9e3779b9} + (value << 6) + (value >> 2);
        };
        for (auto const &level : key.chain) {
            combine(SdfPath::Hash{}(level.instancerPath));
            combine(std::hash<int>{}(level.sourceIndex));
            combine(std::hash<int>{}(level.duplicateRank));
        }
        return value;
    }
};

using prism::mesh::SharedFaceTable;

struct PrototypeStorage {
    std::unique_ptr<Geometry> geometry;
    RTCScene scene = nullptr;
    std::atomic<uint64_t> lastEnabled{0};
    ~PrototypeStorage() {
        if (scene) rtcReleaseScene(scene);
        if (geometry) {
            if (geometry->geom) rtcReleaseGeometry(geometry->geom);
            delete geometry->transform;
            geometry->transform = nullptr;
        }
    }
};
using prism::mesh::MeshConversionInfo;
using prism::mesh::ConvertedMeshDeleter;
using prism::mesh::MeshConversion;

// The materials that displaced a mesh, kept alive: its steps are displaced again (motion blur),
// and conversions compare them by address.
struct MeshDisplacers : prism::mesh::Displacers {
    std::vector<std::shared_ptr<Material>> owners;
};
// MaterialService::DisplacementDigest per material.
using _DisplacementDigests = std::unordered_map<SdfPath, size_t, SdfPath::Hash>;

struct PrototypePool {
    std::atomic<uint64_t> topLevelSceneBuilds{0};
    std::atomic<uint64_t> topLevelSceneCommits{0};
    std::atomic<uint64_t> structuralPlacementDetachCalls{0};
    // Times each material path was taken from the material service into a
    // snapshot, over both banks (the materialResolutionCounts statistic).
    std::mutex resolutionMutex;
    std::unordered_map<SdfPath, uint64_t, SdfPath::Hash> materialResolutions;
    EnvironmentCache environmentCache;
    std::shared_ptr<ColorTexture> whiteEnvironmentTexture =
        std::make_shared<ColorTexture>(Color3(1.0f));
    std::mutex mutex;
    std::unordered_map<size_t, std::vector<std::weak_ptr<PrototypeStorage>>> buckets;
    std::unordered_set<SdfPath, SdfPath::Hash> warnedPointPaths;
    // The volume materials last resolved, for the spare bank's build (_AppendVolume).
    std::unordered_map<SdfPath, std::shared_ptr<const prism::materials::VolumeMaterial>, SdfPath::Hash> volumeMaterials;
    // Meshes whose invalid topology or skipped faces were reported (_AppendMesh).
    std::unordered_set<SdfPath, SdfPath::Hash> warnedTopologyPaths;
    // Captured prim data sources are immutable, so an unchanged handle means
    // an unchanged conversion. Each entry holds its handle so the address
    // cannot be reused while it serves as the key.
    struct ConversionEntry {
        HdContainerDataSourceHandle source;
        std::weak_ptr<PrototypeStorage> storage;
        MeshConversionInfo info;
        uint64_t lastBuild = 0;
        MeshDisplacers displacers;
        // prism:geometry:sharedTangents auto: every bound material was free of the tangent frame.
        bool tangentIndependent = false;
    };
    std::unordered_map<HdDataSourceBase const *, ConversionEntry> conversions;
    uint64_t conversionBuilds = 0;
    // The last inline conversion of each edited mesh, by content: the banks
    // alternate, so the bank that replays an edit (for example under a later
    // transform edit, whose capture gives the prim new data sources) finds the
    // other bank's conversion of the same mesh instead of converting (and
    // subdividing) it again. The source is compared whole, not by a hash.
    // Undisplaced meshes without motion only; an entry goes with its storage.
    struct EditConversionEntry {
        MeshSource source;
        prism::mesh::SubdivisionSettings subdivision;
        bool tangentIndependent = false;
        std::weak_ptr<PrototypeStorage> storage;
        MeshConversionInfo info;
    };
    std::unordered_map<SdfPath, EditConversionEntry, SdfPath::Hash> editConversions;
    std::atomic<uint64_t> editConversionReuses{0};
    std::atomic<uint64_t> residencyClock{0};
    std::atomic<uint64_t> hiddenGeometryBudgetBytes{0};
    std::atomic<uint64_t> hiddenGeometryEvictions{0};
    std::atomic<uint64_t> hiddenGeometryRestorations{0};
    struct Residency {
        std::weak_ptr<PrototypeStorage> storage;
        size_t bytes = 0;
        bool enabled = false;
        std::vector<SdfPath> paths;
    };
    // Immutable manifests allow accounting across banks and pinned historical
    // frames without reading a snapshot while a worker is editing it.
    using ResidencyManifest = std::unordered_map<PrototypeStorage *, Residency>;
    std::unordered_map<void const *, ResidencyManifest> residencyManifests;
    std::unordered_set<SdfPath, SdfPath::Hash> evictedPaths;
    std::unordered_set<PrototypeStorage *> currentEnabledStorage;
    std::unordered_map<PrototypeStorage *, std::weak_ptr<PrototypeStorage>> selectedEvictions;
    mutable uint64_t usageRevision = ~uint64_t{0};
    mutable uint64_t cachedHiddenResidentBytes = 0;
    mutable uint64_t cachedHiddenPinnedBytes = 0;
};

// A mesh prim's conversion resolved to prototype storage. Snapshot builds
// prepare these before the walk; prototype refreshes create one inline.
struct PreparedMesh {
    MeshConversionInfo info;
    // Null when conversion produced no triangles.
    std::shared_ptr<PrototypeStorage> storage;
    bool builtStorage = false;
    MeshDisplacers displacers;
};

using _SubdivisionSettings = prism::mesh::SubdivisionSettings;

struct Snapshot {
    struct PendingSphere {
        SdfPath path;
        int primId = -1;
        Float3 center;
        float radius = 1.0f;
        Material *material = nullptr;
    };
    struct SphereBatch {
        std::shared_ptr<BatchedSpheres> geometry;
        unsigned int geomId = RTC_INVALID_GEOMETRY_ID;
        std::vector<SdfPath> paths;
        std::vector<int> primIds;
    };
    struct SphereBatchLocation { size_t batch = 0; size_t entry = 0; };
    struct Prototype {
        RTCScene scene = nullptr;
        Geometry *geometry = nullptr;
        SharedFaceTable coarseFaces;
        SceneManager::PlacementMaterialBinding binding;
        size_t geometryHash = 0;
        std::shared_ptr<PrototypeStorage> storage;
        MeshDisplacers displacers;
        size_t displacementDigest = 0;  // _DisplacementDigest of the materials it was displaced by
    };
    RTCDevice device = nullptr;
    std::unique_ptr<SceneManager> scene;
    // The renderer's material settings the snapshot was built with
    // (MaterialSettings::Identity: working space, SSS fallback), and the
    // material binding purposes its prims resolve their materials for.
    std::string materialIdentity;
    prism::MaterialSettings materialSettings;
    TfTokenVector bindingPurposes;
    // What untagged display colours are read as (MaterialSettings::untaggedColors).
    prism::color::UntaggedColorPolicy untaggedColors = prism::color::kDefaultUntaggedColorPolicy;
    std::vector<std::shared_ptr<Geometry>> geometries;
    // Cached diagnostics: recomputed with snapshot construction or geometry
    // refreshes, never while polling GetStats().
    size_t meshCount = 0;
    int64_t triangleCount = 0;
    int64_t vertexCount = 0;
    // prism:geometry:sharedTangents auto: meshes checked and those free of the tangent frame.
    int64_t tangentCheckedMeshes = 0, tangentFreeMeshes = 0;
    // prism:geometry:sharedTangents auto: what each mesh prim's merge decision rests on, so an edit
    // re-evaluates the decision the way a full build makes it (_UpdateTangentDecisions).
    // `free`: every material bound to the prim is free of the tangent frame; `wanted`: it
    // merges (free, and so is every prim of its geometry group); `applied`: how its current
    // conversion was made. The key (points and topology) is computed when a group needs it.
    struct TangentMesh {
        bool free = false, wanted = false, applied = false, keyKnown = false;
        uint64_t key = 0;
    };
    std::unordered_map<SdfPath, TangentMesh, SdfPath::Hash> tangentMeshes;
    size_t livePrimCount = 0;
    size_t primPathSlotCount = 0;
    std::shared_ptr<PrototypePool> prototypePool = std::make_shared<PrototypePool>();
    std::unordered_map<SdfPath, std::shared_ptr<Material>, SdfPath::Hash>
        resolvedMaterials;
    _DisplacementDigests displacementDigests;  // of the networks they were resolved from
    // What they were resolved from, for the material AOVs (shader_aovs.h).
    std::unordered_map<SdfPath, MaterialService::Request, SdfPath::Hash> materialRequests;
    // Spare banks are built from the published snapshot's resolved
    // materials instead of a MaterialService; a path missing from that seed
    // is recorded rather than compiled.
    // prism:geometry:backdrop is set: only the backdrop's lights and dome
    // (PrismBackdropSceneIndex) light the scene.
    bool backdropLighting = false;
    // A prim or instancer of a placement has the shadow catcher primvar,
    // whatever its value (_ApplyShadowCatchers).
    bool shadowCatcherPrimvars = false;
    bool materialsSeeded = false;
    bool materialSeedMissed = false;
    std::unique_ptr<ColorTexture> fallbackTexture;
    std::unique_ptr<Diffuse> fallbackMaterial;
    std::vector<std::unique_ptr<ColorTexture>> displayColorTextures;
    std::vector<std::unique_ptr<Diffuse>> displayColorMaterials;
    std::unordered_map<SdfPath, Material *, SdfPath::Hash> displayMaterialsByPath;
    std::unique_ptr<Texture<Color3>> environmentTexture;
    // The texture files of the domes and rect lights (MaterialService::
    // ResourceKey) and the lights that read them, for ReloadResource.
    std::unordered_map<std::string, SdfPathVector> lightTextureFiles;
    // Of those, the resolved paths of the textures a resolver serves from
    // memory (neither local files nor package members), whose modification
    // stamps the bridge checks between frames.
    std::set<std::string> lightMemoryTextures;
    std::unique_ptr<Environment> environment;
    // With several domes: each of them; `environment` is then their composite.
    std::vector<std::unique_ptr<Environment>> domeEnvironments;
    // Light/shadow-link categories of the lights, as bits (SceneLight), and
    // their collections, which instanced prims and the lights of instances are
    // matched with. A category is told apart by the native prototype its light
    // lies in (prism::usd::LinkScope).
    using LinkCategory = std::pair<TfToken, SdfPath>;
    struct LinkCollection {
        SdfPathExpression expression;  // of USD's paths
        bool instancedLight = false;
        bool operator==(LinkCollection const&) const = default;
    };
    prism::revision::LinkCategories<LinkCategory, TfHash> lightLinkBits, shadowLinkBits;
    std::unordered_map<LinkCategory, LinkCollection, TfHash> linkCollections;
    std::unordered_map<unsigned int, int> geomToPrimId;
    std::unordered_map<unsigned int, SharedFaceTable> geomToCoarseFaces;
    std::unordered_map<unsigned int, int> geomToInstanceId;
    std::unordered_map<unsigned int, std::vector<InstanceLevel>>
        geomToInstanceChain;
    std::unordered_map<unsigned int, bool> placementEnabled;
    uint64_t enabledPlacementCount = 0;
    std::unordered_map<SdfPath, uint64_t, SdfPath::Hash> enabledPrototypePlacements;
    std::unordered_map<unsigned int, GfMatrix4d> placementMatrices;
    bool sphereBatching = false;
    // The diameter of curves without widths (prism:geometry:defaultCurveWidth).
    double defaultCurveWidth = prism::defaults::kDefaultCurveWidth;
    prism::CurveAcceleration curveAcceleration = prism::CurveAcceleration::Balanced;
    // Subdivision and displacement levels its meshes convert with.
    _SubdivisionSettings subdivision;
    std::vector<PendingSphere> pendingSpheres;
    std::vector<SphereBatch> sphereBatches;
    std::unordered_map<SdfPath, SphereBatchLocation, SdfPath::Hash>
        sphereBatchLocations;
    std::unordered_map<SdfPath, std::unordered_set<size_t>, SdfPath::Hash>
        sphereBatchDependencies;
    std::unordered_map<unsigned int, std::vector<int>> sphereBatchPrimIds;
    std::vector<SdfPath> primPaths;
    std::vector<SdfPath> instancerPaths;
    std::shared_ptr<const PickingTable> picking;
    CanonicalPrimIds primIds;
    std::shared_ptr<const CanonicalPrimIds> canonicalIds;
    bool primIdentityDirty = true;
    size_t estimatedGeometryBytes = 0;
    uint64_t instanceCount = 0;
    uint64_t prototypeBuildCount = 0;
    uint64_t prototypeConversions = 0;
    uint64_t prototypeConversionCacheHits = 0;
    // Meshes converted alongside material preparation and converted again
    // because a material turned out to displace (see _PrepareMeshes).
    uint64_t speculativeMeshRetries = 0;
    double meshConversionSeconds = 0.0;
    double embreeGeometryCommitSeconds = 0.0;
    double embreeSceneCommitSeconds = 0.0;
    double sceneTraversalSeconds = 0.0;
    size_t domeCount = 0;
    // The application's default dome light (usdview's "Enable Default Dome
    // Light"), held back until the scene's own domes are known.
    SdfPath defaultDomePath;
    // The prim and the instancing chain of each of scene->lights (moving
    // lights: _ComputeMotion).
    struct LightPlacement {
        SdfPath path;
        std::vector<InstanceLevel> chain;
    };
    std::vector<LightPlacement> lightPlacements;
    // The instancers that place light prims, at every level (_MovesLights).
    std::unordered_set<SdfPath, SdfPath::Hash> lightInstancers;
    // The USD prims of the environment's domes that lie in instanced prototypes.
    std::unordered_set<SdfPath, SdfPath::Hash> instancedDomes;
    std::unordered_set<std::string> warnedFeatures;
    // The volumes of the walk, set on the scene before its commit.
    std::vector<prism::volume::Placed> volumes;
    // Every volume prim of the walk, rendered or not.
    std::vector<SdfPath> volumePaths;
    // The materials bound to volume prims.
    std::unordered_set<SdfPath, SdfPath::Hash> volumeMaterials;
    std::unordered_set<SdfPath, SdfPath::Hash> warnedMotionPaths;
    std::unordered_map<SdfPath, Prototype, SdfPath::Hash> prototypes;
    // Canonical prim identities survive eviction; resident Prototype records
    // and every owning geometry alias are removed together.
    std::unordered_set<SdfPath, SdfPath::Hash> evictedPrototypes;
    // Values are paths, not pointers: unordered-map growth and prototype edits
    // cannot invalidate bucket references. Stale paths are checked on lookup.
    std::unordered_map<size_t, std::vector<SdfPath>> prototypeHashBuckets;
    std::unordered_map<SdfPath,
        std::unordered_set<SdfPath, SdfPath::Hash>, SdfPath::Hash>
        materialUsers;
    std::unordered_map<SdfPath,
        std::unordered_set<SdfPath, SdfPath::Hash>, SdfPath::Hash>
        prototypeMaterials;
    std::unordered_map<SdfPath, std::unordered_set<unsigned int>, SdfPath::Hash>
        placementDependencies;
    // Persistent identities avoid reconstructing a hash table for every
    // position-array notice. Input snapshots belong to this bank's generation.
    std::unordered_map<PlacementKey, unsigned int, PlacementKeyHash> placementIds;
    std::unordered_map<SdfPath, std::unordered_map<int, std::unordered_set<unsigned int>>,
        SdfPath::Hash> instanceSourcePlacements;
    std::unordered_map<SdfPath, HdContainerDataSourceHandle, SdfPath::Hash> instancerInputs;
    std::unordered_map<SdfPath, std::unordered_set<SdfPath, SdfPath::Hash>, SdfPath::Hash>
        prototypeDependencies;
    std::unordered_map<SdfPath, std::unordered_set<SdfPath, SdfPath::Hash>, SdfPath::Hash>
        prototypeDependencyPaths, prototypeInstancerPaths, instancerPrototypeUsers;
    uint64_t materialPrototypesVisited = 0;
    uint64_t materialBindingsUpdated = 0;
    uint64_t lastCanonicalRecordsVisited = 0;
    uint64_t lastPickingRecordsVisited = 0;
    std::unordered_set<int> changedPickingPrims;
    uint64_t lastCountRecordsVisited = 0;
    uint64_t lastInputMetadataPrototypesVisited = 0;
    uint64_t lastDependencyPlacementsVisited = 0;
    double lastCanonicalMilliseconds = 0;
    double lastPickingMilliseconds = 0;
    double lastCountsMilliseconds = 0;
    double lastDependencyMilliseconds = 0;
    double lastInputMetadataMilliseconds = 0;
    double lastInputComparisonMilliseconds = 0;
    double lastPlacementReconcileMilliseconds = 0;
    uint64_t lastPlacementRecordsVisited = 0;
    uint64_t lastInstanceArrayElementsScanned = 0;
    uint64_t lastPlacementTopologyAttached = 0;
    uint64_t lastPlacementTopologyDetached = 0;
    uint64_t lastVisibilityPlacementsUpdated = 0;
    uint64_t lastPlacementTransformsUpdated = 0;
    uint64_t lastPrototypePlacementsRepointed = 0;
    uint64_t lastPrototypePathsUpdated = 0;
    uint64_t lastStructuralPathsUpdated = 0;
    uint64_t lastStructuralPlacementsAttached = 0;
    uint64_t lastStructuralPlacementsDetached = 0;
    uint64_t sphereBatchRebuilds = 0;
    uint64_t sphereBatchEntriesUpdated = 0;
    uint64_t sphereBatchMaterialBytes = 0;  // written to the batches' material tables
    uint64_t sphereBatchConservativeFallbacks = 0;
    uint64_t pickingTopologyFailures = 0;

    ~Snapshot()
    {
        {
            std::lock_guard lock(prototypePool->mutex);
            prototypePool->residencyManifests.erase(this);
            ++prototypePool->residencyClock;
        }
        if (scene) {
            scene->clearPlacements();
            if (scene->scene) rtcReleaseScene(scene->scene);
        }
        scene.reset();
        prototypes.clear();
        geometries.clear();
    }
};

struct AccumulateMilliseconds {
    double &total;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    ~AccumulateMilliseconds() {
        total += std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
    }
};

// ── Motion capture (docs/motion_blur.md)
//
// With motion blur on and the camera's shutter open, the capture keeps the
// samples of every sampled leaf that varies over the shutter: its value at
// the shutter's ends and at the times the source contributes inside it, read
// from a velocity-resolving view of the scene (HdsiVelocityMotionResolving-
// SceneIndex: velocities, accelerations and angular velocities become
// samples), plus its own value at time 0. Readers at time 0 get exactly the
// value a capture without motion keeps, so the frame time's instant (the
// static scene) is the same; the snapshot jobs read the other times for the
// motion inputs (_ComputeMotion).
struct _MotionCapture {
    float open = 0.0f, close = 0.0f;
    std::mutex mutex;
    // The authored sample times inside the shutter (the steps, as the CLI's
    // MotionSampleTimes counts them), and whether some prim moves along a
    // curve (accelerations, angular velocities: every step).
    std::set<double> times;
    std::atomic<bool> nonlinear{false};
};
// A prim's capture: whether its velocities move it along a curve, in which
// case its leaves are sampled at every one of the shutter's kMaxSteps steps.
struct _MotionContext {
    _MotionCapture *capture = nullptr;
    bool nonlinear = false;
};

struct _LightTokenSet {
    TfToken treatAsPoint{"treatAsPoint"};
    // Hydra's light:cameraVisibility (HdsiDomeLightCameraVisibilitySceneIndex
    // writes it for domes); UsdImaging reads it from the light prim's
    // `cameraVisibility` attribute.
    TfToken cameraVisibility{"cameraVisibility"};
};

template<class T>
bool _ReadArray(HdSampledDataSourceHandle const &source, VtArray<T> *out)
{
    if (!source) return false;
    VtValue value = source->GetValue(0.0f);
    if (!value.IsHolding<VtArray<T>>()) return false;
    *out = value.UncheckedGet<VtArray<T>>();
    return true;
}


// Data source capture (data_source_capture.cpp).
bool _CapturePrimData(TfToken const &primType);
_LightTokenSet const &_LightTokens();
HdContainerDataSourceHandle _MakeStaticPrimCopy(
    TfToken const &primType, HdContainerDataSourceHandle const &source,
    _MotionContext const *motion = nullptr, HdContainerDataSourceHandle const &resolved = nullptr);
GfMatrix4d _WorldTransform(HdSceneIndexBaseRefPtr const &scene,
                           SdfPath path, float time = 0.0f);
GfMatrix4d _RelativeTransform(HdSceneIndexBaseRefPtr const &scene,
                              SdfPath path, SdfPath const &stopParent, float time = 0.0f);
bool _WorldVisible(HdSceneIndexBaseRefPtr const &scene, SdfPath path);
bool _PurposeMatches(HdContainerDataSourceHandle const &ds,
                     TfTokenVector const &renderTags);
SdfPath _MaterialPath(HdContainerDataSourceHandle const &ds, TfTokenVector const &purposes);

struct HiddenGeometryUsage {
    uint64_t residentBytes = 0;
    uint64_t pinnedBytes = 0;
};


// Snapshot bookkeeping (snapshot.cpp).
std::vector<SdfPath> _SortedPaths(std::unordered_set<SdfPath, SdfPath::Hash> const &paths);
PlacementKey _PlacementKey(SdfPath const &path, std::vector<InstanceLevel> const &chain);
PrimvarData _Primvar(HdPrimvarsSchema const &primvars, TfToken const &name, float time = 0.0f);
_SubdivisionSettings _SubdivisionSettingsFrom(RenderSettings const &settings);
int _EnsurePrimId(Snapshot *snapshot, PrimKey const &key);
void _RefreshCachedCounts(Snapshot *snapshot);
bool _CanonicalizePrimIds(Snapshot *snapshot, CanonicalPrimIds *registry,
    std::shared_ptr<const CanonicalPrimIds> const &registryView = {});
void _RecordMaterialUser(Snapshot *snapshot, SdfPath const &material,
                         SdfPath const &prototype);
void _RemovePrototypeMaterialUsers(Snapshot *snapshot,
                                   SdfPath const &prototype);
bool _IsSampled(HdSampledDataSourceHandle const &source);
// `backFaces`: the geometry is doubleSided (_ShadesBackFaces) and binds the
// material's back-surface variant where it has one
// (MaterialService::BackSurfaceVariant).
std::shared_ptr<Material> _ResolveMaterial(
    HdSceneIndexBaseRefPtr const &sceneIndex, SdfPath const &materialPath,
    MaterialService *materials, Snapshot *snapshot, bool backFaces = false);
// Whether a mesh prim's data source says doubleSided.
bool _ShadesBackFaces(HdContainerDataSourceHandle const &mesh);
// The face sets of a mesh that bind a material (geomSubset children), in their
// order: a later one wins the faces both have.
struct MaterialFaceSet {
    SdfPath material;
    VtIntArray faces;
};
std::vector<MaterialFaceSet> _MaterialFaceSets(HdSceneIndexBaseRefPtr const &sceneIndex, SdfPath const &mesh,
                                               TfTokenVector const &purposes);
MeshDisplacers _Displacers(HdSceneIndexBaseRefPtr const &sceneIndex, SdfPath const &path,
                           HdContainerDataSourceHandle const &ds,
                           MaterialService *materials, Snapshot *snapshot);
size_t _DisplacementDigest(HdSceneIndexBaseRefPtr const &sceneIndex, SdfPath const &path,
                           HdContainerDataSourceHandle const &ds, TfTokenVector const &purposes,
                           _DisplacementDigests *materials);
unsigned int _AttachPrototype(Snapshot *snapshot, SdfPath const &path,
                              Snapshot::Prototype const &prototype,
                              GfMatrix4d const &world);
void _SetInstanceTransform(Snapshot *snapshot, unsigned int id,
                           GfMatrix4d const &world,
                           Snapshot::Prototype const &prototype);
void _TrackPrototypeEnabled(Snapshot *snapshot, unsigned int id, bool enabled);
void _SetInstanceEnabled(Snapshot *snapshot, unsigned int id, bool enabled);
void _IndexPlacementDependency(Snapshot *snapshot, unsigned int id, bool attach);
void _IndexPlacementDependencies(Snapshot *snapshot);
void _SetCurrentResidency(Snapshot const &snapshot);
HiddenGeometryUsage _HiddenGeometryUsage(PrototypePool const &pool);
bool _ApplyHiddenGeometryBudget(Snapshot *snapshot, bool useCurrentEligibility = false);

using prism::usd::PrimvarFloats;

struct InstancePlacement {
    GfMatrix4d transform{1.0};
    SdfPath instancerPath;
    int instanceId = -1;
    std::vector<InstanceLevel> chain;
};

// Mesh prototypes converted ahead of the serial walk, which consumes them in
// traversal order. Instanced placements are kept so they are expanded once.
struct MeshPreparation {
    std::unordered_map<SdfPath, PreparedMesh, SdfPath::Hash> meshes;
    std::unordered_map<SdfPath, std::vector<InstancePlacement>, SdfPath::Hash>
        placements;
};

// Meshes (meshes.cpp).
std::optional<MeshSource> _MeshSource(HdContainerDataSourceHandle const &dataSource, bool *motionBlur,
                                      float pointsTime = 0.0f);
MeshConversion _ConvertMesh(HdContainerDataSourceHandle const &dataSource,
                            _SubdivisionSettings const &subdivision,
                            prism::mesh::Displacers const &displacers = {}, int levelCap = -1,
                            float pointsTime = 0.0f, bool tangentIndependent = false);
bool _PlacementEligible(HdSceneIndexBaseRefPtr const &index,
    SdfPath const &path, HdContainerDataSourceHandle const &data,
    std::vector<InstanceLevel> const &chain, TfTokenVector const &tags);
std::vector<SdfPath> _UpdateTangentDecisions(HdSceneIndexBaseRefPtr const &index, Snapshot *snapshot,
    std::unordered_set<SdfPath, SdfPath::Hash> const &dirty, bool geometryChanged, bool all = false);
bool _AppendMesh(HdSceneIndexBaseRefPtr const &sceneIndex,
                 SdfPath const &path, HdSceneIndexPrim const &prim,
                 MaterialService *materials, Snapshot *snapshot,
                 GfMatrix4d const &world, SdfPath const &instancerPath,
                 int instanceId, std::vector<InstanceLevel> const &instanceChain,
                 TfTokenVector const &renderTags,
                 PreparedMesh const *prepared = nullptr, bool attachPlacement = true);
Material *_BaseMaterial(HdSceneIndexBaseRefPtr const &sceneIndex,
                        SdfPath const &path,
                        HdSceneIndexPrim const &prim,
                        MaterialService *materials, Snapshot *snapshot);
// The material of displayColor / displayOpacity (any interpolation).
Material *_DisplayMaterial(HdPrimvarsSchema const &primvars, SdfPath const &path, Snapshot *snapshot);
bool _HasEligiblePlacement(HdSceneIndexBaseRefPtr const &scene,
    SdfPath const &path, HdSceneIndexPrim const &prim, TfTokenVector const &tags);
bool _MeshTangentFree(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path,
                      HdContainerDataSourceHandle const &ds, TfTokenVector const &purposes,
                      std::unordered_map<SdfPath, bool, SdfPath::Hash> &memo);
MeshPreparation _PrepareMeshes(HdSceneIndexBaseRefPtr const &scene,
                               MaterialService *materials,
                               Snapshot *snapshot,
                               TfTokenVector const &renderTags,
                               std::function<bool()> const &cancelled,
                               std::function<bool()> const &awaitMaterials = {});

// Instancing (instancing.cpp).
std::vector<InstancePlacement> _InstancePlacements(
    HdSceneIndexBaseRefPtr const &scene, SdfPath const &prototypePath,
    HdContainerDataSourceHandle const &prototypeDataSource, int depth = 0);
void _CachePlacementInputs(HdSceneIndexBaseRefPtr const &index, Snapshot *snapshot,
    std::unordered_set<SdfPath, SdfPath::Hash> const *affected = nullptr);
bool _InstanceTransformToken(TfToken const &name);
bool _ChangedInstanceInputs(HdContainerDataSourceHandle const &oldSource,
    HdContainerDataSourceHandle const &newSource, std::unordered_set<int> *changed,
    uint64_t *scanned);
bool _PlacementTransformFromChain(HdSceneIndexBaseRefPtr const &index,
    SdfPath prototype, std::vector<InstanceLevel> const &chain, GfMatrix4d *result, float time = 0.0f);
// The USD paths of a prim that `chain` instances (prism::usd::LinkPaths): in the
// native prototypes it lies in, innermost first, then in the scene (an instance
// proxy for native instances, which set `perInstance`).
std::vector<SdfPathVector> _InstancePaths(HdSceneIndexBaseRefPtr const &index, SdfPath path,
    std::vector<InstanceLevel> const &chain, bool *perInstance = nullptr);
// The USD prim a prim of an instanced prototype copies (/__Prototype_<n>/...
// for native instances).
SdfPath _PrototypePrimPath(SdfPath const &path);
// A path expression of the prim at `path` with USD's paths: UsdImaging's copies
// of a prototype name the prims of the copy.
SdfPathExpression _PrototypeExpression(SdfPath path, SdfPathExpression expression);
void _ComputeMotion(HdSceneIndexBaseRefPtr const &index, Snapshot *snapshot, RenderSettings const &settings);

// Spheres (spheres.cpp).
bool _BatchableSphereTransform(GfMatrix4d const &world, Float3 *center,
                               float *scale);
void _FlushSphereBatches(Snapshot *snapshot);
// Binds the materials of the batch's entries to its placement.
void _BindSphereBatch(Snapshot *snapshot, Snapshot::SphereBatch const &batch);
void _BuildPickingInstanceTopologies(Snapshot *snapshot,
                                     PickingTable *picking,
                                     std::unordered_set<int> const *affected = nullptr);
bool _RefreshSphereBatches(
    HdSceneIndexBaseRefPtr const &index,
    std::unordered_set<SdfPath, SdfPath::Hash> const &dirtyPaths,
    MaterialService *materials, Snapshot *snapshot,
    TfTokenVector const &renderTags,
    std::unordered_set<SdfPath, SdfPath::Hash> *handledPaths, bool deferCommit = false);
// A batched sphere's material reads object space (a material edit made it
// so): the snapshot is built again, which places such spheres on their own.
bool _BatchedSphereReadsObjectSpace(Snapshot const &snapshot);
// A volume prim: its fields placed under its volume material, or the density
// field as the default volume (snapshot->volumes).
void _AppendVolume(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path, HdSceneIndexPrim const &prim,
                   MaterialService *materials, Snapshot *snapshot, GfMatrix4d const &world,
                   TfTokenVector const &renderTags);
// Whether an edit of the materials `paths` (empty: any) changes the volumes, which are placed at the build.
bool _VolumesReadMaterials(Snapshot const &snapshot, std::unordered_set<SdfPath, SdfPath::Hash> const &paths);
bool _AppendSphere(HdSceneIndexBaseRefPtr const &sceneIndex,
                   SdfPath const &path, HdSceneIndexPrim const &prim,
                   MaterialService *materials, Snapshot *snapshot,
                   GfMatrix4d const &world, SdfPath const &instancerPath,
                   int instanceId,
                   std::vector<InstanceLevel> const &instanceChain,
                   TfTokenVector const &renderTags, bool attachPlacement = true);
// BasisCurves (curves.cpp). _CurvesDescOf: prism::usd::CurvesDescOf of the
// prim's data sources, false without a topology or primvars too.
bool _CurvesDescOf(HdSceneIndexPrim const &prim, SdfPath const &path, prism::CurvesDesc *desc,
                   std::vector<std::string> *warnings);
bool _AppendCurves(HdSceneIndexBaseRefPtr const &sceneIndex,
                   SdfPath const &path, HdSceneIndexPrim const &prim,
                   MaterialService *materials, Snapshot *snapshot,
                   GfMatrix4d const &world, SdfPath const &instancerPath,
                   int instanceId,
                   std::vector<InstanceLevel> const &instanceChain,
                   TfTokenVector const &renderTags, bool attachPlacement = true);

template<class T>
T _ContainerValue(HdContainerDataSourceHandle const &container,
                  TfToken const &name, T const &fallback)
{
    if (!container) return fallback;
    if (HdSampledDataSourceHandle source =
            HdSampledDataSource::Cast(container->Get(name))) {
        VtValue value = source->GetValue(0.0f);
        if (value.IsHolding<T>()) return value.UncheckedGet<T>();
    }
    return fallback;
}

// Lights (lights.cpp).
void _PrepareDomes(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path, Snapshot *snapshot,
                   std::function<bool()> const &cancelled,
                   std::vector<std::shared_ptr<const LocalEnvironment>> *prepared);
void _SetDomeEnvironment(HdSceneIndexBaseRefPtr const &scene,
                         SdfPath const &path, HdSceneIndexPrim const &prim,
                         Snapshot *snapshot);
bool _IsEngineLightPath(SdfPath const &path);
void _ApplyDefaultDome(HdSceneIndexBaseRefPtr const &scene, Snapshot *snapshot);
void _AddLight(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path,
               HdSceneIndexPrim const &prim, Snapshot *snapshot);
// Whether a placement edit of `paths` (empty: of every prim) moves instanced lights.
bool _MovesLights(Snapshot const &snapshot, std::unordered_set<SdfPath, SdfPath::Hash> const &paths);

// Snapshot builds (build.cpp).
void _Walk(HdSceneIndexBaseRefPtr const &scene, SdfPath const &path,
           MaterialService *materials, Snapshot *snapshot,
           TfTokenVector const &renderTags,
           std::function<bool()> const &cancelled,
           MeshPreparation *preparation = nullptr, bool traverseChildren = true);
bool _RestoreEvictedPrototypes(HdSceneIndexBaseRefPtr const &scene,
    MaterialService *materials, Snapshot *snapshot, TfTokenVector const &tags,
    std::function<bool()> const &cancelled);
std::shared_ptr<Snapshot> _BuildSnapshot(HdSceneIndexBaseRefPtr const &scene,
                                         MaterialService *materials,
                                         RenderSettings const &settings,
                                         prism::MaterialSettings const &materialSettings,
                                         TfTokenVector const &renderTags,
                                         RTCDevice sharedDevice,
                                         std::shared_ptr<PrototypePool> const& pool = {},
                                         std::function<bool()> cancelled = {},
                                         decltype(Snapshot::resolvedMaterials) const
                                             *seedMaterials = nullptr);

// Incremental updates (incremental.cpp).
void _ApplyLinkMasks(HdSceneIndexBaseRefPtr const &index, Snapshot *snapshot);
void _ApplyInstancePrimvars(HdSceneIndexBaseRefPtr const &index, Snapshot *snapshot);
// Whether a placement is a shadow catcher (usd/shadow_catcher.h). `values`
// keeps the primvar of the prims asked for, over several calls.
using ShadowCatcherValues = std::unordered_map<SdfPath, VtValue, SdfPath::Hash>;
bool _IsShadowCatcher(HdSceneIndexBaseRefPtr const &index, SdfPath const &path,
                      std::vector<InstanceLevel> const &chain, ShadowCatcherValues *values);
// `edited`: the prims an update of the same placements read again; null: all.
void _ApplyShadowCatchers(HdSceneIndexBaseRefPtr const &index, Snapshot *snapshot, TfTokenVector const &renderTags,
                          std::unordered_set<SdfPath, SdfPath::Hash> const *edited = nullptr);
bool _UpdatePlacements(HdSceneIndexBaseRefPtr const &index, Snapshot *snapshot,
                       TfTokenVector const &renderTags,
                       std::unordered_set<SdfPath, SdfPath::Hash> const &dirtyPaths = {},
                       std::function<bool()> const &cancelled = {},
                       bool *rebuiltAll = nullptr,
                       bool *needsFullSnapshot = nullptr,
                       bool *topologyChanged = nullptr,
                       bool forceRebuild = false, bool deferCommit = false,
                       std::string *fallbackReason = nullptr);
bool _GeometryLeafType(TfToken const &type);
bool _EligibleStructuralChanges(HdSceneIndexBaseRefPtr const &oldScene,
    HdSceneIndexBaseRefPtr const &newScene, std::vector<StructuralChange> const &changes,
    bool sphereBatching, std::string *reason,
    std::unordered_set<SdfPath,SdfPath::Hash> const *nativeRoots = nullptr);
bool _RekeyStructuralRenames(HdSceneIndexBaseRefPtr const &index,
    std::vector<StructuralChange> const &changes, Snapshot *snapshot,
    MaterialService *materials, TfTokenVector const &tags,
    std::vector<std::shared_ptr<PrototypeStorage>> *retired,
    std::function<bool()> const &cancel, bool preflightOnly = false);
bool _UpdateStructuralLeaves(HdSceneIndexBaseRefPtr const &retained,
    std::vector<StructuralChange> const &changes, MaterialService *materials,
    Snapshot *snapshot, TfTokenVector const &tags,
    std::vector<std::shared_ptr<PrototypeStorage>> *retired, std::function<bool()> const &cancel);
bool _ReconvertPrototypes(HdSceneIndexBaseRefPtr const &index,
    std::unordered_set<SdfPath, SdfPath::Hash> const &paths, MaterialService *materials,
    Snapshot *snapshot, TfTokenVector const &renderTags,
    std::vector<std::shared_ptr<PrototypeStorage>> *displacedStorage);
bool _RefreshPrototypes(HdSceneIndexBaseRefPtr const &index,
    std::unordered_set<SdfPath, SdfPath::Hash> const &paths, MaterialService *materials,
    Snapshot *snapshot, TfTokenVector const &renderTags,
    std::vector<std::shared_ptr<PrototypeStorage>> *displacedStorage);
bool _ReconvertAfterMaterials(HdSceneIndexBaseRefPtr const &index, MaterialService *materials,
    Snapshot *snapshot, TfTokenVector const &renderTags,
    std::unordered_set<SdfPath, SdfPath::Hash> const &materialPaths,
    std::vector<std::shared_ptr<PrototypeStorage>> *displacedStorage, bool *converted);
void _RefreshEnvironment(HdSceneIndexBaseRefPtr const &index,
                         SdfPath const &path, Snapshot *snapshot);
void _RefreshMaterials(HdSceneIndexBaseRefPtr const &index,
                       MaterialService *materials, Snapshot *snapshot,
                       std::unordered_set<SdfPath, SdfPath::Hash> const &paths = {});

template<class Hit>
int _PrimIdForHit(Snapshot const *snapshot, Hit const &hit)
{
    auto batch = snapshot->sphereBatchPrimIds.find(
        static_cast<unsigned int>(hit.geomid));
    if (batch != snapshot->sphereBatchPrimIds.end() && hit.primid >= 0 &&
        static_cast<size_t>(hit.primid) < batch->second.size())
        return batch->second[hit.primid];
    auto placement = snapshot->geomToPrimId.find(
        static_cast<unsigned int>(hit.geomid));
    return placement == snapshot->geomToPrimId.end() ? -1 : placement->second;
}

using prism::output::AovKind;

// The output space of the presented AOVs (docs/color_management.md, "Output
// space"): the traced AOVs (colour, light AOVs, denoised) convert from the
// working space with `transform` (empty: the output space is the working
// space, nothing converts); `space` is its OCIO name.
struct OutputState {
    PrismRenderBuffer::OutputTransform transform;
    std::string space;
    bool operator==(OutputState const &) const = default;
};

// Outputs (render_outputs.cpp).
prism::CameraRayParameters _CameraParameters(CameraState const &camera);
AovKind _AovKind(TfToken const &name);
// The material value a "shader:<name>" AOV shows; empty for any other AOV.
std::string _ShaderAovSource(TfToken const &name);
bool _TracedAov(AovKind kind);
OutputState _ResolveOutput(RenderSettings const &settings, prism::color::ColorManagement const &color, bool warn);
void _ResolvePrimaryAov(AovKind kind, RayHit const &hit, CameraState const &camera,
                       Snapshot const *snapshot, float *values, int *id);

} // namespace prism::hydra::bridge

namespace prism::hydra {
// The bridge's sources see these names unqualified, as the helpers of one file did.
using namespace bridge;
}
