#include "scene_bridge.h"
#include "scene_bridge_impl.h"
#include "backdrop_scene_index.h"
#include "render_buffer.h"
#include "core/load_profile.h"
#include "core/progress.h"
#include "renderer/runtime.h"
#include "texture/texture_service.h"

#include "pxr/usd/ar/resolver.h"
#include "pxr/usd/ar/resolverContextBinder.h"
#include "pxr/imaging/hd/renderThread.h"
#include "pxr/imaging/hd/tokens.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <thread>
#include <type_traits>
#include <unordered_set>
#include <utility>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::hydra {
namespace {
// The host has been quiet (no Execute, scene notice or settings change) for
// this long while preparation is pending: the worker continues it. Hosts that drive Execute every frame
// (usdview while it renders) never wait that long.
constexpr auto kBackgroundIdle = std::chrono::milliseconds(100);
// The worker's poll interval while a conversion job runs.
constexpr auto kBackgroundPoll = std::chrono::milliseconds(5);
}

bool CameraStatesIdentical(CameraState const &a, CameraState const &b)
{
    auto const sameBits = [](auto const &x, auto const &y) {
        static_assert(std::is_trivially_copyable_v<std::remove_cvref_t<decltype(x)>>);
        return std::memcmp(&x, &y, sizeof(x)) == 0;
    };
    return sameBits(a.worldToView, b.worldToView) &&
        sameBits(a.projection, b.projection) &&
        sameBits(a.nearClip, b.nearClip) && sameBits(a.farClip, b.farClip) &&
        sameBits(a.fStop, b.fStop) && sameBits(a.focalLength, b.focalLength) &&
        sameBits(a.focusDistance, b.focusDistance) &&
        a.orthographic == b.orthographic &&
        sameBits(a.linearExposureScale, b.linearExposureScale) &&
        sameBits(a.shutterOpen, b.shutterOpen) && sameBits(a.shutterClose, b.shutterClose) &&
        a.path == b.path && a.cameraToWorldSamples == b.cameraToWorldSamples;
}

float MediaScale(RenderSettings const &settings)
{
    if (settings.mediaUnits != prism::materials::MediaUnits::Auto) return 1.0f;
    return settings.metersPerUnit > 0.0f ? settings.metersPerUnit
                                         : float(prism::materials::kUsdFallbackMetersPerUnit);
}

SceneBridge::SceneBridge(HdSceneIndexBaseRefPtr sceneIndex, HdRenderThread *thread,
                         std::shared_ptr<RenderDrive> drive)
    : _impl(std::make_unique<Impl>(std::move(sceneIndex), thread, std::move(drive)))
{
    // The delegate's colour management (its renderer's) is the default
    // settings' (Impl::InitialColor). Likewise the SSS fallback
    // (prism:materials:sssFallback).
    _impl->renderer->setSssFallback(_impl->settings.sssFallback);
    _impl->renderer->setMaterialxRepairs(_impl->settings.materialxRepairs);
    _impl->renderer->setUntaggedColors(_impl->settings.untaggedColors);
    _impl->renderer->setMediaUnits(_impl->settings.mediaUnits);
    _impl->renderer->setCacheEnabled(_impl->settings.cacheEnabled);
}
void SceneBridge::SetCardPresentation(std::shared_ptr<CardPresentation> presentation)
{
    _impl->cardPresentation = std::move(presentation);
}
SceneBridge::~SceneBridge()
{
    Shutdown();
    // Render() retains a local snapshot but continues to read Impl state and
    // buffers throughout the callback. Quiesce it before Impl tears either
    // down, including for owners other than PrismTaskDelegate.
    if (_impl && _impl->renderThread)
        _impl->renderThread->StopRender();
    prism::load_profile::Scope profile("teardown.bridge");
    _impl.reset();
}

void SceneBridge::Shutdown()
{
    if (!_impl) return;
    {
        std::lock_guard lock(_impl->mutex);
        _impl->workerStop = true;
        if (_impl->buildCancel)
            _impl->buildCancel->store(true, std::memory_order_relaxed);
    }
    _impl->workerWake.notify_all();
    if (_impl->worker.joinable()) _impl->worker.join();
    _impl->CancelPreparationJobs();
}

void SceneBridge::Stop()
{
    Impl::HostDrive drive(*_impl);
    {
        std::lock_guard lock(_impl->mutex);
        _impl->hostStopped = true;
    }
    _impl->hostBoost.Restore();
    _impl->renderThread->StopRender();
}

void SceneBridge::NoteHostExecute()
{
    HostThreadPriority priority;
    bool interactive;
    {
        std::lock_guard lock(_impl->mutex);
        priority = _impl->settings.hostThreadPriority;
        interactive = _impl->settings.enableInteractive;
    }
    // Render() restores the thread after it marks the render converged.
    _impl->hostBoost.NoteExecute(priority, [&] {
        return interactive && !_converged.load() && !_impl->renderThread->IsPauseRequested();
    });
}

void SceneBridge::RestoreHostThread() { _impl->hostBoost.Restore(); }

void SceneBridge::WaitForPreview()
{
    // PRISM_HYDRA_WAIT_FOR_PREVIEW=0: the host draws what is published, the
    // preview of an earlier camera while the camera moves.
    const char *value = std::getenv("PRISM_HYDRA_WAIT_FOR_PREVIEW");
    const bool enabled = !value || std::strcmp(value, "0") != 0;
    std::unique_lock lock(_impl->mutex);
    if (!std::exchange(_impl->previewWaitDue, false) || !enabled || !_impl->previewWait.Waits() ||
        _impl->renderThread->IsPauseRequested())
        return;
    const uint64_t wanted = _impl->cameraRevision;
    auto const start = std::chrono::steady_clock::now();
    // The run publishes the preview, or ends without one (a failure, a stop,
    // a newer camera from another thread). A start or a stop that never
    // becomes a run, and a device that hangs, end at the limit.
    const bool ended = _impl->previewWake.wait_until(lock, start + PreviewWaitPolicy::kLimit, [&] {
        return _impl->endedCameraRevision >= wanted ||
            (_impl->lastPublishedFrame && _impl->lastPublishedFrame->cameraRevision >= wanted);
    });
    ++_impl->previewWaits;
    if (!ended) {
        ++_impl->previewWaitTimeouts;
        _impl->previewWait.TimedOut();
    }
    _impl->previewWaitMilliseconds = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
}

