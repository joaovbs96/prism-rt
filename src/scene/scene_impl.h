#pragma once

// The public scene's implementation (Scene::Impl), the revisions a commit
// builds, and the helpers its sources share. Internal to src/scene.

#include <prism/renderer.h>
#include <prism/scene.h>

#include "environment_cache.h"
#include "image_source.h"
#include "instance_table.h"
#include "placed_table.h"
#include "revision_parts.h"
#include "scene_internal.h"
#include "scene_outlook.h"

#include "batched_spheres.h"
#include "environment.h"
#include "geometry.h"
#include "scene_lights.h"
#include "lights/ies.h"
#include "material/builtin_materials.h"
#include "material/class_sharing.h"
#include "material/materialx/cached_document.h"
#include "material/materialx/shared_mdl_context.h"
#include "material/materialx/support_modules.h"
#include "core/load_profile.h"
#include "material/mdl/backend_compiler.h"
#include "material/mdl/context.h"
#include "material/mdl/mdl_material.h"
#include "mesh/mesh_conversion.h"
#include "mesh/polygon_mesh.h"
#include "motion/motion.h"
#include "motion/motion_layer.h"
#include "core/progress.h"
#include "renderer/logger.h"
#include "renderer/renderer_context.h"
#include "scene_manager.h"
#include "volume_material.h"
#include "material/volume_shader.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <fstream>
#include <functional>
#include <future>
#include <mutex>
#include <cstring>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <thread>
#include <unordered_map>

