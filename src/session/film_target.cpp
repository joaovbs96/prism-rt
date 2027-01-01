// The progressive render's films (FilmTarget, the session's ProgressiveTarget)
// and one run of the progressive loop into them.

#include "session_impl.h"

#include <tbb/parallel_for.h>

namespace prism {

using namespace session_detail;

// ── Progressive rendering

namespace {

// The session's films as the progressive loop's outputs: accumulation like
// the delegate's render buffers (running means), published as Images at pass
// boundaries. Rows are stored top first.
class FilmTarget final : public session::ProgressiveTarget {
public:
    FilmTarget(Session::Impl& impl, detail::RenderLock& sceneLock, SessionOptions const& options,
               ProgressCallback const& callback, std::function<void(ProgressInfo&)> describe)
        : m_impl(impl), m_sceneLock(sceneLock), m_options(options), m_callback(callback),
          m_describe(std::move(describe))
    {
    }

    // The callback's error, if it threw.
    std::exception_ptr callbackError;

    bool StopRequested() const override { return m_impl.stopRun.load(std::memory_order_relaxed); }
    bool PauseRequested() const override { return false; }  // pause() stops the run and keeps the accumulation

    void PassBoundary() override;

    session::Frame CurrentFrame(bool, std::shared_ptr<device::RenderDevice> const&) override { return film().frame; }
    void FramePublished(session::Frame const&) override {}
    int RefinementDelay(std::chrono::steady_clock::time_point&) override
    {
        return m_options.progressive.refinementDelayMs;
    }
    void WarnUnsupported(size_t) override {}

