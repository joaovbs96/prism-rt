// Internal access to a scene (scene_internal.h): its context, render
// settings and render lock, and the committed revision's materials and
// placements.

#include "scene_impl.h"

#include <cmath>

namespace prism {

using namespace scene_detail;

// ── Internal access

namespace detail {

RendererContext& SceneAccess::context(Scene const& scene) { return *scene.m_impl->context; }

Scene::Impl& SceneAccess::impl(Scene const& scene) { return *scene.m_impl; }

Scene SceneAccess::detached() { return Scene(nullptr); }

MaterialId SceneAccess::addConvertedMaterial(Scene& scene, MaterialDesc const& desc)
{
    const MaterialId id = scene.addMaterial(desc);
    scene.m_impl->materials.get(id.v, "material").converted = true;
    return id;
}

MaterialId SceneAccess::addCompiledMaterial(Scene& scene, std::shared_ptr<Material> material, std::string name,
                                            std::shared_ptr<const MaterialOutputs> outputs)
{
    if (!material) Throw(ErrorCode::InvalidArgument, "a compiled material is null");
    Scene::Impl::MaterialEntry entry;
    entry.desc.name = std::move(name);
    entry.compiled = std::move(material);
    entry.outputs = std::move(outputs);
    entry.prebuilt = true;
    return MaterialId{scene.m_impl->materials.add(std::move(entry))};
}

MaterialId SceneAccess::addPendingMaterial(Scene& scene, std::string name, bool tangentFree)
{
    Scene::Impl::MaterialEntry entry;
    entry.desc.name = std::move(name);
    entry.pending = true;
    entry.pendingTangentFree = tangentFree;
    const MaterialId id{scene.m_impl->materials.add(std::move(entry))};
    scene.m_impl->edited(DirtyKind::Material);
    return id;
}

void SceneAccess::resolvePendingMaterial(Scene& scene, MaterialId id, std::shared_ptr<Material> material,
                                         std::string name, std::shared_ptr<const MaterialOutputs> outputs)
{
    if (!material) Throw(ErrorCode::InvalidArgument, "a compiled material is null");
    Scene::Impl::MaterialEntry& entry = scene.m_impl->materials.get(id.v, "material");
    if (!entry.pending) Throw(ErrorCode::InvalidArgument, "the material is not pending");
    entry.desc.name = std::move(name);
    entry.compiled = std::move(material);
    entry.outputs = std::move(outputs);
    entry.prebuilt = true;
    entry.pending = false;
    scene.m_impl->edited(DirtyKind::Material);
}

void SceneAccess::setCommitBarrier(Scene& scene, std::function<void(Scene&)> barrier)
{
    if (!barrier) {
        scene.m_impl->commitBarrier = nullptr;
        return;
    }
    // A handle made when it runs: the scene does not keep itself alive through its barrier.
    scene.m_impl->commitBarrier = [weak = std::weak_ptr<Scene::Impl>(scene.m_impl),
                                   barrier = std::move(barrier)] {
        if (auto impl = weak.lock()) {
            Scene handle(std::move(impl));
            barrier(handle);
        }
    };
}

uint64_t SceneAccess::newState() { return Scene::Impl::NewState(); }

void SceneAccess::setRenderSettings(Scene& scene, SceneRenderSettings const& settings)
{
    SceneRenderSettings& held = scene.m_impl->renderSettings;
    held.outputAlpha = settings.outputAlpha;
    held.domeVisible = settings.domeVisible;
    const bool onlyBackground = held == settings;
    held = settings;
    if (auto& revision = scene.m_impl->committed) {
        SceneManager& manager = *revision->manager;
        // The background reaches the devices only through glass.
        const bool transparent = manager.transparentBackground();
        manager.setBackgroundView({settings.outputAlpha, settings.domeVisible, scene.m_impl->backdrop.has_value()});
        if (onlyBackground && manager.transparentBackground() == transparent) return;
        // Other settings: devices convert the scene again.
        manager.state = Scene::Impl::NewState();
        manager.moves.reset();
        manager.max_depth = settings.maxDepth;
        manager.rr_min_depth = settings.rouletteDepth;
        manager.max_volume_depth = settings.maxVolumeDepth;
        manager.environmentSampling = settings.environmentSampling;
        manager.emissiveSphereNee = settings.emissiveSphereNee;
        manager.separateDome = settings.separateDome;
        manager.rouletteMode = settings.rouletteMode;
        manager.sobolGroups = settings.sobolGroups;
        manager.domeFolding = settings.domeFolding;
        manager.mneeMode = settings.mnee;
        manager.causticPassMode = settings.causticPass;
        manager.textureFiltering = settings.textureFiltering;
        manager.honorDoubleSided = settings.honorDoubleSided;
        manager.textureStreaming = settings.textureStreaming;
        manager.textureSizeLimit = settings.textureSizeLimit;
        manager.gpuTextureBudgetMiB = settings.gpuTextureBudgetMiB;
        manager.gpuTexturePrecision = settings.gpuTexturePrecision;
        manager.gpuTextureFilter = settings.gpuTextureFilter;
    }
    ++scene.m_impl->renderSettingsGeneration;
}

void SceneAccess::setFileMetersPerUnit(Scene& scene, double metersPerUnit)
{
    if (!(metersPerUnit > 0.0) || !std::isfinite(metersPerUnit)) return;
    scene.m_impl->fileMetersPerUnit = metersPerUnit;
}

double SceneAccess::metersPerUnit(Scene const& scene) { return scene.m_impl->metersPerUnit(); }

SceneRenderSettings const& SceneAccess::renderSettings(Scene const& scene) { return scene.m_impl->renderSettings; }
uint64_t SceneAccess::renderSettingsGeneration(Scene const& scene) { return scene.m_impl->renderSettingsGeneration; }
std::mutex& SceneAccess::renderMutex(Scene const& scene) { return scene.m_impl->renderMutex; }

std::vector<InstanceId> SceneAccess::instances(Scene const& scene)
{
    std::vector<InstanceId> ids;
    scene.m_impl->instances.forEach([&](uint64_t id, InstanceTable::Instance const&) { ids.push_back(InstanceId{id}); });
    return ids;
}

std::vector<LightId> SceneAccess::lights(Scene const& scene)
{
    std::vector<LightId> ids;
    scene.m_impl->lights.forEach([&](uint64_t id, LightDesc&) { ids.push_back(LightId{id}); });
    return ids;
}

SceneManager& SceneAccess::committed(Scene& scene)
{
    if (!scene.m_impl->committed) Throw(ErrorCode::InvalidArgument, "the scene has not been committed");
    return *scene.m_impl->committed->manager;
}

std::atomic<int>& SceneAccess::renderWaiters(Scene const& scene) { return scene.m_impl->renderWaiters; }

CommittedRevision SceneAccess::committedRevision(Scene const& scene)
{
    auto const& revision = scene.m_impl->committed;
    if (!revision) Throw(ErrorCode::InvalidArgument, "the scene has not been committed");
    CommittedRevision result;
    result.manager = std::shared_ptr<SceneManager>(revision, revision->manager.get());
    result.scene = revision;
    result.revision = scene.m_impl->revision.load();
    return result;
}

std::optional<PlacementInfo> CommittedRevision::placement(unsigned geometryId) const
{
    return scene ? scene->placement(int(geometryId)) : std::nullopt;
}

int CommittedRevision::placementOf(InstanceId instance) const
{
    for (int id = 0; scene && id < scene->placed.size(); ++id) {
        const uint32_t slot = scene->placed[id].instance;
        if (scene->instances.handle(slot) == instance.v) return scene->instances.visible(slot) ? id : -1;
    }
    return -1;
}

Geometry const* CommittedRevision::prototypeGeometry(unsigned geometryId) const
{
    if (!scene || int(geometryId) >= scene->placed.size()) return nullptr;
    const PlacedTable::Placed placed = scene->placed[int(geometryId)];
    if (placed.shape) return placed.shape->mesh.get();
    return placed.spheres ? placed.spheres->geometry.get() : nullptr;
}

RenderLock::RenderLock(Scene const& scene)
    : RenderLock(SceneAccess::renderMutex(scene), SceneAccess::renderWaiters(scene))
{
}

RenderLock::RenderLock(std::mutex& mutex, std::atomic<int>& waiters) : m_mutex(mutex), m_waiters(waiters) { lock(); }

RenderLock::~RenderLock()
{
    if (m_locked) m_mutex.unlock();
}

void RenderLock::lock()
{
    m_waiters.fetch_add(1);
    m_mutex.lock();
    m_waiters.fetch_sub(1);
    m_locked = true;
}

void RenderLock::unlock()
{
    m_locked = false;
    m_mutex.unlock();
}

bool RenderLock::yield()
{
    const int waiting = m_waiters.load();
    if (waiting == 0) return false;
    unlock();
    // Until one of them has the lock (or a second passed: one may have
    // given up waiting), then queue again.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (m_waiters.load() >= waiting && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    lock();
    return true;
}

SceneAccess::MaterialOutputTable SceneAccess::committedMaterialOutputs(Scene const& scene)
{
    auto const& revision = scene.m_impl->committed;
    return revision ? revision->materialOutputs : MaterialOutputTable{};
}

Material* SceneAccess::committedMaterial(Scene const& scene, MaterialId material)
{
    auto const& revision = scene.m_impl->committed;
    if (!revision) Throw(ErrorCode::InvalidArgument, "the scene has not been committed");
    // The committed revision's record, not the edit-side table, which the
    // scene's writer may change while a session renders.
    for (size_t i = 0; i < revision->materialHandles.size() && i < revision->materials.size(); ++i)
        if (revision->materialHandles[i] == material.v && revision->materials[i])
            return revision->materials[i].get();
    Throw(ErrorCode::InvalidArgument, "the material is not committed (commit the scene after adding or editing it)");
}

uint64_t SceneAccess::meshLevelBuilds(Scene const& scene) { return scene.m_impl->meshLevelBuilds; }

std::optional<PlacementInfo> SceneAccess::placement(Scene const& scene, unsigned geometryId)
{
    auto const& revision = scene.m_impl->committed;
    return revision ? revision->placement(int(geometryId)) : std::nullopt;
}

} // namespace detail

} // namespace prism
