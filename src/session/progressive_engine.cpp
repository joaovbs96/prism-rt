// The progressive render loop (progressive_engine.h), shared by the Hydra
// delegate's render thread (SceneBridge::Render and its helpers) and the
// public session, so the delegate's images match the session's.

#include "progressive_engine.h"
#include "denoise_worker.h"
#include "preview.h"

#include "camera/camera_ray_diagnostics.h"
#include "core/frame_timeline.h"
#include "core/load_profile.h"
#include "core/progress.h"
#include "core/render_profile.h"
#include "renderer/renderer_context.h"
#include "scene/scene_manager.h"
#include "scene/volume_grid.h"

#include <tbb/blocked_range.h>
#include <tbb/blocked_range2d.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string_view>
#include <thread>
#include <tuple>

namespace prism::session {

Color3 const &LightAovValue(device::LightAovPixel const &pixel, AovKind kind)
{
    return kind == AovKind::Albedo ? pixel.albedo : kind == AovKind::Diffuse ? pixel.diffuse
        : kind == AovKind::Specular ? pixel.specular : pixel.emission;
}

void WarnVolumeLimits(SceneManager const &scene)
{
    if (!volume::HasVolumes(scene.volumes)) return;
    volume::VolumeSet const &set = *scene.volumes;
    auto const &log = logging::Current();
    if (const uint64_t n = set.stepCaps.load(std::memory_order_relaxed))
        log.warnOnce("volume", "stepCaps",
                     std::to_string(n) + " volume walks reached the limit of density lookups and ended there; the "
                                         "image is darker where they did");
    if (const uint64_t n = set.eventCaps.load(std::memory_order_relaxed))
        log.warnOnce("volume", "eventCaps",
                     std::to_string(n) + " paths reached " + std::to_string(defaults::kMaxVolumeDepth) +
                         " scattering events in volumes and ended there; the image is darker where they did");
    if (const uint64_t n = set.majorantMisses.load(std::memory_order_relaxed))
        log.warnOnce("volume", "majorantMisses",
                     std::to_string(n) + " volume density lookups were above their majorant; the image is biased there");
}

ProgressiveEngine::ProgressiveEngine(std::shared_ptr<RendererContext> renderer) : m_renderer(std::move(renderer))
{
    if (const char *value = std::getenv("PRISM_GPU_PREPARATION_PREVIEW_DELAY_MS"); value && *value)
        m_gpuPreviewDelayMs = std::max(0, std::atoi(value));
    if (const char *value = std::getenv("PRISM_GPU_PREPARATION_PREVIEW_THREADS"); value && *value)
        m_gpuPreviewThreads = std::max(0, std::atoi(value));
    if (const char *value = std::getenv("PRISM_PROFILE_BUFFERS"))
        profileBufferWrites = value[0] != '\0' && std::strcmp(value, "0") != 0;
}

ProgressiveEngine::~ProgressiveEngine()
{
    WaitForJobs();
}

void ProgressiveEngine::CancelJobs()
{
    std::shared_ptr<device::RenderDevice> device;
    {
        std::lock_guard lock(m_mutex);
        device = m_preparingDevice.lock();
    }
    if (device) device->CancelPreparation();
}

void ProgressiveEngine::WaitForJobs()
{
    // A preparation job owns its device and scene; let it finish.
    if (m_devicePreparation.valid()) {
        try { m_devicePreparation.get(); }
        catch (...) {}
    }
}

std::string ProgressiveEngine::DescribeDevice(device::RenderDevice const &device,
                                              device::DevicePreference preference, std::string const &note)
{
    const auto info = device.Info();
    std::string name = info.name;
    for (std::string_view suffix : {" (Vulkan)", " (Metal)"})
        if (name.size() > suffix.size() &&
            name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0)
            name.resize(name.size() - suffix.size());
    if (info.kind != device::DeviceKind::Cpu)
        return std::string(device::ToString(info.kind)) + ": " + name;
    if (note.empty()) return "cpu";
    // "no GPU device available (vulkan: reason); using the CPU device"
    std::string reason = note;
    const auto open = note.find('('), close = note.rfind(");");
    if (open != std::string::npos && close != std::string::npos && close > open)
        reason = note.substr(open + 1, close - open - 1);
    std::string kind = device::ToString(preference);
    if (reason.compare(0, kind.size() + 2, kind + ": ") == 0) reason.erase(0, kind.size() + 2);
    if (kind == "auto") kind = "GPU";
    else if (!kind.empty()) kind[0] = char(std::toupper(static_cast<unsigned char>(kind[0])));
    if (reason.size() > 60) reason = reason.substr(0, 57) + "...";
    return "cpu (" + kind + " fallback: " + reason + ")";
}

void ProgressiveEngine::DeviceReplaced()
{
    std::lock_guard lock(m_mutex);
    m_deviceScene = nullptr;
    ++m_deviceSceneEpoch;
}

// The integrator settings GPU devices copy into their scene data; every
// device also keeps what it built for manifold NEE and the caustic pass.
static auto DeviceSettings(SceneManager const &scene)
{
    return std::make_tuple(scene.max_depth, scene.rr_min_depth, scene.max_volume_depth, scene.environmentSampling,
        int(scene.textureFiltering), scene.textureStreaming, scene.gpuTextureBudgetMiB, scene.gpuTexturePrecision, int(scene.gpuTextureFilter), scene.samplingOptions(),
        int(scene.mneeMode), int(scene.causticPassMode), scene.neutralBackdrop, scene.transparentBackground());
}

void ProgressiveEngine::NotedScene(SceneManager &scene, uint64_t generation)
{
    const auto deviceSettings = DeviceSettings(scene);
    std::lock_guard lock(m_mutex);
    if (m_deviceScene == &scene && m_deviceGeneration == generation && m_deviceSettings == deviceSettings) return;
    m_deviceScene = &scene;
    m_deviceGeneration = generation;
    m_deviceSettings = deviceSettings;
    ++m_deviceSceneEpoch;
}

void ProgressiveEngine::NoteScene(device::RenderDevice &device, SceneManager &scene, uint64_t generation)
{
    // Published edits replace the scene or advance its generation; camera
    // changes do neither. A change of the integrator settings devices copy
    // must reach them like an edit.
    const auto deviceSettings = DeviceSettings(scene);
    {
        std::lock_guard lock(m_mutex);
        if (m_deviceScene == &scene && m_deviceGeneration == generation && m_deviceSettings == deviceSettings) return;
    }
    // Outside the mutex, which Stats() takes: the device may wait for a
    // superseded preparation.
    device.SceneChanged(scene);
    m_renderer->progress().End(Phase::Rendering);
    std::lock_guard lock(m_mutex);
    m_deviceScene = &scene;
    m_deviceGeneration = generation;
    m_deviceSettings = deviceSettings;
    ++m_deviceSceneEpoch;
}

ProgressiveStats ProgressiveEngine::Stats() const
{
    std::lock_guard lock(m_mutex);
    ProgressiveStats stats = m_stats;
    stats.devicePreparing = m_devicePreparedEpoch != m_deviceSceneEpoch;
    if (!stats.devicePreparing && m_lightAovs)
        if (auto const device = m_preparingDevice.lock()) stats.devicePreparing = device->LightAovsPending();
    // Render progress timing. A front end that restarted the accumulation
    // (samples 0) before the next run sees it as not started.
    Timing const &t = m_timing;
    if (samples.load() == 0 && !t.rendering && !t.preparing) return stats;
    stats.elapsedSeconds = t.seconds;
    if (t.rendering)
        stats.elapsedSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - t.since).count();
    double pixelSamples = 0.0, seconds = 0.0;
    for (auto const &pass : t.passes) {
        pixelSamples += pass.pixelSamples;
        seconds += pass.seconds;
    }
    stats.samplesPerSecond = seconds > 0.0 ? pixelSamples / seconds : 0.0;
    if (t.complete) {
        stats.estimatedSecondsRemaining = 0.0;
    } else if (!t.preparing && t.completedPasses >= 2 && stats.samplesPerSecond > 0.0) {
        const double remaining = double(std::max<int64_t>(0, int64_t(t.targetSamples) - int64_t(t.completedPasses))) *
            double(t.activePixels);
        double eta = remaining / stats.samplesPerSecond;
        if (t.timeLimit > 0.0) eta = std::min(eta, std::max(0.0, t.timeLimit - stats.elapsedSeconds));
        stats.estimatedSecondsRemaining = eta;
    }
    return stats;
}

