// SceneBridge's state, shared by scene_bridge.cpp (lifecycle, notices, settings, the
// preparation worker), scene_bridge_prepare.cpp and scene_bridge_render.cpp.
#pragma once

#include "hydra/bridge/shader_aovs.h"
#include "hydra/bridge/snapshot.h"
#include "hydra/scene_filters.h"
#include "scene/bvh_build_memory.h"
#include "core/exit_guard.h"
#include "core/load_profile.h"
#include "core/progress.h"
#include "material/mdl/context.h"
#include "motion/motion.h"
#include "renderer/renderer_context.h"
#include "texture/texture_service.h"

#include "pxr/usd/ar/resolverContextBinder.h"
#include "pxr/imaging/hd/renderThread.h"
#include "pxr/imaging/hd/retainedDataSource.h"
#include "pxr/imaging/hd/retainedSceneIndex.h"
#include "pxr/imaging/hd/sceneGlobalsSchema.h"
#include "pxr/imaging/hd/xformSchema.h"
#include "pxr/imaging/hdsi/velocityMotionResolvingSceneIndex.h"

#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <future>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>

namespace prism::hydra {

// Embree memory of a bridge's device, counted by its memory monitor.
struct EmbreeMemory {
    std::atomic<int64_t> live{0};
    std::atomic<int64_t> peak{0};
};

// Conversion jobs a teardown left running (SceneBridge::Impl::~Impl).
inline std::atomic<int64_t> gDetachedBuilds{0};
inline std::atomic<int64_t> gDetachedBuildsRunning{0};

// Stops a conversion job: an edit or a teardown sets it, and an exit of the
// process counts as set (core/exit_guard.h).
class BuildCancel {
public:
    void store(bool value, std::memory_order order) { m_set.store(value, order); }
    bool load(std::memory_order order) const { return m_set.load(order) || prism::exit_guard::Exiting(); }

private:
    std::atomic<bool> m_set{false};
};

class SceneBridge::Impl
{
public:
    static bool MemoryMonitor(void *user, ssize_t bytes, bool post)
    {
        (void)post;
        // The bridge's counters (EmbreeMemory), which a conversion job left
        // running at teardown keeps alive.
        auto *self = static_cast<EmbreeMemory *>(user);
        if (!self) return true;
        // Embree reports each allocation delta once, either before or after
        // the operation. `post` is relevant when an application rejects a
        // pre-allocation callback; Prism always permits allocations.
        const int64_t live = self->live.fetch_add(
            static_cast<int64_t>(bytes), std::memory_order_relaxed) + bytes;
        int64_t peak = self->peak.load(std::memory_order_relaxed);
        while (live > peak && !self->peak.compare_exchange_weak(
                   peak, live, std::memory_order_relaxed)) {}
        return true;
    }
    struct DirtyRecord {
        uint64_t generation = 0;
        unsigned int kinds = 0;
        std::unordered_set<SdfPath, SdfPath::Hash> paths;
        std::vector<StructuralChange> structuralChanges;
        bool structuralEligible = false;
        std::string structuralReason;
    };
    struct BuildResult {
        uint64_t generation = 0;
        std::shared_ptr<Snapshot> snapshot;
        std::shared_ptr<Snapshot> spareSnapshot;
        std::unique_ptr<MaterialService> materialService;
        double seconds = 0.0;
        std::string error;
        // The build ran out of memory; rebuilding the same scene would too.
        bool outOfMemory = false;
        bool reusedBank = false;
        bool residencyUnchanged = false;
        bool pinnedBankFallback = false;
        bool visibilityRecoveryRebuild = false;
        bool sphereBatchFallback = false;
        bool structuralLeafUpdate = false;
        bool structuralFallback = false;
        CanonicalPrimIds canonicalSeed;
        bool prototypeUpdateFallback = false;
        bool placementTopologyFallback = false;
        std::string updateFallbackReason;
        uint64_t prototypeBuilds = 0;
        // A rebuilt snapshot is published before its spare bank exists; the
        // spare job reports its bank in spareSnapshot with spare set.
        bool needsSpare = false;
        bool spare = false;
        // Set only when the spare bank was built to the end. A cancel raised
        // after that point does not make the bank any less complete.
        bool spareComplete = false;
    };