namespace prism {
namespace scene_detail {

[[noreturn]] void Throw(ErrorCode code, std::string const& message);
void Check(bool ok, std::string const& message);

// Descriptions by handle: a slot index and its generation (from 1), so a
// removed handle is never valid again.
template <class T>
class Slots {
public:
    uint64_t add(T value)
    {
        uint32_t slot;
        if (!m_free.empty()) {
            slot = m_free.back();
            m_free.pop_back();
        } else {
            slot = uint32_t(m_entries.size());
            m_entries.emplace_back();
        }
        Entry& entry = m_entries[slot];
        ++entry.generation;
        entry.value = std::move(value);
        return (uint64_t(entry.generation) << 32) | slot;
    }
    T& get(uint64_t handle, const char* kind)
    {
        Entry* entry = find(handle);
        if (!entry) Throw(ErrorCode::InvalidHandle, std::string("invalid ") + kind + " handle");
        return *entry->value;
    }
    T const& get(uint64_t handle, const char* kind) const { return const_cast<Slots*>(this)->get(handle, kind); }
    bool contains(uint64_t handle) const { return const_cast<Slots*>(this)->find(handle) != nullptr; }
    void remove(uint64_t handle, const char* kind)
    {
        Entry* entry = find(handle);
        if (!entry) Throw(ErrorCode::InvalidHandle, std::string("invalid ") + kind + " handle");
        entry->value.reset();
        m_free.push_back(uint32_t(handle & 0xffffffffu));
    }
    // In slot order (the order of addition while nothing was removed).
    template <class F>
    void forEach(F const& f)
    {
        for (uint32_t slot = 0; slot < m_entries.size(); ++slot)
            if (m_entries[slot].value) f((uint64_t(m_entries[slot].generation) << 32) | slot, *m_entries[slot].value);
    }
    size_t size() const { return m_entries.size() - m_free.size(); }

private:
    struct Entry {
        uint32_t generation = 0;
        std::optional<T> value;
    };
    Entry* find(uint64_t handle)
    {
        const uint32_t slot = uint32_t(handle & 0xffffffffu), generation = uint32_t(handle >> 32);
        if (!handle || slot >= m_entries.size()) return nullptr;
        Entry& entry = m_entries[slot];
        return entry.generation == generation && entry.value ? &entry : nullptr;
    }
    std::vector<Entry> m_entries;
    std::vector<uint32_t> m_free;
};

// The sample of the frame time's instant (the static scene): the one
// nearest to time 0.
template <class T>
T const& Nearest(Sampled<T> const& samples)
{
    return samples[motion::NearestIndex(samples, 0.0)].value;
}

// Samples in time order (the motion layer brackets them).
template <class T>
Sampled<T> Sorted(Sampled<T> samples)
{
    std::stable_sort(samples.begin(), samples.end(), [](auto const& a, auto const& b) { return a.time < b.time; });
    return samples;
}

// Descriptions and their conversions (mesh_desc.cpp).
MeshDesc RetainMesh(MeshDesc desc);
SpheresDesc RetainSpheres(SpheresDesc desc);
CurvesDesc RetainCurves(CurvesDesc desc);
InstanceDesc RetainInstance(InstanceDesc desc);
VolumeDesc RetainVolume(VolumeDesc desc);
float FloatAt(BufferView const& v, size_t i);
int IntAt(BufferView const& v, size_t i);
mesh::MeshSource SourceOf(MeshDesc const& desc, std::vector<int> const& counts);
bool VerbatimTriangles(MeshDesc const& desc);
std::unique_ptr<Mesh, mesh::ConvertedMeshDeleter> TriangleMesh(MeshDesc const& desc);
size_t DisplaceTriangleSlots(Mesh& mesh, std::vector<int>& slots, std::vector<Material*> const& materials,
                             mesh::SubdivisionSettings const& subdivision, size_t* displacedSlots);
mesh::Displacers SlotDisplacers(MeshDesc const& desc, size_t faces,
                                std::vector<std::shared_ptr<Material>> const& slotMaterials);
bool Deforms(MeshDesc const& desc);
bool PointsAt(MeshDesc const& desc, double time, double timeCodesPerSecond, std::vector<float>& out);
bool NormalsAt(MeshDesc const& desc, double time, std::vector<float>& out);

struct GeometryDeleter {
    void operator()(Geometry* geometry) const
    {
        if (!geometry) return;
        if (geometry->geom) rtcReleaseGeometry(geometry->geom);
        delete geometry->transform;
        delete geometry;
    }
};

} // namespace scene_detail

// ── Revisions and what they share
//
// A revision is the SceneManager devices render and everything it points
// to. Revisions share what did not change, as the Hydra delegate's snapshot
// banks do: mesh conversions with their Embree geometry and prototype
// scenes (ShapeStorage, pooled by the conversion's inputs: the prototype
// pool), sphere prototypes, compiled materials, the environments and lights,
// and for lighting edits the top-level acceleration structure (TopLevel).
// The scene keeps the published revision and the one before it (the spare
// bank): when nothing renders the spare any more and its placements are the
// same instances, a commit updates it in place (transforms, visibility,
// materials, primvars) instead of building a new revision. Without such a
// spare (the first edit, or a spare still held), a copy of the published
// revision that shares its Embree geometry is updated in place. The meshes in
// world space beside Embree instances have an Embree scene of their own
// (MeshLevel), which revisions share while they place the same ones.

// A mesh's conversion for one set of inputs (ShapeKey).
struct ShapeStorage {
    std::unique_ptr<Mesh, mesh::ConvertedMeshDeleter> mesh;  // null: no triangles
    mesh::SharedFaceTable coarseFaces;
    std::vector<int> triangleSlots;  // per triangle (empty: from the faces)
    bool verbatim = false;           // a triangle list taken as given
    bool instanced = false;          // placed through Embree instances of `scene`
    RTCScene scene = nullptr;        // instanced: the prototype scene
    bool embree = false;             // the Embree geometry (and scene) exists
    BufferView faceSlots;            // the mesh's faceMaterialSlots
    // The materials of the key, alive while the entry is: their addresses
    // are part of the key.
    std::vector<std::shared_ptr<Material>> keyMaterials;
    // The per-triangle bindings made (BindingOf) by their slot materials:
    // placements of the shape with the same materials share the table, also
    // when placements of other materials come between them.
    std::map<std::vector<Material*>, TriangleMaterials> bindings;
    // How it was converted, to convert it again at another time when the
    // mesh deforms (point samples or velocities; docs/motion_blur.md).
    struct Conversion {
        MeshDesc desc;
        std::vector<int> counts;
        std::vector<std::shared_ptr<Material>> slotMaterials;  // of a mesh they displace (SlotDisplacers)
        int level = 0;
        bool flatten = false;
        Matrix4d world;
        mesh::SubdivisionSettings subdivision;
        bool tangentFree = false;  // prism:geometry:sharedTangents auto: every material bound to the shape reads no tangent frame
        // A refined surface's refinement: its steps are evaluated through
        // its stencils (mesh::Reevaluate) instead of converted again.
        std::shared_ptr<const mesh::Reevaluation> reevaluation;
    };
    std::optional<Conversion> conversion;  // set for meshes that deform
    std::shared_ptr<const motion::Deformer> deformer;