void SceneBridge::MarkSceneDirty()
{
    MarkSceneDirty(SceneDirtyKind::Unknown);
}

void SceneBridge::MarkSceneDirty(SceneDirtyKind kind, SdfPath const &path)
{
    MarkScenePathsDirty(kind, path.IsEmpty() ? SdfPathVector{} : SdfPathVector{path});
}

void SceneBridge::MarkScenePathsDirty(SceneDirtyKind kind, SdfPathVector const &paths)
{
    MarkSceneDirtyBatch({{kind, paths, {}}});
}

void SceneBridge::MarkSceneDirtyBatch(std::vector<SceneDirtyNotice> const &notices)
{
    if (notices.empty()) return;
    struct Group {
        std::unordered_set<SdfPath, SdfPath::Hash> paths;
        bool allPaths = false;
        std::string reason;
        std::vector<StructuralChange> structuralChanges;
    };
    std::map<SceneDirtyKind, Group> groups;
    for (auto const &notice : notices) {
        auto &group = groups[notice.kind];
        group.allPaths |= notice.paths.empty();
        group.paths.insert(notice.paths.begin(), notice.paths.end());
        group.structuralChanges.insert(group.structuralChanges.end(),
            notice.structuralChanges.begin(),notice.structuralChanges.end());
        if (notice.kind == SceneDirtyKind::Structure && notice.structuralChanges.empty())
            group.structuralChanges.push_back({StructuralChange::Operation::Unknown,
                notice.paths.empty() ? SdfPath{} : notice.paths.front(),{},{},true});
        if (group.reason.empty())
            group.reason = !notice.reason.empty() ? notice.reason :
                (notice.paths.empty() ? "unknown dirty locator" :
                                       notice.paths.front().GetString());
    }
    Impl::HostDrive drive(*_impl);
    _impl->renderThread->StopRender();
    std::lock_guard lock(_impl->mutex);
    // A sleeping preparation worker has work again, once the host is quiet.
    _impl->lastHostActivity = std::chrono::steady_clock::now();
    _impl->workerWake.notify_all();
    // A running lighting-only build finishes: Prepare publishes it even
    // when newer dome edits follow, so a dome dragged faster than a build
    // takes still shows its intermediate states. A running spare bank
    // finishes too: without it the next lighting build converts the whole
    // scene, and so does every build of a drag whose edits keep cancelling
    // the spare each full build launches. Any other edit cancels either.
    const bool lightingOnlyEdit = groups.size() == 1 &&
        groups.begin()->first == SceneDirtyKind::Environment;
    // The first scene's build also finishes: a host light that follows the
    // camera is edited with every move, and nothing shows until that build ends.
    const bool finishes = _impl->buildLightingOnly || _impl->buildIsSpare || !_impl->snapshot;
    if (_impl->buildCancel && !(lightingOnlyEdit && finishes))
        _impl->buildCancel->store(true, std::memory_order_relaxed);
    _impl->sceneDirty = true;
    ++_impl->requestedGeneration;
    for (auto &[kind, group] : groups) {
        if (group.allPaths) group.paths.clear();
        _impl->dirtyAllPaths |= group.allPaths;
        std::string structuralReason;
        const bool structuralEligible = kind == SceneDirtyKind::Structure &&
            _EligibleStructuralChanges(_impl->retainedSceneCache,_impl->sceneIndex,
                group.structuralChanges,_impl->settings.sphereBatching,&structuralReason,&_impl->nativePrototypeRoots);
        _impl->dirtyJournal.push_back({_impl->requestedGeneration,
            static_cast<unsigned int>(kind), group.paths, group.structuralChanges,
            structuralEligible,structuralReason});
        if (kind == SceneDirtyKind::Structure) {
            _impl->dirtyStructuralSafe &= structuralEligible;
            _impl->dirtyStructuralChanges.insert(_impl->dirtyStructuralChanges.end(),
                group.structuralChanges.begin(),group.structuralChanges.end());
            if (_impl->canonicalIdsInitialized) {
                SdfPathVector reserve;
                for (auto const &change : group.structuralChanges)
                    if (_GeometryLeafType(change.newType)) reserve.push_back(
                        change.operation == StructuralChange::Operation::Rename ? change.newPath : change.path);
                std::sort(reserve.begin(),reserve.end());
                for (auto const &path : reserve) {
                    PrimKey key{path,{}};
                    if (!_impl->canonicalPrimIds.contains(key))
                        _impl->canonicalPrimIds.emplace(key,static_cast<int>(_impl->canonicalPrimIds.size()));
                }
            }
        }
        _impl->dirtyKinds |= static_cast<unsigned int>(kind);
        _impl->dirtyPaths.insert(group.paths.begin(), group.paths.end());
        switch (kind) {
        case SceneDirtyKind::Placement: ++_impl->placementInvalidations; break;
        case SceneDirtyKind::Prototype: ++_impl->prototypeInvalidations; break;
        case SceneDirtyKind::Material:
            ++_impl->materialInvalidations;
            _impl->lastMaterialEdit = std::chrono::steady_clock::now();
            if (!_impl->hostMaterialEditKnown || _impl->hostMaterialEditPrepare != _impl->prepareCalls) {
                // A new edit: the notices of one Prepare interval are one.
                _impl->rapidMaterialEdits = _impl->hostMaterialEditKnown &&
                    _impl->lastMaterialEdit - _impl->lastHostMaterialEdit <
                        std::chrono::milliseconds(_impl->settings.refinementDelayMs);
                _impl->lastHostMaterialEdit = _impl->lastMaterialEdit;
                _impl->hostMaterialEditPrepare = _impl->prepareCalls;
                _impl->hostMaterialEditKnown = true;
            }
            break;
        case SceneDirtyKind::Environment: ++_impl->environmentInvalidations; break;
        default: ++_impl->conservativeRebuilds; break;
        }
        if (_impl->snapshot && _impl->materialService) {
            // Keep resource invalidation attached to its own dirty kind.
            if (kind == SceneDirtyKind::Material) {
                if (group.paths.empty())
                    _impl->materialService->InvalidateAssociations({}, true);
                for (auto const &path : group.paths)
                    _impl->materialService->InvalidateResources(path, true);
            } else if (kind == SceneDirtyKind::Structure || kind == SceneDirtyKind::Unknown) {
                if (group.paths.empty())
                    _impl->materialService->InvalidateAssociations({}, true);
                for (auto const &path : group.paths)
                    _impl->materialService->InvalidateAssociations(path, true);
            }
        }
    }
    auto reason = groups.find(SceneDirtyKind::Unknown);
    if (reason == groups.end()) reason = groups.find(SceneDirtyKind::Structure);
    if (reason == groups.end()) reason = groups.begin();
    _impl->lastRebuildReason = reason->second.reason;
    if (prism::load_profile::Enabled()) {
        std::string kinds;
        for (auto const &[kind, group] : groups)
            kinds += std::to_string(static_cast<unsigned int>(kind)) + ":" +
                std::to_string(group.paths.size()) + (group.allPaths ? "(all)" : "") + ",";
        prism::load_profile::Mark("scene.dirty",
            "generation=" + std::to_string(_impl->requestedGeneration) +
            " building=" + std::to_string(_impl->buildingGeneration) +
            " kinds=" + kinds + " reason=" + reason->second.reason);
    }
    _converged.store(false);
}