    // The environment's options with the delegate's log sink: warnings and
    // errors through TF_WARN, debug output to standard output.
    static prism::RendererOptions HydraRendererOptions()
    {
        auto options = prism::RendererOptions::FromEnvironment();
        options.log = [](prism::LogLevel level, std::string_view, std::string_view message) {
            if (level == prism::LogLevel::Debug || level == prism::LogLevel::Info) {
                std::cout << message << std::flush;
                return;
            }
            const std::string text(message);
            TF_WARN("PrismRT: %s", text.c_str());
        };
        return options;
    }

    Impl(HdSceneIndexBaseRefPtr index, HdRenderThread *thread, std::shared_ptr<RenderDrive> sharedDrive)
        : sceneIndex(std::move(index)), renderThread(thread), device(rtcNewDevice(nullptr))
    {
        backdropScene = PrismFindSceneFilter(sceneIndex, PrismSceneFilter::Backdrop);
        drive = sharedDrive ? std::move(sharedDrive) : std::make_shared<RenderDrive>();
        if (device)
            rtcSetDeviceMemoryMonitorFunction(device, &Impl::MemoryMonitor, embreeMemory.get());
        // PRISM_GPU_PREPARATION_PREVIEW=0/1 sets the initial value of
        // prism:device:gpuPreparationPreview, which a render setting overrides.
        if (const char *value = std::getenv("PRISM_GPU_PREPARATION_PREVIEW"); value && *value)
            settings.gpuPreparationPreview = std::strcmp(value, "0") != 0;
        if (const char *value = std::getenv("PRISM_GPU_PREPARATION_PREVIEW_MAX_MIB"); value && *value)
            settings.gpuPreparationPreviewMaxMiB = std::max(0, std::atoi(value));
        // Before the material service, which reads the colour management.
        InitialColor();
        try {
            mdl::Context &context = SharedMdlContext();
            // Also without the MDL SDK or the MaterialX libraries: the
            // service then resolves every material to the error material.
            materialService = std::make_unique<MaterialService>(
                &context, renderer->options(), renderer->materialSettings(),
                reinterpret_cast<uint64_t>(sceneIndex.operator->()));
            materialService->SetCompileMode(settings.compileMode);
            // Overlaps scene capture; the build job's services share its
            // key, so their first Prefetch waits for it instead.
            if (context.is_valid()) materialService->Prewarm();
        } catch (std::exception const &e) {
            TF_WARN("PrismRT: MDL initialization failed: %s", e.what());
        }
    }

    // The colour options of render settings (docs/hydra_settings.md): an empty config
    // is the renderer's ($OCIO), an empty working space the renderer's
    // (PRISM_WORKING_SPACE), and the settings prim's renderingColorSpace
    // comes before the renderingColorSpace render setting.
    prism::color::Options ColorOptions(RenderSettings const &settings) const
    {
        prism::color::Options options = settings.color;
        if (options.config.empty()) options.config = renderer->options().color.config;
        if (options.workingSpace.empty()) options.workingSpace = renderer->options().color.workingSpace;
        if (options.renderingColorSpace.empty()) options.renderingColorSpace = settings.renderingColorSpaceSetting;
        return options;
    }

    // The delegate's colour management, never throwing into the host: an
    // unusable config or working space warns and falls back
    // (ColorManagement::CreateOrFallback). No view processor: the host
    // applies the view.
    void InitialColor()
    {
        renderer->setColorOrFallback(ColorOptions(settings), false,
            [](std::string const &message) { TF_WARN("PrismRT: %s", message.c_str()); },
            [](std::string const &message) { TF_STATUS("PrismRT: %s", message.c_str()); });
        if (auto color = renderer->colorManagement()) output = _ResolveOutput(settings, *color, true);
    }

    // Loading is active from the first scene edit until its snapshot is
    // published (a spare bank job does not count). Call with mutex held.
    void RefreshLoadingPhaseLocked()
    {
        progress.SetActive(prism::Phase::Loading, sceneDirty || captureActive ||
            (buildFuture.valid() && !buildIsSpare));
    }

    // Whether the requested generation could not be prepared and waits for a
    // change or the host's Restart. Call with mutex held.
    bool PreparationFailedLocked() const
    {
        return failedGeneration == requestedGeneration && !generationFailure.empty();
    }

