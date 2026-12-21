#pragma once

// What a front end hands the progressive render loop and what it gets back:
// its outputs, settings and view, the
// ProgressiveTarget its pixels go to, and the loop's statistics. The loop
// itself (ProgressiveEngine, progressive_engine.h) is internal to the core;
// the public prism::Session drives it with host films, and hdPrism through a
// hosted session (session_internal.h) with its render buffers.
//
// Internal: std and PrismRT types only (no USD).

#include "camera/camera_rays.h"
#include "core/internal_export.h"
#include "device/adaptive_sampling.h"
#include "device/denoiser.h"
#include "device/device.h"
#include "output/aov.h"
#include "refinement_tiles.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace prism::session {

using output::AovKind;

// Outputs of the path tracer: the colour, the light AOVs and the denoised
// colour (written by the denoiser, not by the passes).
inline bool TracedAov(AovKind kind)
{
    return kind == AovKind::Color || output::LightAov(kind) || kind == AovKind::Denoised;
}

// What a front end publishes with its pixels (the delegate's picking tables
// and camera); opaque to the loop, which compares and forwards it.
using Frame = std::shared_ptr<const void>;

// The order outputs are published in: the colour first, so a host that shows
// it does not wait for the other outputs (PRISM_HYDRA_COLOR_FIRST=0: the
// outputs' own order).
template <class KindOf>
std::vector<size_t> PublicationOrder(size_t count, KindOf kindOf)
{
    static const bool colorFirst = [] {
        const char *value = std::getenv("PRISM_HYDRA_COLOR_FIRST");
        return !(value && std::string_view(value) == "0");
    }();
    std::vector<size_t> order;
    order.reserve(count);
    for (size_t pass = colorFirst ? 0 : 1; pass < 2; ++pass)
        for (size_t index = 0; index < count; ++index)
            if (!colorFirst || (kindOf(index) == AovKind::Color) == (pass == 0)) order.push_back(index);
    return order;
}

// How the preview while the camera moves is shaded (ProgressiveSettings).
enum class PreviewMode { PathTraced, Direct, Approximate };

// The settings of one accumulation (the delegate's render settings).
struct ProgressiveSettings {
    int samples = 1;
    int seed = 0;
    // The radiance clamps (SampleShading).
    float sampleClamp = 0.0f;
    float directClamp = 0.0f;
    float indirectClamp = 0.0f;
    // Camera rays go through the pixel centre (PixelSampling::Center).
    bool pixelCenters = false;
    float adaptiveThreshold = 0.0f;
    int adaptiveMinSamples = 1;
    double timeLimitSeconds = 0.0;
    device::NeeSettings nee;
    // Escaped primary rays get zero colour and coverage (no visible dome).
    bool transparentEscapes = false;
    // Preview: sized to previewTargetMs (adaptivePreview) up to
    // previewMaxDimension (0: 96 on the CPU, 256 for the CPU preview that
    // covers a GPU's preparation; on GPU devices the full resolution with
    // adaptive previews, else 512), never below AdaptivePreviewDimension's
    // floor. Without previewEnabled the first pass is the full-resolution
    // one.
    bool previewEnabled = true;
    bool adaptivePreview = true;
    int previewTargetMs = 33;
    int previewMaxDimension = 0;
    // The preview's shading (prism:preview:mode). Direct: one sample per
    // pixel of direct light only (device::PreviewRequest::directOnly).
    // Approximate: deterministic and noise-free (PreviewRequest::approximate).
    // Both are sized to previewTargetMs between previewMinScale of the view's
    // long edge and the full view (previewMaxDimension, when set, caps them);
    // the CPU preview that covers a GPU's preparation is approximate in
    // approximate mode and path traced in direct mode.
    PreviewMode previewMode = PreviewMode::PathTraced;
    float previewMinScale = 0.5f;
    // Direct previews only: denoise with the albedo and normal guides (fast
    // quality, the device's denoiser).
    bool previewDenoise = false;
    // After a direct preview, the accumulation is shown once it has this
    // many samples (0: from its first pass), and the first pass whole rather
    // than tile by tile, for at most previewHoldMs of the full render
    // (negative: 500 ms with previewHoldSamples, else 0).
    int previewHoldSamples = 0;
    int previewHoldMs = -1;
    // CPU device: the hardware threads a pass leaves to the host and the
    // coordinator, and its workers' priority.
    int cpuReservedThreads = 2;
    CpuWorkerPriority cpuWorkerPriority = CpuWorkerPriority::Normal;
    // The pass, denoise and adaptive scratch stay between runs of the same
    // size (an interactive host's camera moves), and only what must start at
    // zero is cleared, in parallel. Images are the same either way.
    bool keepPassScratch = false;
    bool textureStreamingPrepass = false;
    // Denoising (docs/denoising.md): `denoise` shows the colour denoised (the
    // target's PresentDenoisedColor); a bound Denoised output denoises
    // whatever it says.
    bool denoise = false;
    int denoiseInterval = 16;
    device::DenoiseSettings denoiseSettings;
    // While a GPU device prepares, render on the CPU and hand over.
    bool gpuPreparationPreview = true;
    int gpuPreparationPreviewMaxMiB = 8192;
};

