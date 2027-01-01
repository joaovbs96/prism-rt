#pragma once

// Render devices execute the per-pixel path tracing work for both frontends.
// Every device runs the shared integrator (shaders/integrator) on its own
// backend: the CPU device on Embree and the CPU materials, the GPU devices
// (Vulkan, Metal) in shading languages.
// Frontends keep ownership of scene ingestion, accumulation, tiling policy and
// presentation, and describe each unit of work with a request struct.

#include "core/internal_export.h"
#include "adaptive_sampling.h"
#include "denoiser.h"
#include "camera/camera_rays.h"
#include "core/math_types.h"
#include "core/ray.h"
#include "material/program/device_caps.h"
#include "material/program/planner.h"
#include "renderer/renderer_options.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

class SceneManager;

namespace prism::device {

using prism::DeviceOptions;
using prism::DeviceResources;

// Public types (include/prism/settings.h).
using prism::DeviceKind;
// Auto prefers the platform GPU device and falls back to the CPU device.
using prism::DevicePreference;
using prism::DeviceInfo;
using prism::NeeSettings;

PRISM_INTERNAL_API const char* ToString(DeviceKind kind);
PRISM_INTERNAL_API const char* ToString(DevicePreference preference);
PRISM_INTERNAL_API bool ParseDevicePreference(std::string_view text, DevicePreference* preference);
// Why a device name is not accepted ("the cpu-reference device was removed;
// use cpu" for that former device, empty for an ordinary unknown name).
PRISM_INTERNAL_API std::string RemovedDeviceMessage(std::string_view text);

// A screen-space block of pixels. Tiles are processed in the given order.
struct PixelTile {
    unsigned x = 0, y = 0, width = 0, height = 0;
    size_t index = 0;
};

// The light AOVs of a sample, or their mean over a pixel's samples
// (LightAovSample, shaders/integrator/sample_types.h): diffuse + specular +
// emission is the colour; the albedo is that of the first non-delta vertex,
// and the normal (world space, the denoiser's guide) that vertex's shading
// normal.
struct LightAovPixel {
    Color3 albedo, diffuse, specular, emission;
    Float3 normal;
};

// Per-sample post-processing shared by every render loop.
struct SampleShading {
    // Samples whose brightest channel exceeds this are scaled down (0 disables).
    float sampleClamp = 0.0f;
    // Direct and indirect contributions whose brightest channel exceeds these
    // are scaled down as they are gathered (0 disables; SampleSettings).
    float directClamp = 0.0f;
    float indirectClamp = 0.0f;
    float exposureScale = 1.0f;
    // Escaped primary rays get zero coverage and no color but volume emission.
    bool transparentEscapes = false;
    // Camera rays go through the pixel centre (RenderSettings::pixelSampling).
    bool pixelCenters = false;
    prism::PixelFilter pixelFilter = prism::PixelFilter::BlackmanHarris;
    NeeSettings nee;
};

// Progress of a whole-image render, written by the device at row and sample
// boundaries (relaxed atomics, no locks) and polled by the frontend (the
// CLI's progress bar).
struct ImageProgress {
    // Samples traced per still-active pixel; fractional within a round of
    // samples (the share of its pixels done).
    std::atomic<double> samples{0.0};
    // Fraction of pixels adaptive sampling still traces (1 without it).
    std::atomic<double> activeFraction{1.0};
    std::atomic<int> target{1};
    // The scene and its shaders are prepared: samples follow.
    std::atomic<bool> started{false};

