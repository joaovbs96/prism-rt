#pragma once

// The progressive render loop of a session: the device preparation (with the CPU preview that covers a GPU
// device's preparation), the low-resolution preview, the refinement delay,
// the full-resolution passes over refinement tiles with adaptive sampling
// and its publication, the time limit, the restart after a lost device and the
// denoise interval. It is shared by the Hydra delegate's render
// thread and the public session. Sessions own it (src/session/session_impl.h): the public
// prism::Session drives it with host films, and hdPrism's hosted session
// (session_internal.h) with the delegate's render buffers.
//
// A front end describes its outputs (AOV kinds), hands over a prepared view
// and settings, and receives pixels through a ProgressiveTarget
// (progressive_target.h). One accumulation's state (RNG states, adaptive
// sums, denoise sums, sample count) lives here and survives a stopped Run,
// which the next Run resumes; samples = 0 starts over.
//
// Internal to the core library (not exported): the render thread that calls
// Run is the session's own or the front end's (Hydra's render thread).

#include "prism/math/matrix4d.h"
#include "progressive_target.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

class SceneManager;

namespace prism {
class RendererContext;
}

namespace prism::session {

Color3 const &LightAovValue(device::LightAovPixel const &pixel, AovKind kind);

// Warns once per kind about volume walks the last render cut short or found
// above their majorant (the scene's counters, CPU device).
void WarnVolumeLimits(SceneManager const &scene);

struct ProgressiveRun {
    // The device rendering the accumulation (once prepared).
    std::shared_ptr<device::RenderDevice> device;
    device::DevicePreference preference = device::DevicePreference::Auto;
    // The scene, owned by its holder (the delegate's snapshot).
    std::shared_ptr<SceneManager> scene;
    std::vector<ProgressiveOutput> outputs;
    ProgressiveSettings settings;
    ProgressiveView view;
    // For load profile marks.
    uint64_t generation = 0;
    // DumpCameraRayDiagnostics's label.
    const char *diagnosticsLabel = "session";
};

struct DenoiseJob;
class DenoiseWorker;
struct PreviewScratch;

class ProgressiveEngine {
public:
    PRISM_INTERNAL_API explicit ProgressiveEngine(std::shared_ptr<RendererContext> renderer);
    PRISM_INTERNAL_API ~ProgressiveEngine();
    ProgressiveEngine(ProgressiveEngine const &) = delete;
    ProgressiveEngine &operator=(ProgressiveEngine const &) = delete;

    // How a created device is shown in progress (and the delegate's stats):
    // "cpu", "vulkan: <name>", or "cpu (GPU fallback: <reason>)".
    static std::string DescribeDevice(device::RenderDevice const &device, device::DevicePreference preference,
                                      std::string const &note);

    // The front end replaced its device: the scene must reach the new one.
    void DeviceReplaced();
    // Tells the device about the scene when it, its generation or the
    // integrator settings the device copies changed since it last saw them.
    PRISM_INTERNAL_API void NoteScene(device::RenderDevice &device, SceneManager &scene, uint64_t generation);
    // The front end told the device about the scene itself (a session's
    // prepare()): a NoteScene of it leaves the device as it is.
    void NotedScene(SceneManager &scene, uint64_t generation);

    enum class Outcome { Stopped, Finished };
    // Renders the accumulation (resuming one stopped before) until it
    // converges (Finished) or the target asks to stop (Stopped). Calls
    // SetConverged only through the front end (it knows what it displays).
    PRISM_INTERNAL_API Outcome Run(ProgressiveRun const &run, ProgressiveTarget &target);

    ProgressiveStats Stats() const;
    // Waits for device jobs (device preparation) to finish.
    void WaitForJobs();
    // Asks the device a preparation job prepares to end early (teardown).
    void CancelJobs();