    void BeginFrame(size_t output, bool) override
    {
        auto& f = film().films[output];
        const size_t pixels = size_t(film().width) * film().height;
        if (output::IntegerAov(f.kind)) {
            f.ints.assign(pixels, -1);
        } else {
            f.sums.assign(pixels * f.components, 0.0f);
            f.counts.assign(pixels, 0u);
            f.working.assign(pixels * f.components, 0.0f);
        }
    }
    void WriteFloat(size_t output, unsigned x, unsigned bufferY, const float* values, size_t count,
                    bool accumulate) override
    {
        auto& f = film().films[output];
        const size_t pixel = index(x, bufferY);
        float* dst = f.working.data() + pixel * f.components;
        if (accumulate) {
            const uint32_t n = ++f.counts[pixel];
            for (size_t c = 0; c < f.components; ++c) {
                float& sum = f.sums[pixel * f.components + c];
                sum += c < count ? values[c] : (c == 3 ? 1.0f : 0.0f);
                dst[c] = sum / float(n);
            }
            if (f.components == 4) dst[3] = std::clamp(dst[3], 0.0f, 1.0f); // a sample's shadow may leave [0, 1]
        } else {
            for (size_t c = 0; c < f.components; ++c) dst[c] = c < count ? values[c] : (c == 3 ? 1.0f : 0.0f);
        }
    }
    void WriteInt(size_t output, unsigned x, unsigned bufferY, const int* values, size_t) override
    {
        film().films[output].ints[index(x, bufferY)] = values[0];
    }
    void KeepAccumulated(size_t, unsigned, unsigned) override {}  // the working means keep their values
    void Publish(size_t output, session::Frame const&) override
    {
        auto const& f = film().films[output];
        const unsigned width = film().width, height = film().height;
        Image image;
        if (output::IntegerAov(f.kind)) {
            image = Image(width, height, 1, DataType::Int32);
            std::copy(f.ints.begin(), f.ints.end(), static_cast<int32_t*>(image.data()));
        } else {
            const unsigned channels = channelsOf(f);
            image = Image(width, height, channels);
            float* dst = image.floats();
            const size_t pixels = size_t(width) * height;
            for (size_t p = 0; p < pixels; ++p)
                for (unsigned c = 0; c < channels; ++c) dst[p * channels + c] = f.working[p * f.components + c];
        }
        publish(f.aov, std::move(image));
    }
    void SetConverged(size_t, bool) override {}
    uint64_t PublishedBytes(size_t output) const override
    {
        auto const& f = film().films[output];
        return uint64_t(film().width) * film().height * channelsOf(f) * 4;
    }
    void PublishPreviewFloat(size_t output, unsigned previewWidth, unsigned previewHeight,
                             std::vector<float> const& values, size_t components, session::Frame const&,
                             bool) override
    {
        auto const& f = film().films[output];
        const unsigned width = film().width, height = film().height, channels = channelsOf(f);
        Image image(width, height, channels);
        float* dst = image.floats();
        // Nearest preview pixel; preview rows are bottom first.
        for (unsigned y = 0; y < height; ++y) {
            const unsigned py = previewHeight - 1 - unsigned(uint64_t(y) * previewHeight / height);
            for (unsigned x = 0; x < width; ++x) {
                const unsigned px = unsigned(uint64_t(x) * previewWidth / width);
                float const* src = values.data() + (size_t(py) * previewWidth + px) * components;
                for (unsigned c = 0; c < channels; ++c)
                    dst[(size_t(y) * width + x) * channels + c] = c < components ? src[c] : 0.0f;
            }
        }
        publish(f.aov, std::move(image));
    }
    void PublishPreviewInt(size_t output, unsigned previewWidth, unsigned previewHeight,
                           std::vector<int> const& values, size_t components, session::Frame const&) override
    {
        auto const& f = film().films[output];
        const unsigned width = film().width, height = film().height;
        Image image(width, height, 1, DataType::Int32);
        auto* dst = static_cast<int32_t*>(image.data());
        for (unsigned y = 0; y < height; ++y) {
            const unsigned py = previewHeight - 1 - unsigned(uint64_t(y) * previewHeight / height);
            for (unsigned x = 0; x < width; ++x) {
                const unsigned px = unsigned(uint64_t(x) * previewWidth / width);
                dst[size_t(y) * width + x] = values[(size_t(py) * previewWidth + px) * components];
            }
        }
        publish(f.aov, std::move(image));
    }
    void PublishDenoised(size_t output, std::vector<float> const& rgba, unsigned width, unsigned height,
                         session::Frame const&) override
    {
        publish(film().films[output].aov, rgb(rgba, width, height));
    }
    void PresentDenoisedColor(std::vector<float> const& rgba, unsigned width, unsigned height,
                              session::Frame const&) override
    {
        if (!m_options.denoisedColor) return;
        Image image = rgb(rgba, width, height);
        std::lock_guard lock(m_impl.filmMutex);
        film().colorDenoised = true;
        film().published[Aov::Color] = std::move(image);
    }
    void ResolvePrimary(size_t, output::AovKind kind, RayHit const& hit, float* values, int* id) const override
    {
        if (output::IntegerAov(kind)) {
            *id = -1;
            if (hit.geomid == int(RTC_INVALID_GEOMETRY_ID)) return;
            auto const ids = film().revision.placement(unsigned(hit.geomid));
            if (!ids) return;
            if (kind == output::AovKind::PrimId) *id = ids->primId;
            else if (kind == output::AovKind::InstanceId) *id = ids->instanceId;
            else *id = ids->element(hit.primid);
            return;
        }
        output::ResolveGeometricAov(kind, hit, film().worldToView, film().projection, values);
    }

private:
    ProgressiveState& film() const { return m_impl.film; }
    size_t index(unsigned x, unsigned bufferY) const
    {
        return size_t(film().height - 1 - bufferY) * film().width + x;
    }
    static unsigned channelsOf(ProgressiveState::Film const& f)
    {
        // The colours keep their coverage as alpha (RGBA, as RenderResult's).
        return f.components;
    }
    static Image rgb(std::vector<float> const& rgba, unsigned width, unsigned height)
    {
        Image image(width, height, 4);
        std::copy_n(rgba.begin(), size_t(width) * height * 4, image.floats());
        return image;
    }
    void publish(Aov aov, Image image)
    {
        std::lock_guard lock(m_impl.filmMutex);
        if (aov == Aov::Color && film().colorDenoised) return;  // the denoised colour stays shown
        film().published[aov] = std::move(image);
    }