// The camera of one accumulation.
struct ProgressiveView {
    CameraRayParameters rays;
    float exposureScale = 1.0f;
    unsigned width = 0, height = 0;
};

// The tiles a pass finished since the last presentation (the delegate shows
// them before the pass ends).
struct PassTiles {
    std::span<const RefinementTile> tiles;  // all tiles of the pass
    std::span<const size_t> completed;      // positions in `tiles`
    unsigned width = 0, height = 0;
    int sample = 0;
    Color3 const *colors = nullptr;          // this pass's samples, top row first
    float const *coverage = nullptr;
    // Pixels this pass traced (adaptive sampling skips converged ones).
    std::function<bool(size_t pixel)> traced;
};

// Where a front end's outputs go. `output` indexes the outputs given to Run.
// Rows are top-first as the loop renders them unless a method says
// otherwise; the delegate flips them into its bottom-up buffers.
class ProgressiveTarget {
public:
    virtual ~ProgressiveTarget() = default;

    // Control, polled by the loop and the device.
    virtual bool StopRequested() const = 0;
    virtual bool PauseRequested() const = 0;
    // At the top of each full-resolution pass, before the stop and pause
    // checks (the session yields its scene lock here).
    virtual void PassBoundary() {}

    // The frame this accumulation publishes: the last published one when it
    // resumes, else a new one for the device.
    virtual Frame CurrentFrame(bool resumed, std::shared_ptr<device::RenderDevice> const &device) = 0;
    // A preview or pass published `frame`.
    virtual void FramePublished(Frame const &frame) = 0;
    // The refinement delay in milliseconds after a preview, and when the
    // quiet interval started (in: when the preview ended).
    virtual int RefinementDelay(std::chrono::steady_clock::time_point &start) = 0;
    // A new accumulation starts with its first full-resolution pass instead
    // of a coarse preview (and the refinement delay after it): the displayed
    // image stays valid until that pass replaces it.
    virtual bool SkipPreview() { return false; }
    // The output's kind is not supported (once per name).
    virtual void WarnUnsupported(size_t output) = 0;

    // Accumulation storage of an output. bufferY counts from the bottom.
    virtual void BeginFrame(size_t output, bool clearWorking) = 0;
    virtual void WriteFloat(size_t output, unsigned x, unsigned bufferY, const float *values, size_t count,
                            bool accumulate) = 0;
    virtual void WriteInt(size_t output, unsigned x, unsigned bufferY, const int *values, size_t count) = 0;
    virtual void KeepAccumulated(size_t output, unsigned x, unsigned bufferY) = 0;
    virtual void RecordWriteNanoseconds(size_t, uint64_t) {}
    virtual void Publish(size_t output, Frame const &frame) = 0;
    virtual void SetConverged(size_t output, bool converged) = 0;
    // Bytes of a full-resolution publication of the output (statistics).
    virtual uint64_t PublishedBytes(size_t output) const = 0;
    // A preview of previewWidth x previewHeight values, bottom row first.
    virtual void PublishPreviewFloat(size_t output, unsigned previewWidth, unsigned previewHeight,
                                     std::vector<float> const &values, size_t components, Frame const &frame,
                                     bool smooth) = 0;
    virtual void PublishPreviewInt(size_t output, unsigned previewWidth, unsigned previewHeight,
                                   std::vector<int> const &values, size_t components, Frame const &frame) = 0;
    // A finished denoise: RGBA, top row first.
    virtual void PublishDenoised(size_t output, std::vector<float> const &rgba, unsigned width, unsigned height,
                                 Frame const &frame) = 0;
    // With ProgressiveSettings::denoise: show the colour denoised (RGBA, top
    // row first).
    virtual void PresentDenoisedColor(std::vector<float> const &rgba, unsigned width, unsigned height,
                                      Frame const &frame) = 0;
    // A geometric or id AOV of a pixel-centre hit (values: the AOV's floats,
    // id: its integer).
    virtual void ResolvePrimary(AovKind kind, RayHit const &hit, float *values, int *id) const = 0;

