// SceneBridge::_Prepare: one preparation step (camera and bindings, the worker's results, the
// bounded capture of the host's scene, the snapshot jobs and their publication).
#include "scene_bridge_impl.h"
#include "cache/trim_engine.h"
#include "core/frame_timeline.h"
#include "scene/bvh_build_memory.h"
#include "scene/scene_internal.h"
#include "scene/varying_emitter_signal.h"

#include "pxr/usd/ar/resolver.h"
#include "pxr/usd/sdf/assetPath.h"
#include "pxr/imaging/hd/instancedBySchema.h"
#include "pxr/imaging/hd/instancerTopologySchema.h"
#include "pxr/imaging/hd/light.h"
#include "pxr/imaging/hd/lightSchema.h"
#include "pxr/imaging/hd/tokens.h"

#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <new>
#include <stdexcept>
#include <tuple>

PXR_NAMESPACE_USING_DIRECTIVE

namespace prism::hydra {
namespace bridge {

// Nothing is displayed before the first snapshot, so the host has no
// responsiveness to protect and capture can finish in far fewer frames.
constexpr double kInitialCaptureBudgetMilliseconds = 50.0;
// The delegate's very first capture slice (its first Execute): one longer
// slice captures most scenes at once, so the conversion starts after one
// Execute and the worker can publish without reading the host's scene.
// Bounded: a host blocks for it once, at load.
constexpr double kFirstCaptureBudgetMilliseconds = 250.0;
constexpr double kSteadyCaptureBudgetMilliseconds = 3.0;
// The longest edits of lights alone wait for the inactive bank to be
// released (see Prepare) before the build converts the whole scene instead.
constexpr auto kHeldBankWait = std::chrono::milliseconds(1000);

// What the captured prims tell the renderer's devices before the snapshot's
// materials compile (varying_emitter_signal.h, SceneOutlook): the
// scene-level inputs of the GPU kernel features, as _AddAnalyticLight,
// _SetDomeEnvironment and the walk derive them from the same data. A guess:
// visibility and zero intensities are not checked.
template<class Prims>
prism::SceneOutlook _CapturedOutlook(Prims const &prims, bool honorDoubleSided, bool motion)
{
    prism::SceneOutlook outlook;
    outlook.culling = honorDoubleSided;
    outlook.motion = motion;
    bool engineDome = false, engineDomeTextured = false;
    for (auto const &[path, record] : prims) {
        TfToken const &type = record.primType;
        if (type == HdPrimTypeTokens->sphere) {
            outlook.spheres = true;
            continue;
        }
        if (type == HdPrimTypeTokens->basisCurves) {
            outlook.curves = true;
            continue;
        }
        if (type == HdPrimTypeTokens->volume) {
            outlook.volumes = true;
            continue;
        }
        if (!HdPrimTypeIsLight(type)) continue;
        HdContainerDataSourceHandle light = HdLightSchema::GetFromParent(record.dataSource).GetContainer();
        if (!light) continue;
        const bool lobes = _ContainerValue(light, HdLightTokens->diffuse, 1.0f) != 1.0f ||
            _ContainerValue(light, HdLightTokens->specular, 1.0f) != 1.0f;
        const bool textured =
            !_ContainerValue(light, HdLightTokens->textureFile, SdfAssetPath()).GetAssetPath().empty();
        if (type == HdPrimTypeTokens->domeLight) {
            // The host's default dome lights the scene besides its own lights.
            if (_IsEngineLightPath(path)) {
                engineDome = true;
                engineDomeTextured |= textured;
                continue;
            }
            ++outlook.domes;
            // A black dome gets no light table entry (scene_outlook.h AddEnvironmentOutlook).
            const GfVec3f color = _ContainerValue(light, HdLightTokens->color, GfVec3f(1.0f));
            if ((color[0] <= 0.0f && color[1] <= 0.0f && color[2] <= 0.0f) ||
                _ContainerValue(light, HdLightTokens->intensity, 1.0f) == 0.0f)
                ++outlook.blackDomes;
            outlook.lightLobes |= lobes;
            outlook.textures |= textured;
            continue;
        }
        if (type != HdPrimTypeTokens->sphereLight && type != HdPrimTypeTokens->rectLight &&
            type != HdPrimTypeTokens->diskLight && type != HdPrimTypeTokens->cylinderLight &&
            type != HdPrimTypeTokens->distantLight)
            continue;
        outlook.analyticLights = true;
        outlook.lightLobes |= lobes;
        if (type != HdPrimTypeTokens->distantLight)
            for (TfToken const &name : {HdLightTokens->shapingFocus, HdLightTokens->shapingFocusTint,
                                        HdLightTokens->shapingConeAngle, HdLightTokens->shapingConeSoftness,
                                        HdLightTokens->shapingIesFile, HdLightTokens->shapingIesAngleScale,
                                        HdLightTokens->shapingIesNormalize})
                outlook.shapedLights |= bool(HdSampledDataSource::Cast(light->Get(name)));
        if (type == HdPrimTypeTokens->rectLight && textured) {
            outlook.texturedLights = true;
            outlook.textures = true;
        } else if (type == HdPrimTypeTokens->rectLight || type == HdPrimTypeTokens->diskLight ||
                   (type == HdPrimTypeTokens->sphereLight &&
                    !_ContainerValue(light, _LightTokens().treatAsPoint, false))) {
            outlook.areaLights = true;
        }
        const GfVec3f color = _ContainerValue(light, HdLightTokens->color, GfVec3f(1.0f));
        if (_ContainerValue(light, HdLightTokens->intensity, 1.0f) > 0.0f &&
            (color[0] > 0.0f || color[1] > 0.0f || color[2] > 0.0f))
            ++outlook.litLights;
        const bool lightLink = !_ContainerValue(light, HdTokens->lightLink, TfToken()).IsEmpty();
        const bool shadowLink = !_ContainerValue(light, HdTokens->shadowLink, TfToken()).IsEmpty();
        outlook.lightLinking |= lightLink || shadowLink;
        outlook.shadowLinks |= shadowLink;
    }
    if (engineDome) {
        ++outlook.domes;
        outlook.textures |= engineDomeTextured;
    }
    return outlook;
}

// Test hook: PRISM_TEST_SNAPSHOT_FAILURE_COUNT=N fails the next N scene
// conversions and then lets them succeed. A new value of the variable (or
// unsetting it) re-arms the count.
bool _TestFailureCountDue()
{
    static std::mutex mutex;
    static std::string armed;
    static int remaining = 0;
    const char *value = std::getenv("PRISM_TEST_SNAPSHOT_FAILURE_COUNT");
    std::lock_guard lock(mutex);
    if (!value || !*value) {
        armed.clear();
        return false;
    }
    if (armed != value) {
        armed = value;
        remaining = std::atoi(value);
    }
    return remaining-- > 0;
}

} // namespace bridge

bool SceneBridge::_Prepare(CameraState const *cameraInput,
                           HdRenderPassAovBindingVector const *bindingsInput,
                           TfTokenVector const *renderTagsInput,
                           unsigned int width, unsigned int height,
                           bool background, bool *advancedOut)
{
    auto const prepareStart = std::chrono::steady_clock::now();
    bool cameraChanged = false;
    bool sizeChanged = false;
    bool bindingsChanged = false;
    bool renderTagsChanged = false;
    bool stateChanged = false;
    bool resumeRequested = false;
    bool interrupted = false;
    *advancedOut = false;
    // A background step keeps the frame's state as the host gave it.
    static const HdRenderPassAovBindingVector noBindings;
    static const TfTokenVector noTags;
    HdRenderPassAovBindingVector const &bindings = background ? noBindings : *bindingsInput;
    std::vector<uint64_t> allocationRevisions;
    for (auto const &binding : bindings) {
        auto *buffer = dynamic_cast<PrismRenderBuffer *>(binding.renderBuffer);
        allocationRevisions.push_back(buffer ? buffer->GetAllocationRevision() : 0);
    }
    bool hasPreparationWork = false;
    bool spareOnly = false;
    // Whether this call may read the host's scene index (capture): the
    // host's own calls, and the worker only with prism:device:backgroundPreparation
    // full. Otherwise the worker advances only what reads captured data.
    bool readScene = !background;
    // Buffers that have not shown a frame still hold their zero allocation,
    // which the host blends as transparent black over its background.
    bool clearNeeded = false;
    for (HdRenderPassAovBinding const &binding : bindings)
        if (auto *buffer = dynamic_cast<PrismRenderBuffer *>(binding.renderBuffer))
            clearNeeded |= buffer->NeedsInitialClear();
    // Materials compiled for editing fold again once they have been quiet for
    // a while: an edit-like build of those materials, whose programs and
    // kernel compile before it is published (the displayed scene renders
    // meanwhile). It restarts the accumulation, so a nearly finished one is
    // left alone, and so is a scene that could not be prepared: a fold would
    // prepare it again. Called with the mutex held.
    auto refoldDue = [&] {
        if (_impl->PreparationFailedLocked()) return false;
        const int target = std::max(1, _impl->settings.samples);
        return _impl->settings.materialRefoldDelay > 0.0f && _impl->snapshot && _impl->materialService &&
            !_impl->sceneDirty && !_impl->captureActive && !_impl->buildFuture.valid() &&
            !_converged.load() && SessionAccess::accumulatedSamples(_impl->session) * 2 < target &&
            std::chrono::duration<float>(std::chrono::steady_clock::now() - _impl->lastMaterialEdit).count() >=
                _impl->settings.materialRefoldDelay &&
            !_impl->materialService->PromotedMaterials().empty();
    };
    {
        std::lock_guard lock(_impl->mutex);
        _impl->MaintainHiddenGeometryLocked();
        if (!background) {
            CameraState const &camera = *cameraInput;
            _impl->previewWaitDue = false;
            sizeChanged = _impl->width != width || _impl->height != height;
            cameraChanged = !CameraStatesIdentical(_impl->camera, camera) || sizeChanged;
            auto renderBindings = bindings;
            auto previousBindings = _impl->bindings;
            // Color clear values belong to viewport presentation, not traced RGBA.
            for (auto &b : renderBindings) if (b.aovName == HdAovTokens->color) b.clearValue = VtValue();
            for (auto &b : previousBindings) if (b.aovName == HdAovTokens->color) b.clearValue = VtValue();
            bindingsChanged = previousBindings != renderBindings ||
                _impl->bindingAllocationRevisions != allocationRevisions;
            renderTagsChanged = _impl->renderTags != *renderTagsInput;
        }
        if (background)
            readScene = _impl->settings.backgroundPreparation == RenderSettings::BackgroundPreparation::Full;
        stateChanged = _impl->stateDirty;
        resumeRequested = _impl->resumeRequested;
        // Stopped without a change (an unbound buffer's allocation, a frame
        // with an invalid framing): the render goes on.
        interrupted = !background && !_impl->hostStopped &&
            !_impl->renderThread->IsRendering() && !_converged.load();
        hasPreparationWork = _impl->sceneDirty || _impl->captureActive ||
            _impl->buildFuture.valid();
        spareOnly = !_impl->sceneDirty && !_impl->captureActive &&
            _impl->buildFuture.valid() && _impl->buildIsSpare;
        // The quiet time can end after the last build was published, when
        // nothing else brings a call past these returns.
        const bool refold = !hasPreparationWork && refoldDue();
        if (background && !hasPreparationWork && !refold) return false;
        if (!_impl->sceneDirty && !_impl->stateDirty && !resumeRequested && !cameraChanged &&
            !bindingsChanged && !renderTagsChanged && !hasPreparationWork &&
            !clearNeeded && !refold && !interrupted)
            return false;
    }

    // Only state that changes the currently displayed frame needs to quiesce
    // the render worker here. Scene notices already request a stop in
    // MarkSceneDirty; capture-only Prepare calls leave the old shaded snapshot
    // available for navigation.
    if (cameraChanged || bindingsChanged || renderTagsChanged || clearNeeded) {
        const frame_timeline::Scope stopSpan(frame_timeline::Event::Stop);
        auto const stopStart = std::chrono::steady_clock::now();
        _impl->renderThread->StopRender();
        std::lock_guard lock(_impl->mutex);
        _impl->stopRenderMilliseconds = 1000.0 * std::chrono::duration<double>(
            std::chrono::steady_clock::now() - stopStart).count();
    }
    // The worker is stopped here, and only Prepare's caller restarts it, so it
    // cannot be writing these buffers. Each buffer is cleared once per
    // allocation and never after it has shown a frame.
    if (clearNeeded)
        for (HdRenderPassAovBinding const &binding : bindings)
            if (auto *buffer = dynamic_cast<PrismRenderBuffer *>(binding.renderBuffer))
                buffer->ApplyInitialClear(binding.clearValue);

    if (!background) {
        CameraState const &camera = *cameraInput;
        TfTokenVector const &renderTags = *renderTagsInput;
        std::lock_guard lock(_impl->mutex);
        if (renderTagsChanged && _impl->SceneBuiltLocked()) {
            if (_impl->buildCancel)
                _impl->buildCancel->store(true, std::memory_order_relaxed);
            _impl->sceneDirty = true;
            ++_impl->requestedGeneration;
            _impl->dirtyKinds |= static_cast<unsigned int>(
                SceneDirtyKind::Placement);
            _impl->dirtyJournal.push_back({
                _impl->requestedGeneration,
                static_cast<unsigned int>(SceneDirtyKind::Placement), {}});
            _impl->lastRebuildReason = "render tags changed";
        }
        ++_impl->prepareCalls;
        _impl->camera = camera;
        if (cameraChanged) {
            ++_impl->cameraRevision;
            frame_timeline::Mark(frame_timeline::Event::Camera, frame_timeline::Pixels(width, height),
                                 {0, static_cast<uint32_t>(_impl->cameraRevision)});
            _impl->lastCameraChange = std::chrono::steady_clock::now();
            _impl->refineFromCameraChange = false;
        }
        _impl->bindings = bindings;
        _impl->outputAlpha = std::any_of(bindings.begin(), bindings.end(), [](HdRenderPassAovBinding const &binding) {
            return prism::output::ColorAov(prism::output::AovKindFromName(binding.aovName.GetString())) &&
                binding.renderBuffer &&
                HdGetComponentCount(binding.renderBuffer->GetFormat()) == 4;
        });
        _impl->bindingAllocationRevisions = std::move(allocationRevisions);
        _impl->renderTags = renderTags;
        _impl->width = width;
        _impl->height = height;
    }

    // Consume a completed worker result without ever waiting for a running
    // conversion. Superseded generations are destroyed without publication.
    SceneBridge::Impl::BuildResult completed;
    bool hasCompleted = false;
    bool published = false;
    // A lighting-only build, or the first scene's, that newer edits did not
    // cancel (only lighting edits followed it): complete, and published
    // although superseded.
    bool supersededByLighting = false;
    {
        std::lock_guard lock(_impl->mutex);
        if (_impl->buildFuture.valid() &&
            _impl->buildFuture.wait_for(std::chrono::seconds(0)) ==
                std::future_status::ready) {
            completed = _impl->buildFuture.get();
            // These are renderer-lifetime work counters, including obsolete
            // jobs. The historical per-generation timing gauges below remain
            // separate so replacing a service cannot erase measured work.
            if (completed.materialService) {
                const auto work = completed.materialService->GetStats();
                _impl->materialWorkTotals.conversionCalls += work.conversionCalls;
                _impl->materialWorkTotals.generationCalls += work.generationCalls;
                _impl->materialWorkTotals.templateCacheHits += work.templateCacheHits;
                _impl->materialWorkTotals.sdkTranslationCalls += work.sdkTranslationCalls;
                _impl->materialWorkTotals.programCacheHits += work.programCacheHits;
                _impl->materialWorkTotals.bindingCreations += work.bindingCreations;
                _impl->materialWorkTotals.fallbackTranslations += work.fallbackTranslations;
                _impl->materialWorkTotals.programWaitSeconds += work.programWaitSeconds;
                _impl->materialWorkTotals.textureBytes += work.textureBytes;
            }
            supersededByLighting = (_impl->buildLightingOnly || !_impl->snapshot) && !_impl->buildIsSpare &&
                !(_impl->buildCancel && _impl->buildCancel->load(std::memory_order_relaxed));
            _impl->buildingGeneration = 0;
            _impl->buildCancel.reset();
            _impl->buildIsSpare = false;
            hasCompleted = true;
        }
    }
    if (hasCompleted && completed.spare) {
        // Installing the spare bank leaves the displayed snapshot, its
        // accumulation and the material service alone, so the render worker
        // keeps running. A finished spare is installed even when edits
        // arrived after it: it matches activeGeneration, and the journal
        // records newer than it stay for the next job to replay. Only a spare
        // cut short by a cancel, or a failed one, is dropped; the next edit
        // then takes the missing-bank path.
        // The spare job read the retained scene that incremental capture
        // mutates in place. Capture starts only once buildFuture has been
        // consumed here, so the job has finished reading before any capture
        // writes, and this install precedes the bank decision for the newer
        // generation's job.
        std::lock_guard lock(_impl->mutex);
        _impl->spareSnapshotSeconds = completed.seconds;
        if (completed.spareSnapshot) {
            _impl->sparePrototypeConversions =
                completed.spareSnapshot->prototypeConversions;
            _impl->sparePrototypeConversionCacheHits =
                completed.spareSnapshot->prototypeConversionCacheHits;
        }
        if (completed.spareComplete && completed.error.empty() &&
            completed.generation == _impl->activeGeneration) {
            if (_CanonicalizePrimIds(completed.spareSnapshot.get(),&completed.canonicalSeed))
                completed.spareSnapshot->picking.reset();
            _impl->inactiveSnapshot = std::move(completed.spareSnapshot);
            _impl->inactiveGeneration = completed.generation;
            while (!_impl->dirtyJournal.empty() &&
                   _impl->dirtyJournal.front().generation <=
                       _impl->inactiveGeneration)
                _impl->dirtyJournal.pop_front();
            ++_impl->spareSnapshotsInstalled;
        } else {
            ++_impl->spareSnapshotsDiscarded;
        }
    } else if (hasCompleted) {
        bool publish = false;
        bool gaveUp = false;
        {
            std::lock_guard lock(_impl->mutex);
            // A snapshot superseded by lighting alone is shown until the newer
            // generation's: the dirty journal keeps the records after it for
            // the next job, which replays them over the inactive bank.
            publish = completed.snapshot && completed.error.empty() &&
                ((completed.generation == _impl->requestedGeneration && !_impl->sceneDirty) ||
                 (supersededByLighting && completed.generation > _impl->activeGeneration));
            prism::load_profile::Mark(publish ? "snapshot.published" : "snapshot.discarded",
                "generation=" + std::to_string(completed.generation) +
                " requested=" + std::to_string(_impl->requestedGeneration) +
                " reason=" + _impl->lastRebuildReason);
            if (!publish) ++_impl->discardedBuilds;
            if (publish) {
                _impl->failedBuildAttempts = 0;
                _impl->generationFailure.clear();
            } else if (completed.generation == _impl->requestedGeneration &&
                !_impl->sceneDirty) {
                if (_impl->failedGeneration != completed.generation) {
                    _impl->failedGeneration = completed.generation;
                    _impl->failedBuildAttempts = 0;
                }
                ++_impl->failedBuildAttempts;
                if (!completed.error.empty() &&
                    (completed.outOfMemory || _impl->failedBuildAttempts >= 2)) {
                    // Rebuilding would fail the same way and, when out of
                    // memory, keep the process at its peak indefinitely.
                    // Report the failure and wait for a scene change or Restart.
                    _impl->generationFailure = completed.error;
                    _impl->lastRebuildReason = "background generation failed";
                    gaveUp = true;
                } else {
                    _impl->sceneDirty = true;
                    _impl->lastRebuildReason = "background generation failed";
                }
            }
        }
        if (gaveUp) {
            // A run that began during the preparation never converges; the
            // caller starts another, which continues the accumulation.
            _impl->renderThread->StopRender();
            TF_RUNTIME_ERROR("PrismRT: scene preparation failed (%s); "
                "the scene is not rebuilt until it changes or the host calls Restart", completed.error.c_str());
        }
        if (publish) {
            auto const stopStart = std::chrono::steady_clock::now();
            frame_timeline::Scope stopSpan(frame_timeline::Event::Stop);
            _impl->renderThread->StopRender();
            stopSpan.Finish();
            std::lock_guard lock(_impl->mutex);
            _impl->stopRenderMilliseconds = 1000.0 *
                std::chrono::duration<double>(
                    std::chrono::steady_clock::now() - stopStart).count();
            // StopRender above is blocking, so no render callback can retain
            // the displayed snapshot while it becomes the inactive bank.
            if (completed.needsSpare) {
                // The replaced snapshot predates a rebuild; the spare job
                // launched below provides the bank instead.
                _impl->inactiveSnapshot.reset();
                _impl->inactiveGeneration = 0;
            } else if (_impl->snapshot) {
                _impl->inactiveSnapshot = std::move(_impl->snapshot);
                _impl->inactiveGeneration = _impl->activeGeneration;
            }
            const bool idsChanged = _CanonicalizePrimIds(completed.snapshot.get(),&_impl->canonicalPrimIds,
                _impl->canonicalRegistryView);
            _impl->canonicalRegistryView = completed.snapshot->canonicalIds;
            _impl->canonicalIdsInitialized = true;
            if (idsChanged) {
                auto picking = std::make_shared<PickingTable>();
                picking->primPaths = completed.snapshot->primPaths;
                picking->instancerPaths = completed.snapshot->instancerPaths;
                _BuildPickingInstanceTopologies(completed.snapshot.get(),picking.get());
                if (_impl->snapshot && _impl->snapshot->picking && *_impl->snapshot->picking == *picking)
                    completed.snapshot->picking = _impl->snapshot->picking;
                else completed.snapshot->picking = std::move(picking);
            }
            _impl->snapshot = std::move(completed.snapshot);
            // Devices keep what they measured of a scene until it changes.
            if (_impl->snapshot->scene) _impl->snapshot->scene->state = prism::detail::SceneAccess::newState();
            // The first scene of the process has listed its cache entries:
            // the start trim may run (once per process).
            prism::cache::ScheduleStartTrim();
            if (!completed.residencyUnchanged) _SetCurrentResidency(*_impl->snapshot);
            const uint64_t replacedGeneration = _impl->activeGeneration;
            _impl->activeGeneration = completed.generation;
            while (!_impl->dirtyJournal.empty() &&
                   _impl->dirtyJournal.front().generation <=
                       _impl->inactiveGeneration)
                _impl->dirtyJournal.pop_front();
            // An incremental build's service resolved only the dirty materials.
            if (completed.materialService && _impl->materialService)
                completed.materialService->InheritResourceDependencies(*_impl->materialService);
            _impl->materialService = std::move(completed.materialService);
            _impl->snapshotBuildSeconds = completed.seconds;
            if (completed.reusedBank) ++_impl->reusedSnapshotBuilds;
            else ++_impl->snapshotBuilds;
            if (completed.pinnedBankFallback) {
                ++_impl->pinnedSnapshotFallbacks;
                ++_impl->conservativeRebuilds;
                _impl->lastRebuildReason = "inactive snapshot retained by a published frame";
            }
            if (completed.visibilityRecoveryRebuild) {
                ++_impl->visibilityRecoveryRebuilds;
                ++_impl->conservativeRebuilds;
                _impl->lastRebuildReason =
                    "visibility restore requires missing prototype records";
            }
            if (completed.sphereBatchFallback) {
                ++_impl->sphereBatchFallbacks;
                ++_impl->conservativeRebuilds;
                _impl->lastRebuildReason =
                    "sphere batch eligibility or topology changed";
            }
            if (completed.structuralLeafUpdate) ++_impl->structuralLeafUpdates;
            if (completed.structuralFallback) ++_impl->structuralFallbacks;
            if (completed.prototypeUpdateFallback) ++_impl->prototypeUpdateFallbacks;
            if (completed.placementTopologyFallback) ++_impl->placementTopologyFallbacks;
            if (!completed.updateFallbackReason.empty())
                _impl->lastRebuildReason = completed.updateFallbackReason;
            _impl->prototypeBuilds += completed.prototypeBuilds;
            if (_impl->firstPublishSeconds == 0.0)
                _impl->firstPublishSeconds = std::chrono::duration<double>(
                    std::chrono::steady_clock::now() -
                        _impl->constructionTime).count();
            // Occupying buildFuture keeps capture gated and preparation
            // pending until the spare bank is installed or dropped.
            if (completed.needsSpare)
                _impl->LaunchSpareLocked(completed.generation);
            published = true;
            // Lighting that waited for the camera to rest: the camera has
            // already been quiet, so refinement need not wait a full
            // interval again after this snapshot's preview.
            _impl->refineFromCameraChange = _impl->buildLightingOnly &&
                std::chrono::steady_clock::now() - _impl->lastCameraChange < std::chrono::seconds(1);
            // Material values alone (the build compiled no material) over
            // the snapshot whose image is displayed (its accumulation began
            // refining): the accumulation of this snapshot needs no preview.
            // Material values edited faster than the refinement delay (a
            // slider drag) preview instead, as camera moves do.
            const bool materialValues = _impl->buildMaterialOnly && _impl->materialService &&
                _impl->materialService->GetStats().compilations == 0;
            _impl->materialValueGeneration = materialValues && !_impl->rapidMaterialEdits &&
                _impl->refinedCameraKnown && _impl->refinedGeneration == replacedGeneration
                ? completed.generation : 0;
            _impl->rapidMaterialGeneration =
                materialValues && _impl->rapidMaterialEdits ? completed.generation : 0;
            _impl->conversionFailure.clear();
            _impl->PublishErrorLocked();
        } else if (!completed.error.empty()) {
            TF_WARN("PrismRT: background snapshot generation failed: %s",
                    completed.error.c_str());
            std::lock_guard lock(_impl->mutex);
            _impl->conversionFailure = completed.error;
            _impl->PublishErrorLocked();
        }
    }

    {
        std::lock_guard lock(_impl->mutex);
        if (refoldDue()) {
            const std::vector<SdfPath> promoted = _impl->materialService->PromotedMaterials();
            if (!promoted.empty()) {
                // Counts as the last edit: a build that fails is not tried again at once.
                _impl->lastMaterialEdit = std::chrono::steady_clock::now();
                _impl->sceneDirty = true;
                _impl->refoldGeneration = ++_impl->requestedGeneration;
                _impl->dirtyKinds |= static_cast<unsigned int>(SceneDirtyKind::Material);
                _impl->dirtyPaths.insert(promoted.begin(), promoted.end());
                decltype(_impl->dirtyJournal)::value_type record{_impl->requestedGeneration, static_cast<unsigned int>(SceneDirtyKind::Material), {}};
                record.paths.insert(promoted.begin(), promoted.end());
                _impl->dirtyJournal.push_back(std::move(record));
                _impl->lastRebuildReason = "edited materials fold again";
            }
        }
    }
    // Start or advance an owner-thread capture. Each call is bounded between
    // prim boundaries: about three milliseconds once a snapshot is displayed,
    // longer before the first one. _MakeStaticCopy retains typed sampled
    // leaves at time zero and recursively severs live handles.
    double captureBudget = kSteadyCaptureBudgetMilliseconds;
    bool captureWorked = false;
    // Whether the only edits are of lights and wait for the camera to rest.
    bool lightingHeld = false;
    {
        std::lock_guard lock(_impl->mutex);
        if (!_impl->snapshot)
            captureBudget = _impl->captureMilliseconds == 0.0 && _impl->firstPublishSeconds == 0.0
                ? kFirstCaptureBudgetMilliseconds : kInitialCaptureBudgetMilliseconds;
        // Edits of lights alone wait while the camera moves. A host light
        // that follows the camera (usdview's default camera light) changes
        // with every camera move; converting and uploading each of those
        // scenes restarted the render worker before any preview of the moving
        // camera could finish. Previews keep the displayed lighting until the
        // camera rests, then the latest lighting is captured once.
        const auto holdLighting = std::chrono::milliseconds(
            std::clamp(_impl->settings.refinementDelayMs / 2, 0, 50));
        const bool deferLighting = _impl->snapshot &&
            _impl->dirtyKinds == static_cast<unsigned int>(SceneDirtyKind::Environment) &&
            std::chrono::steady_clock::now() - _impl->lastCameraChange < holdLighting;
        lightingHeld = deferLighting && _impl->sceneDirty && !_impl->captureActive && !_impl->buildFuture.valid();
        if (lightingHeld) ++_impl->deferredEnvironmentCaptures;
        // Edits of lights alone also wait, a bounded time, while a frame or
        // a device preparation still holds the inactive bank (the snapshot
        // replaced last): a held bank cannot be updated, and the build would
        // convert the whole scene again instead (the geometry, its upload
        // and acceleration structures on a GPU) for a change of lighting.
        // The first image of the displayed snapshot releases it.
        const bool lightingOnly = _impl->snapshot &&
            _impl->dirtyKinds == static_cast<unsigned int>(SceneDirtyKind::Environment);
        const bool bankHeld = lightingOnly && _impl->sceneDirty && !_impl->captureActive &&
            !_impl->buildFuture.valid() && _impl->inactiveSnapshot &&
            !prism::revision::Exclusive(_impl->inactiveSnapshot);
        bool waitForBank = false;
        if (!bankHeld) {
            _impl->bankWaitKnown = false;
        } else if (!_impl->bankWaitKnown) {
            _impl->bankWaitKnown = true;
            _impl->bankWaitStart = std::chrono::steady_clock::now();
            ++_impl->heldBankWaits;
            waitForBank = true;
        } else {
            waitForBank = std::chrono::steady_clock::now() - _impl->bankWaitStart < kHeldBankWait;
        }
        if (_impl->sceneDirty && !_impl->captureActive &&
            !_impl->buildFuture.valid() && !deferLighting && !waitForBank && readScene) {
            _impl->bankWaitKnown = false;
            _impl->captureActive = true;
            _impl->captureGeneration = _impl->requestedGeneration;
            // The host's frame tells a step in time from an edit.
            std::optional<double> frame;
            if (auto source = HdSceneGlobalsSchema::GetFromSceneIndex(_impl->sceneIndex).GetCurrentFrame()) {
                const double value = source->GetTypedValue(0.0f);
                frame = std::isnan(value) ? std::numeric_limits<double>::lowest() : value; // NaN: the default time
            }
            if (_impl->capturedFrameKnown && frame != _impl->capturedFrame) _impl->captureTimeChanged = true;
            _impl->capturedFrame = frame;
            _impl->capturedFrameKnown = true;
            _impl->captureQueue.clear();
            _impl->captureQueued.clear();
            _impl->captureNativeRootsDirty = false;
            std::string structuralReason;
            const bool leafStructure = (_impl->dirtyKinds & static_cast<unsigned int>(SceneDirtyKind::Structure)) != 0 &&
                _impl->dirtyStructuralSafe &&
                _EligibleStructuralChanges(_impl->retainedSceneCache,_impl->sceneIndex,
                    _impl->dirtyStructuralChanges,_impl->settings.sphereBatching,&structuralReason,&_impl->nativePrototypeRoots);
            const unsigned int unsafeCapture = static_cast<unsigned int>(SceneDirtyKind::Unknown) |
                (leafStructure ? 0u : static_cast<unsigned int>(SceneDirtyKind::Structure));
            if (!leafStructure && !structuralReason.empty()) _impl->lastRebuildReason = structuralReason;
            _impl->captureFull = !_impl->staticPrimsComplete ||
                _impl->dirtyAllPaths ||
                (_impl->dirtyKinds & unsafeCapture) != 0;
            if (_impl->captureFull) {
                // Motion samples over the motion shutter (docs/motion_blur.md).
                _impl->captureMotionOn = prism::motion::Open(_impl->motionShutter) && _impl->motionResolver;
                _impl->captureMotion.open = float(_impl->motionShutter.open);
                _impl->captureMotion.close = float(_impl->motionShutter.close);
                _impl->captureMotion.times.clear();
                _impl->captureMotion.nonlinear = false;
                _impl->captureScene = HdRetainedSceneIndex::New();
                _impl->staticPrims.clear();
                _impl->staticPrimsComplete = false;
                _impl->captureQueue.push_back(SdfPath::AbsoluteRootPath());
                _impl->captureQueued.insert(SdfPath::AbsoluteRootPath());
            } else {
                _impl->captureScene = _impl->retainedSceneCache;
                // In path order: the retained index lists new children in
                // the order they are added, and later builds walk it.
                for (SdfPath const &path : _SortedPaths(_impl->dirtyPaths))
                    if (_impl->captureQueued.insert(path).second)
                        _impl->captureQueue.push_back(path);
            }
            _impl->captureDirtyKinds = _impl->dirtyKinds;
            _impl->captureDirtyPaths = _impl->dirtyPaths;
            _impl->captureResolverContext =
                ArGetResolver().GetCurrentContext();
            _impl->capturedPrims = 0;
            prism::load_profile::Mark("capture.start",
                "generation=" + std::to_string(_impl->captureGeneration) +
                (_impl->captureFull ? " full" : " incremental") +
                " kinds=" + std::to_string(_impl->dirtyKinds) +
                " paths=" + std::to_string(_impl->dirtyPaths.size()));
        }
        _impl->RefreshLoadingPhaseLocked();
    }
    // Prims are captured in batches taken from the queue front. Reading and
    // copying a batch runs in parallel outside the lock (scene index reads
    // are thread-safe, Hydra syncs prims in parallel); lights copy serially,
    // since their legacy data sources may read a host scene delegate. The
    // results are then applied in queue order, as one prim at a time did, so
    // the retained scene and the queue order are unchanged. The first batch
    // holds one prim per thread; later ones fill the remaining budget at the
    // measured cost per prim.
    struct CapturedPrim {
        SdfPath path;
        HdSceneIndexPrim prim;
        HdContainerDataSourceHandle copy;
        SdfPathVector children;
        bool keep = false;
    };
    std::vector<CapturedPrim> batch;
    const size_t threads = size_t(std::max(1, tbb::this_task_arena::max_concurrency()));
    size_t batchSize = threads;
    auto const captureStart = std::chrono::steady_clock::now();
    for (;;) {
        bool walkChildren = false;
        {
            std::lock_guard lock(_impl->mutex);
            if (!_impl->captureActive) break;
            if (_impl->CaptureSupersededLocked()) {
                _impl->captureActive = false;
                _impl->captureScene.Reset();
                _impl->captureQueue.clear();
                _impl->captureQueued.clear();
                break;
            }
            if (_impl->captureQueue.empty() || !readScene) break;
            captureWorked = true;
            batch.clear();
            while (batch.size() < batchSize && !_impl->captureQueue.empty()) {
                batch.push_back({_impl->captureQueue.front()});
                _impl->captureQueue.pop_front();
            }
            walkChildren = _impl->captureFull ||
                (_impl->captureDirtyKinds & static_cast<unsigned int>(SceneDirtyKind::Structure));
        }
        auto const batchStart = std::chrono::steady_clock::now();
        HdSceneIndexBaseRefPtr const &source = _impl->sceneIndex;
        HdSceneIndexBaseRefPtr const motionSource = _impl->captureMotionOn ? _impl->motionResolver : nullptr;
        auto read = [&](CapturedPrim &item) {
            item.prim = source->GetPrim(item.path);
            item.keep = _CapturePrimData(item.prim.primType) &&
                (!item.prim.primType.IsEmpty() || item.prim.dataSource);
            if (item.keep && !HdPrimTypeIsLight(item.prim.primType)) {
                if (motionSource) {
                    // Accelerations and angular velocities move along curves.
                    _MotionContext context{&_impl->captureMotion, false};
                    HdPrimvarsSchema const primvars = HdPrimvarsSchema::GetFromParent(item.prim.dataSource);
                    context.nonlinear = bool(primvars.GetPrimvar(HdTokens->accelerations)) ||
                        bool(primvars.GetPrimvar(HdTokens->angularVelocities));
                    item.copy = _MakeStaticPrimCopy(item.prim.primType, item.prim.dataSource, &context,
                                                    motionSource->GetPrim(item.path).dataSource);
                } else
                    item.copy = _MakeStaticPrimCopy(item.prim.primType, item.prim.dataSource);
            }
            if (walkChildren) item.children = source->GetChildPrimPaths(item.path);
        };
        if (batch.size() == 1) read(batch.front());
        else tbb::this_task_arena::isolate([&] {
            tbb::parallel_for(size_t(0), batch.size(), [&](size_t i) { read(batch[i]); });
        });
        for (CapturedPrim &item : batch) {
            if (!item.keep || !HdPrimTypeIsLight(item.prim.primType)) continue;
            // Lights other than domes keep their transform's motion samples.
            if (motionSource && item.prim.primType != HdPrimTypeTokens->domeLight) {
                _MotionContext context{&_impl->captureMotion, false};
                item.copy = _MakeStaticPrimCopy(item.prim.primType, item.prim.dataSource, &context,
                                                motionSource->GetPrim(item.path).dataSource);
            } else {
                item.copy = _MakeStaticPrimCopy(item.prim.primType, item.prim.dataSource);
            }
        }
        std::lock_guard lock(_impl->mutex);
        if (!_impl->captureActive) break;
        if (_impl->CaptureSupersededLocked()) {
            _impl->captureActive = false;
            _impl->captureScene.Reset();
            _impl->captureQueue.clear();
            _impl->captureQueued.clear();
            break;
        }
        for (CapturedPrim &item : batch) {
            SdfPath const &path = item.path;
            HdSceneIndexPrim const &prim = item.prim;
            auto prior = _impl->staticPrims.find(path);
            if (prim.primType == HdPrimTypeTokens->instancer ||
                HdInstancedBySchema::GetFromParent(prim.dataSource) ||
                (prior != _impl->staticPrims.end() &&
                 (prior->second.primType == HdPrimTypeTokens->instancer ||
                  HdInstancedBySchema::GetFromParent(prior->second.dataSource))))
                _impl->captureNativeRootsDirty = true;
            if (item.keep) {
                _impl->staticPrims[path] = {prim.primType, std::move(item.copy)};
                auto const &record = _impl->staticPrims[path];
                _impl->captureScene->AddPrims({{
                    path, record.primType, record.dataSource}});
                ++_impl->capturedPrims;
            } else {
                std::erase_if(_impl->staticPrims, [&](auto const &record) {
                    return record.first.HasPrefix(path);
                });
                _impl->captureNativeRootsDirty = true;
                // HdRetainedSceneIndex owns its own prim table. Erasing the
                // parallel record cache alone leaves the removed subtree
                // visible to the background converter.
                _impl->captureScene->RemovePrims({path});
            }
            for (SdfPath const &child : item.children)
                if (_impl->captureQueued.insert(child).second)
                    _impl->captureQueue.push_back(child);
        }
        auto const now = std::chrono::steady_clock::now();
        const double elapsed = std::chrono::duration<double, std::milli>(now - captureStart).count();
        if (elapsed >= captureBudget) break;
        const double perPrim = std::chrono::duration<double, std::milli>(now - batchStart).count() /
            double(batch.size());
        const double fit = perPrim > 0.0 ? (captureBudget - elapsed) / perPrim : double(8 * threads);
        batchSize = std::clamp(size_t(std::min(fit, double(8 * threads))), size_t(1), 8 * threads);
    }
    // The captured scene's outlook, noted for the renderer's devices outside
    // the bridge mutex (their listeners start shader compiles).
    std::optional<prism::SceneOutlook> capturedOutlook;
    std::optional<prism::SettingsOutlook> capturedSettings;
    {
        std::lock_guard lock(_impl->mutex);
        _impl->captureMilliseconds += std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - captureStart).count();
        if (captureWorked) _impl->captureBudgetMilliseconds = captureBudget;
        if (_impl->captureActive && _impl->captureQueue.empty() &&
            _impl->CaptureSupersededLocked()) {
            _impl->captureActive = false;
            _impl->captureScene.Reset();
        }
        if (_impl->captureActive && _impl->captureQueue.empty() &&
            !_impl->buildFuture.valid()) {
            _impl->staticPrimsComplete = true;
            if (_impl->captureFull || _impl->captureNativeRootsDirty) {
                _impl->nativePrototypeRoots.clear();
                for (auto const &[path,prim] : _impl->staticPrims) {
                    auto topology = HdInstancerTopologySchema::GetFromParent(prim.dataSource);
                    if (auto prototypes = topology.GetPrototypes())
                        for (auto const &root : prototypes->GetTypedValue(0.0f))
                            _impl->nativePrototypeRoots.insert(root);
                    auto by = HdInstancedBySchema::GetFromParent(prim.dataSource);
                    if (auto roots = by.GetPrototypeRoots())
                        for (auto const &root : roots->GetTypedValue(0.0f))
                            _impl->nativePrototypeRoots.insert(root);
                }
            }
            _impl->retainedSceneCache = _impl->captureScene;
            const uint64_t generation = _impl->captureGeneration;
            prism::load_profile::Mark("capture.done",
                "generation=" + std::to_string(generation) +
                " prims=" + std::to_string(_impl->capturedPrims) +
                " capture_ms=" + std::to_string(int(_impl->captureMilliseconds)));
            // Motion: the capture holds motion samples (a shutter alone moves nothing).
            capturedOutlook = _CapturedOutlook(_impl->staticPrims, _impl->settings.honorDoubleSided,
                                               _impl->captureMotionOn && (_impl->captureMotion.times.size() > 1 ||
                                                                          _impl->captureMotion.nonlinear.load()));
            capturedOutlook->neutralBackdrop = _impl->settings.backdrop != prism::BackdropStyle::None &&
                _impl->settings.backdropLightBounce == prism::BackdropLightBounce::Neutral;
            capturedSettings = prism::SettingsOutlook{_impl->settings.honorDoubleSided,
                                                      _impl->settings.textureStreaming,
                                                      _impl->settings.mnee != prism::MneeMode::Off,
                                                      !_impl->settings.domeLightCameraVisibility,
                                                      _impl->settings.EffectiveTextureSizeLimit()};
            HdSceneIndexBaseRefPtr retained = _impl->captureScene;
            TfTokenVector tags = _impl->renderTags;
            RenderSettings jobSettings = _impl->settings;
            // The motion samples the captured scene holds.
            jobSettings.motionShutterOpen = _impl->captureMotionOn ? double(_impl->captureMotion.open) : 0.0;
            jobSettings.motionShutterClose = _impl->captureMotionOn ? double(_impl->captureMotion.close) : 0.0;
            jobSettings.motionTimes.assign(_impl->captureMotion.times.begin(), _impl->captureMotion.times.end());
            jobSettings.motionMinimumSteps = _impl->captureMotion.nonlinear ? prism::motion::kMaxSteps : 2u;
            // The colour management the snapshot is built in (the renderer's
            // current one, which SetSettings changes).
            const prism::MaterialSettings jobMaterials = _impl->renderer->materialSettings();
            unsigned int jobDirtyKinds = _impl->captureDirtyKinds;
            auto jobDirtyPaths = _impl->captureDirtyPaths;
            decltype(jobDirtyPaths) jobPlacementPaths, jobPrototypePaths, jobMaterialPaths;
            bool jobPathsKnown = true;  // jobDirtyPaths has every edited prim
            std::vector<StructuralChange> jobStructuralChanges;
            bool jobStructuralSafe = true;
            std::string jobStructuralReason;
            if (!_impl->canonicalRegistryView ||
                _impl->canonicalRegistryView->size() != _impl->canonicalPrimIds.size())
                _impl->canonicalRegistryView = std::make_shared<const CanonicalPrimIds>(_impl->canonicalPrimIds);
            auto canonicalSeed = _impl->canonicalRegistryView;
            ArResolverContext resolverContext = _impl->captureResolverContext;
            RTCDevice device = _impl->device;
            std::shared_ptr<PrototypePool> prototypePool =
                _impl->prototypePool;
            std::shared_ptr<Snapshot> bank = std::move(
                _impl->inactiveSnapshot);
            std::shared_ptr<const PickingTable> publishedPicking =
                _impl->snapshot ? _impl->snapshot->picking : nullptr;
            const bool pinnedBankFallback = bank && !prism::revision::Exclusive(bank);
            if (pinnedBankFallback) bank.reset();
            // A bank loaded in another working space or with another SSS
            // fallback or binding purposes cannot be updated.
            if (bank && (bank->materialIdentity != jobMaterials.Identity() ||
                         bank->bindingPurposes != jobSettings.materialBindingPurposes)) bank.reset();
            const uint64_t bankGeneration = _impl->inactiveGeneration;
            {
                // Even without a bank, each kind must keep its own paths.
                // With a bank, replay every generation it has not yet seen.
                const uint64_t replayAfter = bank ? bankGeneration : _impl->activeGeneration;
                jobDirtyKinds = 0;
                jobDirtyPaths.clear();
                jobPlacementPaths.clear();
                jobPrototypePaths.clear();
                jobMaterialPaths.clear();
                bool allPlacements = false, allPrototypes = false, allMaterials = false;
                for (auto const &record : _impl->dirtyJournal) {
                    if (record.generation <= replayAfter ||
                        record.generation > generation) continue;
                    jobDirtyKinds |= record.kinds;
                    if (record.kinds & static_cast<unsigned int>(SceneDirtyKind::Structure)) {
                        jobStructuralSafe &= record.structuralEligible;
                        if (!record.structuralReason.empty()) jobStructuralReason = record.structuralReason;
                        if (record.structuralChanges.empty())
                            jobStructuralChanges.push_back({StructuralChange::Operation::Unknown,{},{},{},true});
                        else jobStructuralChanges.insert(jobStructuralChanges.end(),
                            record.structuralChanges.begin(),record.structuralChanges.end());
                    }
                    jobDirtyPaths.insert(
                        record.paths.begin(), record.paths.end());
                    jobPathsKnown &= !record.paths.empty();
                    if (record.kinds & static_cast<unsigned int>(
                            SceneDirtyKind::Placement)) {
                        allPlacements |= record.paths.empty();
                        jobPlacementPaths.insert(
                            record.paths.begin(), record.paths.end());
                    }
                    if (record.kinds & static_cast<unsigned int>(
                            SceneDirtyKind::Prototype)) {
                        allPrototypes |= record.paths.empty();
                        jobPrototypePaths.insert(
                            record.paths.begin(), record.paths.end());
                    }
                    if (record.kinds & static_cast<unsigned int>(
                            SceneDirtyKind::Material)) {
                        allMaterials |= record.paths.empty();
                        jobMaterialPaths.insert(
                            record.paths.begin(), record.paths.end());
                    }
                }
                if (allPlacements) jobPlacementPaths.clear();
                if (allPrototypes) {
                    // Prototype refresh interprets an empty set as no work,
                    // so enumerate captured geometry plus old bank records.
                    // Retaining old paths lets a now-unsupported prim drop
                    // its stale prototype too.
                    jobPrototypePaths.clear();
                    for (auto const &[path, prim] : _impl->staticPrims)
                        if (prim.primType == HdPrimTypeTokens->mesh ||
                            prim.primType == HdPrimTypeTokens->sphere)
                            jobPrototypePaths.insert(path);
                    if (bank) {
                        for (auto const &[path, prototype] : bank->prototypes)
                            jobPrototypePaths.insert(path);
                        for (auto const &[path, location] : bank->sphereBatchLocations)
                            jobPrototypePaths.insert(path);
                    }
                }
                if (allMaterials) jobMaterialPaths.clear();
            }
            _impl->lastPlacementDirtyPathCount = jobPlacementPaths.size();
            _impl->lastPrototypeDirtyPathCount = jobPrototypePaths.size();
            _impl->lastMaterialDirtyPathCount = jobMaterialPaths.size();
            const bool promoteEdits = _impl->capturedFrame.has_value() && !_impl->captureTimeChanged;
            _impl->captureTimeChanged = false;
            std::vector<SdfPath> refold;
            std::shared_ptr<prism::device::RenderDevice> refoldDevice;
            if (generation == _impl->refoldGeneration && _impl->materialService) {
                refold = _impl->materialService->PromotedMaterials();
                refoldDevice = SessionAccess::device(_impl->session);
                ++_impl->materialRefolds;
            }
            _impl->inactiveGeneration = 0;
            _impl->captureActive = false;
            _impl->captureScene.Reset();
            _impl->sceneDirty = false;
            _impl->dirtyKinds = 0;
            _impl->dirtyAllPaths = false;
            _impl->dirtyPaths.clear();
            _impl->dirtyStructuralChanges.clear();
            _impl->dirtyStructuralSafe = true;
            // Edits of lights that came during the first capture: the next one takes them.
            for (auto const &record : _impl->dirtyJournal) {
                if (record.generation <= generation) continue;
                _impl->sceneDirty = true;
                _impl->dirtyKinds |= record.kinds;
                _impl->dirtyAllPaths |= record.paths.empty();
                _impl->dirtyPaths.insert(record.paths.begin(), record.paths.end());
            }
            _impl->buildingGeneration = generation;
            _impl->jobScene = retained;
            _impl->jobRenderTags = tags;
            _impl->jobSettings = jobSettings;
            _impl->jobMaterials = jobMaterials;
            _impl->jobResolverContext = resolverContext;
            _impl->buildIsSpare = false;
            _impl->buildLightingOnly =
                jobDirtyKinds == static_cast<unsigned int>(SceneDirtyKind::Environment);
            _impl->buildMaterialOnly =
                jobDirtyKinds == static_cast<unsigned int>(SceneDirtyKind::Material);
            auto cancel = std::make_shared<BuildCancel>();
            _impl->buildCancel = cancel;
            _impl->buildFuture = std::async(std::launch::async,
                [generation, associationScope = reinterpret_cast<uint64_t>(_impl->sceneIndex.operator->()),
                 retained = std::move(retained),
                 tags = std::move(tags), jobSettings, jobOutputAlpha = _impl->outputAlpha, resolverContext,
                 jobDirtyKinds, canonicalSeed = std::move(canonicalSeed),
                 jobStructuralChanges = std::move(jobStructuralChanges),
                 jobStructuralSafe, jobStructuralReason = std::move(jobStructuralReason),
                 jobDirtyPaths = std::move(jobDirtyPaths), jobPathsKnown,
                 jobPlacementPaths = std::move(jobPlacementPaths),
                 jobPrototypePaths = std::move(jobPrototypePaths),
                 jobMaterialPaths = std::move(jobMaterialPaths),
                 bank = std::move(bank), device, pinnedBankFallback,
                 publishedPicking = std::move(publishedPicking),
                 prototypePool = std::move(prototypePool),
                 cancel = std::move(cancel),
                 promoteEdits, refold = std::move(refold), refoldDevice = std::move(refoldDevice),
                 renderer = _impl->renderer, jobMaterials, work = prism::exit_guard::Work()]() mutable {
                    // The exit of the process waits for the job (core/exit_guard.h).
                    const prism::exit_guard::Work running = std::move(work);
                    // The delegate's diagnostics and progress on this thread.
                    prism::logging::Bind logBinding(&renderer->logger());
                    prism::progress::Bind progressBinding(&renderer->progress());
                    SceneBridge::Impl::BuildResult result;
                    result.generation = generation;
                    result.pinnedBankFallback = pinnedBankFallback;
                    auto const start = std::chrono::steady_clock::now();
                    prism::load_profile::Scope profile("snapshot.build");
                    profile.detail("generation=" + std::to_string(generation) +
                                   (bank ? " bank" : " full"));
                    try {
                        // Test hooks: PRISM_TEST_SNAPSHOT_FAILURE set fails
                        // every scene conversion; see _TestFailureCountDue.
                        if (bridge::_TestFailureCountDue())
                            throw std::runtime_error("PRISM_TEST_SNAPSHOT_FAILURE_COUNT: forced scene conversion failure");
                        if (const char *failure = std::getenv("PRISM_TEST_SNAPSHOT_FAILURE");
                            failure && *failure)
                            throw std::runtime_error("PRISM_TEST_SNAPSHOT_FAILURE: forced scene conversion failure");
                        bool placementTopologyChanged = false;
                        bool sphereBatchTopologyChanged = false;
                        ArResolverContextBinder binder(resolverContext);
                        mdl::Context &context = SharedMdlContext();
                        result.materialService =
                            std::make_unique<MaterialService>(
                                &context, renderer->options(), jobMaterials, associationScope);
                        result.materialService->SetResourceRevision(
                            static_cast<uint64_t>(jobSettings.resourceRevision));
                        result.materialService->SetCompileMode(jobSettings.compileMode);
                        result.materialService->SetPromoteEdits(promoteEdits);
                        result.materialService->SetRefold(refold);
                        std::string structuralReason = jobStructuralReason;
                        bool leafStructure = jobStructuralSafe &&
                            (jobDirtyKinds & static_cast<unsigned int>(SceneDirtyKind::Structure)) != 0 &&
                            _EligibleStructuralChanges(retained,retained,jobStructuralChanges,
                                jobSettings.sphereBatching,&structuralReason);
                        if (leafStructure && bank) for (auto const &change : jobStructuralChanges) {
                            for (auto const &[path,location] : bank->sphereBatchLocations)
                                if (path.HasPrefix(change.path) ||
                                    (!change.newPath.IsEmpty() && path.HasPrefix(change.newPath))) leafStructure = false;
                        }
                        if (leafStructure && bank && !_RekeyStructuralRenames(retained,
                                jobStructuralChanges,bank.get(),nullptr,tags,nullptr,{},true)) {
                            leafStructure = false;
                            structuralReason = "structural rename destination conflicts with retained identities";
                        }
                        const unsigned int unsafeKinds = static_cast<unsigned int>(SceneDirtyKind::Unknown) |
                            (leafStructure ? 0u : static_cast<unsigned int>(SceneDirtyKind::Structure));
                        result.structuralFallback = (jobDirtyKinds & static_cast<unsigned int>(SceneDirtyKind::Structure)) && !leafStructure;
                        if (result.structuralFallback) result.updateFallbackReason = structuralReason.empty()
                            ? "structural bank topology requires full rebuild" : structuralReason;
                        if (cancel->load(std::memory_order_relaxed)) {
                            return result;
                        } else if (bank && (jobDirtyKinds & unsafeKinds) == 0) {
                            const uint64_t priorPrototypeBuilds =
                                bank->prototypeBuildCount;
                            bank->canonicalIds = canonicalSeed;
                            bank->primPaths.resize(std::max(bank->primPaths.size(),canonicalSeed->size()));
                            bank->instancerPaths.resize(bank->primPaths.size());
                            bank->lastStructuralPathsUpdated = 0;
                            bank->lastStructuralPlacementsAttached = 0;
                            bank->lastStructuralPlacementsDetached = 0;
                            bank->lastCanonicalRecordsVisited = 0;
                            bank->lastPickingRecordsVisited = 0;
                            bank->changedPickingPrims.clear();
                            bank->lastCountRecordsVisited = 0;
                            bank->lastInputMetadataPrototypesVisited = 0;
                            bank->lastDependencyPlacementsVisited = 0;
                            bank->lastCanonicalMilliseconds = 0;
                            bank->lastPickingMilliseconds = 0;
                            bank->lastCountsMilliseconds = 0;
                            bank->lastDependencyMilliseconds = 0;
                            bank->lastInputMetadataMilliseconds = 0;
                            bank->lastInputComparisonMilliseconds = 0;
                            bank->lastPlacementReconcileMilliseconds = 0;
                            bank->lastPlacementRecordsVisited = 0;
                            bank->lastInstanceArrayElementsScanned = 0;
                            bank->lastPlacementTopologyAttached = 0;
                            bank->lastPlacementTopologyDetached = 0;
                            bank->lastVisibilityPlacementsUpdated = 0;
                            bank->lastPlacementTransformsUpdated = 0;
                            bank->lastPrototypePlacementsRepointed = 0;
                            bank->lastPrototypePathsUpdated = 0;
                            const bool restoredPrototypes = _RestoreEvictedPrototypes(
                                retained, result.materialService.get(), bank.get(), tags,
                                [cancel] { return cancel->load(std::memory_order_relaxed); });
                            std::vector<std::shared_ptr<PrototypeStorage>> displacedStorage;
                            struct BankCleanup {
                                std::shared_ptr<Snapshot> *bank;
                                ~BankCleanup() { bank->reset(); }
                            } bankCleanup{&bank};
                            for (auto path = jobPrototypePaths.begin(); path != jobPrototypePaths.end();) {
                                if (retained->GetPrim(*path).primType == HdPrimTypeTokens->instancer) {
                                    jobPlacementPaths.insert(*path);
                                    jobDirtyKinds |= static_cast<unsigned int>(SceneDirtyKind::Placement);
                                    path = jobPrototypePaths.erase(path);
                                } else ++path;
                            }
                            const bool lightsMoved = (jobDirtyKinds & static_cast<unsigned int>(
                                SceneDirtyKind::Placement)) != 0 && _MovesLights(*bank, jobPlacementPaths);
                            bool placementRebuiltAll = false;
                            bool placementNeedsFullSnapshot = false;
                            bool batchNeedsFullSnapshot = false;
                            const bool hadGlobalPlacement = jobPlacementPaths.empty() &&
                                (jobDirtyKinds & static_cast<unsigned int>(SceneDirtyKind::Placement));
                            if (leafStructure) {
                                result.structuralLeafUpdate = true;
                                placementTopologyChanged = true;
                                if (!_UpdateStructuralLeaves(retained,jobStructuralChanges,
                                    result.materialService.get(),bank.get(),tags,&displacedStorage,[cancel] {
                                        return cancel->load(std::memory_order_relaxed);
                                    })) {
                                    if (cancel->load(std::memory_order_relaxed)) return result;
                                    bank = _BuildSnapshot(retained,result.materialService.get(),jobSettings,jobMaterials,tags,
                                        device,prototypePool,[cancel] { return cancel->load(std::memory_order_relaxed); });
                                    if (!bank) return result;
                                    batchNeedsFullSnapshot = true; placementRebuiltAll = true;
                                    result.structuralLeafUpdate = false; result.structuralFallback = true;
                                    result.updateFallbackReason = "structural leaf update failed; full rebuild required";
                                }
                                for (auto const &change : jobStructuralChanges) {
                                    jobPrototypePaths.erase(change.path); jobPlacementPaths.erase(change.path);
                                }
                                if (!hadGlobalPlacement && jobPlacementPaths.empty())
                                    jobDirtyKinds &= ~static_cast<unsigned int>(SceneDirtyKind::Placement);
                            }
                            std::unordered_set<SdfPath, SdfPath::Hash>
                                batchDirtyPaths = jobPrototypePaths;
                            batchDirtyPaths.insert(jobPlacementPaths.begin(),
                                                   jobPlacementPaths.end());
                            if (jobPlacementPaths.empty() &&
                                (jobDirtyKinds & static_cast<unsigned int>(
                                    SceneDirtyKind::Placement)) != 0) {
                                for (auto const &dependency :
                                     bank->sphereBatchDependencies)
                                    batchDirtyPaths.insert(dependency.first);
                            }
                            std::unordered_set<SdfPath, SdfPath::Hash>
                                handledBatchPaths;
                            if (!batchNeedsFullSnapshot && !_RefreshSphereBatches(
                                    retained, batchDirtyPaths,
                                    result.materialService.get(), bank.get(),
                                    tags, &handledBatchPaths, true)) {
                                bank = _BuildSnapshot(
                                    retained, result.materialService.get(),
                                    jobSettings, jobMaterials, tags, device, prototypePool,
                                    [cancel] {
                                        return cancel->load(
                                            std::memory_order_relaxed);
                                    });
                                if (!bank) return result;
                                batchNeedsFullSnapshot = true;
                                placementRebuiltAll = true;
                                result.sphereBatchFallback = true;
                            }
                            for (SdfPath const &path : handledBatchPaths) {
                                jobPrototypePaths.erase(path);
                                jobPlacementPaths.erase(path);
                            }
                            sphereBatchTopologyChanged =
                                !handledBatchPaths.empty() || batchNeedsFullSnapshot;
                            if (!batchNeedsFullSnapshot &&
                                jobDirtyKinds & static_cast<unsigned int>(
                                    SceneDirtyKind::Prototype))
                            {
                                if (!jobPrototypePaths.empty() && !_RefreshPrototypes(
                                    retained, jobPrototypePaths, result.materialService.get(),
                                    bank.get(), tags, &displacedStorage)) {
                                    bank = _BuildSnapshot(retained, result.materialService.get(),
                                        jobSettings, jobMaterials, tags, device, prototypePool, [cancel] {
                                            return cancel->load(std::memory_order_relaxed);
                                        });
                                    if (!bank) return result;
                                    batchNeedsFullSnapshot = true;
                                    placementRebuiltAll = true;
                                    result.prototypeUpdateFallback = true;
                                    result.updateFallbackReason = "prototype conversion or geometry type requires full rebuild";
                                }
                            }
                            if (cancel->load(std::memory_order_relaxed))
                                return result;
                            // Replay placement edits after prototype repointing,
                            // then commit the complete inactive scene once.
                            if (!batchNeedsFullSnapshot &&
                                jobDirtyKinds & static_cast<unsigned int>(
                                    SceneDirtyKind::Placement)) {
                                // These steps stored every instancer's newest inputs: without earlier
                                // ones to compare with, an edited instancer updates all its placements.
                                if (leafStructure || restoredPrototypes)
                                    for (SdfPath const &path : jobPlacementPaths)
                                        bank->instancerInputs.erase(path);
                                bool const placementUpdated = _UpdatePlacements(retained, bank.get(),
                                  tags, jobPlacementPaths, [cancel] {
                                    return cancel->load(
                                        std::memory_order_relaxed);
                                }, &placementRebuiltAll,
                                    &placementNeedsFullSnapshot,
                                    &placementTopologyChanged, false, true,
                                    &result.updateFallbackReason);
                                if (!placementUpdated && !cancel->load(std::memory_order_relaxed)) {
                                    placementNeedsFullSnapshot = true;
                                    placementRebuiltAll = true;
                                    if (result.updateFallbackReason.empty())
                                        result.updateFallbackReason = "placement update failed; full rebuild required";
                                }
                            }
                            if (cancel->load(std::memory_order_relaxed))
                                return result;
                            result.placementTopologyFallback = placementRebuiltAll && !batchNeedsFullSnapshot;
                            if (!batchNeedsFullSnapshot &&
                                placementNeedsFullSnapshot) {
                                bank = _BuildSnapshot(
                                    retained, result.materialService.get(),
                                    jobSettings, jobMaterials, tags, device, prototypePool,
                                    [cancel] {
                                        return cancel->load(
                                            std::memory_order_relaxed);
                                    });
                                placementRebuiltAll = true;
                                if (!bank) return result;
                            }
                            // A material edit can change how meshes are displaced or, with
                            // prism:geometry:sharedTangents auto, flip a mesh's (or its geometry group's)
                            // decision, which converts those meshes again.
                            bool meshesReconverted = false;
                            if (jobDirtyKinds & static_cast<unsigned int>(
                                    SceneDirtyKind::Material)) {
                                _RefreshMaterials(
                                    retained, result.materialService.get(), bank.get(),
                                    jobMaterialPaths);
                                if (!batchNeedsFullSnapshot && !placementNeedsFullSnapshot &&
                                    !cancel->load(std::memory_order_relaxed) &&
                                    !_ReconvertAfterMaterials(retained, result.materialService.get(),
                                        bank.get(), tags, jobMaterialPaths, &displacedStorage,
                                        &meshesReconverted)) {
                                    if (cancel->load(std::memory_order_relaxed)) return result;
                                    bank = _BuildSnapshot(retained, result.materialService.get(),
                                        jobSettings, jobMaterials, tags, device, prototypePool, [cancel] {
                                            return cancel->load(std::memory_order_relaxed);
                                        });
                                    if (!bank) return result;
                                    batchNeedsFullSnapshot = true;
                                    placementRebuiltAll = true;
                                    meshesReconverted = false;
                                    result.prototypeUpdateFallback = true;
                                    result.updateFallbackReason = "material edit that changes meshes requires full rebuild";
                                }
                                char const *const rebuildReason =
                                    _VolumesReadMaterials(*bank, jobMaterialPaths) ? "a volume's material changed"
                                    : _BatchedSphereReadsObjectSpace(*bank)
                                        ? "a batched sphere's material reads object space" : nullptr;
                                if (!batchNeedsFullSnapshot && !placementNeedsFullSnapshot &&
                                    !cancel->load(std::memory_order_relaxed) && rebuildReason) {
                                    bank = _BuildSnapshot(retained, result.materialService.get(),
                                        jobSettings, jobMaterials, tags, device, prototypePool, [cancel] {
                                            return cancel->load(std::memory_order_relaxed);
                                        });
                                    if (!bank) return result;
                                    batchNeedsFullSnapshot = true;
                                    placementRebuiltAll = true;
                                    meshesReconverted = false;
                                    result.prototypeUpdateFallback = true;
                                    result.updateFallbackReason = rebuildReason;
                                }
                            }
                            if (cancel->load(std::memory_order_relaxed))
                                return result;
                            if (lightsMoved || (jobDirtyKinds & static_cast<unsigned int>(
                                    SceneDirtyKind::Environment)) != 0) {
                                bank->domeCount = 0;
                                bank->scene->noEnvironment = true;
                                auto black = std::make_unique<ColorTexture>(
                                    Color3(0.0f));
                                bank->environment =
                                    std::make_unique<ConstantColorBackground>(
                                        black.get());
                                bank->environmentTexture = std::move(black);
                                bank->scene->environment = bank->environment.get();
                                bank->domeEnvironments.clear();
                                bank->lightTextureFiles.clear();
                                bank->lightMemoryTextures.clear();
                                bank->scene->lights.clear();
                                bank->lightPlacements.clear();
                                bank->lightInstancers.clear();
                                bank->instancedDomes.clear();
                                auto const links = std::tuple(bank->lightLinkBits, bank->shadowLinkBits,
                                                              bank->linkCollections);
                                bank->lightLinkBits.clear();
                                bank->shadowLinkBits.clear();
                                bank->linkCollections.clear();
                                _RefreshEnvironment(
                                    retained, SdfPath::AbsoluteRootPath(), bank.get());
                                _ApplyDefaultDome(retained, bank.get());
                                // The masks stay right while the placements and the links are the same.
                                if (leafStructure || restoredPrototypes || placementTopologyChanged ||
                                    sphereBatchTopologyChanged ||
                                    links != std::tie(bank->lightLinkBits, bank->shadowLinkBits,
                                                      bank->linkCollections))
                                    _ApplyLinkMasks(retained, bank.get());
                            } else if (leafStructure || restoredPrototypes || placementTopologyChanged) {
                                // Placements this job attached have no link masks yet; an edit that
                                // only moves placements keeps the bank's.
                                _ApplyLinkMasks(retained, bank.get());
                            }
                            const bool samePlacements = !leafStructure && !restoredPrototypes &&
                                !placementTopologyChanged && !sphereBatchTopologyChanged;
                            _ApplyShadowCatchers(retained, bank.get(), tags,
                                                 samePlacements && jobPathsKnown ? &jobDirtyPaths : nullptr);
                            _ApplyInstancePrimvars(retained, bank.get());
                            result.residencyUnchanged =
                                jobDirtyKinds == static_cast<unsigned int>(SceneDirtyKind::Placement) &&
                                !restoredPrototypes && !placementTopologyChanged && !sphereBatchTopologyChanged &&
                                !placementNeedsFullSnapshot && !batchNeedsFullSnapshot &&
                                bank->lastVisibilityPlacementsUpdated == 0 &&
                                prototypePool->hiddenGeometryBudgetBytes.load() == 0;
                            const bool retentionDetached = !result.residencyUnchanged &&
                                _ApplyHiddenGeometryBudget(bank.get());
                            placementTopologyChanged |= restoredPrototypes || retentionDetached;
                            if (!batchNeedsFullSnapshot && !placementNeedsFullSnapshot &&
                                (retentionDetached || meshesReconverted || (jobDirtyKinds & (static_cast<unsigned int>(SceneDirtyKind::Prototype) |
                                    static_cast<unsigned int>(SceneDirtyKind::Placement) |
                                    static_cast<unsigned int>(SceneDirtyKind::Structure))) != 0)) {
                                if (cancel->load(std::memory_order_relaxed)) return result;
                                auto const commitStart = std::chrono::steady_clock::now();
                                prism::CommitLargeScene(bank->scene->scene);
                                ++bank->prototypePool->topLevelSceneCommits;
                                bank->embreeSceneCommitSeconds += std::chrono::duration<double>(
                                    std::chrono::steady_clock::now() - commitStart).count();
                            }
                            result.snapshot = std::move(bank);
                            const bool rebuiltSnapshot =
                                placementNeedsFullSnapshot ||
                                batchNeedsFullSnapshot;
                            result.reusedBank = !rebuiltSnapshot;
                            if (result.reusedBank &&
                                (meshesReconverted || (jobDirtyKinds & (static_cast<unsigned int>(
                                    SceneDirtyKind::Prototype) | static_cast<unsigned int>(SceneDirtyKind::Structure))) != 0))
                                _RefreshCachedCounts(result.snapshot.get());
                            result.visibilityRecoveryRebuild =
                                placementNeedsFullSnapshot;
                            result.prototypeBuilds = rebuiltSnapshot
                                ? result.snapshot->prototypeBuildCount
                                : result.snapshot->prototypeBuildCount -
                                    priorPrototypeBuilds;
                            // A visibility restore with no retained
                            // placement IDs rebuilt the full TLAS. Keep the
                            // second bank at the same state so the next
                            // unrelated edit cannot republish an older hidden
                            // scene; Prepare builds it after publication.
                            result.needsSpare = placementRebuiltAll &&
                                result.snapshot &&
                                !cancel->load(std::memory_order_relaxed);
                        } else {
                            result.snapshot = _BuildSnapshot(
                                retained, result.materialService.get(),
                                jobSettings, jobMaterials, tags, device, prototypePool,
                                [cancel] {
                                    return cancel->load(
                                        std::memory_order_relaxed);
                                });
                            result.prototypeBuilds = result.snapshot
                                ? result.snapshot->prototypeBuildCount : 0;
                            // Keep a synchronized mutable bank so the first
                            // local edit after a structural rebuild does not
                            // require another full conversion. Prepare builds
                            // it after publication so the first image does
                            // not wait for it.
                            result.needsSpare = result.snapshot &&
                                !cancel->load(std::memory_order_relaxed);
                        }
                        if (result.snapshot && result.snapshot->scene) {
                            auto const previousPicking =
                                result.snapshot->picking;
                            auto const fallbackPicking = publishedPicking
                                ? publishedPicking : previousPicking;
                            const unsigned int nonTopologyKinds =
                                jobDirtyKinds & ~static_cast<unsigned int>(
                                    SceneDirtyKind::Placement);
                            const bool placementOnly =
                                (jobDirtyKinds & static_cast<unsigned int>(
                                    SceneDirtyKind::Placement)) != 0 &&
                                nonTopologyKinds == 0;
                            const bool onlyMaterialEnvironment =
                                jobDirtyKinds != 0 &&
                                (jobDirtyKinds & ~(
                                    static_cast<unsigned int>(SceneDirtyKind::Material) |
                                    static_cast<unsigned int>(SceneDirtyKind::Environment))) == 0;
                            const bool canReusePickingDirectly = result.reusedBank &&
                                fallbackPicking &&
                                (onlyMaterialEnvironment ||
                                 (placementOnly && !placementTopologyChanged &&
                                  !sphereBatchTopologyChanged));
                            if (canReusePickingDirectly) {
                                result.snapshot->picking = fallbackPicking;
                            } else {
                                const bool partialPicking = result.reusedBank && placementOnly &&
                                    !sphereBatchTopologyChanged && fallbackPicking;
                                auto picking = partialPicking
                                    ? std::make_shared<PickingTable>(*fallbackPicking)
                                    : std::make_shared<PickingTable>();
                                picking->primPaths = result.snapshot->primPaths;
                                picking->instancerPaths =
                                    result.snapshot->instancerPaths;
                                _BuildPickingInstanceTopologies(
                                    result.snapshot.get(), picking.get(), partialPicking
                                        ? &result.snapshot->changedPickingPrims : nullptr);
                                if (publishedPicking &&
                                    *publishedPicking == *picking)
                                    result.snapshot->picking = publishedPicking;
                                else if (previousPicking &&
                                    *previousPicking == *picking)
                                    result.snapshot->picking = previousPicking;
                                else
                                    result.snapshot->picking = std::move(picking);
                            }
                            result.snapshot->scene->max_depth =
                                jobSettings.maxDepth;
                            result.snapshot->scene->rr_min_depth =
                                jobSettings.rouletteDepth;
                            result.snapshot->scene->max_volume_depth = jobSettings.maxVolumeDepth;
                            result.snapshot->scene->emissiveSphereNee =
                                jobSettings.emissiveSphereNee;
                            result.snapshot->scene->separateDome = jobSettings.separateDome;
                            result.snapshot->scene->rouletteMode = jobSettings.rouletteMode;
                            result.snapshot->scene->sobolGroups = jobSettings.sobolGroups;
                            result.snapshot->scene->domeFolding = jobSettings.domeFolding;
                            result.snapshot->scene->mneeMode = jobSettings.mnee;
                            result.snapshot->scene->causticPassMode = jobSettings.causticPass;
                            result.snapshot->scene->setBackgroundView(
                                {jobOutputAlpha, jobSettings.domeLightCameraVisibility,
                                 jobSettings.backdrop != prism::BackdropStyle::None});
                            result.snapshot->scene->neutralBackdrop =
                                jobSettings.backdropLightBounce == prism::BackdropLightBounce::Neutral;
                            result.snapshot->scene->environmentSampling =
                                jobSettings.environmentSampling ==
                                    RenderSettings::EnvironmentSampling::Mis;
                            result.snapshot->scene->textureFiltering =
                                jobSettings.textureFiltering;
                            result.snapshot->scene->honorDoubleSided =
                                jobSettings.honorDoubleSided;
                            result.snapshot->scene->metersPerUnit = MediaScale(jobSettings);
                            result.snapshot->scene->textureStreaming =
                                jobSettings.textureStreaming;
                            result.snapshot->scene->textureSizeLimit =
                                jobSettings.EffectiveTextureSizeLimit();
                            result.snapshot->scene->gpuTextureBudgetMiB =
                                jobSettings.gpuTextureBudgetMiB;
                            result.snapshot->scene->gpuTexturePrecision =
                                jobSettings.gpuTexturePrecision;
                            result.snapshot->scene->gpuTextureFilter =
                                jobSettings.gpuTextureFilter;
                            _ComputeMotion(retained, result.snapshot.get(), jobSettings);
                            // The folded programs' kernel compiles while the displayed scene renders.
                            if (!refold.empty() && !cancel->load(std::memory_order_relaxed)) {
                                if (refoldDevice) refoldDevice->PrepareAhead(*result.snapshot->scene);
                                if (!cancel->load(std::memory_order_relaxed)) result.materialService->CommitRefold();
                            }
                        }
                    } catch (std::bad_alloc const &) {
                        // Release the partial scene before reporting.
                        result.snapshot.reset();
                        result.error = "out of memory while preparing the scene";
                        result.outOfMemory = true;
                    } catch (std::exception const &e) {
                        result.error = e.what();
                    } catch (...) {
                        result.error = "unknown exception";
                    }
                    result.seconds = std::chrono::duration<double>(
                        std::chrono::steady_clock::now() - start).count();
                    return result;
                });
        }
    }
    if (capturedOutlook)
        if (auto const &signal = _impl->renderer->varyingEmitters()) {
            if (capturedSettings) signal->NoteSettings(*capturedSettings);
            signal->NoteScene(*capturedOutlook);
        }