    // Whether a scene, a build or a failed preparation holds the settings and
    // render tags it started with: a change of those needs another build.
    // Call with mutex held.
    bool SceneBuiltLocked() const { return snapshot || buildFuture.valid() || PreparationFailedLocked(); }

    // Whether edits newer than its generation make the running capture
    // useless. The capture of the first scene goes on under edits of lights
    // alone: the next one takes them. Call with mutex held.
    bool CaptureSupersededLocked() const
    {
        if (captureGeneration == requestedGeneration) return false;
        return snapshot || std::any_of(dirtyJournal.begin(), dirtyJournal.end(), [this](auto const &record) {
            return record.generation > captureGeneration &&
                record.kinds != static_cast<unsigned int>(SceneDirtyKind::Environment);
        });
    }

    // The fallback notes warned about (render worker only).
    std::set<std::string> deviceNotesWarned;
    // The material AOVs' programs (render worker only).
    bridge::ShaderAovCompiler shaderAovs;

    // The render thread's work ends: at a stop, or at an exit of the process.
    bool RenderStopRequested() const { return renderThread->IsStopRequested() || prism::exit_guard::Exiting(); }

    // Returns the render device for the requested preference, creating it
    // on first use or when the preference changed (the session's job).
    // Render worker only; returns null if a stop was requested before the
    // device was ready.
    std::shared_ptr<prism::device::RenderDevice> AcquireRenderDevice(
        prism::device::DevicePreference preference)
    {
        prism::detail::HostedDevice acquired = SessionAccess::acquireDevice(
            session, preference, [this] { return RenderStopRequested(); });
        if (!acquired.created) return acquired.device;
        if (!acquired.error.empty())
            TF_WARN("PrismRT: render device creation failed: %s", acquired.error.c_str());
        // Once per session and reason: the device is created again whenever
        // the setting changes.
        if (!acquired.note.empty() && deviceNotesWarned.insert(acquired.note).second)
            TF_WARN("PrismRT: %s", acquired.note.c_str());
        const auto info = acquired.device->Info();
        TF_STATUS("PrismRT: rendering on %s device: %s",
            prism::device::ToString(info.kind), info.name.c_str());
        return acquired.device;
    }