    // The accumulation's completed passes; zero starts over at the next Run.
    std::atomic<uint64_t> samples{0};
    // Progress of the accumulation (percentDone): the fraction of pixels
    // adaptive sampling still traces, and the elapsed fraction of the time
    // limit.
    std::atomic<double> activePixelFraction{1.0};
    std::atomic<double> timeLimitFraction{0.0};
    std::atomic<bool> timeLimitReached{false};
    std::atomic<uint64_t> denoisesPublished{0};
    std::atomic<double> lastDenoiseMilliseconds{0.0};
    // The passes of the accumulation the last published denoise read; 0
    // until this accumulation has one. Set when the denoise is shown, not
    // when it starts, so a host can tell how far the denoised image lags.
    std::atomic<uint64_t> denoisedSamples{0};
    std::atomic<uint64_t> colorTracedPixels{0};
    std::atomic<uint64_t> geometricOnlyPixels{0};
    // CPU preview while a GPU device prepares.
    std::atomic<bool> gpuPreviewActive{false};
    std::atomic<uint64_t> gpuPreviewSamples{0};
    std::atomic<uint64_t> gpuPreviewHandovers{0};
    std::atomic<uint64_t> gpuPreviewHandoverSample{0};
    std::atomic<uint64_t> devicePreparationsInterrupted{0};
    std::atomic<uint64_t> devicePreparations{0};
    // Embree memory of the scene (the GPU preparation preview is skipped
    // above gpuPreparationPreviewMaxMiB); the front end keeps it.
    std::atomic<int64_t> const *embreeLiveBytes = nullptr;
    // PRISM_PROFILE_BUFFERS: per-output write timing.
    bool profileBufferWrites = false;

private:
    enum class PreparationOutcome { Stopped, Ready, Preview };
    bool AdvanceDevicePreparation(std::shared_ptr<device::RenderDevice> const &device,
                                  std::shared_ptr<SceneManager> const &prepared);
    bool PrepareRenderDevice(std::shared_ptr<device::RenderDevice> const &device,
                             std::shared_ptr<SceneManager> const &prepared, ProgressiveTarget const &target);
    PreparationOutcome PrepareOrPreview(std::shared_ptr<device::RenderDevice> const &device,
                                        std::shared_ptr<SceneManager> const &prepared,
                                        ProgressiveSettings const &settings, ProgressiveTarget const &target);
    // Loads the textures that `view`, whose camera is at rest, needs. Render
    // thread only; false if a stop was requested first.
    bool PrepareTextures(std::shared_ptr<device::RenderDevice> const &device,
                         std::shared_ptr<SceneManager> const &prepared, ProgressiveView const &view,
                         ProgressiveTarget const &target);
    void BeginGpuPreview();
    void EndGpuPreview(device::RenderDevice const &gpu, device::DevicePreference preference);
    void ResetDenoise(size_t pixels, bool keep);
    // Frees the pass scratch kept between runs (keepPassScratch).
    void ReleasePassScratch();
    void CancelDenoise();

    std::shared_ptr<RendererContext> m_renderer;
    mutable std::mutex m_mutex;  // statistics and the device epochs
    ProgressiveStats m_stats;    // under m_mutex (devicePreparing is computed)