    ~ShapeStorage()
    {
        if (scene) rtcReleaseScene(scene);
        if (mesh && mesh->geom) {
            rtcReleaseGeometry(mesh->geom);
            mesh->geom = nullptr;
        }
    }
};

// What a mesh's conversion depends on. Material addresses stand for the
// materials (ShapeStorage keeps them alive); worlds compare bit for bit.
struct ShapeKey {
    uint64_t mesh = 0, version = 0;
    std::vector<Material const*> slotMaterials;  // of a mesh they displace
    int level = 0;
    bool instanced = false;
    bool baked = false;  // world-space conversion: `world` is part of the key
    bool tangentFree = false;  // merged (prism:geometry:sharedTangents auto)
    std::array<uint64_t, 16> world{};
    auto operator<=>(ShapeKey const&) const = default;
};

struct SphereStorage {
    std::unique_ptr<Geometry, scene_detail::GeometryDeleter> geometry;
    RTCScene scene = nullptr;
    std::shared_ptr<const motion::Deformer> deformer;  // centres with samples
    bool deformationReported = false;                  // curves: their samples gave a diagnostic
    ~SphereStorage()
    {
        if (scene) rtcReleaseScene(scene);
    }
};

// Meshes in world space in the order of their placement ids, which are their
// geometry ids in the Embree scene that holds them.
using WorldMeshes = std::vector<std::pair<unsigned, RTCGeometry>>;

// The world-space meshes of revisions that also place Embree instances
// (SceneManager::meshScene): committed once and never edited, so a commit that
// changes only instances keeps their BVH.
struct MeshLevel {
    RTCScene scene = nullptr;
    WorldMeshes meshes;
    ~MeshLevel()
    {
        if (scene) rtcReleaseScene(scene);
    }
};

// The top-level Embree scene of one or more revisions (lighting edits share it).
struct TopLevel {
    RTCScene scene = nullptr;
    // The world-space meshes: of a revision without instances in `scene` (null
    // geometry: detached since), of one with instances beside it.
    WorldMeshes meshes;
    std::shared_ptr<const MeshLevel> apart;
    ~TopLevel()
    {
        if (scene) rtcReleaseScene(scene);
    }
};

struct EnvironmentStorage {
    std::vector<std::unique_ptr<Texture<Color3>>> textures;
    std::vector<std::unique_ptr<Environment>> environments;
    Environment* environment = nullptr;
    bool black = true;  // `environment` is the black background (no environment)
};

struct LightStorage {
    std::vector<SceneLight> lights;
    // Per light: its transform samples when it moves (empty: it does not),
    // and the transform its SceneLight was made with (motion::LightMotion).
    std::vector<Sampled<Matrix4d>> motion;
    std::vector<Matrix4d> placed;
    revision::LinkCategories<std::string> lightCategories, shadowCategories;
};

struct DefaultDomeStorage {
    std::shared_ptr<const color::ColorManagement> colorManagement;
    std::string path;
    std::unique_ptr<Texture<Color3>> texture;
    std::unique_ptr<Environment> dome;
};

struct Revision {
    std::unique_ptr<SceneManager> manager;
    std::shared_ptr<TopLevel> top;           // owns manager->scene and meshScene
    PlacedTable placed;                      // by Embree geometry id; hidden ones are not attached
    scene_detail::InstanceRecords instances; // as this revision places them
    std::vector<std::shared_ptr<Material>> materials;
    std::vector<uint64_t> materialHandles;   // the MaterialId of each of `materials`
    // The materials that declare outputs, with them (material AOVs).
    detail::SceneAccess::MaterialOutputTable materialOutputs;
    std::shared_ptr<EnvironmentStorage> environment;
    std::shared_ptr<LightStorage> lights;
    std::shared_ptr<DefaultDomeStorage> defaultDome;
    std::shared_ptr<const volume::VolumeSet> volumes;
    // What placement `id` reports (none: there is none, or it is hidden).
    std::optional<detail::PlacementInfo> placement(int id) const;
};

struct Scene::Impl {
    std::shared_ptr<RendererContext> context;
    SceneOptions options;
    // The metres per scene unit of the file a loader read
    // (SceneAccess::setFileMetersPerUnit); a positive SceneOptions::
    // metersPerUnit wins.
    std::optional<double> fileMetersPerUnit;
    // The value the metres-per-unit warning was given for (1: none yet).
    double warnedMetersPerUnit = 1.0;
    // The same for the volumes' warning.
    double warnedVolumeMetersPerUnit = 1.0;
    // The (volume, material) pairs reported as no volume material.
    std::set<std::pair<uint64_t, uint64_t>> volumeWarnedMaterials;
    // Instances of volumes warned about their motion.
    std::set<uint64_t> volumeWarnedMotion;
    // The scale of media: 1 in scene media units (every value in scene
    // units), else the scene's metres per unit.
    double metersPerUnit() const
    {
        if (!context || context->mediaUnits() != materials::MediaUnits::Auto) return 1.0;
        const double requested = options.metersPerUnit;
        const double value = requested > 0.0 && std::isfinite(requested) ? requested : fileMetersPerUnit.value_or(1.0);
        return value > 0.0 && std::isfinite(value) ? value : 1.0;
    }
    // Mesh and spheres data with a version that changes with every edit (a
    // conversion's key).
    struct MeshEntry {
        MeshDesc desc;
        uint64_t version = 0;
        // The faces the conversion leaves out (mesh::MalformedFaceCount), counted once per version.
        uint64_t facesChecked = 0;
        size_t malformedFaces = 0;
    };
    struct SpheresEntry {
        SpheresDesc desc;
        uint64_t version = 0;
    };
    struct CurvesEntry {
        CurvesDesc desc;
        uint64_t version = 0;
    };
    scene_detail::Slots<MeshEntry> meshes;
    scene_detail::Slots<SpheresEntry> spheres;
    scene_detail::Slots<CurvesEntry> curves;
    // The prototype's description exists (Error(InvalidArgument) otherwise).
    void checkPrototype(PrototypeId prototype);
    scene_detail::InstanceTable instances;
    // The kinds an edit of an instance dirties: `kinds`, or Volume alone for a
    // volume's (it is no geometry of the acceleration structure).
    static uint32_t instanceEdit(PrototypeId prototype, uint32_t kinds)
    {
        return prototype.kind() == PrototypeId::Kind::Volume ? uint32_t(DirtyKind::Volume) : kinds;
    }
    struct MaterialEntry {
        MaterialDesc desc;
        std::shared_ptr<Material> compiled;  // null: not compiled yet
        // A volume material: what volumes render (surfaces take `compiled`, a grey).
        std::shared_ptr<const material::VolumeShader> volume;
        bool surfaceWarned = false;  // a surface with a volume material was reported
        bool prebuilt = false;
        bool converted = false; // SceneAccess::addConvertedMaterial
        // What is wrong with the material (strict mode): it failed to load, or
        // a texture it names cannot be found or read. Kept with the material,
        // so a strict commit keeps failing until the material changes.
        std::vector<MaterialProblem> problems;
        bool inspected = false;  // a prebuilt material's validity was checked
        // A prebuilt material's outputs that its loader compiled apart from
        // it (addCompiledMaterial), and whether they were reported.
        std::shared_ptr<const MaterialOutputs> outputs;
        bool outputsReported = false;
        bool pending = false;  // its loader still compiles it (SceneAccess::addPendingMaterial)
        // A pending material known, from its source, to be free of the tangent frame: shapes planned
        // ahead of its compile take the tangent independence it will have once compiled.
        bool pendingTangentFree = false;
        std::string label() const { return desc.name.empty() ? std::string("(unnamed)") : desc.name; }
        // Its declared outputs (null: none).
        MaterialOutputs const* declared() const
        {
            if (outputs) return outputs.get();
            return compiled ? compiled->outputs() : nullptr;
        }
        std::shared_ptr<const MaterialOutputs> sharedOutputs() const
        {
            if (outputs) return outputs;
            MaterialOutputs const* own = compiled ? compiled->outputs() : nullptr;
            return own ? std::shared_ptr<const MaterialOutputs>(compiled, own) : nullptr;
        }
    };
    // Problems of no material of the scene (strict mode).
    std::vector<MaterialProblem> looseProblems;
    void inspectMaterials(std::vector<MaterialEntry*> const& entries);
    void checkStrict();
    // Declared outputs of a newly compiled material that are not valid:
    // diagnostics, and problems for strict mode (material_outputs.h, default 5).
    void reportOutputs(MaterialEntry& entry);
    // The declared outputs of a compiled entry as Scene::materialOutputs reports them.
    static std::vector<MaterialOutputInfo> outputInfos(MaterialEntry const& entry);
    scene_detail::Slots<MaterialEntry> materials;
    // The images registered with setImage (created with the first), and the
    // names edited since the last commit.
    std::unique_ptr<detail::ImageSource> images;
    std::set<std::string> changedImages;
    bool mentionsImage(MaterialEntry const& entry, std::set<std::string> const& names) const;
    scene_detail::Slots<LightDesc> lights;
    scene_detail::Slots<EnvironmentDesc> environments;
    struct VolumeEntry {
        // The volume under a material, untransformed, kept while an instance uses it.
        struct Applied {
            std::shared_ptr<const material::VolumeShader> shader;
            float unit = 1.0f;
            volume::MaterialVolumes volumes;
            bool used = false;
        };
        VolumeDesc desc;
        // The fields' grids loaded so far, by name; its instances share them.
        std::map<std::string, std::shared_ptr<const volume::Grid>> grids;
        std::vector<Applied> applied;
    };
    scene_detail::Slots<VolumeEntry> volumes;
    // Sessions read cameras when a render starts, on their own threads, while
    // the scene's writer may edit them: the table has its own lock.
    mutable std::mutex camerasMutex;
    scene_detail::Slots<CameraDesc> cameras;
    // The backdrop (prism/backdrop.h) while one is added: commits render its
    // lights only, and its dome instead of the scene's environments unless
    // sceneEnvironments.
    struct BackdropState {
        uint64_t instance = 0;
        std::set<uint64_t> lights, environments;
        bool sceneEnvironments = false;
        bool neutral = false;  // BackdropLightBounce::Neutral
    };
    std::optional<BackdropState> backdrop;
    detail::SceneRenderSettings renderSettings;
    uint64_t renderSettingsGeneration = 0;
    std::mutex renderMutex;  // the scene's sessions render one at a time
    std::atomic<int> renderWaiters{0};  // RenderLock: renders and commits waiting for it
    // Replaced under the render lock; a progressive session keeps the
    // revision it renders alive (SceneAccess::committedRevision). `spare` is
    // the one before it, updated in place by a later commit when nothing
    // holds it any more.
    std::shared_ptr<Revision> committed, spare;
    std::atomic<uint64_t> revision{0};
    std::vector<Diagnostic> diagnostics;