bool SceneBridge::ReloadResource(std::string const &path)
{
    if (path.empty()) return false;
    std::vector<std::string> spellings{path};
    ArResolverContext context;
    {
        std::lock_guard lock(_impl->mutex);
        context = _impl->captureResolverContext;
    }
    try {
        ArResolverContextBinder binder(context);
        const std::string resolved = ArGetResolver().Resolve(path).GetPathString();
        if (!resolved.empty() && resolved != path) spellings.push_back(resolved);
    } catch (std::exception const &) {
    }
    // Spellings of one file share a key; each file is reloaded once.
    std::vector<std::pair<std::string, std::string>> files;
    for (auto const &spelling : spellings) {
        const std::string key = MaterialService::ResourceKey(spelling);
        if (std::none_of(files.begin(), files.end(),
                         [&](auto const &file) { return file.first == key; }))
            files.emplace_back(key, spelling);
    }
    std::set<SdfPath> materials, lights;
    {
        std::lock_guard lock(_impl->mutex);
        for (auto const &[key, spelling] : files) {
            try {
                // Advances the texture service's generation for the file, so
                // the next preparation hashes its bytes again whatever its
                // size and modification time.
                if (_impl->materialService) {
                    // A back-surface variant (a property path) refreshes as its material.
                    for (SdfPath const &material : _impl->materialService->ReloadResource(spelling))
                        materials.insert(material.GetPrimPath());
                } else {
                    prism::TextureService::Acquire()->invalidate(prism::Utf8Path(spelling));
                }
            } catch (std::exception const &error) {
                TF_WARN("PrismRT: reloading '%s' failed: %s", spelling.c_str(), error.what());
            }
            for (Snapshot const *snapshot : {_impl->snapshot.get(), _impl->inactiveSnapshot.get()}) {
                if (!snapshot) continue;
                auto const found = snapshot->lightTextureFiles.find(key);
                if (found != snapshot->lightTextureFiles.end())
                    lights.insert(found->second.begin(), found->second.end());
            }
        }
    }
    // Dependencies of materials since removed from the scene are skipped.
    SdfPathVector materialPaths, lightPaths(lights.begin(), lights.end());
    for (SdfPath const &material : materials)
        if (_impl->sceneIndex->GetPrim(material).primType == HdPrimTypeTokens->material)
            materialPaths.push_back(material);
    if (materialPaths.empty() && lightPaths.empty()) {
        prism::logging::Current().debug("hydra",
            "ReloadResource: no material or light of the scene reads '" + path + "'");
        return false;
    }
    const std::string reason = "texture reloaded: " + path;
    std::vector<SceneDirtyNotice> notices;
    if (!materialPaths.empty())
        notices.push_back({SceneDirtyKind::Material, std::move(materialPaths), reason, {}});
    if (!lightPaths.empty())
        notices.push_back({SceneDirtyKind::Environment, std::move(lightPaths), reason, {}});
    MarkSceneDirtyBatch(notices);
    return true;
}

void SceneBridge::RestartAccumulation()
{
    Impl::HostDrive drive(*_impl);
    _impl->renderThread->StopRender();
    std::lock_guard lock(_impl->mutex);
    // The host's Restart ends its Stop.
    _impl->hostStopped = false;
    _impl->lastHostActivity = std::chrono::steady_clock::now();
    // A scene that could not be prepared is prepared again: the host's
    // Restart is an explicit request to retry. This holds the mutex of the
    // worker's failure path, so it cannot race the worker's own retry.
    if (_impl->PreparationFailedLocked()) {
        _impl->generationFailure.clear();
        _impl->failedBuildAttempts = 0;
        _impl->sceneDirty = true;
        _impl->lastRebuildReason = "host restart after a failed preparation";
    }
    _impl->workerWake.notify_all();
    SessionAccess::restartAccumulation(_impl->session);
    // A restart starts over as for a new view: a preview, then the
    // refinement delay.
    _impl->refinedCameraKnown = false;
    _impl->stateDirty = true;
    for (HdRenderPassAovBinding const &binding : _impl->bindings)
        if (auto *buffer = dynamic_cast<PrismRenderBuffer *>(binding.renderBuffer))
            buffer->SetConverged(false);
    _impl->startTime = std::chrono::steady_clock::now();
    _impl->renderSeconds = 0.0;
    _converged.store(false);
}