    // Overall progress in [0, 1]: pixels adaptive sampling stopped count as
    // done, the others by their samples out of the target (the same measure
    // as the Hydra delegate's percentDone).
    double Fraction() const
    {
        const double active = activeFraction.load(std::memory_order_relaxed);
        const double done = samples.load(std::memory_order_relaxed) /
            double(std::max(1, target.load(std::memory_order_relaxed)));
        const double fraction = (1.0 - active) + active * std::min(1.0, done);
        return fraction < 0.0 ? 0.0 : fraction > 1.0 ? 1.0 : fraction;
    }
};

// Whole-image render with all samples of a pixel accumulated at once
// (standalone frontend). Writes width*height RGB triples, top row first.
struct ImageRequest {
    prism::CameraRayParameters camera;
    unsigned width = 0, height = 0;
    int samples = 1;
    unsigned seed = 0;
    // The radiance clamps (SampleShading).
    float sampleClamp = 0.0f;
    float directClamp = 0.0f;
    float indirectClamp = 0.0f;
    // Camera rays go through the pixel centre (RenderSettings::pixelSampling).
    bool pixelCenters = false;
    prism::PixelFilter pixelFilter = prism::PixelFilter::BlackmanHarris;
    // Escaped primary rays get zero coverage and no colour but volume emission (a
    // scene with no environment, as the Hydra delegate's passes without a visible dome).
    bool transparentEscapes = false;
    // When non-null, receives width*height coverage means (the share of a
    // pixel's samples whose primary ray did not escape transparently), top
    // row first: the colour's alpha.
    std::vector<float>* coverage = nullptr;
    // With SceneManager::transparentBackground (else left as they are), the means of what
    // gets through to the background per channel, and LightTable::backgroundLight. The
    // caller makes the alpha and the tint of them (session/background_tint.h).
    std::vector<Color3>* through = nullptr;
    float* backgroundLight = nullptr;
    // With adaptive sampling, `samples` is the per-pixel maximum.
    AdaptiveSettings adaptive;
    // Receives the mean number of samples per pixel (when non-null).
    double* meanSamples = nullptr;
    // Receives the fraction of pixels that received `samples` samples
    // (adaptive sampling did not stop them first).
    double* fractionAtMaxSamples = nullptr;
    // Wall-clock limit in seconds for the sampling, without scene preparation
    // (0: none). Every pixel gets at least one sample; then sampling stops at
    // the first sample boundary past the limit.
    double timeLimitSeconds = 0.0;
    // Set to whether the time limit stopped the render (when non-null).
    bool* timeLimitReached = nullptr;
    // Updated while the render runs (when non-null).
    ImageProgress* progress = nullptr;
    // When non-null and set (from any thread), the render stops at its next
    // sample boundary (the CPU device also skips the remaining rows) and
    // returns an empty image; the outputs other than meanSamples,
    // timeLimitReached and progress are not written.
    std::atomic<bool> const* cancel = nullptr;
    // Light contributions to keep (kContribution* mask; noise analysis).
    unsigned contributions = 7;
    NeeSettings nee;
    // When non-null, also renders the light AOVs: receives width*height
    // means over the same samples as the colour, top row first.
    std::vector<LightAovPixel>* lightAovs = nullptr;
    // When `denoised` is non-null, also denoises the colour with `denoise`
    // (docs/denoising.md): *denoised receives width*height RGB triples like
    // the returned colour, guided by the light AOVs' albedo and normal
    // (rendered for it even when lightAovs is null). The device denoises
    // where its accumulation lives (the Vulkan device on the GPU with
    // vk_oidn, the Metal device with OIDN's Metal device;
    // RenderDevice::CreateDenoiser). Throws when the build has no
    // denoiser.
    DenoiseSettings denoise;
    std::vector<float>* denoised = nullptr;
    // Receive the denoising time in milliseconds and the denoiser's name
    // (Denoiser::Name), when non-null.
    double* denoiseMilliseconds = nullptr;
    std::string* denoiser = nullptr;
};

// One progressive pass: one sample per pixel over the given tiles. All
// full-frame arrays are width*height, top row first, and must be allocated.
struct PassRequest {
    prism::CameraRayParameters camera;
    unsigned width = 0, height = 0;
    unsigned seed = 0;
    int sample = 0;
    SampleShading shading;
    std::span<const PixelTile> tiles;
    // When set, color samples are traced only for pixels whose flag is
    // nonzero (adaptive sampling); width*height flags, top row first.
    const uint8_t* activePixels = nullptr;
    // Trace one color sample per pixel; false traces only primary hits.
    bool traceColor = true;
    // Resolve pixel-center primary hits (deterministic geometric outputs).
    bool tracePrimary = false;
    // Persistent per-pixel RNG states; initialized by the device on sample 0.
    unsigned int* rngStates = nullptr;
    Color3* colors = nullptr;
    float* coverage = nullptr;
    // As ImageRequest's, of each traced pixel's sample; the light with the exposure, and
    // there before the first tileFinished.
    Color3* through = nullptr;
    float* backgroundLight = nullptr;
    // When non-null, also the light AOVs of each traced pixel's sample
    // (width*height, like colors).
    LightAovPixel* lightAovs = nullptr;
    // Only the albedo and normal of lightAovs are needed (the denoising
    // guides, no light AOV output bound): a device may then leave the others
    // unwritten and move less data (the Vulkan device).
    bool lightAovGuidesOnly = false;
    // Polled between rows and tiles; returning true ends the pass early.
    std::function<bool()> abandoned;
    // While true, workers wait between tiles (unless abandoned).
    std::function<bool()> paused;
    // Receives the pixel-center primary hit of pixel (x, y), top row first.
    // May be called concurrently for different pixels.
    std::function<void(unsigned x, unsigned y, RayHit const& hit)> resolvePrimary;
    // Called with the tile's position in `tiles` once its color and primary
    // outputs are complete.
    std::function<void(size_t position)> tileFinished;
    // Worker threads available to the pass and their priority (CPU device).
    int concurrency = 1;
    prism::CpuWorkerPriority workerPriority = prism::CpuWorkerPriority::Normal;
    std::atomic<uint64_t>* colorPixels = nullptr;
    std::atomic<uint64_t>* geometricOnlyPixels = nullptr;
    std::atomic<uint64_t>* rayNanoseconds = nullptr;
    std::atomic<uint64_t>* primaryNanoseconds = nullptr;
};

struct CardPreview; // card_picture.h

// A reduced-resolution single-sample preview of a width x height raster.
struct PreviewRequest {
    prism::CameraRayParameters camera;
    unsigned width = 0, height = 0;
    unsigned previewWidth = 0, previewHeight = 0;
    unsigned seed = 0;
    SampleShading shading;
    // The filtered preview: a short path trace without manifold NEE that the
    // session filters (FilterPreviewOnHost).
    bool filtered = false;
    bool tracePrimary = false;
    // False: no path is traced (a view of geometric outputs only); writePixel
    // gets black with no coverage and, with tracePrimary, the primary hit.
    bool traceColor = true;
    std::function<bool()> stopRequested;
    // Called per preview pixel (px, py top row first); primary may be null.
    std::function<void(unsigned px, unsigned py, Color3 const& color, float coverage,
                       RayHit const* primary)> writePixel;
    // When set, also renders the light AOVs and calls this per preview pixel
    // (after writePixel).
    std::function<void(unsigned px, unsigned py, LightAovPixel const& aovs)> writeLightAovs;
    // With SceneManager::transparentBackground also calls this per traced preview pixel
    // (after the others), once *backgroundLight is there, as PassRequest's.
    std::function<void(unsigned px, unsigned py, Color3 const& through)> writeThrough;
    float* backgroundLight = nullptr;
    std::atomic<uint64_t>* colorPixels = nullptr;
    // A filtered preview that stays on the device (RenderDevice::KeepsPreviews): it is
    // filtered and finished there, and writePixel is not called.
    CardPreview* card = nullptr;
    // Receives the time spent tracing, without scene preparation.
    double* traceMilliseconds = nullptr;
};

// The filtered preview's filter (session FilterPreviewOnHost) on a
// device: the same values bit for bit. `colour` (RGBA float, rows top-down)
// is filtered in place, its coverage kept; `guides` holds the session's
// PreviewGuidePixel per pixel (4 four-byte words: the normal and the
// distance), already sanitised.
struct PreviewFilterRequest {
    float* colour = nullptr;
    void const* guides = nullptr;
    unsigned width = 0, height = 0;
    int passes = 0;              // a-trous passes
    // False: a device that compiles its filter in the background (Metal) does
    // not wait for it, and the host filters. A hint: Vulkan always waits.
    bool wait = true;
};

// Texture streaming state of a device that streams textures (Vulkan; see
// src/device/gpu/texture_streaming.h). All zero otherwise.
struct TextureStreamingStats {
    bool active = false;          // the current scene streams
    uint64_t budgetBytes = 0;     // for streamed images
    uint64_t residentBytes = 0;   // their resident levels (estimate)
    uint64_t imageBytes = 0;      // device memory of every image (allocated)
    uint64_t deviceBytes = 0;     // device-local memory the process uses (0: unknown)
    uint32_t images = 0;          // streamed images
    uint32_t requested = 0;       // requested finer than their tail
    uint32_t pending = 0;         // planned finer than resident
    uint32_t belowRequested = 0;  // kept coarser than requested (budget)
    uint64_t uploads = 0;         // images (re)created by streaming
    uint64_t uploadedBytes = 0;
    uint64_t feedbackRounds = 0;
    uint64_t restarts = 0;        // accumulation restarts asked for
};

// A GPU device's bottom-level (primitive) acceleration structures over its
// scene builds so far: kept from the build before (the prototype's geometry
// did not change) and built.
struct AccelerationStats {
    uint64_t structuresKept = 0;
    uint64_t structuresBuilt = 0;
    // The top level built and kept (its instances unchanged: an edit of
    // lights only), the scene preparations and those that uploaded the
    // geometry, and the scene buffers uploaded (other than lighting),
    // uploaded for lighting (lights, domes and their tables), the
    // environment tables among those, and the buffers kept. Zero on devices
    // that do not count them. instanceMoves: scene changes that moved some
    // instances only, updated without a scene preparation.
    uint64_t topLevelBuilt = 0;
    uint64_t topLevelKept = 0;
    uint64_t scenePreparations = 0;
    uint64_t instanceMoves = 0;
    uint64_t geometryUploads = 0;
    uint64_t bufferUploads = 0;
    uint64_t lightingUploads = 0;
    uint64_t environmentTableUploads = 0;
    uint64_t buffersKept = 0;
};

class PRISM_INTERNAL_API RenderDevice {
public:
    virtual ~RenderDevice() = default;
    virtual DeviceInfo Info() const = 0;