    Session::Impl& m_impl;
    detail::RenderLock& m_sceneLock;
    SessionOptions const& m_options;
    ProgressCallback const& m_callback;
    std::function<void(ProgressInfo&)> m_describe;
    std::chrono::steady_clock::time_point m_lastCallback{};
};

} // namespace

// At each pass boundary: report progress (at most ten times a second), let
// other renders and commits of the scene go first, and end the run when the
// scene committed a new revision (restart) or another session changed the
// scene's render settings (the run resumes with this session's).
void FilmTarget::PassBoundary()
{
    if (m_callback) {
        const auto now = std::chrono::steady_clock::now();
        if (now - m_lastCallback >= std::chrono::milliseconds(100)) {
            m_lastCallback = now;
            ProgressInfo info;
            m_describe(info);
            bool keep = true;
            try {
                keep = m_callback(info);
            } catch (...) {
                callbackError = std::current_exception();
                keep = false;
            }
            if (!keep) {
                std::lock_guard lock(m_impl.control);
                m_impl.cancelProgressive = true;
                m_impl.stopRun.store(true);
                return;
            }
        }
    }
    if (!m_sceneLock.yield()) return;
    const uint64_t revision = m_impl.scene.revision();
    if (revision != film().revision.revision) {
        std::lock_guard lock(m_impl.control);
        m_impl.restartRequested = true;
        m_impl.stopRun.store(true);
        return;
    }
    if (!(detail::SceneAccess::renderSettings(m_impl.scene) == SceneSettings(m_options.settings, m_impl.outputAlpha)))
        m_impl.stopRun.store(true);
}

// One run of the progressive loop: a new accumulation (restart) or the
// current one resumed, until it converges or something stops it.
session::ProgressiveEngine::Outcome Session::Impl::runProgressive(SessionOptions const& options, bool restart,
                                                                  ProgressCallback const& callback)
{
    const ViewSetup setup = Setup(options, scene, false);
    std::lock_guard lock(renderMutex);
    detail::RenderLock sceneLock(scene);
    detail::CommittedRevision revision = detail::SceneAccess::committedRevision(scene);
    const detail::SceneRenderSettings wanted = SceneSettings(options.settings, outputAlpha);
    if (!(detail::SceneAccess::renderSettings(scene) == wanted)) detail::SceneAccess::setRenderSettings(scene, wanted);
    const uint64_t generation = detail::SceneAccess::renderSettingsGeneration(scene);
    if (revision.revision != film.revision.revision || !film.hasView) restart = true;
    const bool fresh = restart || engine->samples.load() == 0;
    if (fresh) {
        engine->samples.store(0);
        // The outputs: each AOV once.
        std::vector<Aov> aovs;
        for (Aov aov : options.aovs)
            if (std::find(aovs.begin(), aovs.end(), aov) == aovs.end()) aovs.push_back(aov);
        film.films.clear();
        for (Aov aov : aovs) {
            ProgressiveState::Film f;
            f.aov = aov;
            f.kind = KindOf(aov);
            f.components = unsigned(output::AovComponents(f.kind));
            film.films.push_back(std::move(f));
        }
        std::lock_guard filmLock(filmMutex);  // pick() reads the size with the rays
        film.width = setup.window.width;
        film.height = setup.window.height;
        film.frame = std::make_shared<uint64_t>(accumulations);
        film.published.clear();
        film.materialAovs.clear();
        film.materialAovTypes.clear();
        film.colorDenoised = false;
        film.rays = setup.rays;
        film.worldToView = setup.rays.cameraToWorld.inverse();
        film.projection = setup.rays.inverseProjection.inverse();
        film.revision = revision;
        film.culling = revision.manager->cullsBackFaces();
        film.hasView = true;
        std::lock_guard controlLock(control);
        ++accumulations;
        runningRevision = revision.revision;
        targetSamples = options.settings.samples;
        timeLimitSeconds = options.settings.timeLimitSeconds;
    }
    if (fresh && !options.materialAovs.empty()) {
        // Material AOVs do not depend on samples: evaluated once per
        // accumulation, at the pixel-centre hits of its view, as render()'s.
        MaterialAovPlanes planes(options.materialAovs, scene, setup.window.width, setup.window.height);
        CameraRayParameters rays = setup.rays;
        motion::ResolveRender(rays, *revision.manager, device->Info(), true, scene.options().timeCodesPerSecond,
                              &detail::SceneAccess::renderMutex(scene));
        SceneManager& manager = *revision.manager;
        const bool culling = manager.cullsBackFaces();
        const unsigned width = setup.window.width, height = setup.window.height;
        tbb::parallel_for(0u, height, [&](unsigned y) {
            MaterialAovPlanes::Cursor cursor;
            for (unsigned x = 0; x < width; ++x) {
                const RayHit hit = manager.castRayCulled(
                    MakeCameraRayWithLens(rays, float(x) + 0.5f, float(y) + 0.5f, width, height, nullptr), culling);
                planes.evaluate(manager, hit, size_t(y) * width + x, cursor);
            }
        });
        std::map<std::string, Image> images;
        std::map<std::string, std::string> types;
        WarnMaterialAovFailures(*context, planes.take(images, types));
        std::lock_guard filmLock(filmMutex);
        film.materialAovs = std::move(images);
        film.materialAovTypes = std::move(types);
    }
    if (film.films.empty()) {
        // Material AOVs alone: nothing to trace, the accumulation is complete.
        if (callback) {
            ProgressInfo info;
            info.phase = "done";
            info.fraction = 1.0;
            callback(info);
        }
        return session::ProgressiveEngine::Outcome::Finished;
    }
    // A prepare() (or a batch render) told the device about this revision
    // and settings already.
    const uint64_t noted = (revision.revision << 32) ^ generation;
    if (preparedScene == revision.manager.get() && preparedRevision == revision.revision &&
        preparedSettings == generation)
        engine->NotedScene(*revision.manager, noted);
    engine->NoteScene(*device, *revision.manager, noted);
    preparedScene = revision.manager.get();
    preparedRevision = revision.revision;
    preparedSettings = generation;

    session::ProgressiveRun run;
    run.device = device;
    run.preference = options.device;
    run.scene = revision.manager;
    for (auto const& f : film.films) run.outputs.push_back({f.kind, true});
    session::ProgressiveSettings& s = run.settings;
    RenderSettings const& settings = options.settings;
    s.samples = settings.samples;
    s.seed = int(settings.seed);
    s.sampleClamp = settings.sampleClamp;
    s.directClamp = settings.directClamp;
    s.indirectClamp = settings.indirectClamp;
    s.pixelCenters = settings.pixelSampling == PixelSampling::Center;
    s.pixelFilter = settings.pixelFilter;
    s.adaptiveThreshold = settings.adaptiveThreshold;
    s.adaptiveMinSamples = settings.adaptiveMinSamples;
    s.timeLimitSeconds = settings.timeLimitSeconds;
    s.nee = settings.nee;
    // Escapes of a scene with no environment, or whose domes the camera does
    // not see, are transparent, as render()'s.
    s.transparentEscapes = revision.manager->noEnvironment || !settings.domeCameraVisibility;
    s.previewEnabled = options.progressive.previewEnabled;
    s.adaptivePreview = options.progressive.adaptivePreview;
    s.previewTargetMs = options.progressive.previewTargetMs;
    s.previewMaxDimension = options.progressive.previewMaxDimension;
    s.denoise = options.denoise.has_value();
    s.denoiseInterval = options.progressive.denoiseInterval;
    s.denoiseSettings = options.denoise.value_or(DenoiseSettings{});
    s.gpuPreparationPreview = options.progressive.gpuPreparationPreview;
    s.gpuPreparationPreviewMaxMiB = options.progressive.gpuPreparationPreviewMaxMiB;
    s.cpuReservedThreads = options.progressive.cpuReservedThreads;
    s.cpuWorkerPriority = options.progressive.cpuWorkerPriority;
    s.keepPassScratch = options.progressive.keepPassScratch;
    run.view.rays = setup.rays;
    motion::ResolveRender(run.view.rays, *revision.manager, device->Info(), true, scene.options().timeCodesPerSecond,
                          &detail::SceneAccess::renderMutex(scene));
    run.view.exposureScale = setup.exposureScale;
    run.view.width = setup.window.width;
    run.view.height = setup.window.height;
    run.view.textures = device::ViewTextures::Repeatable;
    run.generation = revision.revision;
    run.diagnosticsLabel = "session";

    auto describe = [&](ProgressInfo& info) {
        SessionStatus status;
        {
            std::lock_guard controlLock(control);
            status = statusLocked();
        }
        info.phase = status.preparing ? "device" : "rendering";
        if (status.preparing) info.detail = context->progress().Read().detail;
        info.samples = double(status.samples);
        info.targetSamples = status.targetSamples;
        info.activeFraction = status.activeFraction;
        info.fraction = status.fraction;
        info.elapsedSeconds = status.elapsedSeconds;
        info.samplesPerSecond = status.samplesPerSecond;
        info.estimatedSecondsRemaining = status.estimatedSecondsRemaining;
    };
    FilmTarget target(*this, sceneLock, options, callback, describe);
    const auto outcome = engine->Run(run, target);
    if (target.callbackError) std::rethrow_exception(target.callbackError);
    if (outcome == session::ProgressiveEngine::Outcome::Finished && callback) {
        ProgressInfo info;
        describe(info);
        info.phase = "done";
        info.fraction = 1.0;
        callback(info);  // complete: a false return is too late to cancel
    }
    return outcome;
}

} // namespace prism