void SceneBridge::SetSettings(RenderSettings const &requested)
{
    if (requested.hiddenGeometryBudgetMiB < 0) {
        TF_WARN("PrismRT: hidden geometry budget must be non-negative; retaining the previous settings");
        return;
    }
    // The render thread stops below while the settings change.
    Impl::HostDrive drive(*_impl);
    RenderSettings settings = requested;
    {
        // The renderer's colour management: an unusable config, working space
        // or view keeps the previous one.
        RenderSettings const previous = GetSettings();
        if (_impl->ColorOptions(settings) != _impl->ColorOptions(previous)) {
            try {
                _impl->renderer->setColor(_impl->ColorOptions(settings), false);
            } catch (std::exception const &error) {
                TF_WARN("PrismRT: %s; retaining the previous colour management", error.what());
                settings.color = previous.color;
                settings.renderingColorSpaceSetting = previous.renderingColorSpaceSetting;
            }
        }
    }
    // The output space follows the settings and the colour management.
    OutputState output;
    if (auto color = _impl->renderer->colorManagement())
        output = _ResolveOutput(settings, *color, settings.outputSpace != GetSettings().outputSpace);
    bool imageChanged = false;
    bool budgetChanged = false;
    bool colorChanged = false;
    bool bindingsChanged = false;
    bool backdropChanged = false;
    bool geometryChanged = false;
    bool sssChanged = false;
    bool repairsChanged = false;
    bool mediaUnitsChanged = false;
    bool compileModeChanged = false;
    // Takes effect at once, whichever file is opened next; no rebuild.
    _impl->renderer->setCacheEnabled(settings.cacheEnabled);
    // Before the scene prepares its textures (GPU texture copies).
    prism::device::RequestTextureCopiesFor(settings.device);
    // The cache policy is machine-wide and changes no image: no rebuild, no
    // restart.
    prism::Runtime::Instance().SetCachePolicy(_impl->renderer.get(), settings.cachePolicy);
    {
        std::lock_guard lock(_impl->mutex);
        RenderSettings const &current = _impl->settings;
        // Only decides when edited materials fold again.
        _impl->settings.materialRefoldDelay = settings.materialRefoldDelay;
        _impl->settings.cachePolicy = settings.cachePolicy;
        if (current.samples == settings.samples &&
            current.maxDepth == settings.maxDepth &&
            current.rouletteDepth == settings.rouletteDepth &&
            current.maxVolumeDepth == settings.maxVolumeDepth &&
            current.seed == settings.seed &&
            current.sampleClamp == settings.sampleClamp &&
            current.exposure == settings.exposure &&
            current.directClamp == settings.directClamp &&
            current.indirectClamp == settings.indirectClamp &&
            current.pixelCenters == settings.pixelCenters &&
            current.pixelFilter == settings.pixelFilter &&
            current.adaptiveThreshold == settings.adaptiveThreshold &&
            current.adaptiveMinSamples == settings.adaptiveMinSamples &&
            current.timeLimitSeconds == settings.timeLimitSeconds &&
            current.subdivisionLevel == settings.subdivisionLevel &&
            current.subdivisionMaxFaces == settings.subdivisionMaxFaces &&
            current.subdivisionBudgetFaces == settings.subdivisionBudgetFaces &&
            current.displacementLevel == settings.displacementLevel &&
            current.displacementMaxFaces == settings.displacementMaxFaces &&
            current.defaultCurveWidth == settings.defaultCurveWidth &&
            current.curveAcceleration == settings.curveAcceleration &&
            current.textureSizeLimit == settings.textureSizeLimit &&
            current.viewportTextureSizeLimit == settings.viewportTextureSizeLimit &&
            current.gpuTextureBudgetMiB == settings.gpuTextureBudgetMiB &&
            current.gpuTexturePrecision == settings.gpuTexturePrecision &&
            current.gpuTextureFilter == settings.gpuTextureFilter &&
            current.sssFallback == settings.sssFallback &&
            current.materialxRepairs == settings.materialxRepairs &&
            current.untaggedColors == settings.untaggedColors &&
            current.mediaUnits == settings.mediaUnits &&
            current.compileMode == settings.compileMode &&
            current.sharedTangents == settings.sharedTangents &&
            current.bvhQuality == settings.bvhQuality &&
            current.cacheEnabled == settings.cacheEnabled &&
            current.neeProbabilityMin == settings.neeProbabilityMin &&
            current.neeFromDepth == settings.neeFromDepth &&
            current.spatialLights == settings.spatialLights &&
            current.allLights == settings.allLights &&
            current.mediumGuiding == settings.mediumGuiding &&
            current.emissiveSphereNee == settings.emissiveSphereNee &&
            current.separateDome == settings.separateDome &&
            current.rouletteMode == settings.rouletteMode &&
            current.sobolGroups == settings.sobolGroups &&
            current.domeFolding == settings.domeFolding &&
            current.mnee == settings.mnee &&
            current.causticPass == settings.causticPass &&
            current.previewEnabled == settings.previewEnabled &&
            current.enableInteractive == settings.enableInteractive &&
            current.adaptivePreview == settings.adaptivePreview &&
            current.previewTargetMs == settings.previewTargetMs &&
            current.previewMaxDimension == settings.previewMaxDimension &&
            current.refinementDelayMs == settings.refinementDelayMs &&
            current.previewMode == settings.previewMode &&
            current.previewMinScale == settings.previewMinScale &&
            current.previewHoldSamples == settings.previewHoldSamples &&
            current.previewHoldMs == settings.previewHoldMs &&
            current.cpuReservedThreads == settings.cpuReservedThreads &&
            current.cpuWorkerPriority == settings.cpuWorkerPriority &&
            current.keepPassScratch == settings.keepPassScratch &&
            current.hostThreadPriority == settings.hostThreadPriority &&
            current.resourceRevision == settings.resourceRevision &&
            current.sphereBatching == settings.sphereBatching &&
            current.honorDoubleSided == settings.honorDoubleSided &&
            current.metersPerUnit == settings.metersPerUnit &&
            current.motionBlur == settings.motionBlur &&
            current.disableMotionBlur == settings.disableMotionBlur &&
            current.backdrop == settings.backdrop &&
            current.backdropUpAxis == settings.backdropUpAxis &&
            current.backdropShape == settings.backdropShape &&
            current.backdropAzimuth == settings.backdropAzimuth &&
            current.backdropLightBounce == settings.backdropLightBounce &&
            current.hiddenGeometryBudgetMiB == settings.hiddenGeometryBudgetMiB &&
            current.textureFiltering == settings.textureFiltering &&
            current.textureStreaming == settings.textureStreaming &&
            current.textureStreamingPrepass == settings.textureStreamingPrepass &&
            current.domeLightCameraVisibility == settings.domeLightCameraVisibility &&
            current.environmentSampling == settings.environmentSampling &&
            current.gpuPreparationPreview == settings.gpuPreparationPreview &&
            current.gpuPreparationPreviewMaxMiB == settings.gpuPreparationPreviewMaxMiB &&
            current.backgroundPreparation == settings.backgroundPreparation &&
            current.device == settings.device && current.color == settings.color &&
            current.renderingColorSpaceSetting == settings.renderingColorSpaceSetting &&
            current.outputSpace == settings.outputSpace && _impl->output == output &&
            current.denoise == settings.denoise &&
            current.denoiseInterval == settings.denoiseInterval &&
            current.denoiseSettings == settings.denoiseSettings &&
            current.materialBindingPurposes == settings.materialBindingPurposes)
            return;
        bindingsChanged = current.materialBindingPurposes != settings.materialBindingPurposes;
        // Without a backdrop, its up axis, shape and azimuth change nothing.
        backdropChanged = current.backdrop != settings.backdrop ||
            (settings.backdrop != prism::BackdropStyle::None &&
             (current.backdropUpAxis != settings.backdropUpAxis ||
              current.backdropShape != settings.backdropShape ||
              current.backdropAzimuth != settings.backdropAzimuth));
        geometryChanged = _SubdivisionSettingsFrom(current) != _SubdivisionSettingsFrom(settings) ||
            current.defaultCurveWidth != settings.defaultCurveWidth ||
            current.curveAcceleration != settings.curveAcceleration;
        sssChanged = current.sssFallback != settings.sssFallback;
        repairsChanged = current.materialxRepairs != settings.materialxRepairs;
        mediaUnitsChanged = current.mediaUnits != settings.mediaUnits;
        compileModeChanged = current.compileMode != settings.compileMode;
        // Display and view do not touch the linear colour AOV.
        {
            const auto before = _impl->ColorOptions(current), after = _impl->ColorOptions(settings);
            colorChanged = before.config != after.config || before.workingSpace != after.workingSpace ||
                before.renderingColorSpace != after.renderingColorSpace;
            // Untagged colours read in another space convert differently:
            // materials, and the display colours of geometry without one.
            colorChanged = colorChanged || current.untaggedColors != settings.untaggedColors;
        }
        // A new output space converts the presented AOVs differently.
        const bool outputChanged = !(_impl->output == output);
        imageChanged = current.maxDepth != settings.maxDepth ||
            current.rouletteDepth != settings.rouletteDepth ||
            current.maxVolumeDepth != settings.maxVolumeDepth ||
            current.seed != settings.seed ||
            current.sampleClamp != settings.sampleClamp ||
            current.exposure != settings.exposure ||
            current.directClamp != settings.directClamp ||
            current.indirectClamp != settings.indirectClamp ||
            current.pixelCenters != settings.pixelCenters ||
            current.pixelFilter != settings.pixelFilter ||
            current.adaptiveThreshold != settings.adaptiveThreshold ||
            current.adaptiveMinSamples != settings.adaptiveMinSamples ||
            current.neeProbabilityMin != settings.neeProbabilityMin ||
            current.neeFromDepth != settings.neeFromDepth ||
            current.spatialLights != settings.spatialLights ||
            current.allLights != settings.allLights ||
            current.mediumGuiding != settings.mediumGuiding ||
            current.emissiveSphereNee != settings.emissiveSphereNee ||
            current.separateDome != settings.separateDome ||
            current.rouletteMode != settings.rouletteMode ||
            current.sobolGroups != settings.sobolGroups ||
            current.domeFolding != settings.domeFolding ||
            current.mnee != settings.mnee ||
            current.causticPass != settings.causticPass ||
            current.backdropLightBounce != settings.backdropLightBounce ||
            current.resourceRevision != settings.resourceRevision ||
            current.sphereBatching != settings.sphereBatching ||
            current.honorDoubleSided != settings.honorDoubleSided ||
            MediaScale(current) != MediaScale(settings) ||
            current.textureFiltering != settings.textureFiltering ||
            current.textureStreaming != settings.textureStreaming ||
            current.EffectiveTextureSizeLimit() != settings.EffectiveTextureSizeLimit() ||
            current.gpuTextureBudgetMiB != settings.gpuTextureBudgetMiB ||
            current.gpuTexturePrecision != settings.gpuTexturePrecision ||
            current.gpuTextureFilter != settings.gpuTextureFilter ||
            current.environmentSampling != settings.environmentSampling ||
            current.domeLightCameraVisibility != settings.domeLightCameraVisibility ||
            current.device != settings.device || colorChanged || outputChanged || bindingsChanged ||
            geometryChanged || sssChanged || repairsChanged || mediaUnitsChanged ||
            compileModeChanged || backdropChanged ||
            // Denoising needs its guides from the accumulation's first sample.
            current.denoise != settings.denoise;
        // Other denoise settings resume the accumulation, which then denoises
        // again with them (a converged render at once).
        budgetChanged = current.samples != settings.samples ||
            current.timeLimitSeconds != settings.timeLimitSeconds ||
            current.denoiseInterval != settings.denoiseInterval ||
            current.denoiseSettings != settings.denoiseSettings;
        if (budgetChanged && !imageChanged && _converged.load() &&
            SessionAccess::counters(_impl->session).samples != 0 &&
            std::none_of(_impl->bindings.begin(), _impl->bindings.end(),
                [](auto const &binding) {
                    return _TracedAov(_AovKind(binding.aovName)) &&
                        dynamic_cast<PrismRenderBuffer *>(binding.renderBuffer);
                })) {
            // A completed deterministic output pass has no color sample budget.
            budgetChanged = false;
        }
    }
    // Budget changes quiesce a staged pass without discarding committed work.
    // Presentation controls are read at preview boundaries and need no stop.
    if (imageChanged || budgetChanged) _impl->renderThread->StopRender();
    std::lock_guard lock(_impl->mutex);
    const bool built = _impl->SceneBuiltLocked();
    if (_impl->materialService)
        _impl->materialService->SetResourceRevision(
            static_cast<uint64_t>(settings.resourceRevision));
    if (built &&
        _impl->settings.resourceRevision != settings.resourceRevision) {
        if (_impl->materialService) _impl->materialService->InvalidateAll();
        _impl->sceneDirty = true;
        if (_impl->buildCancel)
            _impl->buildCancel->store(true, std::memory_order_relaxed);
        ++_impl->requestedGeneration;
        _impl->dirtyJournal.push_back({
            _impl->requestedGeneration,
            static_cast<unsigned int>(SceneDirtyKind::Material) |
                static_cast<unsigned int>(SceneDirtyKind::Environment),
            {}});
        _impl->dirtyKinds |= static_cast<unsigned int>(SceneDirtyKind::Material) |
            static_cast<unsigned int>(SceneDirtyKind::Environment);
        ++_impl->materialInvalidations;
        ++_impl->environmentInvalidations;
        _impl->lastRebuildReason = "resource revision changed";
    }
    if (bindingsChanged) {
        // Every prim may bind another material (snapshots resolve bindings
        // for their settings' purposes, Snapshot::bindingPurposes).
        if (built) {
            _impl->sceneDirty = true;
            if (_impl->buildCancel)
                _impl->buildCancel->store(true, std::memory_order_relaxed);
            ++_impl->requestedGeneration;
            _impl->dirtyJournal.push_back({
                _impl->requestedGeneration,
                static_cast<unsigned int>(SceneDirtyKind::Unknown), {}});
            _impl->dirtyKinds |= static_cast<unsigned int>(SceneDirtyKind::Unknown);
            ++_impl->materialInvalidations;
            ++_impl->conservativeRebuilds;
            _impl->lastRebuildReason = "material binding purposes changed";
        }
    }
    if (backdropChanged && built) {
        // The scene's lights and domes come and go with the backdrop's
        // (Snapshot::backdropLighting); its prims arrive as notices.
        _impl->sceneDirty = true;
        if (_impl->buildCancel)
            _impl->buildCancel->store(true, std::memory_order_relaxed);
        ++_impl->requestedGeneration;
        _impl->dirtyJournal.push_back({
            _impl->requestedGeneration,
            static_cast<unsigned int>(SceneDirtyKind::Unknown), {}});
        _impl->dirtyKinds |= static_cast<unsigned int>(SceneDirtyKind::Unknown);
        ++_impl->environmentInvalidations;
        ++_impl->conservativeRebuilds;
        _impl->lastRebuildReason = "backdrop changed";
    }
    // A new working space changes every converted colour: materials (their
    // generated colour transforms), lights, domes and their textures.
    if (colorChanged) _impl->renderer->setUntaggedColors(settings.untaggedColors);
    if (built && colorChanged) {
        if (_impl->materialService) _impl->materialService->InvalidateAll();
        _impl->sceneDirty = true;
        if (_impl->buildCancel)
            _impl->buildCancel->store(true, std::memory_order_relaxed);
        ++_impl->requestedGeneration;
        _impl->dirtyJournal.push_back({
            _impl->requestedGeneration,
            static_cast<unsigned int>(SceneDirtyKind::Unknown), {}});
        _impl->dirtyKinds |= static_cast<unsigned int>(SceneDirtyKind::Unknown);
        ++_impl->materialInvalidations;
        ++_impl->environmentInvalidations;
        ++_impl->conservativeRebuilds;
        _impl->lastRebuildReason = "colour management changed";
    }
    if (built &&
        _impl->settings.sphereBatching != settings.sphereBatching) {
        _impl->sceneDirty = true;
        if (_impl->buildCancel)
            _impl->buildCancel->store(true, std::memory_order_relaxed);
        ++_impl->requestedGeneration;
        _impl->dirtyJournal.push_back({
            _impl->requestedGeneration,
            static_cast<unsigned int>(SceneDirtyKind::Structure), {}});
        _impl->dirtyKinds |= static_cast<unsigned int>(SceneDirtyKind::Structure);
        ++_impl->conservativeRebuilds;
        _impl->lastRebuildReason = "sphere batching changed";
    }
    // Subdivision and displacement: every mesh converts again (the
    // conversion cache keeps meshes refined at the old levels).
    if (geometryChanged) {
        {
            std::lock_guard poolLock(_impl->prototypePool->mutex);
            _impl->prototypePool->conversions.clear();
        }
        if (built) {
            _impl->sceneDirty = true;
            if (_impl->buildCancel)
                _impl->buildCancel->store(true, std::memory_order_relaxed);
            ++_impl->requestedGeneration;
            _impl->dirtyJournal.push_back({
                _impl->requestedGeneration,
                static_cast<unsigned int>(SceneDirtyKind::Structure), {}});
            _impl->dirtyKinds |= static_cast<unsigned int>(SceneDirtyKind::Structure);
            ++_impl->conservativeRebuilds;
            _impl->lastRebuildReason = "subdivision or displacement settings changed";
        }
    }
    // The SSS fallback and the MaterialX repairs rewrite the MaterialX
    // documents: every material generates again (as for a new resource
    // revision). A spec that names the same repairs changes nothing.
    if (repairsChanged) {
        const std::string before = _impl->renderer->materialxRepairs();
        repairsChanged = _impl->renderer->setMaterialxRepairs(settings.materialxRepairs) != before;
    }
    if (sssChanged || repairsChanged || mediaUnitsChanged) {
        _impl->renderer->setSssFallback(settings.sssFallback);
        _impl->renderer->setMediaUnits(settings.mediaUnits);
        if (built) {
            if (_impl->materialService) _impl->materialService->InvalidateAll();
            _impl->sceneDirty = true;
            if (_impl->buildCancel)
                _impl->buildCancel->store(true, std::memory_order_relaxed);
            ++_impl->requestedGeneration;
            _impl->dirtyJournal.push_back({
                _impl->requestedGeneration,
                static_cast<unsigned int>(SceneDirtyKind::Material), {}});
            _impl->dirtyKinds |= static_cast<unsigned int>(SceneDirtyKind::Material);
            ++_impl->materialInvalidations;
            _impl->lastRebuildReason = sssChanged       ? "SSS fallback changed"
                                       : repairsChanged ? "MaterialX repairs changed"
                                                        : "media units changed";
        }
    }
    // Another compile mode compiles every material again (folded class
    // parameters, or none).
    if (compileModeChanged) {
        if (_impl->materialService) _impl->materialService->SetCompileMode(settings.compileMode);
        if (built) {
            if (_impl->materialService) _impl->materialService->InvalidateAll();
            _impl->sceneDirty = true;
            if (_impl->buildCancel)
                _impl->buildCancel->store(true, std::memory_order_relaxed);
            ++_impl->requestedGeneration;
            _impl->dirtyJournal.push_back({
                _impl->requestedGeneration,
                static_cast<unsigned int>(SceneDirtyKind::Material), {}});
            _impl->dirtyKinds |= static_cast<unsigned int>(SceneDirtyKind::Material);
            ++_impl->materialInvalidations;
            _impl->lastRebuildReason = "material compile mode changed";
        }
    }
    if (built &&
        _impl->settings.honorDoubleSided != settings.honorDoubleSided) {
        _impl->sceneDirty = true;
        if (_impl->buildCancel)
            _impl->buildCancel->store(true, std::memory_order_relaxed);
        ++_impl->requestedGeneration;
        _impl->dirtyJournal.push_back({
            _impl->requestedGeneration,
            static_cast<unsigned int>(SceneDirtyKind::Structure), {}});
        _impl->dirtyKinds |= static_cast<unsigned int>(SceneDirtyKind::Structure);
        ++_impl->conservativeRebuilds;
        _impl->lastRebuildReason = "honorDoubleSided changed";
    }
    // The scene's media are scaled by it (SceneManager::metersPerUnit).
    if (built && MediaScale(_impl->settings) != MediaScale(settings)) {
        _impl->sceneDirty = true;
        if (_impl->buildCancel)
            _impl->buildCancel->store(true, std::memory_order_relaxed);
        ++_impl->requestedGeneration;
        _impl->dirtyJournal.push_back({
            _impl->requestedGeneration,
            static_cast<unsigned int>(SceneDirtyKind::Structure), {}});
        _impl->dirtyKinds |= static_cast<unsigned int>(SceneDirtyKind::Structure);
        ++_impl->conservativeRebuilds;
        _impl->lastRebuildReason = "metersPerUnit changed";
    }
    _impl->settings = settings;
    _impl->output = std::move(output);
    _impl->prototypePool->hiddenGeometryBudgetBytes.store(
        static_cast<uint64_t>(settings.hiddenGeometryBudgetMiB) * 1024u * 1024u);
    _impl->MaintainHiddenGeometryLocked();
    _impl->stateDirty |= imageChanged;
    _impl->resumeRequested |= budgetChanged;
    _impl->lastHostActivity = std::chrono::steady_clock::now();
    _impl->workerWake.notify_all();
    if (imageChanged || budgetChanged) {
        for (auto const &binding : _impl->bindings)
            if (auto *buffer = dynamic_cast<PrismRenderBuffer *>(binding.renderBuffer))
                buffer->SetConverged(false);
        _converged.store(false);
    }
}