    // Texture streaming. Progressive frontends ask at each pass boundary
    // after the first pass of an accumulation: true means the samples so far
    // used textures coarser than the device holds now, and the frontend
    // should start the accumulation again (its next pass is sample 0). A
    // device asks for a bounded number of restarts per accumulation, once
    // the residency its feedback asked for is in place.
    virtual bool AccumulationOutdated(SceneManager& scene) { (void)scene; return false; }
    // After a RenderPass: true (once) when the device stopped using its GPU
    // during that pass (a lost device, a timeout, a scene or shutter instant it
    // could not prepare) and renders on the CPU device from now on, or throws
    // in the next pass when it was asked for. The pass's output is incomplete
    // and the samples before it come from the GPU, so the frontend discards
    // them and starts the accumulation again at sample 0. A pass that fails on
    // a GPU still in use throws instead.
    virtual bool TakeAccumulationRestart() { return false; }
    // Renders a few passes of `request` (camera, size, seed and shading; no
    // outputs) that only collect texture feedback, loads what they ask for,
    // and returns once residency is stable; the next accumulation then keeps
    // it unchanged, so all of its samples see the same textures (offline
    // rendering). False when the device does not stream textures.
    virtual bool SettleTextures(SceneManager& scene, PassRequest const& request)
    {
        (void)scene; (void)request;
        return false;
    }
    virtual TextureStreamingStats TextureStreaming() const { return {}; }
    // Zero on devices without acceleration structures of their own.
    virtual AccelerationStats Acceleration() const { return {}; }
    // How the device planned the scene's materials (layout,
    // programs); not planned (all zero) on devices that do not plan.
    virtual prism::material::PlanCounts MaterialPlan() const { return {}; }