    // Edits since the last commit (DirtyKind bits), and the version counter.
    uint32_t dirty = 0;
    uint64_t versions = 0;
    // The instances setTransform moved since the last commit, and whether
    // anything else was edited (moveInstances applies moves alone).
    std::vector<uint64_t> movedInstances;
    bool editedBesidesMoves = false;
    // By instance slot, its id in Revision::placed (-1: none); and the ids
    // `spare` has other transforms for than `committed` (none: unknown).
    std::vector<int> placementOfSlot;
    std::optional<std::vector<int>> spareBehind;
    std::shared_ptr<Revision> moveInstances(RTCDevice& device, std::vector<int>& changed, CommitResult& result,
                                            std::function<void()> const& report);
    void publish(std::shared_ptr<Revision> next, std::optional<std::vector<int>> changed, CommitResult& result);
    // Shared by revisions: the grey of geometry without a material, the
    // prototype pool, sphere prototypes, the default dome and the faces
    // meshes refine to (by mesh, version and the slots that displace it).
    std::shared_ptr<Material> grey;
    // Run by the next commit before its materials (SceneAccess::setCommitBarrier).
    std::function<void()> commitBarrier;
    std::map<ShapeKey, std::weak_ptr<ShapeStorage>> shapePool;
    std::map<std::pair<uint64_t, uint64_t>, std::weak_ptr<SphereStorage>> spherePool;
    std::map<std::pair<uint64_t, uint64_t>, std::weak_ptr<SphereStorage>> curvePool;
    std::shared_ptr<DefaultDomeStorage> defaultDome;
    std::map<std::tuple<uint64_t, uint64_t, std::vector<bool>>, std::vector<size_t>> refinementFaces;
    // Domes' importance tables, shared by revisions (and by a dome's moves).
    revision::EnvironmentCache environmentCache;
    std::shared_ptr<ColorTexture> whiteEnvironment = std::make_shared<ColorTexture>(Color3(1));