RenderSettings SceneBridge::GetSettings() const
{
    std::lock_guard lock(_impl->mutex);
    return _impl->settings;
}

std::string SceneBridge::GetOutputColorSpace() const
{
    std::lock_guard lock(_impl->mutex);
    return _impl->output.space;
}

bool SceneBridge::Prepare(CameraState const &hostCamera,
                          HdRenderPassAovBindingVector const &bindings,
                          TfTokenVector const &renderTags,
                          unsigned int width, unsigned int height)
{
    // Motion blur: the camera's samples over its shutter; a new motion
    // shutter captures the scene again with samples over it.
    _CheckMemoryTextures();
    CameraState camera = hostCamera;
    // The studio backdrop turns its open side to the render camera; a new
    // quarter turn arrives as the backdrop prims' notices.
    if (auto *backdrop = dynamic_cast<PXR_NS::PrismBackdropSceneIndex *>(get_pointer(_impl->backdropScene)))
        backdrop->SetFacing(hostCamera.worldToView.GetInverse().ExtractTranslation());
    if (_impl->PrepareMotion(camera))
        MarkSceneDirtyBatch({{SceneDirtyKind::Unknown, {}, "motion blur shutter changed", {}}});
    Impl::HostDrive drive(*_impl);
    {
        std::lock_guard lock(_impl->mutex);
        _impl->lastHostActivity = std::chrono::steady_clock::now();
        _impl->hostPrepared = true;
        _impl->hostResolverContext = ArGetResolver().GetCurrentContext();
    }
    bool advanced = false;
    const bool start = _Prepare(&camera, &bindings, &renderTags, width, height, false, &advanced);
    std::lock_guard lock(_impl->mutex);
    // The caller restarts the render thread: a Stop before ends.
    if (start) _impl->hostStopped = false;
    if (!_impl->worker.joinable() && !_impl->workerStop)
        _impl->worker = std::thread([this] { _PreparationWorker(); });
    _impl->workerWake.notify_all();
    return start;
}