    // Inform the device that a scene was (re)built or edited before rendering it.
    // The scene must stay alive and unmodified while the device renders it.
    virtual void SceneChanged(SceneManager& scene) { (void)scene; }
    // Performs the per-scene setup that rendering would otherwise do on first
    // use (GPU kernel compilation, scene upload, light tables). Rendering
    // calls it implicitly; calling it first lets a host run that work on a
    // thread it can stop waiting for. Not concurrent with rendering calls;
    // SceneChanged may be called while it runs.
    virtual void Prepare(SceneManager& scene) { (void)scene; }
    // Prepare for the pictures of a camera at rest, of `width` x `height` pixels:
    // on a device that cannot hold every texture whole it also loads the levels
    // this view needs (texture_plan.h). They stay, whatever the camera does, until
    // the next call: a moving camera's previews read what is loaded. RenderImage
    // prepares its own view.
    virtual void PrepareView(SceneManager& scene, prism::CameraRayParameters const& camera, unsigned width,
                             unsigned height)
    {
        (void)camera; (void)width; (void)height;
        Prepare(scene);
    }
    // Whether the device holds what this view of the prepared scene needs, so
    // that PrepareView would load nothing. Never waits: false while the device
    // is in use.
    virtual bool ViewPrepared(SceneManager& scene, prism::CameraRayParameters const& camera, unsigned width,
                              unsigned height)
    {
        (void)scene; (void)camera; (void)width; (void)height;
        return true;
    }
    // Compiles what `scene`'s programs need ahead of its SceneChanged, while
    // another scene renders (any thread; `scene` is not edited meanwhile).
    // Optional: without it the next Prepare compiles.
    virtual void PrepareAhead(SceneManager& scene) { (void)scene; }
    // Frames will ask for the light AOVs (or denoise, which reads their
    // guides): a device may build what they need alongside the scene's
    // kernel, and Prepare includes it (or leaves it pending, below).
    // False when a scene prepared before lacks it: prepare it again. Any
    // thread; optional.
    virtual bool ExpectLightAovs() { return true; }
    // Whether what frames with the light AOVs need is still being built in
    // the background (ExpectLightAovs): such a frame would wait for it
    // inside its render call. A caller that must stay responsive (a viewport)
    // waits here first, where it can stop. Any thread; optional.
    virtual bool LightAovsPending() const { return false; }
    // Whether other shaders may stand in for a kernel that compiles in the background, until
    // it is ready. The last bits then depend on timing: off by default.
    // False when the scene must be prepared again. Any thread.
    virtual bool AllowInterimLayout(bool allow) { (void)allow; return true; }
    // Before the device is destroyed (a front end's teardown): ends running
    // preparation work early (shader compiles, uploads; a single driver call
    // already running finishes) and makes later preparation fail at once, so
    // that destroying the device does not wait for work nobody will use. Any
    // thread; the device renders nothing afterwards. Caches it writes are
    // complete files or none.
    virtual void CancelPreparation() {}