    void diagnose(DiagnosticLevel level, std::string category, std::string message, bool print = true,
                  bool materialLoadFailed = false)
    {
        if (print) std::cerr << "PrismRT: " << message << '\n';
        diagnostics.push_back({level, std::move(category), std::move(message), materialLoadFailed});
    }
    void edited(DirtyKind kind) { edited(uint32_t(kind)); }
    void edited(uint32_t kinds)
    {
        dirty |= kinds;
        editedBesidesMoves = true;
    }

    std::shared_ptr<Material> compile(MaterialEntry& entry);
    // compile() in three steps, so that commit() compiles MaterialX materials
    // on workers: prepareCompile on the committing thread (built-in
    // materials, the document, the MDL SDK's resource paths), runCompile on
    // any thread (the MDL compilation), finishCompile again on the committing
    // thread in the materials' order (diagnostics, errors).
    struct CompileJob {
        std::string label;
        std::string path;  // the MaterialX document
        std::string materialName;
        std::string libraries, mdlPath;
        MaterialSettings settings;
        mdl::Context* mdlContext = nullptr;
        std::vector<MaterialOutputDesc> outputs;       // declared material outputs
        std::vector<MaterialOutputDesc> sceneOutputs;  // SceneOptions::materialOutputs
        bool converted = false;          // MaterialEntry::converted
        // Class sharing (CompileMode::Shared): compile folded, keeping these.
        std::optional<material::SharedClasses::Kept> shared;
        std::string failure;             // set: failed before or while compiling
        std::exception_ptr notFound;      // an Error(NotFound) to rethrow
        std::shared_ptr<Material> material;
        // A volume material: compiled into `volume`, with `grey` as its material.
        bool isVolume = false;
        std::shared_ptr<const material::VolumeShader> volume;
        std::shared_ptr<Material> grey;
    };
    std::shared_ptr<Material> prepareCompile(MaterialEntry& entry, CompileJob& job);
    static void runCompile(CompileJob& job) noexcept;
    void shareClasses(std::vector<CompileJob>& jobs);
    material::SharedClasses sharedClasses;
    std::set<std::string> classSignatures; // of the jobs so far
    std::shared_ptr<Material> finishCompile(CompileJob& job);
    void compileAll(std::vector<CompileJob>& jobs, std::function<void(size_t)> const& finished);
    CommitResult commit(ProgressCallback const& progress);
    void checkLightingTextures(uint32_t edits);
    std::shared_ptr<EnvironmentStorage> buildEnvironment(std::shared_ptr<const color::ColorManagement> const& color);
    std::shared_ptr<LightStorage> buildLights(color::ColorManagement const& color);
    std::shared_ptr<const volume::VolumeSet> buildVolumes();
    void attach(Revision& revision, unsigned id, RTCDevice device);
    void detach(Revision& revision, unsigned id);
    void placeWorldMeshes(Revision& revision, RTCDevice device);
    uint64_t meshLevelBuilds = 0;  // MeshLevels made (SceneAccess::meshLevelBuilds)
    std::shared_ptr<Revision> copyRevision(Revision const& from, RTCDevice& device, BvhQuality quality);
    // A new SceneManager::state (commits, render settings).
    static uint64_t NewState();
};

} // namespace prism