void SceneBridge::_CheckMemoryTextures()
{
    const auto start = std::chrono::steady_clock::now();
    ArResolverContext context;
    std::vector<std::string> paths;
    {
        std::lock_guard lock(_impl->mutex);
        context = _impl->captureResolverContext;
        Snapshot const *snapshot = _impl->snapshot.get();
        const uint64_t generation = _impl->materialService ? _impl->materialService->ResourceGeneration() : 0;
        if (generation != _impl->memoryTextureGeneration || snapshot != _impl->memoryTextureSnapshot) {
            std::set<std::string> all;
            if (_impl->materialService)
                for (auto &path : _impl->materialService->MemoryResources()) all.insert(std::move(path));
            for (Snapshot const *bank : {_impl->snapshot.get(), _impl->inactiveSnapshot.get()})
                if (bank) all.insert(bank->lightMemoryTextures.begin(), bank->lightMemoryTextures.end());
            _impl->memoryTextures.assign(all.begin(), all.end());
            _impl->memoryTextureGeneration = generation;
            _impl->memoryTextureSnapshot = snapshot;
            std::erase_if(_impl->memoryTextureStamps, [&](auto const &entry) { return !all.contains(entry.first); });
        }
        paths = _impl->memoryTextures;
    }
    std::vector<std::string> changed;
    if (!paths.empty()) {
        ArResolverContextBinder binder(context);
        ArResolver &resolver = ArGetResolver();
        for (auto const &path : paths) {
            const ArTimestamp stamp = resolver.GetModificationTimestamp(path, ArResolvedPath(path));
            const double time = stamp.IsValid() ? stamp.GetTime() : -1.0;
            // The first stamp is the one the texture was prepared at.
            auto const [entry, inserted] = _impl->memoryTextureStamps.emplace(path, time);
            if (inserted || entry->second == time) continue;
            entry->second = time;
            changed.push_back(path);
        }
    }
    for (auto const &path : changed) {
        prism::logging::Current().debug("hydra", "texture served from memory changed: " + path);
        ReloadResource(path);
    }
    _impl->memoryTextureReloads.fetch_add(changed.size(), std::memory_order_relaxed);
    _impl->memoryTextureCheckNanoseconds.store(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count()),
        std::memory_order_relaxed);
}