    // Presentation while a pass runs (the delegate's refinement tiles): true
    // when some output shows the pass's tiles before it ends.
    virtual bool BeginPresentation(Frame const &, size_t /*tileCount*/) { return false; }
    // Packs the completed tiles and, unless none completed or a stop is
    // requested, publishes them: true when it did, with the time publishing
    // took in publicationMilliseconds.
    virtual bool PresentTiles(PassTiles const &, double & /*publicationMilliseconds*/) { return false; }
    virtual void EndPresentation() {}
    // When Run returns: drop presentation state.
    virtual void ClearPresentation() {}
};

// One output of the front end: its kind, and whether it has storage (the
// delegate's bindings to buffers of other renderers have none).
struct ProgressiveOutput {
    AovKind kind = AovKind::Unknown;
    bool bound = true;
};

// The last published preview, as adaptive preview sizes the next one.
struct PreviewMeasurement {
    bool valid = false;
    bool gpu = false;              // the device that rendered it
    double traceMilliseconds = 0.0;
    double publicationMilliseconds = 0.0;
    unsigned width = 0, height = 0;
};

// The long edge of the next preview. Publication copies the preview to the
// full-size buffers, so its cost does not shrink with the preview: it is
// taken off the budget and only the tracing is scaled (a camera preview over
// a large viewport would otherwise shrink at every move down to the minimum).
// A measurement from the other kind of device (the CPU preview that covers a
// GPU's preparation) says nothing about this one. The result is never
// below a floor (for a GPU, a quarter of the view's long edge
// `viewDimension`, up to 480 pixels; for the CPU, 48) nor above
// `maxDimension`.
PRISM_INTERNAL_API int AdaptivePreviewDimension(PreviewMeasurement const &last, int targetMilliseconds,
                                                int maxDimension, int viewDimension, bool gpu);
// The same for a direct-light or approximate preview: between
// `floorDimension` (the view's long edge times previewMinScale) and
// `maxDimension` (the view's), starting on a GPU at the full size up to
// kFirstGpuDirectPreview (one dispatch of unmeasured cost) and on the CPU at
// the floor.
constexpr int kFirstGpuDirectPreview = 1024;
PRISM_INTERNAL_API int AdaptiveDirectPreviewDimension(PreviewMeasurement const &last, int targetMilliseconds,
                                                      int maxDimension, int floorDimension, bool gpu);
// The approximate preview's guides of one pixel: the light that reached the
// guide vertex directly (device::ApproximatePixel), that vertex (the primary
// hit, or past mirrors and glass the first vertex whose material is not
// purely sharp): its distance along the path, shading normal (zero: none)
// and placement (~0u: none), and the primary hit's position (the plane test)
// and, for a guide vertex past it, its normal, distance and placement (the
// second stop).
struct ApproximateGuidePixel {
    float direct[3] = {0.0f, 0.0f, 0.0f};
    float distance = 0.0f;
    float normal[3] = {0.0f, 0.0f, 0.0f};
    uint32_t instance = ~0u;
    float position[3] = {0.0f, 0.0f, 0.0f};
    float primaryNormal[3] = {0.0f, 0.0f, 0.0f};
    float primaryDistance = 0.0f;
    uint32_t primaryInstance = ~0u;
};
// A pixel's guide as the filter reads it: unit normals (zero: none, then
// `none` is 1) and inverse distances, ready for the per-tap weights.
struct ApproximateFilterGuide {
    float normal[3] = {0.0f, 0.0f, 0.0f};
    float distance = 0.0f;
    float inverseDistance = 0.0f;
    uint32_t instance = ~0u;
    uint32_t none = 1;
    float position[3] = {0.0f, 0.0f, 0.0f};
    float primaryNormal[3] = {0.0f, 0.0f, 0.0f};
    float primaryInverseDistance = 0.0f;
    uint32_t primaryInstance = ~0u;
    uint32_t primaryNone = 1;
};
struct ApproximateFilterScratch {
    std::vector<float> direct, indirect, work;
    std::vector<ApproximateFilterGuide> guides;
};
// A-trous passes of the approximate preview's light: the whole radiance, or
// the direct and indirect light apart.
constexpr int kApproximatePasses = 5;
constexpr int kApproximateDirectPasses = 3;
constexpr int kApproximateIndirectPasses = 5;
// The widest a-trous footprint, in view pixels (its radius: twice the last
// step, over the preview's scale): a preview far below the view's size takes
// fewer passes, so that the filter does not reach across what the view shows
// as separate detail.
constexpr float kApproximateFootprint = 48.0f;
// PRISM_TMP: the filter's parts, switchable for comparisons (RenderPreview
// reads them from PRISM_TMP_PREVIEW_*).
struct ApproximateFilterOptions {
    bool split = false;          // direct and indirect apart (else the whole radiance)
    int passes = kApproximatePasses; // the whole radiance's
    int directPasses = kApproximateDirectPasses;
    int indirectPasses = kApproximateIndirectPasses;
    bool indirectStops = false;  // luminance stops on the indirect light
    // The guides are guide vertices past mirrors and glass: their path
    // length and normal, with the primary hit's normal and plane as a second
    // stop. Else the guides are the primary hits.
    bool vertexGuides = false;
    float scale = 1.0f;          // the preview's size over the view's (kApproximateFootprint)
    bool footprintCap = false;   // PRISM_TMP: limit the passes by kApproximateFootprint (CAP)
    bool firefly = true;         // PRISM_TMP: the firefly clamp before the variance (FIREFLY)
    // PRISM_TMP: the distance from p's tangent plane (PLANE=1) instead of the
    // difference of the primary hits' distances; and different placements
    // never mix (PLACEMENT=1).
    bool plane = false;
    bool placement = false;
};
// The approximate preview's filter: edge-aware a-trous wavelet filters (5x5
// B3 kernel at growing steps, kApproximateFootprint) over one sample per
// pixel, in place on `colour` (RGBA, the coverage kept): the whole radiance,
// or the direct light (from the guides) and the rest apart. The weights come
// from the guides (placement, normal, the distance from the centre's tangent
// plane) and from the luminance difference against the local noise, so
// silhouettes, creases and shadow boundaries stay sharp.
PRISM_INTERNAL_API void FilterApproximatePreview(float *colour, ApproximateGuidePixel const *guides,
                                                 unsigned width, unsigned height,
                                                 ApproximateFilterScratch &scratch,
                                                 ApproximateFilterOptions const &options = {});


