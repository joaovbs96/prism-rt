// The public session (include/prism/session.h): its options, the
// progressive render thread, and the sessions front ends host
// (session_internal.h).

#include "session_impl.h"

#include "camera/clipping_range.h"
#include "device/gpu/shader_failure.h"

namespace prism {
namespace session_detail {

[[noreturn]] void Throw(ErrorCode code, std::string const& message) { throw Error(code, message); }

void Check(bool ok, std::string const& message)
{
    if (!ok) Throw(ErrorCode::InvalidArgument, message);
}

detail::SceneRenderSettings SceneSettings(RenderSettings const& settings, bool outputAlpha)
{
    detail::SceneRenderSettings scene;
    scene.maxDepth = settings.maxDepth;
    scene.rouletteDepth = settings.rouletteDepth;
    scene.maxVolumeDepth = settings.maxVolumeDepth;
    scene.environmentSampling = settings.environmentMis;
    scene.emissiveSphereNee = settings.nee.emissiveSphereNee;
    scene.separateDome = settings.nee.separateDome;
    scene.rouletteMode = settings.nee.rouletteMode;
    scene.sobolGroups = settings.nee.sobolGroups;
    scene.domeFolding = settings.nee.domeFolding;
    scene.mnee = settings.nee.mnee;
    scene.causticPass = settings.nee.causticPass;
    scene.outputAlpha = outputAlpha;
    scene.domeVisible = settings.domeCameraVisibility;
    scene.textureFiltering = settings.textureFiltering;
    scene.honorDoubleSided = settings.honorDoubleSided;
    scene.textureStreaming = settings.textureStreaming;
    scene.textureSizeLimit = settings.textureSizeLimit;
    scene.gpuTextureBudgetMiB = defaults::ClampGpuTextureBudgetMiB(settings.gpuTextureBudgetMiB);
    scene.gpuTexturePrecision = settings.gpuTexturePrecision;
    scene.gpuTextureFilter = settings.gpuTextureFilter;
    return scene;
}

void Validate(RenderSettings const& s)
{
    Check(s.samples > 0, "render settings: samples must be positive");
    Check(s.maxDepth > 0 && s.rouletteDepth >= 0, "render settings: maxDepth must be positive and rouletteDepth nonnegative");
    Check(s.maxVolumeDepth >= 0 && s.maxVolumeDepth <= defaults::kMaxVolumeDepth,
          "render settings: maxVolumeDepth must be in [0, 1024]");
    Check(s.sampleClamp >= 0 && s.indirectClamp >= 0 && s.directClamp >= 0,
          "render settings: sampleClamp, indirectClamp and directClamp must be nonnegative");
    Check(s.nee.probabilityMin >= 0 && s.nee.probabilityMin <= 1 && s.nee.fromDepth >= 0,
          "render settings: nee.probabilityMin must be in [0, 1] and nee.fromDepth nonnegative");
    Check(s.adaptiveThreshold >= 0 && s.adaptiveMinSamples >= 1,
          "render settings: adaptiveThreshold must be nonnegative and adaptiveMinSamples positive");
    Check(s.timeLimitSeconds >= 0 && std::isfinite(s.timeLimitSeconds),
          "render settings: timeLimitSeconds must be a nonnegative number of seconds");
    Check(s.pixelFilter == PixelFilter::BlackmanHarris || s.pixelFilter == PixelFilter::Box,
          "render settings: pixelFilter must be BlackmanHarris or Box");
    Check(s.textureSizeLimit >= 0, "render settings: textureSizeLimit must be nonnegative");
    Check(s.gpuTextureBudgetMiB >= 0, "render settings: gpuTextureBudgetMiB must be nonnegative");
    Check(defaults::ValidGpuTexturePrecision(s.gpuTexturePrecision), "render settings: gpuTexturePrecision must be 8 or 16");
    Check(std::isfinite(s.exposure), "render settings: exposure must be finite");
    Check(std::isfinite(s.shutter.open) && std::isfinite(s.shutter.close) && s.shutter.close >= s.shutter.open,
          "render settings: the shutter must be finite with close not before open");
}

bool Finite(Matrix4d const& m)
{
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            if (!std::isfinite(m[i][j])) return false;
    return true;
}

// A camera whose values would give NaN rays is wrong use: the devices would
// render NaN pixels (or, on a GPU, trace NaN rays).
void Validate(CameraDesc const& c)
{
    for (auto const& sample : c.cameraToWorld)
        Check(std::isfinite(sample.time) && Finite(sample.value), "the camera's transform must be finite");
    Check(std::isfinite(c.focalLength) && std::isfinite(c.horizontalAperture) && std::isfinite(c.verticalAperture) &&
              std::isfinite(c.horizontalApertureOffset) && std::isfinite(c.verticalApertureOffset),
          "the camera's focal length and apertures must be finite");
    Check(!std::isnan(c.nearClip) && !std::isnan(c.farClip) && !std::isnan(c.fStop) && !std::isnan(c.focusDistance),
          "the camera's clipping range, f-stop and focus distance must be numbers");
}

ViewSetup Setup(SessionOptions const& options, Scene const& scene, bool batch)
{
    ViewSetup setup;
    RenderSettings const& settings = options.settings;
    Validate(settings);
    Check(options.width > 0 && options.height > 0, "the session's image size must be positive");
    Window window{0, 0, options.width, options.height};
    if (options.dataWindow) window = *options.dataWindow;
    Check(window.width > 0 && window.height > 0 && uint64_t(window.x) + window.width <= options.width &&
              uint64_t(window.y) + window.height <= options.height,
          "the data window must be a nonempty part of the image");
    Check(uint64_t(window.width) * window.height <= std::numeric_limits<unsigned>::max() / 4, "the image is too large");
    Check(options.pixelAspectRatio > 0 && std::isfinite(options.pixelAspectRatio),
          "the pixel aspect ratio must be positive");
    Check(!options.aovs.empty() || !options.materialAovs.empty(), "the session renders no AOVs");
    for (size_t i = 0; i < options.materialAovs.size(); ++i) {
        std::string const& name = options.materialAovs[i];
        Check(!name.empty(), "a material AOV has no name");
        Check(std::find(options.materialAovs.begin(), options.materialAovs.begin() + i, name) ==
                  options.materialAovs.begin() + i,
              "the material AOV '" + name + "' is asked for twice");
        for (Aov aov : options.aovs)
            Check(AovName(aov) != name, "the material AOV '" + name + "' has the name of a requested AOV");
    }
    Check(!options.denoisedColor || options.denoise, "denoisedColor needs denoise settings");
    if (options.uvLayout) {
        // A UV layout: host AOVs at surface
        // points; no camera, nothing traced.
        UvLayout const& layout = *options.uvLayout;
        Check(batch, "a UV layout renders with render() only (progressive sessions are not built for UV layouts)");
        Check(std::isfinite(layout.uvMin.u()) && std::isfinite(layout.uvMin.v()) && std::isfinite(layout.uvMax.u()) &&
                  std::isfinite(layout.uvMax.v()) && layout.uvMax.u() > layout.uvMin.u() &&
                  layout.uvMax.v() > layout.uvMin.v(),
              "the UV layout's rectangle must be finite with uvMax above uvMin");
        if (layout.instance) Check(!layout.material, "a UV layout of an instance takes the instance's materials (UvLayout::material is for the UV plane)");
        else Check(bool(layout.material), "the UV plane needs a material (UvLayout::material)");
        Check(layout.instance || layout.uvSet.empty(), "the UV plane has no UV sets");
        Check(settings.shutter.close <= settings.shutter.open,
              "a UV layout bakes one instant: the shutter must be closed");
        for (Aov aov : options.aovs) {
            Check(!(aov == Aov::Color || aov == Aov::Denoised || LightAov(aov)),
                  "the " + std::string(AovName(aov)) + " AOV is not available under a UV layout: lighting bakes "
                  "(colour, light AOVs, denoising) are not supported; geometric and material AOVs are");
            Check(!(aov == Aov::Depth || aov == Aov::CameraDepth || aov == Aov::Peye || aov == Aov::Neye),
                  "the " + std::string(AovName(aov)) + " AOV needs a camera, and a UV layout has none");
        }
        Check(!options.denoise, "denoising is not available under a UV layout: lighting bakes are not supported");
        setup.window = window;
        return setup;
    }
    if (options.camera) setup.camera = scene.camera(options.camera);
    else if (options.cameraDesc) setup.camera = *options.cameraDesc;
    else Throw(ErrorCode::InvalidArgument, "the session has no camera (SessionOptions::camera or cameraDesc)");

    auto wants = [&](Aov aov) { return std::find(options.aovs.begin(), options.aovs.end(), aov) != options.aovs.end(); };
    for (Aov aov : options.aovs) {
        KindOf(aov);
        setup.lightAovs |= LightAov(aov);
        setup.traced |= aov == Aov::Color || aov == Aov::Denoised || LightAov(aov);
    }
    Check(!options.denoise || options.denoise->memoryBudgetMiB >= 0, "denoise settings: memoryBudgetMiB must be nonnegative");
    setup.denoise = setup.traced && (options.denoise.has_value() || wants(Aov::Denoised));
    if (setup.denoise && !device::DenoisingAvailable()) {
        std::string reason;
        device::SharedCpuDenoiser(&reason);
        Throw(ErrorCode::Unsupported, "denoising was asked for but " + reason);
    }

    camera::Framing framing;
    framing.width = int(options.width);
    framing.height = int(options.height);
    framing.dataX = int(window.x);
    framing.dataY = int(window.y);
    framing.dataWidth = int(window.width);
    framing.dataHeight = int(window.height);
    framing.pixelAspectRatio = options.pixelAspectRatio;
    framing.policy = options.conformPolicy;
    Validate(setup.camera);
    // An infinite or inverted far clip is repaired, as in the Hydra delegate.
    camera::RepairClippingRange<Matrix4d>(setup.camera.nearClip, setup.camera.farClip,
                                          setup.camera.projection == CameraDesc::Projection::Orthographic);
    setup.rays = camera::RayParameters(setup.camera, framing);
    Check(Finite(setup.rays.inverseProjection),
          "the camera has no valid projection (check its focal length, apertures and clipping range)");
    // The camera's shutter, else the settings'.
    if (!setup.camera.shutter) setup.rays.motion.shutter = settings.shutter;
    setup.window = window;
    float scale = std::isfinite(setup.camera.exposureScale) ? setup.camera.exposureScale : 1.0f;
    if (settings.exposure != 0.0f) scale *= std::exp2(settings.exposure);
    setup.exposureScale = scale;
    return setup;
}

ProgressiveOptions const& ValidProgressive(ProgressiveOptions const& p)
{
    Check(p.previewTargetMs > 0 && p.previewMaxDimension >= 0 && p.refinementDelayMs >= 0 && p.denoiseInterval >= 1 &&
              p.gpuPreparationPreviewMaxMiB >= 0 && p.cpuReservedThreads >= 0,
          "progressive options: previewTargetMs and denoiseInterval must be positive, the others nonnegative");
    return p;
}

} // namespace session_detail

using namespace session_detail;

// Called with the scene's render mutex held (SceneAccess::renderMutex).
SceneManager& Session::Impl::sceneForDevice(SessionOptions const& options)
{
    SceneManager& manager = detail::SceneAccess::committed(scene);
    // The render settings still live on the committed scene, shared by its
    // sessions: set this session's when the scene holds
    // others, and tell the device whenever the scene's revision or settings
    // changed since it last saw them (also by another session).
    const detail::SceneRenderSettings wanted = SceneSettings(options.settings, outputAlpha);
    if (!(detail::SceneAccess::renderSettings(scene) == wanted)) detail::SceneAccess::setRenderSettings(scene, wanted);
    const uint64_t generation = detail::SceneAccess::renderSettingsGeneration(scene);
    if (scene.revision() != preparedRevision || generation != preparedSettings) {
        device->SceneChanged(manager);
        preparedScene = &manager;
        preparedRevision = scene.revision();
        preparedSettings = generation;
    }
    return manager;
}

Session::Impl::~Impl()
{
    {
        std::lock_guard lock(control);
        quit = true;
        stopRun.store(true);
    }
    controlChanged.notify_all();
    if (thread.joinable()) thread.join();
    // The creation job owns what it uses (the renderer context).
    detail::ReleaseDeviceCreation(std::move(deviceCreation), true);
    engine.reset();
}

void Session::Impl::restartProgressive()
{
    {
        std::lock_guard lock(control);
        if (!active) return;
        restartRequested = true;
        stopRun.store(true);
    }
    controlChanged.notify_all();
}

// A running accumulation stops and goes on with the current options.
void Session::Impl::resumeProgressive()
{
    std::lock_guard lock(control);
    if (active && state == SessionState::Running) stopRun.store(true);
}

material::PlanCounts Session::Impl::materialPlan() const
{
    std::shared_ptr<device::RenderDevice> current;
    {
        std::lock_guard lock(deviceMutex);
        current = device;
    }
    return current ? current->MaterialPlan() : material::PlanCounts{};
}

SessionStatus Session::Impl::statusLocked() const
{
    SessionStatus status;
    status.state = state;
    status.targetSamples = targetSamples;
    status.accumulations = accumulations;
    status.revision = runningRevision;
    status.error = errorText;
    {
        const material::PlanCounts plan = materialPlan();
        MaterialPlanStatus& out = status.materialPlan;
        out.planned = plan.planned;
        if (plan.planned) out.layout = material::LayoutName(plan.layout);
        out.materials = plan.materials;
        out.programs = plan.programs;
        out.sets = plan.sets;
        out.speculationMisses = plan.speculationMisses;
    }
    if (!engine) return status;
    // The timing first: the passes it counts are then at most `samples`.
    const session::ProgressiveStats stats = engine->Stats();
    status.elapsedSeconds = stats.elapsedSeconds;
    status.samplesPerSecond = stats.samplesPerSecond;
    status.estimatedSecondsRemaining = stats.estimatedSecondsRemaining;
    status.passScratchBytes = stats.passScratchBytes;
    status.preparing = state == SessionState::Running && stats.devicePreparing;
    status.samples = engine->samples.load();
    status.activeFraction = status.samples ? engine->activePixelFraction.load() : 1.0;
    status.timeLimitReached = engine->timeLimitReached.load();
    // As the delegate's percentDone.
    const double fraction = detail::ProgressFraction(status.samples, targetSamples, status.activeFraction,
                                                     timeLimitSeconds, engine->timeLimitFraction.load());
    status.fraction = state == SessionState::Converged ? 1.0 : std::clamp(fraction, 0.0, 1.0);
    return status;
}

// The session's render thread: waits for work, runs the progressive loop,
// and records how each run ended.
void Session::Impl::progressiveLoop()
{
    progress::Bind progressBinding(&context->progress());
    logging::Bind logBinding(&context->logger());
    for (;;) {
        bool restart = false;
        ProgressCallback callback;
        {
            std::unique_lock lock(control);
            for (;;) {
                if (quit) return;
                // A cancel() that came between two runs (a run stopped for a
                // restart or a new revision): the next run must not start, or
                // it would clear the stop and render on.
                if (cancelProgressive && active && state == SessionState::Running) {
                    cancelProgressive = false;
                    state = SessionState::Cancelled;
                    active = false;
                    restartRequested = false;
                    lock.unlock();
                    controlChanged.notify_all();
                    lock.lock();
                    continue;
                }
                const bool runnable = active && !pauseRequested && batchRenders == 0;
                if (runnable && (restartRequested || state == SessionState::Running)) break;
                // A converged render takes a new commit.
                if (runnable && state == SessionState::Converged && scene.revision() != runningRevision) {
                    restartRequested = true;
                    break;
                }
                controlChanged.wait_for(lock, std::chrono::milliseconds(20));
            }
            restart = restartRequested;
            restartRequested = false;
            stopRun.store(false);
            state = SessionState::Running;
            callback = progressCallback;
        }
        controlChanged.notify_all();
        session::ProgressiveEngine::Outcome outcome = session::ProgressiveEngine::Outcome::Stopped;
        std::exception_ptr failure;
        try {
            outcome = runProgressive(options(), restart, callback);
        } catch (...) {
            failure = std::current_exception();
        }
        {
            std::lock_guard lock(control);
            if (failure) {
                state = SessionState::Failed;
                error = failure;
                try {
                    std::rethrow_exception(failure);
                } catch (std::exception const& e) {
                    errorText = e.what();
                } catch (...) {
                    errorText = "unknown error";
                }
                active = false;
            } else if (outcome == session::ProgressiveEngine::Outcome::Finished) {
                state = restartRequested ? SessionState::Running : SessionState::Converged;
            } else if (quit) {
                return;
            } else if (cancelProgressive) {
                cancelProgressive = false;
                state = SessionState::Cancelled;
                active = false;
            } else if (pauseRequested) {
                state = SessionState::Paused;
            }  // else: a restart or a resume, at once
        }
        controlChanged.notify_all();
    }
}

Session::Session(std::shared_ptr<Impl> impl) : m_impl(std::move(impl)) {}
Session::~Session() = default;

DeviceInfo Session::device() const { return m_impl->info; }
std::string Session::deviceNote() const
{
    std::shared_ptr<device::RenderDevice> device;
    std::string note;
    {
        std::lock_guard lock(m_impl->deviceMutex);
        device = m_impl->device;
        note = m_impl->note;
    }
    // A GPU device that renders the scene on the CPU device (its shaders
    // or buffers for the scene failed) says so here too.
    const std::string reason = device ? device->CpuFallbackReason() : std::string();
    if (reason.empty()) return note;
    return (note.empty() ? std::string() : note + "; ") + "the scene renders on the CPU device: " + reason;
}
SessionOptions Session::options() const { return m_impl->options(); }

void Session::setSettings(RenderSettings const& settings)
{
    Validate(settings);
    {
        std::lock_guard lock(m_impl->optionsMutex);
        m_impl->current.settings = settings;
    }
    m_impl->restartProgressive();
}
void Session::setCamera(CameraId camera)
{
    m_impl->scene.camera(camera);  // throws for an invalid handle
    {
        std::lock_guard lock(m_impl->optionsMutex);
        m_impl->current.camera = camera;
    }
    m_impl->restartProgressive();
}
void Session::setCamera(CameraDesc const& camera)
{
    Check(!camera.cameraToWorld.empty(), "a camera needs a transform");
    Validate(camera);
    {
        std::lock_guard lock(m_impl->optionsMutex);
        m_impl->current.camera = CameraId{};
        m_impl->current.cameraDesc = camera;
    }
    m_impl->restartProgressive();
}
void Session::resize(unsigned width, unsigned height, std::optional<Window> dataWindow, float pixelAspectRatio,
                     ConformPolicy policy)
{
    Check(width > 0 && height > 0, "the session's image size must be positive");
    {
        std::lock_guard lock(m_impl->optionsMutex);
        m_impl->current.width = width;
        m_impl->current.height = height;
        m_impl->current.dataWindow = dataWindow;
        m_impl->current.pixelAspectRatio = pixelAspectRatio;
        m_impl->current.conformPolicy = policy;
    }
    m_impl->restartProgressive();
}
void Session::setAovs(std::vector<Aov> const& aovs)
{
    for (Aov aov : aovs) KindOf(aov);
    {
        std::lock_guard lock(m_impl->optionsMutex);
        m_impl->current.aovs = aovs;
    }
    m_impl->restartProgressive();
}
void Session::setMaterialAovs(std::vector<std::string> const& names)
{
    {
        std::lock_guard lock(m_impl->optionsMutex);
        m_impl->current.materialAovs = names;
    }
    m_impl->restartProgressive();
}
void Session::setUvLayout(std::optional<UvLayout> const& layout)
{
    {
        std::lock_guard lock(m_impl->optionsMutex);
        m_impl->current.uvLayout = layout;
    }
    m_impl->restartProgressive();
}
void Session::setDenoise(std::optional<DenoiseSettings> const& denoise, bool denoisedColor)
{
    Check(!denoisedColor || denoise, "denoisedColor needs denoise settings");
    Check(!denoise || denoise->memoryBudgetMiB >= 0, "denoise settings: memoryBudgetMiB must be nonnegative");
    bool onlyMemory = false;
    {
        std::lock_guard lock(m_impl->optionsMutex);
        if (auto const& before = m_impl->current.denoise;
            before && denoise && m_impl->current.denoisedColor == denoisedColor &&
            before->memoryBudgetMiB != denoise->memoryBudgetMiB) {
            DenoiseSettings other = *before;
            other.memoryBudgetMiB = denoise->memoryBudgetMiB;
            onlyMemory = other == *denoise;
        }
        m_impl->current.denoise = denoise;
        m_impl->current.denoisedColor = denoisedColor;
    }
    // The memory limit changes no samples: the accumulation goes on.
    if (onlyMemory) m_impl->resumeProgressive();
    else m_impl->restartProgressive();
}

void Session::prepare()
{
    m_impl->checkNotHosted();
    {
        std::lock_guard guard(m_impl->control);
        if (m_impl->state == SessionState::Running || m_impl->state == SessionState::Paused)
            Throw(ErrorCode::InvalidArgument, "a progressive render is active (cancel() and wait() first)");
        ++m_impl->batchRenders;
    }
    struct BatchEnd {
        Impl& impl;
        ~BatchEnd()
        {
            std::lock_guard guard(impl.control);
            --impl.batchRenders;
        }
    } batchEnd{*m_impl};
    std::lock_guard lock(m_impl->renderMutex);
    const SessionOptions options = m_impl->options();
    detail::RenderLock sceneLock(m_impl->scene);
    Validate(options.settings);
    progress::Bind progressBinding(&m_impl->context->progress());
    logging::Bind logBinding(&m_impl->context->logger());
    m_impl->device->AllowInterimLayout(false);
    if (options.denoise || std::any_of(options.aovs.begin(), options.aovs.end(), [](Aov aov) {
            return aov == Aov::Denoised || output::LightAov(KindOf(aov));
        }))
        (void)m_impl->device->ExpectLightAovs();
    SceneManager& manager = m_impl->sceneForDevice(options);
    std::optional<ViewSetup> setup;
    try {
        if (!options.uvLayout) setup = Setup(options, m_impl->scene);
    } catch (prism::Error const&) {
        // render() reports what is wrong with the view.
    }
    if (!setup) return m_impl->device->Prepare(manager);
    CameraRayParameters rays = setup->rays;
    motion::ResolveRender(rays, manager, m_impl->device->Info(), true, m_impl->scene.options().timeCodesPerSecond,
                          &detail::SceneAccess::renderMutex(m_impl->scene));
    m_impl->device->PrepareView(manager, rays, setup->window.width, setup->window.height,
                                device::ViewTextures::Repeatable); // as start()'s
}

RenderResult Session::render(ProgressCallback const& progress) { return m_impl->render(progress); }

void Session::cancel()
{
    m_impl->cancelRequested.store(true);
    {
        std::lock_guard lock(m_impl->control);
        if (!m_impl->active) return;
        if (m_impl->state == SessionState::Running) {
            m_impl->cancelProgressive = true;
            m_impl->stopRun.store(true);
        } else {
            // Not rendering (paused or converged): cancelled at once.
            m_impl->state = SessionState::Cancelled;
            m_impl->active = false;
            m_impl->pauseRequested = false;
            m_impl->restartRequested = false;
        }
    }
    m_impl->controlChanged.notify_all();
}

void Session::start(ProgressCallback const& progress)
{
    m_impl->checkNotHosted();
    const SessionOptions options = m_impl->options();
    Setup(options, m_impl->scene, false);  // throws for invalid options
    ValidProgressive(options.progressive);
    Check(m_impl->scene.revision() > 0, "the scene has not been committed");
    {
        std::lock_guard lock(m_impl->control);
        if (m_impl->batchRenders > 0)
            Throw(ErrorCode::InvalidArgument, "a batch render() is running on this session");
        m_impl->progressCallback = progress;
        switch (m_impl->state) {
        case SessionState::Running:
        case SessionState::Converged:
            if (m_impl->active) break;
            [[fallthrough]];
        case SessionState::Idle:
        case SessionState::Cancelled:
        case SessionState::Failed:
            m_impl->active = true;
            m_impl->restartRequested = true;
            m_impl->pauseRequested = false;
            m_impl->cancelProgressive = false;
            m_impl->error = nullptr;
            m_impl->errorText.clear();
            m_impl->state = SessionState::Running;
            break;
        case SessionState::Paused:
            m_impl->pauseRequested = false;
            m_impl->state = SessionState::Running;
            break;
        }
        if (!m_impl->engine) m_impl->engine = std::make_unique<session::ProgressiveEngine>(m_impl->context);
        if (!m_impl->thread.joinable()) {
            Impl* impl = m_impl.get();
            m_impl->thread = std::thread([impl] { impl->progressiveLoop(); });
        }
    }
    m_impl->controlChanged.notify_all();
}

void Session::pause()
{
    {
        std::lock_guard lock(m_impl->control);
        if (!m_impl->active || m_impl->state != SessionState::Running) return;
        m_impl->pauseRequested = true;
        m_impl->stopRun.store(true);
    }
    m_impl->controlChanged.notify_all();
}

void Session::resume()
{
    {
        std::lock_guard lock(m_impl->control);
        if (!m_impl->active) return;
        m_impl->pauseRequested = false;
        if (m_impl->state == SessionState::Paused) m_impl->state = SessionState::Running;
    }
    m_impl->controlChanged.notify_all();
}

void Session::restart() { m_impl->restartProgressive(); }

SessionStatus Session::wait(double timeoutSeconds) const
{
    std::unique_lock lock(m_impl->control);
    auto done = [&] {
        return !m_impl->active || (m_impl->state != SessionState::Running && !m_impl->restartRequested);
    };
    if (timeoutSeconds < 0) m_impl->controlChanged.wait(lock, done);
    else m_impl->controlChanged.wait_for(lock, std::chrono::duration<double>(timeoutSeconds), done);
    if (m_impl->state == SessionState::Failed && m_impl->error) std::rethrow_exception(m_impl->error);
    return m_impl->statusLocked();
}

SessionStatus Session::status() const
{
    std::lock_guard lock(m_impl->control);
    return m_impl->statusLocked();
}

Image Session::aov(Aov aov) const
{
    KindOf(aov);
    {
        const SessionOptions options = m_impl->options();
        if (std::find(options.aovs.begin(), options.aovs.end(), aov) == options.aovs.end())
            Throw(ErrorCode::NotFound, "the session does not render the " + std::string(AovName(aov)) + " AOV");
    }
    std::lock_guard lock(m_impl->filmMutex);
    auto found = m_impl->film.published.find(aov);
    return found == m_impl->film.published.end() ? Image() : found->second;
}

Image Session::materialAov(std::string const& name) const
{
    {
        const SessionOptions options = m_impl->options();
        if (std::find(options.materialAovs.begin(), options.materialAovs.end(), name) == options.materialAovs.end())
            Throw(ErrorCode::NotFound, "the session does not render the material AOV '" + name + "'");
    }
    std::lock_guard lock(m_impl->filmMutex);
    auto found = m_impl->film.materialAovs.find(name);
    return found == m_impl->film.materialAovs.end() ? Image() : found->second;
}

Pick Session::pick(unsigned x, unsigned y) const
{
    CameraRayParameters rays;
    Matrix4d worldToView, projection;
    detail::CommittedRevision revision;
    unsigned width, height;
    bool culling;
    {
        std::lock_guard lock(m_impl->filmMutex);
        Check(m_impl->film.hasView, "pick() needs a progressive render (start())");
        rays = m_impl->film.rays;
        worldToView = m_impl->film.worldToView;
        projection = m_impl->film.projection;
        revision = m_impl->film.revision;
        width = m_impl->film.width;
        height = m_impl->film.height;
        culling = m_impl->film.culling;
    }
    Check(x < width && y < height, "pick(): the pixel is outside the image");
    const RayHit hit = revision.manager->castRayCulled(
        MakeCameraRayWithLens(rays, float(x) + 0.5f, float(y) + 0.5f, width, height, nullptr), culling);
    Pick pick;
    if (hit.geomid == int(RTC_INVALID_GEOMETRY_ID)) return pick;
    pick.hit = true;
    pick.position = hit.p;
    pick.normal = hit.n;
    output::ResolveGeometricAov(output::AovKind::Depth, hit, worldToView, projection, &pick.depth);
    if (auto const ids = revision.placement(unsigned(hit.geomid))) {
        pick.instance = ids->instance;
        pick.primId = ids->primId;
        pick.instanceId = ids->instanceId;
        pick.userData = ids->userData;
        pick.elementId = ids->element(hit.primid);
    }
    return pick;
}

// ── Hosted sessions (session_internal.h): the front end's scene revisions
// and render targets, this session's device, loop and state.

double detail::ProgressFraction(uint64_t samples, int targetSamples, double activeFraction, double timeLimitSeconds,
                                double timeLimitFraction)
{
    const double sampleFraction = std::clamp(double(samples) / double(std::max(1, targetSamples)), 0.0, 1.0);
    double fraction = (1.0 - activeFraction) + activeFraction * sampleFraction;
    if (samples && timeLimitSeconds > 0.0) fraction = std::max(fraction, timeLimitFraction);
    return fraction;
}

// Moved from the Hydra delegate's render worker (AcquireRenderDevice).
detail::HostedDevice Session::Impl::acquireDevice(device::DevicePreference preference,
                                                  std::function<bool()> const& stopRequested)
{
    detail::HostedDevice result;
    {
        std::lock_guard lock(deviceMutex);
        if (device && devicePreference == preference) {
            result.device = device;
            return result;
        }
    }
    auto waitFor = [&](std::future<CreatedDevice>& job) {
        while (job.wait_for(std::chrono::milliseconds(2)) != std::future_status::ready)
            if (stopRequested()) return false;
        return true;
    };
    if (deviceCreation.valid() && deviceCreationPreference != preference) {
        if (!waitFor(deviceCreation)) {
            ++engine->devicePreparationsInterrupted;
            return result;
        }
        try { (void)deviceCreation.get(); }
        catch (...) {}
    }
    if (!deviceCreation.valid()) {
        device::RequestTextureCopiesFor(preference);
        deviceCreationPreference = preference;
        context->progress().Begin(Phase::Device);
        deviceCreation = detail::StartDeviceCreation(context, preference, true);
    }
    if (!waitFor(deviceCreation)) {
        ++engine->devicePreparationsInterrupted;
        return result;
    }
    CreatedDevice created;
    try {
        created = deviceCreation.get();
    } catch (std::exception const& e) {
        result.error = e.what();
    }
    if (!created.device) {
        if (preference != device::DevicePreference::Cpu)
            device::gpu::StrictFallback("the render device could not be created (" + result.error +
                                        "); using the CPU device");
        created.device = device::CreateDevice(device::DevicePreference::Cpu, context->deviceOptions(), &created.note);
    }
    context->progress().SetDevice(session::ProgressiveEngine::DescribeDevice(*created.device, preference, created.note));
    {
        std::lock_guard lock(deviceMutex);
        device = created.device;
        devicePreference = preference;
        info = device->Info();
        note = created.note;
    }
    engine->DeviceReplaced();
    result.device = std::move(created.device);
    result.created = true;
    result.note = std::move(created.note);
    return result;
}

namespace detail {

Session SessionAccess::createHosted(std::shared_ptr<RendererContext> context,
                                    std::atomic<int64_t> const* embreeLiveBytes)
{
    auto impl = std::make_shared<Session::Impl>(context, SceneAccess::detached(), SessionOptions{});
    impl->hosted = true;
    impl->engine = std::make_unique<session::ProgressiveEngine>(impl->context);
    impl->engine->embreeLiveBytes = embreeLiveBytes;
    return Session(std::move(impl));
}

HostedDevice SessionAccess::acquireDevice(Session& session, device::DevicePreference preference,
                                          std::function<bool()> const& stopRequested)
{
    return session.m_impl->acquireDevice(preference, stopRequested);
}

std::shared_ptr<device::RenderDevice> SessionAccess::device(Session const& session)
{
    std::lock_guard lock(session.m_impl->deviceMutex);
    return session.m_impl->device;
}

void SessionAccess::noteScene(Session& session, SceneManager& scene, uint64_t generation)
{
    if (auto current = device(session)) session.m_impl->engine->NoteScene(*current, scene, generation);
}

bool SessionAccess::runHosted(Session& session, HostedRun const& hosted, session::ProgressiveTarget& target)
{
    Session::Impl& impl = *session.m_impl;
    session::ProgressiveEngine& engine = *impl.engine;
    {
        std::lock_guard lock(impl.control);
        if (engine.samples.load() == 0) ++impl.accumulations;
        impl.active = true;
        impl.state = SessionState::Running;
        impl.runningRevision = hosted.generation;
        impl.targetSamples = hosted.settings.samples;
        impl.timeLimitSeconds = hosted.settings.timeLimitSeconds;
    }
    session::ProgressiveRun run;
    run.device = device(session);
    run.preference = hosted.preference;
    run.scene = hosted.scene;
    run.outputs = hosted.outputs;
    run.settings = hosted.settings;
    run.view = hosted.view;
    if (run.device && run.scene)
        motion::ResolveRender(run.view.rays, *run.scene, run.device->Info(), hosted.motionBlur,
                              hosted.timeCodesPerSecond, &impl);
    run.generation = hosted.generation;
    run.diagnosticsLabel = hosted.diagnosticsLabel;
    session::ProgressiveEngine::Outcome outcome;
    try {
        outcome = engine.Run(run, target);
    } catch (...) {
        {
            std::lock_guard lock(impl.control);
            impl.state = SessionState::Failed;
            impl.active = false;
            try {
                throw;
            } catch (std::exception const& e) {
                impl.errorText = e.what();
            } catch (...) {
                impl.errorText = "unknown error";
            }
        }
        impl.controlChanged.notify_all();
        throw;  // the host reports it (SceneBridge::Render)
    }
    {
        // A stopped run keeps its accumulation for the next one (paused).
        std::lock_guard lock(impl.control);
        impl.state = outcome == session::ProgressiveEngine::Outcome::Finished ? SessionState::Converged
                                                                               : SessionState::Paused;
    }
    impl.controlChanged.notify_all();
    return outcome == session::ProgressiveEngine::Outcome::Finished;
}

void SessionAccess::setOutputAlpha(Session& session, bool alpha) { session.m_impl->outputAlpha = alpha; }
void SessionAccess::setRenderThreads(Session& session, int reserved, CpuWorkerPriority priority)
{
    std::lock_guard lock(session.m_impl->renderMutex);
    session.m_impl->reservedThreads = std::max(0, reserved);
    session.m_impl->workerPriority = priority;
}
SessionAccess::RenderThreads SessionAccess::renderThreads(Session const& session)
{
    std::lock_guard lock(session.m_impl->renderMutex);
    return session.m_impl->renderThreads;
}
void SessionAccess::restartAccumulation(Session& session) { session.m_impl->engine->samples.store(0); }
int SessionAccess::accumulatedSamples(Session const& session) { return int(session.m_impl->engine->samples.load()); }

HostedCounters SessionAccess::counters(Session const& session)
{
    session::ProgressiveEngine const& engine = *session.m_impl->engine;
    HostedCounters counters;
    counters.samples = engine.samples.load();
    counters.activePixelFraction = engine.activePixelFraction.load();
    counters.timeLimitFraction = engine.timeLimitFraction.load();
    counters.timeLimitReached = engine.timeLimitReached.load();
    counters.denoisesPublished = engine.denoisesPublished.load();
    counters.lastDenoiseMilliseconds = engine.lastDenoiseMilliseconds.load();
    counters.denoisedSamples = engine.denoisedSamples.load();
    counters.colorTracedPixels = engine.colorTracedPixels.load();
    counters.geometricOnlyPixels = engine.geometricOnlyPixels.load();
    counters.gpuPreviewActive = engine.gpuPreviewActive.load(std::memory_order_relaxed);
    counters.gpuPreviewSamples = engine.gpuPreviewSamples.load();
    counters.gpuPreviewHandovers = engine.gpuPreviewHandovers.load();
    counters.gpuPreviewHandoverSample = engine.gpuPreviewHandoverSample.load();
    counters.devicePreparations = engine.devicePreparations.load();
    counters.devicePreparationsInterrupted = engine.devicePreparationsInterrupted.load();
    counters.profileBufferWrites = engine.profileBufferWrites;
    return counters;
}

session::ProgressiveStats SessionAccess::stats(Session const& session) { return session.m_impl->engine->Stats(); }

prism::material::PlanCounts SessionAccess::materialPlan(Session const& session)
{
    return session.m_impl->materialPlan();
}

void SessionAccess::cancelJobs(Session& session)
{
    Session::Impl& impl = *session.m_impl;
    std::shared_ptr<device::RenderDevice> current;
    {
        std::lock_guard lock(impl.deviceMutex);
        current = impl.device;
    }
    impl.jobsCancelled.store(true);
    if (current) current->CancelPreparation();
    impl.engine->CancelJobs();
}

void SessionAccess::waitForJobs(Session& session)
{
    Session::Impl& impl = *session.m_impl;
    ReleaseDeviceCreation(std::move(impl.deviceCreation), impl.jobsCancelled.load());
    impl.engine->WaitForJobs();
}

} // namespace detail

} // namespace prism