void SceneBridge::_PreparationWorker()
{
    // The delegate's diagnostics and progress on this thread, as its jobs'.
    prism::logging::Bind logBinding(&_impl->renderer->logger());
    prism::progress::Bind progressBinding(&_impl->progress);
    std::unique_lock lock(_impl->mutex);
    while (!_impl->workerStop) {
        // Publish: only once Execute has captured the scene (a job to
        // consume, or a finished capture to launch); Full: any preparation.
        using Mode = RenderSettings::BackgroundPreparation;
        const Mode mode = _impl->settings.backgroundPreparation;
        const bool pending = mode != Mode::Off && _impl->hostPrepared && !_impl->hostStopped &&
            !prism::exit_guard::Exiting() &&
            (mode == Mode::Full
                ? (_impl->sceneDirty || _impl->captureActive || _impl->buildFuture.valid())
                : (_impl->buildFuture.valid() || (_impl->captureActive && _impl->captureQueue.empty())));
        if (!pending) {
            _impl->workerWake.wait(lock);
            continue;
        }
        // The host drives preparation while it calls Execute.
        const auto now = std::chrono::steady_clock::now();
        const auto due = _impl->lastHostActivity + kBackgroundIdle;
        if (now < due || _impl->drive->HostWaiting()) {
            _impl->workerWake.wait_until(lock, std::max(due, now + std::chrono::milliseconds(1)));
            continue;
        }
        lock.unlock();
        bool advanced = false;
        try {
            advanced = _BackgroundStep();
        } catch (std::exception const &e) {
            TF_WARN("PrismRT: background scene preparation failed: %s", e.what());
        } catch (...) {
            TF_WARN("PrismRT: background scene preparation failed");
        }
        lock.lock();
        if (!advanced && !_impl->workerStop)
            _impl->workerWake.wait_for(lock, kBackgroundPoll);
    }
}