// Stops a denoise in flight (its accumulation is over or interrupted): it
// is never published, and the loop schedules a fresh one when it resumes.
void ProgressiveEngine::CancelDenoise()
{
    if (m_denoiseJob && !m_denoiseJob->done.load(std::memory_order_acquire)) {
        m_denoiseJob->cancel.store(true, std::memory_order_relaxed);
    }
}

namespace {
// `values` holds `count` zeros. With `keep`, storage of that size is cleared
// in parallel rather than allocated again.
template <class T>
void ClearScratch(std::vector<T> &values, size_t count, bool keep)
{
    if (!keep || values.size() != count) {
        values.assign(count, T{});
        return;
    }
    tbb::parallel_for(tbb::blocked_range<size_t>(0, count, size_t(1) << 16),
        [&](tbb::blocked_range<size_t> const &range) {
            std::fill(values.begin() + range.begin(), values.begin() + range.end(), T{});
        });
}
} // namespace

// A new accumulation of `pixels` pixels (0: not denoised). A denoise in
// flight is cancelled. `keep`: storage of that size is reused, and kept
// when the accumulation is not denoised (keepPassScratch).
void ProgressiveEngine::ResetDenoise(size_t pixels, bool keep)
{
    CancelDenoise();
    if (pixels) {
        ClearScratch(m_denoiseSums, pixels * kDenoiseFloats, keep);
        ClearScratch(m_denoiseCounts, pixels, keep);
    } else if (keep) {
        // Emptied but not freed: a resumed accumulation that denoises starts
        // its sums over (their size no longer matches).
        m_denoiseSums.clear();
        m_denoiseCounts.clear();
    } else {
        std::vector<float>().swap(m_denoiseSums);
        std::vector<uint32_t>().swap(m_denoiseCounts);
    }
    m_denoiseJob.reset();
    m_denoisedSamples = 0;
    denoisedSamples.store(0);
}

void ProgressiveEngine::ReleasePassScratch()
{
    m_passScratch = {};
    std::lock_guard lock(m_mutex);
    m_stats.passScratchBytes = 0;
}