    // The device was chosen explicitly: a scene it cannot render (a kernel that
    // does not compile) is an error (a std::runtime_error from Prepare and the
    // rendering calls) rather than rendered by the CPU device. Before rendering.
    virtual void RequireDevice() {}
    // Why the device renders the scene it last prepared on the CPU device
    // (a GPU device whose shaders or buffers for it failed); empty when it
    // renders it itself. Does not wait for a render.
    virtual std::string CpuFallbackReason() const { return {}; }

    virtual std::vector<float> RenderImage(SceneManager& scene, ImageRequest const& request) = 0;
    virtual void RenderPass(SceneManager& scene, PassRequest const& request) = 0;
    // Whether RenderPreview takes PreviewRequest::card.
    virtual bool KeepsPreviews() const { return false; }
    // Gives back the memory of such previews that no picture uses, unless one was made within
    // `unused`: at rest, or after a failure. False: not all of it, ask again. A device does it by
    // itself for a scene that needs the room.
    virtual bool TrimPreviews(std::chrono::milliseconds unused) { (void)unused; return true; }
    // Returns false if stopped before every pixel was written.
    virtual bool RenderPreview(SceneManager& scene, PreviewRequest const& request) = 0;
    // Closest hit of a single ray (picking).
    virtual RTCRayHit Intersect(SceneManager& scene, prism::PathRay const& ray) = 0;