    // Builds the second bank for the snapshot just published, from the same
    // retained scene and inputs as the job that produced it. It copies that
    // snapshot's resolved materials, so it never prefetches or compiles and
    // binds exactly the materials the displayed snapshot uses.
    void LaunchSpareLocked(uint64_t generation)
    {
        std::optional<decltype(Snapshot::resolvedMaterials)> seed;
        decltype(Snapshot::materialRequests) requests;
        if (materialService && snapshot) {
            seed = snapshot->resolvedMaterials;
            requests = snapshot->materialRequests;
        }
        auto cancel = std::make_shared<BuildCancel>();
        buildCancel = cancel;
        buildingGeneration = generation;
        buildIsSpare = true;
        buildFuture = std::async(std::launch::async,
            [generation, retained = jobScene, tags = jobRenderTags,
             settings = jobSettings, materials = jobMaterials, resolverContext = jobResolverContext,
             device = device, prototypePool = prototypePool,
             canonicalSeed = canonicalPrimIds,
             cancel = std::move(cancel), seed = std::move(seed), requests = std::move(requests),
             renderer = renderer, work = prism::exit_guard::Work()]() mutable {
                const prism::exit_guard::Work running = std::move(work);
                // The delegate's diagnostics and progress on this thread.
                prism::logging::Bind logBinding(&renderer->logger());
                prism::progress::Bind progressBinding(&renderer->progress());
                BuildResult result;
                result.generation = generation;
                result.spare = true;
                result.canonicalSeed = canonicalSeed;
                auto const start = std::chrono::steady_clock::now();
                prism::load_profile::Scope profile("snapshot.spare");
                try {
                    ArResolverContextBinder binder(resolverContext);
                    result.spareSnapshot = _BuildSnapshot(
                        retained, nullptr, settings, materials, tags, device,
                        prototypePool, [cancel] {
                            return cancel->load(std::memory_order_relaxed);
                        }, seed ? &*seed : nullptr);
                    if (result.spareSnapshot) {
                        result.spareSnapshot->materialRequests = std::move(requests);
                        _ComputeMotion(retained, result.spareSnapshot.get(), settings);
                    }
                    // _BuildSnapshot returns null whenever it saw the cancel
                    // flag before committing, so a snapshot here is whole.
                    if (result.spareSnapshot &&
                        result.spareSnapshot->materialSeedMissed)
                        result.error = "spare bank needs an unresolved material";
                    result.spareComplete = result.spareSnapshot &&
                        result.error.empty();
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

    void MaintainHiddenGeometryLocked()
    {
        // Published snapshots (including frame-owned picking scenes) remain
        // immutable. Policy changes wait for an exclusive inactive bank.
        const auto budget = prototypePool->hiddenGeometryBudgetBytes.load();
        const auto revision = prototypePool->residencyClock.load();
        if (!budget || !prism::revision::Exclusive(inactiveSnapshot) ||
            (hiddenMaintenanceBank == inactiveSnapshot.get() &&
             hiddenMaintenanceBudget == budget && hiddenMaintenanceRevision == revision)) return;
        if (_ApplyHiddenGeometryBudget(inactiveSnapshot.get(), true)) {
            prism::CommitLargeScene(inactiveSnapshot->scene->scene);
            ++prototypePool->topLevelSceneCommits;
        }
        hiddenMaintenanceBank = inactiveSnapshot.get();
        hiddenMaintenanceBudget = budget;
        hiddenMaintenanceRevision = prototypePool->residencyClock.load();
    }

    // How long a teardown waits for a cancelled conversion job before
    // leaving it to finish on its own thread (~Impl).
    static constexpr auto kTeardownBuildWait = std::chrono::milliseconds(150);

    // Teardown: the conversion job and the device's preparation end early.
    void CancelPreparationJobs()
    {
        {
            std::lock_guard lock(mutex);
            if (buildCancel) buildCancel->store(true, std::memory_order_relaxed);
        }
        SessionAccess::cancelJobs(session);
    }

    ~Impl()
    {
        // Device jobs own their device and snapshot; let them finish (early:
        // cancelled first) before the snapshots' shared Embree device is
        // released.
        CancelPreparationJobs();
        {
            prism::load_profile::Scope profile("teardown.device_jobs");
            SessionAccess::waitForJobs(session);
        }
        if (buildFuture.valid()) {
            prism::load_profile::Scope profile("teardown.build");
            // The cancelled job returns at its next check, but a material
            // compile already running (one MDL SDK call) cannot be stopped
            // and takes seconds for some materials. After a short wait the
            // job finishes on its own thread: it owns its inputs (retained
            // scene, prototype pool, renderer context) and keeps the Embree
            // device alive; nothing it does reaches this bridge, whose memory
            // monitor is removed first. Its result is discarded.
            if (buildFuture.wait_for(kTeardownBuildWait) == std::future_status::ready) {
                try { (void)buildFuture.get(); }
                catch (...) {}
            } else {
                // The monitor's counters are the job's too (memory, below),
                // so it stays installed: an allocation that already read it
                // never reaches freed memory.
                if (device) rtcRetainDevice(device);
                ++gDetachedBuilds;
                ++gDetachedBuildsRunning;
                // Exit waits for it, and it abandons once the process exits
                // (core/exit_guard.h).
                prism::exit_guard::Arm();
                std::thread([job = std::move(buildFuture), retainedDevice = device,
                             memory = embreeMemory, work = prism::exit_guard::Work()]() mutable {
                    const prism::exit_guard::Work running = std::move(work);
                    try { (void)job.get(); }
                    catch (...) {}
                    if (retainedDevice) rtcReleaseDevice(retainedDevice);
                    memory.reset();
                    --gDetachedBuildsRunning;
                }).detach();
                profile.detail("detached");
            }
        }
        // A retained published pick frame can outlive this bridge. Remove the
        // callback's Impl userdata after all bridge workers have quiesced.
        if (device) rtcSetDeviceMemoryMonitorFunction(device, nullptr, nullptr);
        prism::load_profile::Scope releaseProfile("teardown.snapshots");
        snapshot.reset();
        inactiveSnapshot.reset();
        // PrototypeStorage releases Embree scenes/geometries. Expire every
        // strong snapshot owner before releasing their shared RTCDevice.
        prototypePool.reset();
        if (device) rtcReleaseDevice(device);
    }

    // This delegate's renderer context (its options from the environment;
    // render settings override some per render; its diagnostics go to
    // TF_WARN). Declared first: its progress model must outlive every worker
    // that reports to it, and jobs hold the context.
    std::shared_ptr<prism::RendererContext> renderer =
        std::make_shared<prism::RendererContext>(HydraRendererOptions());
    prism::Progress &progress = renderer->progress();
    // The session the delegate renders through (a hosted session,
    // src/session/session_internal.h): the render device, created as a job
    // the render worker waits on while polling for a stop (a host StopRender
    // never waits for it), and the progressive render loop (device
    // preparation with the GPU preparation preview, previews, passes,
    // adaptive sampling, the denoise interval), whose accumulation persists
    // across Render calls.
    std::shared_ptr<EmbreeMemory> embreeMemory = std::make_shared<EmbreeMemory>();
    prism::Session session = SessionAccess::createHosted(renderer, &embreeMemory->live);
    HdSceneIndexBaseRefPtr sceneIndex;
    // The studio backdrop's filter in sceneIndex's inputs (PrismBackdropSceneIndex), if any.
    HdSceneIndexBaseRefPtr backdropScene;
    HdRenderThread *renderThread;
    RTCDevice device = nullptr;
    mutable std::mutex mutex;
    bool sceneDirty = true;
    bool stateDirty = true;
    bool resumeRequested = false;
    unsigned int dirtyKinds = static_cast<unsigned int>(SceneDirtyKind::Unknown);
    std::unordered_set<SdfPath, SdfPath::Hash> dirtyPaths;
    RenderSettings settings;
    // The output space of the presented AOVs (settings and the colour
    // management; _ResolveOutput).
    OutputState output;
    CameraState camera;
    HdRenderPassAovBindingVector bindings;
    std::vector<uint64_t> bindingAllocationRevisions;
    bool outputAlpha = true; // a bound colour buffer has an alpha channel
    TfTokenVector renderTags;
    unsigned int width = 0, height = 0;
    std::shared_ptr<Snapshot> snapshot;
    std::shared_ptr<Snapshot> inactiveSnapshot;
    Snapshot const *hiddenMaintenanceBank = nullptr;
    uint64_t hiddenMaintenanceBudget = 0;
    uint64_t hiddenMaintenanceRevision = 0;
    std::shared_ptr<const PublishedFrame> lastPublishedFrame;
    uint64_t activeGeneration = 0;
    uint64_t inactiveGeneration = 0;
    std::unique_ptr<MaterialService> materialService;
    MaterialService::MaterialStats materialWorkTotals;
    std::shared_ptr<prism::TextureService> textureService = renderer->textures();
    std::shared_ptr<PrototypePool> prototypePool =
        std::make_shared<PrototypePool>();
    uint64_t requestedGeneration = 1;
    // Edited materials (MaterialService::SetPromoteEdits): the frame the host
    // last captured the scene at (none: it publishes no frame, and nothing is
    // promoted), whether the capture being built moved in time, the last
    // material edit, and the generation that folds the materials again.
    std::optional<double> capturedFrame;
    bool capturedFrameKnown = false;
    bool captureTimeChanged = false;
    std::chrono::steady_clock::time_point lastMaterialEdit{};
    uint64_t refoldGeneration = 0;
    uint64_t materialRefolds = 0;
    uint64_t cameraRevision = 0;
    // When Prepare last saw the camera change; lighting-only edits wait for
    // the camera to rest (see Prepare).
    std::chrono::steady_clock::time_point lastCameraChange{};
    uint64_t deferredEnvironmentCaptures = 0;
    // The running build converts edits of lights alone.
    bool buildLightingOnly = false;
    // The displayed snapshot brought lighting held back during camera motion:
    // its quiet interval before refinement counts from that motion.
    bool refineFromCameraChange = false;
    // The camera revision of the last accumulation that began refining. The
    // refinement delay keeps full-resolution passes from contending with
    // camera motion: an accumulation of the same camera (a scene, material or
    // settings edit) refines without it.
    uint64_t refinedCameraRevision = 0;
    bool refinedCameraKnown = false;
    // The snapshot generation of that accumulation.
    uint64_t refinedGeneration = 0;
    // The running build converts edits of materials alone.
    bool buildMaterialOnly = false;
    // The generation of the displayed snapshot when its edit changed material
    // values only (no material compiled): its accumulation skips the preview,
    // since the image on display differs from it in material values alone.
    uint64_t materialValueGeneration = 0;
    // The host's Prepare calls: the notices that arrive between two of them
    // are one edit.
    uint64_t prepareCalls = 0;
    // The host's material edits (one per Prepare): when the last arrived, in
    // which Prepare, and whether it followed the one before it within the
    // refinement delay (a slider drag). Such edits preview and wait for the
    // refinement delay as camera moves do, rather than skip the preview.
    std::chrono::steady_clock::time_point lastHostMaterialEdit{};
    uint64_t hostMaterialEditPrepare = 0;
    bool hostMaterialEditKnown = false;
    bool rapidMaterialEdits = false;
    // The generation of the displayed snapshot when it was published during
    // such edits (material values only, camera unchanged).
    uint64_t rapidMaterialGeneration = 0;
    std::deque<DirtyRecord> dirtyJournal;
    std::vector<StructuralChange> dirtyStructuralChanges;
    CanonicalPrimIds canonicalPrimIds;
    std::shared_ptr<const CanonicalPrimIds> canonicalRegistryView;
    bool canonicalIdsInitialized = false;
    bool dirtyStructuralSafe = true;
    std::unordered_set<SdfPath,SdfPath::Hash> nativePrototypeRoots;
    bool captureNativeRootsDirty = false;
    uint64_t captureGeneration = 0;
    size_t lastPlacementDirtyPathCount = 0;
    size_t lastPrototypeDirtyPathCount = 0;
    size_t lastMaterialDirtyPathCount = 0;
    bool captureActive = false;
    HdRetainedSceneIndexRefPtr captureScene;
    HdRetainedSceneIndexRefPtr retainedSceneCache;
    std::deque<SdfPath> captureQueue;
    std::unordered_set<SdfPath,SdfPath::Hash> captureQueued;
    struct StaticPrimRecord {
        TfToken primType;
        HdContainerDataSourceHandle dataSource;
    };
    std::unordered_map<SdfPath, StaticPrimRecord, SdfPath::Hash> staticPrims;
    bool staticPrimsComplete = false;
    bool captureFull = true;
    bool dirtyAllPaths = false;
    unsigned int captureDirtyKinds = 0;
    std::unordered_set<SdfPath, SdfPath::Hash> captureDirtyPaths;
    ArResolverContext captureResolverContext;
    // Textures a resolver serves from memory that materials and lights read
    // (SceneBridge::_CheckMemoryTextures): the list, the records it was taken
    // from, and (host sync thread only) the modification stamp last seen.
    std::vector<std::string> memoryTextures;
    uint64_t memoryTextureGeneration = ~uint64_t(0);
    Snapshot const *memoryTextureSnapshot = nullptr;
    std::unordered_map<std::string, double> memoryTextureStamps;
    std::atomic<uint64_t> memoryTextureCheckNanoseconds{0}, memoryTextureReloads{0};
    std::future<BuildResult> buildFuture;
    std::shared_ptr<BuildCancel> buildCancel;
    uint64_t buildingGeneration = 0;
    uint64_t discardedBuilds = 0;
    // Failed builds of requestedGeneration. After an out-of-memory failure, or
    // a second failure, the scene is not rebuilt until it changes again or the
    // host calls Restart; generationFailure (the snapshotError statistic) then
    // says why.
    uint64_t failedGeneration = 0;
    unsigned failedBuildAttempts = 0;
    std::string generationFailure;
    // Why the last render run failed: the device could not render at this
    // size or broke down. Cleared when a later run publishes a frame or
    // finishes. The renderError statistic shows it only while the scene
    // generation and camera revision the run rendered are still the
    // requested ones, as snapshotError shows a failure only for the
    // requested generation.
    std::string renderFailure;
    uint64_t renderFailureGeneration = 0;
    uint64_t renderFailureCameraRevision = 0;
    // A run ended without an image of its own (it failed, or there was no
    // scene or no pixel to render) and none has been published since.
    bool lastRunWithoutImage = false;
    // The last scene conversion failure, until a conversion succeeds.
    std::string conversionFailure;
    // The progress error (the prismError statistic) holds both failures: a
    // successful run clears only the render part. Called with `mutex` held.
    void PublishErrorLocked()
    {
        std::string text;
        if (!conversionFailure.empty()) text = "scene conversion failed: " + conversionFailure;
        if (!renderFailure.empty()) {
            if (!text.empty()) text += "; ";
            text += "render failed: " + renderFailure;
        }
        progress.SetError(text);
    }
    void ClearRenderFailureLocked()
    {
        if (renderFailure.empty()) return;
        renderFailure.clear();
        PublishErrorLocked();
    }
    // The image on show is of a scene older than the host's edits. Its frame
    // decides: an installed scene is on show only from its first image on.
    // With no image yet, the installed scene does.
    bool DisplayedScenePredatesEditsLocked() const
    {
        return snapshot &&
            (lastPublishedFrame ? lastPublishedFrame->generation : activeGeneration) < requestedGeneration;
    }
    uint64_t reusedSnapshotBuilds = 0;
    uint64_t prototypeBuilds = 0;
    uint64_t capturedPrims = 0;
    double captureMilliseconds = 0.0;
    double captureBudgetMilliseconds = 0.0;
    std::chrono::steady_clock::time_point startTime;
    uint64_t snapshotBuilds = 0;
    double snapshotBuildSeconds = 0.0;
    // Inputs of the last launched job, reused by its follow-up spare job.
    HdSceneIndexBaseRefPtr jobScene;
    TfTokenVector jobRenderTags;
    RenderSettings jobSettings;
    prism::MaterialSettings jobMaterials;
    ArResolverContext jobResolverContext;
    bool buildIsSpare = false;
    std::chrono::steady_clock::time_point constructionTime =
        std::chrono::steady_clock::now();
    double firstPublishSeconds = 0.0;
    double spareSnapshotSeconds = 0.0;
    uint64_t spareSnapshotsInstalled = 0;
    uint64_t spareSnapshotsDiscarded = 0;
    uint64_t sparePrototypeConversions = 0;
    uint64_t sparePrototypeConversionCacheHits = 0;
    double renderSeconds = 0.0;
    double prepareMilliseconds = 0.0;
    double stopRenderMilliseconds = 0.0;
    uint64_t placementInvalidations = 0;
    uint64_t prototypeInvalidations = 0;
    uint64_t materialInvalidations = 0;
    uint64_t environmentInvalidations = 0;
    uint64_t conservativeRebuilds = 0;
    uint64_t visibilityRecoveryRebuilds = 0;
    uint64_t pinnedSnapshotFallbacks = 0;
    // Lighting edits waiting for the inactive bank to be released (Prepare):
    // since when, and how many waits began.
    bool bankWaitKnown = false;
    std::chrono::steady_clock::time_point bankWaitStart{};
    uint64_t heldBankWaits = 0;
    uint64_t sphereBatchFallbacks = 0;
    uint64_t structuralLeafUpdates = 0;
    uint64_t structuralFallbacks = 0;
    uint64_t prototypeUpdateFallbacks = 0;
    uint64_t placementTopologyFallbacks = 0;
    std::string lastRebuildReason = "initial population";

    // The preparation worker (SceneBridge::_PreparationWorker) advances the
    // scene's preparation while the host does not call Execute, so that one
    // Execute starts the render. Prepare releases `mutex` between its steps;
    // the drive (render_drive.h, taken before `mutex`) serialises Prepare's
    // work with the worker's, and host calls that stop the render thread and
    // change what it reads hold it too, so the worker cannot restart the
    // render thread in between. Shared with the delegate's render buffers.
    std::shared_ptr<RenderDrive> drive;
    // prism:hydra:gpuPresentation (null: previews go through host memory).
    std::shared_ptr<CardPresentation> cardPresentation;
    std::thread worker;
    std::condition_variable workerWake;
    // Under `mutex`.
    bool workerStop = false;
    bool hostPrepared = false;   // a host Prepare gave the frame's state
    bool hostStopped = false;    // the host's Stop, until its next start or Restart
    // The host thread that runs the render pass (NoteHostExecute).
    HostThreadBoost hostBoost;
    // The host's last Execute, scene notice or settings change: the worker
    // waits for the host to be quiet, so the notices of one host update are
    // prepared together, as under Execute.
    std::chrono::steady_clock::time_point lastHostActivity{};
    // The resolver context the host had bound in its last Prepare, which the
    // worker binds for the capture (asset paths resolve as in Execute).
    ArResolverContext hostResolverContext;
    uint64_t backgroundSteps = 0;
    uint64_t backgroundStarts = 0;

    // SceneBridge::WaitForPreview. The longest it holds the host, and the
    // slowest preview it waits for at all: 20 pictures per second.
    static constexpr std::chrono::milliseconds kPreviewWaitLimit{50};
    std::condition_variable previewWake;
    // Under `mutex`. The last host Prepare changed the camera only.
    bool previewWaitDue = false;
    // From the start of a render of a new camera to its first image, measured
    // on every camera change with previews on. Unknown again once a wait
    // reached the limit, until the next such measurement.
    bool previewLatencyKnown = false;
    std::chrono::steady_clock::duration previewLatency{};
    // The camera whose first image is being timed (0: none), and since when.
    uint64_t previewTimedCamera = 0;
    std::chrono::steady_clock::time_point previewTimedStart{};
    // The camera of the last render run that ended, with or without an image.
    uint64_t endedCameraRevision = 0;
    uint64_t previewWaits = 0;
    uint64_t previewWaitTimeouts = 0;
    double previewWaitMilliseconds = 0.0;

    // Holds the drive for a host call.
    class HostDrive : public RenderDrive::HostLock {
    public:
        explicit HostDrive(Impl &impl) : RenderDrive::HostLock(impl.drive.get()) {}
    };

    // Motion blur (docs/motion_blur.md): the shutter the scene is captured
    // with motion samples over (closed: none), the velocity-resolving view
    // the samples are read from, the capture in progress, and the stage's
    // time codes per second.
    prism::Shutter motionShutter;
    HdSceneIndexBaseRefPtr motionResolver;
    double motionResolverRate = 0.0;
    bool captureMotionOn = false;
    _MotionCapture captureMotion;
    double timeCodesPerSecond = 24.0;

    // The camera's motion samples and whether the capture's motion shutter
    // changed (true: the scene must be captured again).
    bool PrepareMotion(CameraState &camera)
    {
        RenderSettings current;
        {
            std::lock_guard lock(mutex);
            current = settings;
        }
        double rate = 24.0;
        if (auto source = HdSceneGlobalsSchema::GetFromSceneIndex(sceneIndex).GetTimeCodesPerSecond())
            rate = source->GetTypedValue(0.0f);
        if (!(rate > 0.0) || !std::isfinite(rate)) rate = 24.0;
        const prism::Shutter shutter{camera.shutterOpen, camera.shutterClose};
        const bool on = current.MotionBlur() && prism::motion::Open(shutter);
        camera.cameraToWorldSamples.clear();
        if (on && !camera.path.IsEmpty()) {
            // Uniform times over the shutter, enough for the authored samples
            // of the camera's transforms inside it.
            std::vector<double> inner;
            for (SdfPath path = camera.path; !path.IsEmpty() && path != SdfPath::AbsoluteRootPath();
                 path = path.GetParentPath()) {
                HdXformSchema xform = HdXformSchema::GetFromParent(sceneIndex->GetPrim(path).dataSource);
                std::vector<HdSampledDataSource::Time> times;
                if (auto matrix = xform.GetMatrix())
                    if (matrix->GetContributingSampleTimesForInterval(float(shutter.open), float(shutter.close), &times))
                        for (auto t : times) inner.push_back(double(t));
            }
            const unsigned steps = prism::motion::StepCount(shutter, inner);
            bool moves = false;
            for (unsigned k = 0; k < steps; ++k) {
                const double t = prism::motion::StepTime(shutter, k, steps);
                camera.cameraToWorldSamples.emplace_back(t, _WorldTransform(sceneIndex, camera.path, float(t)));
                moves = moves || camera.cameraToWorldSamples.back().second != camera.cameraToWorldSamples.front().second;
            }
            if (!moves) camera.cameraToWorldSamples.clear();
        }
        std::lock_guard lock(mutex);
        timeCodesPerSecond = rate;
        if (on && (!motionResolver || motionResolverRate != rate)) {
            motionResolver = HdsiVelocityMotionResolvingSceneIndex::New(sceneIndex,
                HdRetainedContainerDataSource::New(HdsiVelocityMotionResolvingSceneIndexTokens->timeCodesPerSecond,
                                                   HdRetainedTypedSampledDataSource<double>::New(rate)));
            motionResolverRate = rate;
        }
        const prism::Shutter wanted = on ? shutter : prism::Shutter{};
        if (wanted == motionShutter) return false;
        motionShutter = wanted;
        return true;
    }
};

} // namespace prism::hydra