ProgressiveEngine::Outcome ProgressiveEngine::Run(ProgressiveRun const &run, ProgressiveTarget &target)
{
    Progress &progress = m_renderer->progress();
    std::shared_ptr<device::RenderDevice> const &renderDevice = run.device;
    ProgressiveSettings const &settings = run.settings;
    std::vector<ProgressiveOutput> const &outputs = run.outputs;
    const unsigned int width = run.view.width, height = run.view.height;
    SceneManager &scene = *run.scene;
    // hasColor: some bound output is path traced (the colour or a light AOV).
    bool hasColor = false, hasGeometric = false, hasLight = false, hasDenoised = false;
    for (auto const &output : outputs) {
        if (!output.bound) continue;
        const AovKind kind = output.kind;
        hasColor |= TracedAov(kind);
        hasLight |= output::LightAov(kind);
        hasDenoised |= kind == AovKind::Denoised;
        hasGeometric |= !TracedAov(kind) && kind != AovKind::Unknown;
    }
    // Denoising (docs/denoising.md): the displayed colour or a bound denoised
    // AOV. Its albedo and normal guides come with the light AOVs; without it
    // nothing below changes.
    const bool denoising = hasColor && (settings.denoise || hasDenoised);
    // Denoising alone reads only the albedo and normal of the light AOVs.
    const bool guidesOnly = denoising && !hasLight;
    hasLight |= denoising;
    const int sampleCount = hasColor ? std::max(1, settings.samples) : 1;
    const bool keepScratch = settings.keepPassScratch;
    if (!keepScratch) ReleasePassScratch();
    // Render progress timing: a new accumulation starts over; the time
    // counts from the end of device preparation to the end of this run.
    {
        std::lock_guard lock(m_mutex);
        if (samples.load() == 0) {
            m_timing = {};
            m_timing.activePixels = size_t(width) * height;
        }
        m_timing.preparing = true;
        m_timing.complete = false;
        m_timing.targetSamples = sampleCount;
        m_timing.timeLimit = hasColor ? settings.timeLimitSeconds : 0.0;
    }
    struct TimingEnd {
        ProgressiveEngine &engine;
        ~TimingEnd()
        {
            std::lock_guard lock(engine.m_mutex);
            Timing &t = engine.m_timing;
            if (t.rendering)
                t.seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - t.since).count();
            t.rendering = t.preparing = false;
        }
    } timingEnd{*this};
    // A stopped run (a camera move, an edit, a pause) cancels its denoise in
    // flight, which would otherwise hold the cores the next preview needs.
    struct StopDenoise {
        ProgressiveEngine &engine;
        ProgressiveTarget &target;
        ~StopDenoise()
        {
            if (target.StopRequested()) engine.CancelDenoise();
        }
    } stopDenoise{*this, target};
    // Kernel compilation and scene upload happen here, not inside the
    // preview or pass, so a host stop never waits for them.
    // While a GPU device is still preparing, the CPU device renders instead
    // (activeDevice) and the loop below hands over once the GPU is ready.
    // The light AOVs (and denoising's guides) are asked for from the first
    // pass: the device may build their kernel alongside the scene's.
    {
        const bool prepared = !renderDevice || !hasLight || renderDevice->ExpectLightAovs();
        std::lock_guard lock(m_mutex);
        m_lightAovs = hasLight;
        // A new epoch: a preparation that already ran, collected or not, lacks them.
        if (!prepared) ++m_deviceSceneEpoch;
    }
    // Where a CPU preview may cover the preparation, the images already
    // depend on its timing: the GPU may then start before its kernel is built.
    if (renderDevice &&
        !renderDevice->AllowInterimLayout(settings.gpuPreparationPreview && !settings.textureStreamingPrepass)) {
        std::lock_guard lock(m_mutex);
        ++m_deviceSceneEpoch;
    }
    device::RenderDevice *activeDevice = renderDevice.get();
    bool previewingGpu = false;
    if (hasColor || hasGeometric) {
        if (!m_preparedView) m_preparedView = run.view;
        const PreparationOutcome outcome = PrepareOrPreview(renderDevice, run.scene, settings, target);
        if (outcome == PreparationOutcome::Stopped) return Outcome::Stopped;
        if (outcome == PreparationOutcome::Preview) {
            previewingGpu = true;
            activeDevice = m_previewDevice.get();
            BeginGpuPreview();
        }
    }
    if (!previewingGpu) EndGpuPreview(*renderDevice, run.preference);
    progress.Begin(Phase::Rendering);
    {
        std::lock_guard lock(m_mutex);
        m_timing.preparing = false;
        m_timing.rendering = true;
        m_timing.since = std::chrono::steady_clock::now();
    }
    for (size_t index = 0; index < outputs.size(); ++index)
        if (outputs[index].kind == AovKind::Unknown) target.WarnUnsupported(index);
    const int firstSample = static_cast<int>(samples.load());
    const Frame frame = target.CurrentFrame(firstSample != 0, renderDevice);
    // Offline renders (textureStreamingPrepass) show no image before the
    // last sample, so they skip the coarse preview and the refinement delay
    // after it, which came before every first sample (docs/hydra_settings.md);
    // so does an accumulation whose target keeps its image meanwhile.
    // Preparation, not rendering time.
    auto setPreparing = [&](bool preparing) {
        std::lock_guard lock(m_mutex);
        auto const now = std::chrono::steady_clock::now();
        if (preparing) m_timing.seconds += std::chrono::duration<double>(now - m_timing.since).count();
        m_timing.since = now;
        m_timing.preparing = preparing;
        m_timing.rendering = !preparing;
    };
    // What the light AOVs need may still compile in the background
    // (LightAovsPending, such as the variant's shaders after a scene's first
    // load): a frame that reads them would wait for it inside its render
    // call, where a stop cannot end the wait. Wait here instead.
    auto lightAovsReady = [&] {
        if (!activeDevice->LightAovsPending()) return true;
        setPreparing(true);
        while (activeDevice->LightAovsPending()) {
            if (target.StopRequested()) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        setPreparing(false);
        return true;
    };
    // Do not let full-resolution work contend with camera interaction.
    // Each new camera state cancels this wait in at most two milliseconds
    // and starts a fresh quiet period; refinement begins automatically
    // after input stops. False: stopped.
    bool rested = false; // that wait is over
    auto cameraRests = [&] {
        auto const quietStart = std::chrono::steady_clock::now();
        bool waited = false;
        for (;;) {
            if (target.StopRequested()) return false;
            auto start = quietStart;
            const int delay = target.RefinementDelay(start);
            if (std::chrono::steady_clock::now() >= start +
                std::chrono::milliseconds(std::clamp(delay, 0, 2000))) break;
            if (!waited) {
                waited = true;
                std::lock_guard lock(m_mutex);
                ++m_stats.refinementDelays;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return !target.StopRequested();
    };
    const bool previewLightAovs = std::any_of(outputs.begin(), outputs.end(), [](ProgressiveOutput const &output) {
        return output.bound && output::LightAov(output.kind);
    });
    // A filtered preview was shown before this accumulation's first pass
    // (the pass loop shows that pass whole and honours previewHoldSamples).
    bool filteredPreviewShown = false;
    // A view of geometric outputs only (no colour, no light AOV) previews
    // too in filtered mode: that preview traces the primary rays alone
    // (PreviewRequest::traceColor; on the host for every device) at the
    // preview's reduced size, before the full-resolution geometric pass.
    const bool geometricPreview = !hasColor && hasGeometric &&
                                  settings.previewMode == PreviewMode::Filtered && !previewingGpu;
    if (firstSample == 0 && (hasColor || geometricPreview) && settings.previewEnabled &&
        !settings.textureStreamingPrepass && !target.SkipPreview()) {
        // The preview runs on the render thread. The front end captured its
        // outputs after stopping their previous user.
        const auto deviceKind = activeDevice->Info().kind;
        const bool gpuPreview = deviceKind == device::DeviceKind::Metal || deviceKind == device::DeviceKind::Vulkan;
        // The automatic maximum keeps CPU previews coarse; the CPU preview
        // that covers a GPU's preparation may grow to 256 pixels when the
        // CPU traces it within the target. On a GPU device the
        // preview may grow to the full resolution (a first pass of one
        // sample) when the device traces it within the target; adaptive
        // sizing keeps it smaller only on a slower device or a larger view
        // (without adaptive sizing a GPU preview stays at 512 pixels).
        const int fullDimension = static_cast<int>(std::max(run.view.width, run.view.height));
        const int maxDimension = settings.previewMaxDimension > 0
            ? std::clamp(settings.previewMaxDimension, 16, 1024)
            : !gpuPreview ? (previewingGpu && settings.adaptivePreview ? 256 : 96)
            : settings.adaptivePreview ? std::max(fullDimension, 16) : 512;
        int previewMaxDimension = maxDimension;
        // A filtered preview is sized between previewMinScale of the view
        // and the full view, or previewMaxDimension when set. So is the CPU
        // preview that covers a GPU's preparation (the first image of a
        // viewport that opens a scene).
        const bool filtered = settings.previewMode == PreviewMode::Filtered;
        if (filtered) {
            const int filteredMax = settings.previewMaxDimension > 0
                ? std::clamp(settings.previewMaxDimension, 16, std::max(fullDimension, 16))
                : std::max(fullDimension, 16);
            const float minScale = std::clamp(settings.previewMinScale, 0.1f, 1.0f);
            const int filteredFloor = static_cast<int>(std::lround(minScale * fullDimension));
            // A geometric-only preview traces on the host whatever the
            // device: it is sized as the CPU device's.
            previewMaxDimension = settings.adaptivePreview
                ? AdaptiveFilteredPreviewDimension(geometricPreview ? m_geometricPreviewMeasurement
                                                                    : m_filteredPreviewMeasurement,
                                                   settings.previewTargetMs, filteredMax, filteredFloor,
                                                   gpuPreview && !geometricPreview)
                : filteredMax;
        } else if (settings.adaptivePreview) {
            previewMaxDimension = AdaptivePreviewDimension(m_previewMeasurement, settings.previewTargetMs,
                                                           maxDimension, fullDimension, gpuPreview);
        }
        if (previewLightAovs && !lightAovsReady()) return Outcome::Stopped;
        PreviewOptions previewOptions;
        previewOptions.filtered = filtered;
        if (!m_previewScratch) m_previewScratch = std::make_unique<PreviewScratch>();
        auto const previewStart = std::chrono::steady_clock::now();
        const frame_timeline::PictureScope previewPicture;
        frame_timeline::Scope previewSpan(frame_timeline::Event::Preview);
        PreviewResult const preview = RenderPreview(scene, run.view, settings, previewMaxDimension, outputs, target,
                                                    frame, colorTracedPixels, *activeDevice, previewOptions,
                                                    m_previewScratch.get());
        if (preview.published) previewSpan.SetValue(frame_timeline::Pixels(preview.width, preview.height));
        previewSpan.Finish();
        // A preview published before a stop is shown: it counts, it sizes
        // the next one and its frame is the displayed one. The host's camera
        // updates usually arrive while a preview publishes; ignoring those
        // previews left the size at its first guess and the statistics short.
        if (!preview.published && target.StopRequested()) return Outcome::Stopped;
        bool firstPreview = false;
        {
            std::lock_guard lock(m_mutex);
            m_stats.previewMilliseconds = 1000.0 * std::chrono::duration<double>(
                std::chrono::steady_clock::now() - previewStart).count();
            m_stats.previewPublicationMilliseconds = preview.publicationMilliseconds;
            m_stats.previewRayWorkMilliseconds = std::max(
                0.0, m_stats.previewMilliseconds - preview.publicationMilliseconds);
            m_stats.previewPublishedBytes = preview.publishedBytes;
            m_stats.previewTracedPixels = preview.tracedPixels;
            m_stats.previewBoundAovCount = preview.boundAovCount;
            m_stats.previewWidth = preview.width;
            m_stats.previewHeight = preview.height;
            m_stats.previewMode = int(settings.previewMode);
            if (preview.published) {
                m_stats.previewCostMilliseconds = preview.traceMilliseconds + preview.publicationMilliseconds;
                (geometricPreview ? m_geometricPreviewMeasurement
                 : filtered       ? m_filteredPreviewMeasurement
                                  : m_previewMeasurement) =
                    {true, gpuPreview && !geometricPreview, preview.traceMilliseconds, preview.publicationMilliseconds, preview.width,
                     preview.height};
                if (filtered && m_stats.previewCostMilliseconds > double(settings.previewTargetMs))
                    ++m_stats.previewOverTarget;
                firstPreview = m_stats.previewPublishes++ == 0;
                filteredPreviewShown = filtered;
            }
        }
        if (preview.published) {
            if (firstPreview)
                load_profile::Mark("frame.first_preview", "generation=" + std::to_string(run.generation));
            target.FramePublished(frame);
        }
        if (target.StopRequested()) return Outcome::Stopped;
        if (!cameraRests()) return Outcome::Stopped;
        rested = true;
    }
    if (!lightAovsReady()) return Outcome::Stopped;
    // The camera is at rest: a device whose textures depend on the view loads this
    // one's before the first pass, so that all passes read the same levels.
    auto loadTextures = [&] {
        if (activeDevice->ViewPrepared(scene, run.view.rays, width, height)) {
            m_preparedView = run.view;
            return true;
        }
        if (!rested && !settings.textureStreamingPrepass && !cameraRests()) return false;
        setPreparing(true);
        const bool loaded = PrepareTextures(renderDevice, run.scene, run.view, target);
        setPreparing(false);
        return loaded && !target.StopRequested();
    };
    if (hasColor && !previewingGpu && firstSample < sampleCount && !loadTextures()) return Outcome::Stopped;
    // Per pixel: RGB sums (RGBA with a noisy coverage) of all samples, of the
    // even-numbered ones, and the sample count.
    const size_t adaptiveChannels = scene.noisyCoverage() ? 4 : 3;
    const size_t adaptiveFloats = 2 * adaptiveChannels + 1;
    // Glass before a transparent background (background_tint.h).
    const bool glass = hasColor && scene.transparentBackground();
    if (!glass) {
        std::vector<Color3>().swap(m_throughSums);
    } else if (firstSample == 0 || m_throughSums.size() != static_cast<size_t>(width) * height) {
        ClearScratch(m_throughSums, static_cast<size_t>(width) * height, keepScratch);
        m_backgroundLight = 0.0f;
    }
    if (firstSample == 0) {
        for (size_t index = 0; index < outputs.size(); ++index)
            if (outputs[index].bound) target.BeginFrame(index, outputs[index].kind == AovKind::Unknown);
        // Full-resolution RNG setup belongs to the render thread. Camera
        // motion only pays for the bounded preview above.
        if (hasColor)
            m_committedRngStates.resize(static_cast<size_t>(width) * height);
        else
            std::vector<unsigned int>().swap(m_committedRngStates);
        if (hasColor && settings.adaptiveThreshold > 0.0f) {
            ClearScratch(m_adaptiveSums, static_cast<size_t>(width) * height * adaptiveFloats, keepScratch);
            m_adaptiveActive.Reset(width, height);
        } else {
            if (keepScratch) m_adaptiveSums.clear();
            else std::vector<float>().swap(m_adaptiveSums);
            m_adaptiveActive = {};
        }
        activePixelFraction.store(1.0);
        timeLimitFraction.store(0.0);
        timeLimitReached.store(false);
        ResetDenoise(denoising ? static_cast<size_t>(width) * height : 0, keepScratch);
    }
    // A resumed accumulation keeps its sums (they always match its size).
    if (denoising && m_denoiseCounts.size() != static_cast<size_t>(width) * height)
        ResetDenoise(static_cast<size_t>(width) * height, keepScratch);
    CameraRayParameters const &cameraParameters = run.view.rays;
    DumpCameraRayDiagnostics(cameraParameters, width, height, settings.seed, run.diagnosticsLabel);
    // A device that streams textures loads the levels this view asks for and
    // keeps them for the rest of the accumulation from the pass of `sample`.
    auto settleTextures = [&](int sample) {
        device::PassRequest settle;
        settle.camera = cameraParameters;
        settle.width = width;
        settle.height = height;
        settle.seed = static_cast<unsigned int>(settings.seed);
        settle.sample = sample;
        settle.shading.sampleClamp = settings.sampleClamp;
        settle.shading.directClamp = settings.directClamp;
        settle.shading.indirectClamp = settings.indirectClamp;
        settle.shading.pixelCenters = settings.pixelCenters;
        settle.shading.pixelFilter = settings.pixelFilter;
        settle.shading.nee = settings.nee;
        settle.shading.exposureScale = run.view.exposureScale;
        settle.shading.transparentEscapes = settings.transparentEscapes;
        settle.abandoned = [&] { return target.StopRequested(); };
        load_profile::Scope settleProfile("frame.texture_settle");
        activeDevice->SettleTextures(scene, settle);
    };
    // Offline renders settle before the first sample (deterministic images).
    if (firstSample == 0 && firstSample < sampleCount && hasColor && !previewingGpu &&
        settings.textureStreamingPrepass) {
        settleTextures(0);
        if (target.StopRequested()) return Outcome::Stopped;
    }
    struct ResolvedOutput { bool bound; AovKind kind; size_t plane; };
    struct AovPlane {
        size_t output;
        AovKind kind;
        size_t components;
        std::vector<float> floats;
        std::vector<int> ints;
    };
    std::vector<ResolvedOutput> resolvedOutputs;
    std::vector<AovPlane> primaryPlanes;
    const size_t scratchPixels = firstSample < sampleCount && (hasColor || hasGeometric)
        ? static_cast<size_t>(width) * height : 0;
    for (size_t index = 0; index < outputs.size(); ++index) {
        auto const &output = outputs[index];
        const AovKind kind = output.kind;
        size_t plane = 0;
        if (firstSample == 0 && output.bound && !TracedAov(kind) && kind != AovKind::Unknown) {
            // Material outputs of one kind hold different values.
            auto found = std::find_if(primaryPlanes.begin(), primaryPlanes.end(),
                [kind](auto const &p) { return p.kind == kind && kind != AovKind::Material; });
            plane = static_cast<size_t>(found - primaryPlanes.begin());
            if (found == primaryPlanes.end()) {
                AovPlane staging{index, kind, static_cast<size_t>(output::AovComponents(kind)), {}, {}};
                if (output::IntegerAov(kind)) staging.ints.resize(scratchPixels);
                else staging.floats.resize(scratchPixels * staging.components);
                primaryPlanes.push_back(std::move(staging));
            }
        }
        resolvedOutputs.push_back({output.bound, kind, plane});
    }
    const std::vector<size_t> publishOrder =
        PublicationOrder(outputs.size(), [&](size_t index) { return outputs[index].kind; });
    // Starts a denoise of the accumulation so far on the denoise worker.
    // `interval`: a preview while the render goes on (every denoiseInterval
    // passes), denoised without the guides' prefilter: the guides are means
    // that barely change between intervals, and on the CPU the prefilter
    // costs several times the plain denoise's time on the render's threads
    // (docs/denoising.md). The final and paused denoises keep the settings,
    // so the finished image is unchanged.
    auto launchDenoise = [&](bool interval) {
        const size_t count = static_cast<size_t>(width) * height;
        auto job = std::make_shared<DenoiseJob>();
        job->width = width;
        job->height = height;
        job->samples = samples.load();
        job->frame = frame;
        job->settings = settings.denoiseSettings;
        job->coverage = scene.noisyCoverage() && settings.transparentEscapes;
        if (interval) job->settings.prefilter = false;
        if (frame_timeline::Enabled())
            job->timeline = {frame_timeline::NewPicture(), frame_timeline::Current().view};
        std::string error;
        job->denoiser = renderDevice->CreateDenoiser(&error);
        if (!job->denoiser && !m_denoiserWarned) {
            m_denoiserWarned = true;
            m_renderer->logger().warning("denoise",
                "cannot denoise (" + error + "); the denoised colour is the raw colour");
        }
        job->input.resize(count * kDenoiseFloats);
        float const *sums = m_denoiseSums.data();
        uint32_t const *counts = m_denoiseCounts.data();
        tbb::parallel_for(size_t(0), count, [&](size_t pixel) {
            const float scale = counts[pixel] ? 1.0f / float(counts[pixel]) : 0.0f;
            float *input = job->input.data() + pixel * kDenoiseFloats;
            for (size_t i = 0; i < kDenoiseFloats; ++i) input[i] = sums[pixel * kDenoiseFloats + i] * scale;
            input[3] = std::clamp(input[3], 0.0f, 1.0f);
        });
        if (glass) {
            job->backgroundLight = m_backgroundLight;
            job->through.resize(count * 3);
            for (size_t pixel = 0; pixel < count; ++pixel)
                for (int c = 0; c < 3; ++c)
                    job->through[3 * pixel + c] = m_throughSums[pixel][c] / float(std::max(1u, counts[pixel]));
        }
        if (!m_denoiseWorker) m_denoiseWorker = std::make_unique<DenoiseWorker>();
        m_denoiseWorker->Submit(job);
        // What was denoised: an interval denoise does not stand for the
        // final one (the final loop below compares these settings).
        m_denoisedSettings = job->settings;
        m_denoiseJob = std::move(job);
        m_denoisedSamples = samples.load();
    };
    // Publishes a finished denoise of this accumulation: the denoised AOVs,
    // and with `denoise` the colour's display. True when one was.
    auto publishDenoise = [&]() -> bool {
        auto const job = m_denoiseJob;
        if (!job || job->published || !job->done.load(std::memory_order_acquire)) return false;
        if (job->cancelled) {
            // Dropped: the next denoise covers the samples since the last
            // published one.
            m_denoiseJob.reset();
            m_denoisedSamples = denoisedSamples.load();
            return false;
        }
        job->published = true;
        if (job->frame != frame || job->output.size() != static_cast<size_t>(width) * height * 4)
            return false;
        if (!job->error.empty()) m_renderer->logger().warning("denoise", "denoising failed: " + job->error);
        const frame_timeline::LabelScope labels(job->timeline);
        const frame_timeline::Scope publishSpan(frame_timeline::Event::Publish,
                                                job->output.size() * sizeof(float));
        for (size_t index = 0; index < resolvedOutputs.size(); ++index) {
            auto const &resolved = resolvedOutputs[index];
            if (resolved.kind != AovKind::Denoised || !resolved.bound) continue;
            target.PublishDenoised(index, job->output, width, height, frame);
        }
        if (settings.denoise) target.PresentDenoisedColor(job->output, width, height, frame);
        denoisesPublished.fetch_add(1);
        denoisedSamples.store(job->samples);
        lastDenoiseMilliseconds.store(job->milliseconds);
        {
            std::lock_guard lock(m_mutex);
            m_stats.denoiserName = job->denoiser ? job->denoiser->Name() : std::string("none (raw colour)");
        }
        return true;
    };
    auto denoiseInFlight = [&] {
        return m_denoiseJob && !m_denoiseJob->done.load(std::memory_order_acquire);
    };
    // The pass's samples and RNG states: this run's, or with keepPassScratch
    // the engine's, kept between runs. A pass writes every pixel it traces
    // and nothing reads the others, so kept storage is not cleared.
    PassScratch localScratch;
    PassScratch &scratch = keepScratch ? m_passScratch : localScratch;
    // A plane this run doesn't use is freed, not kept for a later run.
    auto size = [](auto &plane, bool used, size_t count) {
        if (used) plane.resize(count);
        else std::decay_t<decltype(plane)>().swap(plane);
    };
    size(scratch.colors, hasColor, scratchPixels);
    size(scratch.coverage, hasColor, scratchPixels);
    size(scratch.through, glass, scratchPixels);
    size(scratch.lightAovs, hasLight, scratchPixels);
    size(scratch.rngStates, hasColor, scratchPixels);
    std::vector<Color3> &passColors = scratch.colors;
    std::vector<float> &passCoverage = scratch.coverage;
    std::vector<Color3> &passThrough = scratch.through;
    std::vector<device::LightAovPixel> &passLightAovs = scratch.lightAovs;
    std::vector<unsigned int> &rngStates = scratch.rngStates;
    {
        std::lock_guard lock(m_mutex);
        m_stats.firstPassPrimaryScratchBytes = 0;
        for (auto const &plane : primaryPlanes)
            m_stats.firstPassPrimaryScratchBytes += plane.floats.capacity() * sizeof(float) +
                plane.ints.capacity() * sizeof(int);
        m_stats.colorPassScratchBytes = passColors.capacity() * sizeof(Color3) +
            passCoverage.capacity() * sizeof(float) + passThrough.capacity() * sizeof(Color3) +
            passLightAovs.capacity() * sizeof(device::LightAovPixel);
        m_stats.passScratchBytes = !keepScratch ? 0 :
            passColors.capacity() * sizeof(Color3) + passCoverage.capacity() * sizeof(float) +
            passThrough.capacity() * sizeof(Color3) +
            passLightAovs.capacity() * sizeof(device::LightAovPixel) + rngStates.capacity() * sizeof(unsigned int);
        m_stats.colorRngStorageBytes = (rngStates.capacity() + m_committedRngStates.capacity()) * sizeof(unsigned int);
    }
    if (!hasColor && !hasGeometric) {
        if (target.StopRequested()) return Outcome::Stopped;
        if (firstSample == 0) {
            for (size_t index = 0; index < resolvedOutputs.size(); ++index)
                if (resolvedOutputs[index].bound) target.Publish(index, frame);
            samples.store(1);
        }
        if (target.StopRequested()) return Outcome::Stopped;
        target.FramePublished(frame);
        {
            std::lock_guard lock(m_mutex);
            m_timing.complete = true;
        }
        return Outcome::Finished;
    }
    struct PresentationCleanup {
        ProgressiveTarget &target;
        ~PresentationCleanup() { target.ClearPresentation(); }
    } presentationCleanup{target};
    if (m_tileWidth != width || m_tileHeight != height) {
        // Enough tiles per thread for the pass barrier's tail to stay short.
        const size_t minTiles = size_t(kTilesPerThread) *
            size_t(std::max(1, tbb::this_task_arena::max_concurrency()));
        m_refinementTiles = MakeRefinementTiles(width, height,
            ChooseRefinementTileSize(width, height, minTiles));
        m_tileWidth = width; m_tileHeight = height;
    }
    auto const &tiles = m_refinementTiles;
    std::vector<device::PixelTile> deviceTiles;
    deviceTiles.reserve(tiles.size());
    for (auto const &tile : tiles)
        deviceTiles.push_back({tile.x, tile.y, tile.width, tile.height, tile.index});
    device::AdaptiveSettings adaptive;
    adaptive.threshold = m_adaptiveSums.empty() ? 0.0f : settings.adaptiveThreshold;
    adaptive.minSamples = settings.adaptiveMinSamples;
    // Pixels traced by the current pass; converged pixels keep their value.
    auto traced = [&](size_t pixel) {
        return !adaptive.Enabled() || m_adaptiveActive.Active(pixel);
    };
    // What this pass's sample adds to a pixel so that the shown sum is the tinted one:
    // the alpha and tint of a mean are not the means of the samples'.
    auto passTint = [&](size_t pixel) {
        const BackgroundTint before = TintOf(m_throughSums[pixel], m_backgroundLight);
        const BackgroundTint after = TintOf(m_throughSums[pixel] + passThrough[pixel], m_backgroundLight);
        return BackgroundTint{after.color - before.color, 1.0f + after.alpha - before.alpha};
    };
    // Set once texture streaming restarted the accumulation: the geometric
    // outputs of the first pass are already published.
    bool restarted = false;
    // The time limit: the wall-clock time the render thread spends on the
    // accumulation's full-resolution passes (preview, refinement delay,
    // texture settling and time between Runs excluded; pauses included).
    // Checked at pass boundaries, so every pixel has at least one sample; a
    // resumed accumulation keeps the time it spent.
    if (firstSample == 0) m_accumulationSeconds = 0.0;
    const double timeLimit = hasColor ? settings.timeLimitSeconds : 0.0;
    auto timeMark = std::chrono::steady_clock::now();
    auto elapsedFraction = [&] {
        const auto now = std::chrono::steady_clock::now();
        m_accumulationSeconds += std::chrono::duration<double>(now - timeMark).count();
        timeMark = now;
        return timeLimit > 0.0 ? m_accumulationSeconds / timeLimit : 0.0;
    };
    // Discards the colour accumulation so far; the next pass is sample 0.
    // Geometric outputs are kept: they do not depend on the device's samples.
    auto restartAccumulation = [&] {
        for (size_t index = 0; index < outputs.size(); ++index)
            if (TracedAov(outputs[index].kind) && outputs[index].bound) target.BeginFrame(index, false);
        if (!m_adaptiveSums.empty()) {
            std::fill(m_adaptiveSums.begin(), m_adaptiveSums.end(), 0.0f);
            m_adaptiveActive.Reset(width, height);
        }
        std::fill(m_throughSums.begin(), m_throughSums.end(), Color3(0.0f));
        m_backgroundLight = 0.0f;
        samples.store(0);
        if (denoising) ResetDenoise(static_cast<size_t>(width) * height, keepScratch);
        std::lock_guard lock(m_mutex);
        m_timing.passes.clear();
        m_timing.completedPasses = 0;
        m_timing.activePixels = size_t(width) * height;
    };
    // The first passes are noisier than a filtered preview: after one, the
    // first pass is shown whole rather than tile by tile, and with
    // previewHoldSamples the preview stays until that many samples. Both only
    // for previewHoldMs (by default half a second with previewHoldSamples,
    // else none), so a slow scene never looks frozen.
    const int holdMilliseconds = settings.previewHoldMs >= 0 ? std::min(settings.previewHoldMs, 2000)
                                 : settings.previewHoldSamples > 0 ? 500 : 0;
    const auto handoverDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(holdMilliseconds);
    auto handoverOpen = [&] {
        return filteredPreviewShown && std::chrono::steady_clock::now() < handoverDeadline;
    };
    auto holdPublication = [&](int sample) {
        return sample + 1 < std::min(settings.previewHoldSamples, sampleCount) && handoverOpen();
    };
    auto holdTiles = [&](int sample) { return (sample == 0 || holdPublication(sample)) && handoverOpen(); };
    // The last pass was held: the loop ended early (adaptive convergence, the
    // time limit) with the preview still on display, so the accumulation is
    // published after it.
    bool lastHeld = false;
    profiling::Attach profile;
    for (int sample = firstSample; sample < sampleCount; ++sample) {
        if (adaptive.Enabled() && m_adaptiveActive.Count() == 0) break;
        if (timeLimit > 0.0 && sample > 0) {
            const double fraction = elapsedFraction();
            timeLimitFraction.store(std::min(fraction, 1.0));
            if (fraction >= 1.0) {
                timeLimitReached.store(true);
                break;
            }
        }
        target.PassBoundary();
        if (target.StopRequested()) return Outcome::Stopped;
        while (target.PauseRequested()) {
            if (target.StopRequested()) return Outcome::Stopped;
            // Paused: show the accumulation so far denoised.
            if (denoising) {
                publishDenoise();
                if (!denoiseInFlight() && samples.load() > 0 &&
                    (samples.load() > m_denoisedSamples || !(m_denoisedSettings == settings.denoiseSettings)))
                    launchDenoise(false);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        // Pass boundary: continue on the GPU from this sample index. The
        // per-pixel RNG state and the accumulated average carry over, so the
        // image keeps converging instead of restarting.
        if (previewingGpu) {
            // Test hook: the CPU preview renders at most this many samples
            // and then waits here for the GPU, so the handover happens
            // however long the GPU's preparation takes.
            if (const char *limit = std::getenv("PRISM_TEST_GPU_PREVIEW_MAX_SAMPLES");
                limit && *limit && std::atoi(limit) > 0 && sample >= std::atoi(limit)) {
                while (!AdvanceDevicePreparation(renderDevice, run.scene)) {
                    if (target.StopRequested()) return Outcome::Stopped;
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
            }
            // The GPU takes over once what its passes need is built: its
            // light AOV shaders may still compile after its preparation.
            if (AdvanceDevicePreparation(renderDevice, run.scene) && !renderDevice->LightAovsPending()) {
                previewingGpu = false;
                activeDevice = renderDevice.get();
                gpuPreviewHandoverSample.store(static_cast<uint64_t>(sample));
                EndGpuPreview(*renderDevice, run.preference);
                // Last: who waits for this count reads the device next.
                gpuPreviewHandovers.fetch_add(1);
                // The GPU continues the CPU's accumulation: it settles its
                // streamed textures for this view first, as an offline
                // render does before its first sample, instead of tracing
                // the rest with the coarse levels its first passes find.
                // If that fails, its passes load them as they go.
                if (hasColor) {
                    if (!loadTextures()) return Outcome::Stopped;
                    try {
                        settleTextures(sample);
                    } catch (std::exception const &failure) {
                        m_renderer->logger().warning("device", failure.what());
                    }
                    if (target.StopRequested()) return Outcome::Stopped;
                }
            } else {
                gpuPreviewSamples.fetch_add(1);
            }
        }
        // Texture streaming: once the levels the first samples asked for are
        // resident, the accumulation starts again (the device bounds how
        // often). Geometric outputs are kept: they do not sample textures.
        if (!previewingGpu && sample > 0 && hasColor && activeDevice->AccumulationOutdated(scene)) {
            restartAccumulation();
            textureStreamingRestarts.fetch_add(1);
            load_profile::Mark("frame.texture_restart", "sample=" + std::to_string(sample));
            restarted = true;
            sample = 0;
        }
        if (sample != 0)
            std::copy(m_committedRngStates.begin(), m_committedRngStates.end(), rngStates.begin());
        const frame_timeline::PictureScope passPicture;
        frame_timeline::Scope passSpan(frame_timeline::Event::Pass);
        const bool presenting = target.BeginPresentation(frame, tiles.size());
        const auto traceStart = std::chrono::steady_clock::now();
        // The pixel-samples this pass traces (render progress timing).
        const size_t passPixels = !hasColor ? 0
            : adaptive.Enabled() ? m_adaptiveActive.Count() : static_cast<size_t>(width) * height;
        using Clock = std::chrono::steady_clock;
        const auto milliseconds = [](auto duration) {
            return std::chrono::duration<double, std::milli>(duration).count();
        };
        std::vector<std::atomic<bool>> ready(tiles.size());
        for (auto &flag : ready) flag.store(false, std::memory_order_relaxed);
        std::vector<bool> emitted(tiles.size(), false);
        std::atomic<uint64_t> rayNanoseconds{0}, aovNanoseconds{0};
        std::atomic<bool> abandonPass{false};
        std::mutex completionMutex;
        std::condition_variable completion;
        bool finished = false;
        double waitMilliseconds = 0, payloadMilliseconds = 0, publicationMilliseconds = 0;
        device::PassRequest passRequest;
        passRequest.camera = cameraParameters;
        passRequest.width = width;
        passRequest.height = height;
        passRequest.seed = static_cast<unsigned int>(settings.seed);
        passRequest.sample = sample;
        passRequest.shading.sampleClamp = settings.sampleClamp;
        passRequest.shading.directClamp = settings.directClamp;
        passRequest.shading.indirectClamp = settings.indirectClamp;
        passRequest.shading.pixelCenters = settings.pixelCenters;
        passRequest.shading.pixelFilter = settings.pixelFilter;
        passRequest.shading.nee = settings.nee;
        passRequest.shading.exposureScale = run.view.exposureScale;
        passRequest.shading.transparentEscapes = settings.transparentEscapes;
        passRequest.tiles = deviceTiles;
        passRequest.activePixels = adaptive.Enabled() ? m_adaptiveActive.Mask() : nullptr;
        passRequest.traceColor = hasColor;
        passRequest.tracePrimary = sample == 0 && !primaryPlanes.empty();
        passRequest.rngStates = rngStates.data();
        passRequest.colors = passColors.data();
        passRequest.coverage = passCoverage.data();
        if (glass) {
            passRequest.through = passThrough.data();
            passRequest.backgroundLight = &m_backgroundLight;
        }
        passRequest.lightAovs = hasLight ? passLightAovs.data() : nullptr;
        passRequest.lightAovGuidesOnly = guidesOnly;
        passRequest.abandoned = [&] {
            return abandonPass.load(std::memory_order_relaxed) || target.StopRequested();
        };
        passRequest.paused = [&] { return target.PauseRequested(); };
        passRequest.resolvePrimary = [&](unsigned x, unsigned y, RayHit const &hit) {
            const size_t pixel = static_cast<size_t>(y) * width + x;
            for (auto &plane : primaryPlanes)
                target.ResolvePrimary(plane.output, plane.kind, hit,
                    plane.floats.empty() ? nullptr : plane.floats.data() + pixel * plane.components,
                    plane.ints.empty() ? nullptr : plane.ints.data() + pixel);
        };
        passRequest.tileFinished = [&](size_t position) {
            ready[position].store(true, std::memory_order_release);
        };
        // Reserve execution capacity for the host and coordinator.
        passRequest.concurrency =
            std::max(1, tbb::this_task_arena::max_concurrency() - std::max(0, settings.cpuReservedThreads));
        passRequest.workerPriority = settings.cpuWorkerPriority;
        // The CPU preview shares the machine with the GPU preparation (DXC and
        // driver compiles). More preview threads than about a quarter of the
        // machine's slow the preparation noticeably, a few do not: keep an
        // eighth of the threads.
        if (previewingGpu)
            passRequest.concurrency = std::max(1, std::min(passRequest.concurrency,
                m_gpuPreviewThreads > 0 ? m_gpuPreviewThreads
                    : std::max(2, tbb::this_task_arena::max_concurrency() / 8)));
        passRequest.colorPixels = &colorTracedPixels;
        passRequest.geometricOnlyPixels = &geometricOnlyPixels;
        passRequest.rayNanoseconds = &rayNanoseconds;
        passRequest.primaryNanoseconds = &aovNanoseconds;
        // One pass-wide device job replaces the barrier after each 64 tiles.
        // The coordinator alone owns presentation packets. Acquire/release
        // completion flags make only fully written tiles visible to it.
        device::RenderDevice *const passDevice = activeDevice;
        const frame_timeline::Labels passLabels = frame_timeline::Current();
        auto worker = std::async(std::launch::async, [&] {
            logging::Bind logBinding(&m_renderer->logger());
            progress::Bind progressBinding(&progress);
            const frame_timeline::LabelScope labels(passLabels);
            auto finish = [&] {
                { std::lock_guard lock(completionMutex); finished = true; }
                completion.notify_one();
            };
            try {
                const frame_timeline::Scope traceSpan(frame_timeline::Event::Trace);
                passDevice->RenderPass(scene, passRequest);
                WarnVolumeLimits(scene);
            } catch (...) { finish(); throw; }
            finish();
        });
        struct DrainPass {
            std::atomic<bool> &abandon;
            std::future<void> &worker;
            ~DrainPass() {
                // Packing/allocation can throw while workers are paused.
                // Unblock them before the future's destructor waits, and
                // before any of the captured pass storage is destroyed.
                abandon.store(true, std::memory_order_relaxed);
                if (worker.valid()) worker.wait();
            }
        } drainPass{abandonPass, worker};
        auto nextDisplay = traceStart + std::chrono::milliseconds(100);
        for (;;) {
            const auto waitStart = Clock::now();
            bool done;
            {
                std::unique_lock lock(completionMutex);
                completion.wait_until(lock, nextDisplay, [&] { return finished; });
                done = finished;
            }
            waitMilliseconds += milliseconds(Clock::now() - waitStart);
            if (done) break;
            if (denoising && !target.StopRequested() && !holdPublication(sample)) publishDenoise();
            if (!target.StopRequested() && presenting && !holdTiles(sample)) {
                const auto payloadStart = Clock::now();
                std::vector<size_t> completed;
                for (size_t i = 0; i < tiles.size(); ++i)
                    if (!emitted[i] && ready[i].load(std::memory_order_acquire)) {
                        completed.push_back(i); emitted[i] = true;
                    }
                PassTiles passTiles;
                passTiles.tiles = tiles;
                passTiles.completed = completed;
                passTiles.width = width;
                passTiles.height = height;
                passTiles.sample = sample;
                passTiles.colors = passColors.data();
                passTiles.coverage = passCoverage.data();
                passTiles.traced = traced;
                if (glass) passTiles.tint = passTint;
                // Packing a publication is bounded memory work. Running it
                // here avoids entering the render scheduler while the host
                // is waiting for the next immutable display packet.
                double publication = 0.0;
                frame_timeline::Scope tilesSpan(frame_timeline::Event::Tiles, completed.size());
                const bool published = target.PresentTiles(passTiles, publication);
                if (published) tilesSpan.Finish();
                else tilesSpan.Cancel();
                payloadMilliseconds += milliseconds(Clock::now() - payloadStart) - publication;
                publicationMilliseconds += publication;
                if (published) {
                    std::lock_guard lock(m_mutex);
                    ++m_stats.refinementPublishes;
                }
            }
            // Keep cadence anchored to the pass, rather than adding payload
            // construction time to every interval. If packing overran an
            // interval, consume new completions immediately instead of
            // queuing a backlog of timer events.
            nextDisplay = std::max(nextDisplay + std::chrono::milliseconds(100), Clock::now());
        }
        // Also propagates worker errors; never release worker-owned memory
        // while cancellation or an exception is still draining the TBB job.
        worker.get();
        // The device lost its GPU during the pass and renders on the CPU
        // device from now on: this pass and the samples before it are
        // discarded, and the frame renders again from sample 0, so the image
        // is the CPU device's alone. After a stop the next Run does so.
        const bool restart = passDevice->TakeAccumulationRestart();
        if (target.StopRequested()) {
            if (restart) samples.store(0);
            return Outcome::Stopped;
        }
        const auto commitStart = std::chrono::steady_clock::now();
        profiling::Scope filmTimer(profiling::Film);
        frame_timeline::Scope filmSpan(frame_timeline::Event::Film);
        // Release previous raw image references so publication can recycle
        // their storage.
        if (presenting) target.EndPresentation();
        if (restart) {
            restartAccumulation();
            // The geometric outputs were published after the first pass and
            // its primary hits released; a failed first pass resolves them again.
            if (sample > 0) restarted = true;
            load_profile::Mark("frame.device_fallback_restart", "sample=" + std::to_string(sample));
            sample = -1;
            continue;
        }
        // Commit is bounded buffer work: finish it even if a stop arrives.
        // The next RNG state and sample count advance only with publication.
        tbb::parallel_for(tbb::blocked_range2d<unsigned int>(0, height, 8, 0, width, 8),
            [&](tbb::blocked_range2d<unsigned int> const &range) {
                std::vector<uint64_t> tileWriteNanoseconds(profileBufferWrites ? outputs.size() : 0, 0);
                for (unsigned int y = range.rows().begin(); y != range.rows().end(); ++y) {
                    for (unsigned int x = range.cols().begin(); x != range.cols().end(); ++x) {
                        const size_t pixel = static_cast<size_t>(y) * width + x;
                        // Front ends address their storage bottom-up (Hydra's
                        // render buffers). Camera sampling remains top-down
                        // so the generated rays match standalone PrismRT.
                        const unsigned int bufferY = height - 1 - y;
                        const bool tinted = glass && traced(pixel);
                        const BackgroundTint tint = tinted ? passTint(pixel) : BackgroundTint{};
                        if (tinted) m_throughSums[pixel] += passThrough[pixel];
                        for (size_t index = 0; index < outputs.size(); ++index) {
                            auto const &resolved = resolvedOutputs[index];
                            const AovKind kind = resolved.kind;
                            if ((sample != 0 || restarted) && !TracedAov(kind)) continue;
                            // Written by the denoise publication.
                            if (kind == AovKind::Denoised) continue;
                            if (!resolved.bound) continue;
                            const auto writeStart = profileBufferWrites
                                ? std::chrono::steady_clock::now()
                                : std::chrono::steady_clock::time_point{};
                            // Converged pixels keep their accumulated value
                            // in the storage this pass publishes.
                            if (TracedAov(kind) && !traced(pixel)) {
                                target.KeepAccumulated(index, x, bufferY);
                                continue;
                            }
                            if (kind == AovKind::Color) {
                                const Color3 c = passColors[pixel] + tint.color;
                                float v[4] = {c.x(), c.y(), c.z(), tinted ? tint.alpha : passCoverage[pixel]};
                                target.WriteFloat(index, x, bufferY, v, 4, true);
                            } else if (output::LightAov(kind)) {
                                Color3 c = LightAovValue(passLightAovs[pixel], kind);
                                if (kind == AovKind::Specular) c += tint.color; // they add up to the colour
                                const float v[3] = {c.x(), c.y(), c.z()};
                                target.WriteFloat(index, x, bufferY, v, 3, true);
                            } else if (kind != AovKind::Unknown && sample == 0) {
                                auto const &plane = primaryPlanes[resolved.plane];
                                if (output::IntegerAov(kind))
                                    target.WriteInt(index, x, bufferY, plane.ints.data() + pixel, 1);
                                else
                                    target.WriteFloat(index, x, bufferY,
                                        plane.floats.data() + pixel * plane.components, plane.components, false);
                            }
                            if (profileBufferWrites) {
                                tileWriteNanoseconds[index] += static_cast<uint64_t>(
                                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        std::chrono::steady_clock::now() - writeStart).count());
                            }
                        }
                    }
                }
                if (profileBufferWrites) {
                    for (size_t i = 0; i < outputs.size(); ++i) {
                        if (tileWriteNanoseconds[i] == 0) continue;
                        if (resolvedOutputs[i].bound) target.RecordWriteNanoseconds(i, tileWriteNanoseconds[i]);
                    }
                }
            });
        filmSpan.Finish();
        frame_timeline::Scope publishSpan(frame_timeline::Event::Publish);
        // Held passes (previewHoldSamples) keep the preview on display; the
        // geometric AOVs, written only now, are published all the same.
        const bool held = holdPublication(sample);
        lastHeld = held;
        if (held) {
            std::lock_guard lock(m_mutex);
            ++m_stats.previewHeldPasses;
        }
        for (size_t index : publishOrder) {
            // Geometric AOVs are deterministic and only written on sample 0.
            // Color changes every pass as accumulation progresses.
            if ((sample != 0 || restarted) && !TracedAov(outputs[index].kind)) continue;
            if (outputs[index].kind == AovKind::Denoised) continue;
            if (held && TracedAov(outputs[index].kind)) continue;
            if (!outputs[index].bound) continue;
            target.Publish(index, frame);
            if (publishSpan.Active()) publishSpan.Add(target.PublishedBytes(index));
        }
        target.FramePublished(frame);
        filmTimer.stop();
        publishSpan.Finish();
        passSpan.SetValue(static_cast<uint64_t>(sample + 1));
        passSpan.Finish();
        {
            std::lock_guard lock(m_mutex);
            m_stats.lastPassTraceMilliseconds = std::chrono::duration<double, std::milli>(commitStart - traceStart).count();
            m_stats.lastPassCommitMilliseconds = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - commitStart).count();
            m_stats.lastPassRayWorkerMilliseconds = rayNanoseconds.load() * 1e-6;
            m_stats.lastPassAovWorkerMilliseconds = aovNanoseconds.load() * 1e-6;
            m_stats.lastPassWaitMilliseconds = waitMilliseconds;
            m_stats.lastPassPayloadMilliseconds = payloadMilliseconds;
            m_stats.lastPassPublicationMilliseconds = publicationMilliseconds;
        }
        if (denoising) {
            float *sums = m_denoiseSums.data();
            uint32_t *counts = m_denoiseCounts.data();
            tbb::parallel_for(size_t(0), passColors.size(), [&](size_t pixel) {
                if (!traced(pixel)) return;
                float *s = sums + kDenoiseFloats * pixel;
                Color3 const &c = passColors[pixel];
                auto const &a = passLightAovs[pixel];
                for (int i = 0; i < 3; ++i) {
                    s[i] += c[i];
                    s[4 + i] += a.albedo[i];
                    s[7 + i] += a.normal[i];
                }
                s[3] += passCoverage[pixel];
                ++counts[pixel];
            });
        }
        if (adaptive.Enabled()) {
            float *sums = m_adaptiveSums.data();
            tbb::parallel_for(size_t(0), passColors.size(), [&](size_t pixel) {
                if (!traced(pixel)) return;
                Color3 const &c = passColors[pixel];
                float *s = sums + adaptiveFloats * pixel;
                for (size_t channel = 0; channel < adaptiveChannels; ++channel) {
                    const float value = channel < 3 ? c[int(channel)] : passCoverage[pixel];
                    s[channel] += value;
                    if (sample % 2 == 0) s[adaptiveChannels + channel] += value;
                }
                s[2 * adaptiveChannels] += 1.0f;
            });
            if (sample + 1 < sampleCount && adaptive.CheckAfter(sample + 1)) {
                profiling::Scope checkTimer(profiling::AdaptiveCheck);
                const float scale = device::ImageScale(passColors.size(), [&](size_t pixel) {
                    const float *p = sums + adaptiveFloats * pixel;
                    const float count = p[2 * adaptiveChannels];
                    return count > 0.0f ? (p[0] + p[1] + p[2]) / count : 0.0f;
                });
                const size_t active = m_adaptiveActive.Update(adaptive.threshold, [&](size_t pixel) {
                    const float *s = sums + adaptiveFloats * pixel;
                    return adaptiveChannels == 4 ? device::AdaptiveErrorOver(s, s + 4, sample + 1, scale)
                                                 : device::AdaptiveError(s, s + 3, sample + 1, scale);
                });
                activePixelFraction.store(passColors.empty() ? 0.0 :
                    static_cast<double>(active) / static_cast<double>(passColors.size()));
            }
        }
        m_committedRngStates.swap(rngStates);
        samples.store(static_cast<uint64_t>(sample + 1));
        {
            std::lock_guard lock(m_mutex);
            Timing &t = m_timing;
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - traceStart).count();
            if (passPixels && seconds > 0.0) {
                if (t.passes.size() == kRatePasses) t.passes.erase(t.passes.begin());
                t.passes.push_back({double(passPixels), seconds});
            }
            t.completedPasses = static_cast<uint64_t>(sample + 1);
            t.activePixels = adaptive.Enabled() ? m_adaptiveActive.Count() : static_cast<size_t>(width) * height;
        }
        if (denoising && !held) {
            publishDenoise();
            // Every denoiseInterval passes (the last pass denoises below).
            if (!denoiseInFlight() && sample + 1 < sampleCount &&
                static_cast<uint64_t>(sample + 1) >=
                    m_denoisedSamples + static_cast<uint64_t>(std::max(1, settings.denoiseInterval)))
                launchDenoise(true);
        }
        if (sample == 0 && !restarted) {
            std::vector<AovPlane>().swap(primaryPlanes);
            load_profile::Mark("frame.full_sample", "generation=" + std::to_string(run.generation));
        }
    }
    if (target.StopRequested()) return Outcome::Stopped;
    if (lastHeld) {
        const frame_timeline::PictureScope heldPicture;
        for (size_t index : publishOrder)
            if (outputs[index].bound && TracedAov(outputs[index].kind) && outputs[index].kind != AovKind::Denoised)
                target.Publish(index, frame);
        target.FramePublished(frame);
    }
    // The final denoise: the last samples with the current settings. The
    // render thread waits for it here, still answering a stop at once.
    if (denoising && samples.load() > 0) {
        // Its own span in the load profile: a converged image waits for it.
        load_profile::Scope finalDenoiseProfile("frame.final_denoise");
        for (;;) {
            if (target.StopRequested()) return Outcome::Stopped;
            publishDenoise();
            if (!denoiseInFlight()) {
                // A job of another frame is dropped unpublished: it cannot
                // stand for this accumulation's final denoise.
                const bool current = m_denoiseJob && m_denoiseJob->frame == frame &&
                    m_denoisedSamples == samples.load() &&
                    m_denoisedSettings == settings.denoiseSettings;
                if (!current) launchDenoise(false);
                else if (m_denoiseJob->published) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    {
        std::lock_guard lock(m_mutex);
        m_timing.complete = true;
    }
    return Outcome::Finished;
}

} // namespace prism::session