// Statistics under the engine's mutex (the delegate reports them).
struct ProgressiveStats {
    uint64_t previewPublishes = 0;
    uint64_t refinementPublishes = 0;
    // Accumulations whose refinement waited for the refinement delay.
    uint64_t refinementDelays = 0;
    double previewMilliseconds = 0.0;
    // Tracing plus publication of the last preview: what adaptive preview
    // sizes against.
    double previewCostMilliseconds = 0.0;
    double previewRayWorkMilliseconds = 0.0;
    double previewPublicationMilliseconds = 0.0;
    uint64_t previewPublishedBytes = 0;
    uint64_t previewTracedPixels = 0;
    uint64_t previewBoundAovCount = 0;
    unsigned previewWidth = 0, previewHeight = 0;
    // The last preview's mode (PreviewMode: 0 path traced, 1 direct, 2
    // approximate); it was direct light only (PreviewMode::Direct), and
    // denoised (previewDenoise) taking previewDenoiseMilliseconds.
    int previewMode = 0;
    bool previewDirect = false;
    bool previewDenoised = false;
    double previewDenoiseMilliseconds = 0.0;
    // Direct previews whose cost exceeded previewTargetMs.
    uint64_t previewOverTarget = 0;
    // Passes after a direct preview that were not shown (previewHoldSamples)
    // and tile presentations held back while the first pass ran.
    uint64_t previewHeldPasses = 0;
    uint64_t firstPassPrimaryScratchBytes = 0;
    uint64_t colorPassScratchBytes = 0;
    // The pass storage held between runs (keepPassScratch): colours, coverage,
    // light AOVs and RNG states; 0 when none is kept.
    uint64_t passScratchBytes = 0;
    uint64_t colorRngStorageBytes = 0;
    double lastPassTraceMilliseconds = 0;
    double lastPassCommitMilliseconds = 0;
    double lastPassRayWorkerMilliseconds = 0;
    double lastPassAovWorkerMilliseconds = 0;
    double lastPassWaitMilliseconds = 0;
    double lastPassPayloadMilliseconds = 0;
    double lastPassPublicationMilliseconds = 0;
    double devicePreparationSeconds = 0.0;
    bool devicePreparing = false;
    std::string denoiserName;
    // Render progress timing of the current accumulation:
    // - elapsedSeconds: time spent rendering it since it (re)started (the
    //   preview and the passes; scene loading and device preparation
    //   excluded);
    // - samplesPerSecond: pixel-samples per second over the last few passes
    //   (0 before the first);
    // - estimatedSecondsRemaining: the remaining pixel-samples ((target -
    //   completed) passes over the pixels adaptive sampling still traces) at
    //   that rate, at most the time limit's remainder; -1 while unknown
    //   (preparing, or before two passes), 0 once the accumulation is done.
    double elapsedSeconds = 0.0;
    double samplesPerSecond = 0.0;
    double estimatedSecondsRemaining = -1.0;
};

} // namespace prism::session