bool SceneBridge::_BackgroundStep()
{
    auto drive = _impl->drive->WorkerLock();
    // The exit of the process waits for a step, and none begins after it (core/exit_guard.h).
    // Taken after the drive, which a host call that exits may hold.
    const prism::exit_guard::Work work;
    if (prism::exit_guard::Exiting()) return false;
    ArResolverContext context;
    {
        std::lock_guard lock(_impl->mutex);
        if (_impl->workerStop || _impl->hostStopped || _impl->drive->HostWaiting() ||
            _impl->settings.backgroundPreparation == RenderSettings::BackgroundPreparation::Off)
            return false;
        context = _impl->hostResolverContext;
    }
    // Asset paths resolve as in the host's Execute.
    ArResolverContextBinder binder(context);
    bool advanced = false;
    const bool start = _Prepare(nullptr, nullptr, nullptr, 0, 0, true, &advanced);
    bool restart = false;
    {
        std::lock_guard lock(_impl->mutex);
        if (advanced) ++_impl->backgroundSteps;
        // Never restart into render buffers the host reallocated since its
        // last Execute (its next Prepare sees the new allocation first).
        restart = start && !_impl->hostStopped && !_impl->workerStop;
        for (size_t i = 0; restart && i < _impl->bindings.size(); ++i) {
            auto *buffer = dynamic_cast<PrismRenderBuffer *>(_impl->bindings[i].renderBuffer);
            restart = i < _impl->bindingAllocationRevisions.size() &&
                (buffer ? buffer->GetAllocationRevision() : 0) == _impl->bindingAllocationRevisions[i];
        }
        if (restart) ++_impl->backgroundStarts;
    }
    // Still under the drive: no host call that stops the render thread runs
    // in between.
    if (restart) _impl->renderThread->StartRender();
    return advanced;
}

} // namespace prism::hydra