    // Device preparation (GPU kernel compilation, scene and texture upload)
    // can take tens of seconds. It runs as a job the render thread waits on
    // while polling for a stop, so a host stop never waits for it; an
    // interrupted job keeps running and the next Run resumes waiting on it.
    SceneManager const *m_deviceScene = nullptr;
    uint64_t m_deviceGeneration = 0;
    // NoteScene's integrator settings; the bool: an opt-in sampling setting
    // is on; the last two: the manifold NEE and caustic pass modes.
    std::tuple<int, int, int, bool, int, bool, int, int, int, int, bool, int, int, bool, bool> m_deviceSettings{};
    // Advanced (under m_mutex) whenever the device or its view of the scene
    // changes; m_devicePreparedEpoch records the last epoch fully prepared.
    uint64_t m_deviceSceneEpoch = 1;
    uint64_t m_devicePreparedEpoch = 0;
    std::future<void> m_devicePreparation;
    // Set: the job loads no more of its view's textures (render thread only).
    std::shared_ptr<std::atomic<bool>> m_devicePreparationStop;
    // The device m_devicePreparation prepares (under m_mutex).
    std::weak_ptr<device::RenderDevice> m_preparingDevice;
    // The view a changed scene is prepared for: the last one that rendered at rest,
    // so an edit while the camera moves loads no textures for a view on its way
    // (render thread only).
    std::optional<ProgressiveView> m_preparedView;
    bool m_lightAovs = false; // the last run's passes write the light AOVs
    uint64_t m_devicePreparationEpoch = 0;
    std::chrono::steady_clock::time_point m_devicePreparationStart;
    std::shared_ptr<device::RenderDevice> m_previewDevice;
    PreviewMeasurement m_previewMeasurement;  // render thread only
    // Filtered previews' (PreviewMode::Filtered), sized on their own.
    PreviewMeasurement m_filteredPreviewMeasurement;  // render thread only
    // Previews of geometric outputs only (primary rays alone), sized on
    // their own: they cost far less than a colour preview of the same size.
    PreviewMeasurement m_geometricPreviewMeasurement;  // render thread only
    std::unique_ptr<PreviewScratch> m_previewScratch;  // render thread only
    int m_gpuPreviewDelayMs = 1000;
    // The preparation whose wait for m_gpuPreviewDelayMs a stop ended (the
    // host's interaction): later frames of it preview at once.
    uint64_t m_previewWaitStoppedEpoch = ~uint64_t(0);
    int m_gpuPreviewThreads = 0;  // 0: a fraction of the cores

    // The accumulation (render thread only).
    std::vector<unsigned int> m_committedRngStates;
    // A pass's samples and RNG states (ProgressiveSettings::keepPassScratch
    // keeps them here between runs).
    struct PassScratch {
        std::vector<Color3> colors;
        std::vector<float> coverage;
        std::vector<Color3> through;
        std::vector<device::LightAovPixel> lightAovs;
        std::vector<unsigned int> rngStates;
    };
    PassScratch m_passScratch;
    // Glass before a transparent background: the sums of what gets through to it,
    // and the light that gives them their colour (LightTable::backgroundLight).
    std::vector<Color3> m_throughSums;
    float m_backgroundLight = 0.0f;
    // Adaptive sampling: per-pixel RGB sums of all and of even-numbered
    // samples (RGBA with shadow catchers) and the sample count, and the
    // pixels still sampled.
    std::vector<float> m_adaptiveSums;
    device::ActivePixels m_adaptiveActive;
    // Denoising: the accumulation's sums as the denoiser takes them and
    // their sample counts, kept while it resumes; the latest denoise (in
    // flight, or done and maybe not yet published) and what it denoised.
    std::vector<float> m_denoiseSums;
    std::vector<uint32_t> m_denoiseCounts;
    std::shared_ptr<DenoiseJob> m_denoiseJob;
    uint64_t m_denoisedSamples = 0;
    device::DenoiseSettings m_denoisedSettings;
    bool m_denoiserWarned = false;
    std::unique_ptr<DenoiseWorker> m_denoiseWorker;
    // Time spent on the accumulation's full-resolution passes (the time
    // limit); kept while it resumes.
    double m_accumulationSeconds = 0.0;
    unsigned m_tileWidth = 0, m_tileHeight = 0;
    std::vector<RefinementTile> m_refinementTiles;

    // Render progress timing (under m_mutex; ProgressiveStats).
    struct Timing {
        bool preparing = false;   // inside Run, before rendering
        bool rendering = false;   // inside Run, past device preparation
        bool complete = false;    // the accumulation finished
        std::chrono::steady_clock::time_point since;  // while rendering
        double seconds = 0.0;     // rendering time before `since`
        struct Pass {
            double pixelSamples, seconds;
        };
        std::vector<Pass> passes;  // the last few
        uint64_t completedPasses = 0;
        size_t activePixels = 0;
        int targetSamples = 0;
        double timeLimit = 0.0;
    } m_timing;
    static constexpr size_t kRatePasses = 4;
};

} // namespace prism::session
