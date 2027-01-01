#pragma once

// Internal access to a public prism::Scene for the code in this repository
// (the loader modules and the CLI), not part of the public API: materials the
// modules compile themselves (USD's material service),
// the committed SceneManager the CLI renders, and the render settings that still live on
// SceneManager (deferred: they are shared with the Hydra delegate).

#include "core/internal_export.h"
#include <functional>
#include <prism/scene.h>

#include "mesh/mesh_conversion.h"
#include "texture/texture.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class Material;
class Geometry;
class SceneManager;

namespace prism {
class RendererContext;
class MaterialOutputs;
struct Revision;
}

namespace prism::detail {

// What the id AOVs report for an Embree placement of the committed scene.
struct PlacementInfo {
    InstanceId instance;
    int primId = -1;
    int instanceId = -1;
    uint64_t userData = 0;
    // The mesh's coarse face per triangle (elementId), its revision's; empty:
    // the triangle for triangle lists, none (-1) otherwise.
    prism::mesh::SharedFaceTable const* coarseFaces = nullptr;
    bool triangleList = false;  // a mesh taken as given (glTF, OBJ)
    // The elementId of a hit's primitive.
    int32_t element(int primitive) const
    {
        const size_t faces = coarseFaces ? coarseFaces->size() : 0;
        if (triangleList && faces == 0) return primitive;
        return primitive >= 0 && size_t(primitive) < faces ? int32_t((*coarseFaces)[size_t(primitive)]) : -1;
    }
};

// SceneManager's render settings, applied to
// each committed SceneManager; sessions set them from their RenderSettings
// before they render.
struct SceneRenderSettings {
    int maxDepth = 32;
    int rouletteDepth = 4;
    int maxVolumeDepth = prism::defaults::kMaxVolumeDepth;
    bool environmentSampling = true;
    bool emissiveSphereNee = prism::defaults::kEmissiveSphereNee;
    bool separateDome = prism::defaults::kSeparateDome;
    int rouletteMode = 0;
    int sobolGroups = 4;
    bool domeFolding = false;
    prism::MneeMode mnee = prism::MneeMode::Auto;
    prism::CausticPassMode causticPass = prism::CausticPassMode::Off;
    bool outputAlpha = true; // the image has an alpha channel
    bool domeVisible = true; // to the camera
    prism::TextureFiltering textureFiltering = prism::TextureFiltering::Filtered;
    bool honorDoubleSided = false;
    bool textureStreaming = true;
    int textureSizeLimit = 0;
    int gpuTextureBudgetMiB = 0;
    int gpuTexturePrecision = 8;
    prism::GpuTextureFilter gpuTextureFilter = prism::GpuTextureFilter::Hardware;
    bool operator==(SceneRenderSettings const&) const = default;
};

// A committed revision kept alive by its holder: a progressive session
// renders it while the scene commits the next one.
struct CommittedRevision {
    std::shared_ptr<SceneManager> manager;
    std::shared_ptr<const Revision> scene;
    uint64_t revision = 0;
    // What an Embree geometry id places (none: nothing).
    PRISM_INTERNAL_API std::optional<PlacementInfo> placement(unsigned geometryId) const;
    // The geometry id `instance` is placed as (-1: it is not).
    PRISM_INTERNAL_API int placementOf(InstanceId instance) const;
    // The geometry a placement's prototype owns (null: no such placement).
    PRISM_INTERNAL_API Geometry const* prototypeGeometry(unsigned geometryId) const;
};

// The render lock of a scene (its sessions render one at a time, and a
// commit replaces the revision under it). It counts who waits for it, so a
// progressive session that holds it across passes yields to them at its pass
// boundaries (yield()).
class PRISM_INTERNAL_API RenderLock {
public:
    explicit RenderLock(Scene const& scene);
    RenderLock(std::mutex& mutex, std::atomic<int>& waiters);
    ~RenderLock();
    RenderLock(RenderLock const&) = delete;
    RenderLock& operator=(RenderLock const&) = delete;
    void lock();
    void unlock();
    // Lets a waiting render or commit go first, then locks again; true when
    // it did.
    bool yield();

private:
    std::mutex& m_mutex;
    std::atomic<int>& m_waiters;
    bool m_locked = false;
};

struct PRISM_INTERNAL_API SceneAccess {
    static RendererContext& context(Scene const& scene);
    // The scene's implementation (src/scene, e.g. the backdrop helpers).
    static Scene::Impl& impl(Scene const& scene);
    // A Scene handle without a scene (a hosted session's, which renders its
    // front end's revisions); only copied and destroyed.
    static Scene detached();
    // A material whose document a loader converted from the scene's own
    // material (glTF, OBJ): with CompileMode::Auto it compiles as with Shared.
    static MaterialId addConvertedMaterial(Scene& scene, MaterialDesc const& desc);
    // A material the caller compiled (or a built-in one): the scene holds
    // it while any revision uses it. A null material is rejected.
    // `outputs`: its declared outputs when the material's own are not them
    // (outputs a loader compiled apart from the material, src/material/material_output_values.h).
    static MaterialId addCompiledMaterial(Scene& scene, std::shared_ptr<Material> material, std::string name,
                                          std::shared_ptr<const MaterialOutputs> outputs = nullptr);
    // A material its loader is still compiling: placements may bind it, and the commit barrier
    // resolves it (resolvePendingMaterial, with the material, its name and outputs) or removes it.
    // `tangentFree`: the compiled material will be free of the tangent frame (its loader read
    // that from the material's source), so shapes converted ahead of the compile share tangents
    // as the commit will.
    static MaterialId addPendingMaterial(Scene& scene, std::string name, bool tangentFree = false);
    static void resolvePendingMaterial(Scene& scene, MaterialId id, std::shared_ptr<Material> material,
                                       std::string name, std::shared_ptr<const MaterialOutputs> outputs = nullptr);
    // Called by the scene's next commit, once, before its materials: a loader finishes its
    // materials there (pending ones resolved, placements edited), while the commit converts the
    // shapes it can plan without them. Replaces an earlier barrier not run yet.
    static void setCommitBarrier(Scene& scene, std::function<void(Scene&)> barrier);
    static void setRenderSettings(Scene& scene, SceneRenderSettings const& settings);
    // A name for the content of a scene that no scene had yet (SceneManager::state).
    static uint64_t newState();
    // The metres per scene unit of the file a loader reads (the USD stage's
    // metersPerUnit, 0.01 when unauthored; glTF and OBJ 1), used in auto
    // media units unless SceneOptions::metersPerUnit is positive; the next
    // commit applies it. metersPerUnit(): the value commits use (1 in scene
    // media units).
    static void setFileMetersPerUnit(Scene& scene, double metersPerUnit);
    static double metersPerUnit(Scene const& scene);
    // The settings last set and a counter of their changes (each
    // setRenderSettings), so sessions see another session's change.
    static SceneRenderSettings const& renderSettings(Scene const& scene);
    static uint64_t renderSettingsGeneration(Scene const& scene);
    // The scene's instances and lights: what a loader added is the difference
    // of the lists before and after it.
    static std::vector<InstanceId> instances(Scene const& scene);
    static std::vector<LightId> lights(Scene const& scene);
    // Held by the scene's sessions while they render: one at a time per
    // scene (the render settings above live on the committed revision).
    static std::mutex& renderMutex(Scene const& scene);
    static std::atomic<int>& renderWaiters(Scene const& scene);
    // The last committed revision, kept alive by the result; call with the
    // render lock held. Throws when nothing is committed.
    static CommittedRevision committedRevision(Scene const& scene);
    // The last committed revision's scene; throws when nothing is committed.
    static SceneManager& committed(Scene& scene);
    // What an Embree geometry id of the committed scene places (none: nothing).
    static std::optional<PlacementInfo> placement(Scene const& scene, unsigned geometryId);
    // The materials of the committed revision that declare outputs, with
    // them (empty: none, or nothing committed); call with the render lock held.
    using MaterialOutputTable = std::vector<std::pair<Material const*, std::shared_ptr<const MaterialOutputs>>>;
    static MaterialOutputTable committedMaterialOutputs(Scene const& scene);
    // A material as the committed revision holds it; throws
    // Error(InvalidArgument) when it is not committed (new or edited since
    // the last commit). Call with the render lock held.
    static Material* committedMaterial(Scene const& scene, MaterialId material);
    // How often commits built the BVH of the world-space meshes beside
    // instances (SceneManager::meshScene).
    static uint64_t meshLevelBuilds(Scene const& scene);
};

} // namespace prism::detail