    // The denoiser for this device's images (docs/denoising.md); null with
    // the reason in *error when the build has none. The default is OIDN's CPU
    // device on host images (the CPU device's). The Vulkan device returns
    // vk_oidn's and the Metal device OIDN's Metal device when they can run
    // (host images are copied to the GPU), else this default.
    virtual std::shared_ptr<Denoiser> CreateDenoiser(std::string* error = nullptr);
    // Filters the filtered preview on the device (PreviewFilterRequest);
    // false when it has no such filter or it fails, and the host filters.
    virtual bool FilterPreview(PreviewFilterRequest const& request) { (void)request; return false; }

    // What a GPU device offers the material planner, filled when it
    // initialises; null for the CPU device.
    virtual prism::material::DeviceMaterialCaps const* MaterialCaps() const { return nullptr; }
};

// ImageRequest::denoised for a render's colour and light AOVs (width*height
// each), on the device's denoiser: the devices' RenderImage call it. Throws
// std::runtime_error when the device has no denoiser.
void DenoiseRenderedImage(RenderDevice& device, ImageRequest const& request,
                          std::vector<float> const& color, std::vector<LightAovPixel> const& aovs);

// Devices compiled into this build with a usable adapter and not disabled by
// `options`, CPU always last.
PRISM_INTERNAL_API std::vector<DeviceInfo> AvailableDevices(DeviceResources const& options);

// Diagnostics without a GPU device (PRISM_GPU_PROGRAM_REPORT): the scene's GPU programs and their sizes.
// False if this build has no Vulkan device.
// `varyingEmitters`: the renderer's note of varying emission (which raygen
// variants a device would predict); null: none.
PRISM_INTERNAL_API bool ReportGpuPrograms(SceneManager& scene, std::ostream& out,
                       prism::VaryingEmitterSignal const* varyingEmitters = nullptr);

// Creates the preferred device. If it is unavailable, falls back to the CPU
// device and explains why in *note (when non-null). `options` disable
// devices and set their initial texture budget (the renderer's).
// Auto takes no software Vulkan device (TakesSoftwareVulkan).
PRISM_INTERNAL_API std::unique_ptr<RenderDevice> CreateDevice(DevicePreference preference, DeviceResources const& options,
                                           std::string* note = nullptr);

// Whether `preference` may take a Vulkan driver that runs on the processor
// (VK_PHYSICAL_DEVICE_TYPE_CPU, e.g. lavapipe). It is no GPU: only a choice on
// purpose takes it, of the Vulkan device or, with the Vulkan loader's
// variables, of the driver.
PRISM_INTERNAL_API bool TakesSoftwareVulkan(DevicePreference preference);

// Why Vulkan's best device cannot render, empty if it can. `best`: the name of
// the best device with ray queries, empty without one; `software`: it runs on
// the processor; `withoutRayQueries`: the names of the devices passed over.
PRISM_INTERNAL_API std::string VulkanRefusal(std::string const& best, bool software, bool takesSoftware,
                                             std::string const& withoutRayQueries);

// Tells the texture service that a device of `preference` may render next,
// before its scene loads: the Vulkan and Metal devices read GPU texture
// copies, which cold preparations then write from the same decode
// (TextureService::RequestGpuCopies). Does nothing for the CPU device.
PRISM_INTERNAL_API void RequestTextureCopiesFor(DevicePreference preference);

// CreateDevice calls running in this process (a GPU device's creation can
// take seconds), for the hosts' statistics and the tests.
PRISM_INTERNAL_API uint64_t DeviceCreationsRunning();

} // namespace prism::device