    std::lock_guard lock(_impl->mutex);
    _impl->RefreshLoadingPhaseLocked();
    *advancedOut = hasCompleted || published || captureWorked;
    if (spareOnly && !stateChanged && !resumeRequested && !cameraChanged && !bindingsChanged &&
        !renderTagsChanged && !clearNeeded && !published && !captureWorked && !interrupted &&
        !_impl->sceneDirty && !_impl->captureActive) {
        // Only the spare bank advanced. The displayed frame is unchanged, so
        // neither restart the render worker nor clear its convergence.
        _impl->prepareMilliseconds = 1000.0 * std::chrono::duration<double>(
            std::chrono::steady_clock::now() - prepareStart).count();
        return false;
    }
    if ((stateChanged || bindingsChanged || published) && _impl->snapshot &&
        _impl->snapshot->scene) {
        _impl->snapshot->scene->max_depth = _impl->settings.maxDepth;
        _impl->snapshot->scene->rr_min_depth = _impl->settings.rouletteDepth;
        _impl->snapshot->scene->max_volume_depth = _impl->settings.maxVolumeDepth;
        _impl->snapshot->scene->emissiveSphereNee = _impl->settings.emissiveSphereNee;
        _impl->snapshot->scene->separateDome = _impl->settings.separateDome;
        _impl->snapshot->scene->rouletteMode = _impl->settings.rouletteMode;
        _impl->snapshot->scene->sobolGroups = _impl->settings.sobolGroups;
        _impl->snapshot->scene->domeFolding = _impl->settings.domeFolding;
        _impl->snapshot->scene->mneeMode = _impl->settings.mnee;
        _impl->snapshot->scene->causticPassMode = _impl->settings.causticPass;
        _impl->snapshot->scene->setBackgroundView(
            {_impl->outputAlpha, _impl->settings.domeLightCameraVisibility,
             _impl->settings.backdrop != prism::BackdropStyle::None});
        _impl->snapshot->scene->neutralBackdrop =
            _impl->settings.backdropLightBounce == prism::BackdropLightBounce::Neutral;
        _impl->snapshot->scene->environmentSampling =
            _impl->settings.environmentSampling ==
                RenderSettings::EnvironmentSampling::Mis;
        _impl->snapshot->scene->textureFiltering =
            _impl->settings.textureFiltering;
        _impl->snapshot->scene->honorDoubleSided =
            _impl->settings.honorDoubleSided;
        _impl->snapshot->scene->metersPerUnit = MediaScale(_impl->settings);
        _impl->snapshot->scene->textureStreaming =
            _impl->settings.textureStreaming;
        _impl->snapshot->scene->textureSizeLimit =
            _impl->settings.EffectiveTextureSizeLimit();
        _impl->snapshot->scene->gpuTextureBudgetMiB =
            _impl->settings.gpuTextureBudgetMiB;
        _impl->snapshot->scene->gpuTexturePrecision =
            _impl->settings.gpuTexturePrecision;
        _impl->snapshot->scene->gpuTextureFilter =
            _impl->settings.gpuTextureFilter;
    }
    if (stateChanged || cameraChanged || bindingsChanged ||
        renderTagsChanged || published) {
        SessionAccess::restartAccumulation(_impl->session);
        for (HdRenderPassAovBinding const &binding : _impl->bindings) {
            if (auto *buffer = dynamic_cast<PrismRenderBuffer *>(binding.renderBuffer)) {
                buffer->SetConverged(false);
            }
        }
        _impl->startTime = std::chrono::steady_clock::now();
        _impl->renderSeconds = 0.0;
    }
    if (cameraChanged) {
        // As the progressive loop decides: a view of geometric outputs only
        // has just the filtered preview, and renders that wait for their
        // textures have none.
        const bool previews = _impl->settings.previewEnabled && _impl->settings.enableInteractive &&
            !_impl->settings.textureStreamingPrepass &&
            (_impl->settings.previewMode == RenderSettings::PreviewMode::Filtered ||
             std::any_of(_impl->bindings.begin(), _impl->bindings.end(), [](HdRenderPassAovBinding const &binding) {
                 return binding.renderBuffer && _TracedAov(_AovKind(binding.aovName)); }));
        _impl->previewTimedCamera = previews ? _impl->cameraRevision : 0;
        _impl->previewTimedStart = std::chrono::steady_clock::now();
        // An edit under way, a new size or new outputs: the time of the last
        // preview says nothing about the next one. Edits of lights that wait
        // for the camera to rest change no preview.
        const bool editing = hasPreparationWork || _impl->sceneDirty || _impl->captureActive ||
            _impl->buildFuture.valid();
        _impl->previewWaitDue = previews && !sizeChanged && !bindingsChanged && !renderTagsChanged &&
            !stateChanged && !resumeRequested && !clearNeeded && !published && (!editing || lightingHeld);
    }
    _impl->stateDirty = false;
    _impl->resumeRequested = false;
    _converged.store(false);
    _impl->prepareMilliseconds = 1000.0 * std::chrono::duration<double>(
        std::chrono::steady_clock::now() - prepareStart).count();
    return true;
}

} // namespace prism::hydra
