#include "gpu_device.h"
#include "kernel_features.h"
#include "device/card_picture.h"
#include "device/caustic_scene.h"
#include "integrator/caustic.h"
#include "integrator/sample_types.h"
#include "device/motion_time.h"
#include "device/pixel_center_hit.h"
#include "core/frame_timeline.h"
#include "motion/motion.h"
#include "renderer/logger.h"
#include "shader_failure.h"

#include "scene/scene_manager.h"
#include "color/color_management.h"
#include "prism/types.h"

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <format>
#include <iostream>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

namespace prism::device::gpu {

// The pixel-center hit `index` of `count` stored by the kernel
// (gpu_store_primary_hit: three planes of `count` float4), in the RayHit
// fields that geometric outputs read.
static RayHit PrimaryHit(float const* hits, size_t index, size_t count)
{
    float h[12];
    for (size_t plane = 0; plane < 3; ++plane)
        std::memcpy(h + 4 * plane, hits + 4 * (plane * count + index), 4 * sizeof(float));
    RTCRayHit miss{};
    miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
    RayHit hit(miss);
    if (h[3] != 0.0f) {
        hit.geomid = int(std::bit_cast<uint32_t>(h[10]));
        hit.primid = int(std::bit_cast<uint32_t>(h[11]));
        hit.p = Float3(h[0], h[1], h[2]);
        hit.n = Float3(h[4], h[5], h[6]);
        hit.u = h[8];
        hit.v = h[9];
    }
    return hit;
}

// The calling thread's logger shows "gpu" debug output (PRISM_GPU_VERBOSE).
bool GpuVerbose()
{
    return prism::logging::Debug("gpu");
}

// The GPU time one image dispatch aims at. PRISM_GPU_BATCH_TARGET_MS=<ms>
// moves it (longer dispatches risk the display driver's watchdog; for
// measurements).
static double BatchTargetSeconds()
{
    const char* value = std::getenv("PRISM_GPU_BATCH_TARGET_MS");
    const double ms = value && *value ? std::atof(value) : 0.0;
    return ms > 0.0 ? std::min(ms, 10000.0) / 1000.0 : 0.03;
}

static double SecondsSince(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

GpuFrame GpuRenderDevice::BaseFrame(prism::CameraRayParameters const& camera, unsigned width,
                                    unsigned height) const
{
    GpuSceneData const& data = Data();
    GpuFrame frame{};
    for (int r = 0; r < 4; ++r) {
        frame.inverseProjection[r] = {float(camera.inverseProjection[r][0]), float(camera.inverseProjection[r][1]),
                                      float(camera.inverseProjection[r][2]), float(camera.inverseProjection[r][3])};
        frame.cameraToWorld[r] = {float(camera.cameraToWorld[r][0]), float(camera.cameraToWorld[r][1]),
                                  float(camera.cameraToWorld[r][2]), float(camera.cameraToWorld[r][3])};
    }
    frame.camera = {camera.nearClip, camera.farClip, float(camera.apertureRadius), float(camera.focusDistance)};
    frame.size = {width, height, 0, 0};
    uint32_t flags = 0;
    if (camera.orthographic) flags |= kFrameOrthographic;
    if (data.environmentMis) flags |= kFrameEnvironmentMis;
    if (data.filteredTextures) flags |= kFrameFiltered;
    if (data.referenceTextures) flags |= kFrameReferenceTextures;
    if (data.hasCutouts) flags |= kFrameCutouts;
    if (data.lightLinking) flags |= kFrameLightLinking;
    if (data.lightLobes) flags |= kFrameLightLobes;
    if (data.mnee) flags |= kFrameMnee;
    if (data.transparentBackground) flags |= kFrameTransparentBackground;
    frame.settings = {uint32_t(std::max(0, data.maxDepth)), uint32_t(std::max(0, data.rouletteDepth)), flags, 0};
    frame.counts = {MdlTextureCount(), 0, 0, 0};
    frame.lights = {uint32_t(data.lights.size()), data.analyticLights, uint32_t(data.environments.size()), 0};
    const auto& luminance = data.luminanceWeights;
    frame.color = {luminance[0], luminance[1], luminance[2], data.metersPerUnit};
    if (data.mneeBoxes) frame.mnee = {data.mneeBoxOffset, data.mneeBoxCount, 1u, 0u};
    // Debug views of the primary hit (debugView in shaders/gpu/kernel.hlsl).
    if (const char* debug = std::getenv("PRISM_GPU_DEBUG")) frame.counts.y = uint32_t(std::atoi(debug));
    return frame;
}

bool GpuRenderDevice::CausticFrame(prism::CameraRayParameters const& camera, bool pixelCenters, bool lightAovs) const
{
    GpuSceneData const& data = Data();
    return data.causticPass && data.causticAliasCount > 0 && data.environmentMis && !camera.orthographic &&
           !camera.motion.active && !pixelCenters && !lightAovs;
}

void GpuRenderDevice::CausticSettings(GpuFrame& frame, uint32_t paths) const
{
    frame.clamps.z = Data().causticMass;
    frame.clamps.w = asfloat(paths);
    const unsigned debug = CausticDebugMode();
    if (debug == kCausticDebugPathTracer) frame.settings.z |= kFrameCausticPathTracer;
    if (debug == kCausticDebugLightTracer) frame.settings.z |= kFrameCausticLightTracer;
}

bool GpuRenderDevice::ClearCausticFilm(uint32_t pixels, std::string* error)
{
    // The film: six words (a 64-bit sum per channel) per pixel after the
    // random states, allocated with them (RenderBuffer does not keep the
    // contents of a buffer it grows).
    const size_t base = size_t(pixels) * 4, bytes = size_t(pixels) * 24;
    auto* view = static_cast<uint8_t*>(RenderBuffer(kSlotRng, base + bytes));
    std::memset(view + base, 0, bytes);
    return UploadRenderBuffer(kSlotRng, {{base, bytes}}, error);
}

bool GpuRenderDevice::TraceCausticRound(GpuFrame const& frame, uint32_t sample, uint32_t paths, uint32_t seed,
                                        uint32_t pixels, PartSizes& sizes, std::vector<float>* color,
                                        double* gpuSeconds, std::string* error)
{
    if (color && !ClearCausticFilm(pixels, error)) return false;
    GpuSceneData const& data = Data();
    GpuFrame f = frame;
    f.work = {paths, 0, kModeCaustic, 0};
    f.counts.z = sample;
    f.settings.w = seed;
    f.settings.z &= ~(kFrameSeedRng | kFramePrimaryHits | kFrameLightAovs | kFrameGuidesOnly);
    CausticSettings(f, paths);
    f.motion.y = asfloat(data.causticAliasOffset);
    f.motion.z = asfloat(data.causticAliasCount);
    f.motion.w = asfloat(pixels);
    // Each light path starts at random: any run of them is a part.
    sizes.Begin(paths, 1);
    for (uint32_t first = 0; first < paths; first += f.work.x) {
        if (StopsDispatch()) return false;
        const size_t blocks = sizes.Next((size_t(paths - first) + PartSizes::kBlock - 1) / PartSizes::kBlock);
        f.work.x = uint32_t(std::min<size_t>(paths - first, blocks * PartSizes::kBlock));
        f.work.y = first;
        if (first + f.work.x < paths) KeepFeedback();
        if (!DispatchPart(f, f.work.x, sizes, gpuSeconds, error)) return false;
    }
    sizes.End();
    if (!color) {
        // The resolve: one thread per listed pixel, the same float additions
        // as the host's below (kModeCausticResolve, gpu_caustic_resolve).
        f.work = {paths, 0, kModeCausticResolve, 0};
        return Dispatch(f, paths, gpuSeconds, error);
    }
    const size_t base = size_t(pixels) * 4, bytes = size_t(pixels) * 24;
    if (!DownloadRenderBuffer(kSlotRng, {{base, bytes}}, error)) return false;
    auto const* words = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(RenderBuffer(kSlotRng, base + bytes)) + base);
    color->resize(size_t(pixels) * 3);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, size_t(pixels) * 3, 4096), [&](tbb::blocked_range<size_t> const& range) {
        for (size_t i = range.begin(); i != range.end(); ++i)
            (*color)[i] = float((double(words[2 * i + 1]) * 4294967296.0 + double(words[2 * i])) / 16777216.0);
    });
    return true;
}

bool GpuRenderDevice::ApplyMotion(SceneManager& scene, prism::CameraRayParameters const& camera, int sample,
                                  unsigned seed, GpuFrame& frame, std::string* error)
{
    prism::CameraMotion const& motion = camera.motion;
    if (!motion.active) return SetInstant(scene, nullptr, 0.0, error);
    const double time =
        prism::motion::TimeAt(motion.shutter, double(PassShutterFraction(unsigned(std::max(0, sample)), seed)));
    if (motion.cameraToWorld.size() > 1) {
        const prism::Matrix4d toWorld = prism::motion::TransformAt(motion.cameraToWorld, time);
        for (int r = 0; r < 4; ++r)
            frame.cameraToWorld[r] = {float(toWorld[size_t(r)][0]), float(toWorld[size_t(r)][1]),
                                      float(toWorld[size_t(r)][2]), float(toWorld[size_t(r)][3])};
    }
    frame.motion = {float(time / motion.timeCodesPerSecond), 0.0f, 0.0f, 0.0f};
    std::shared_ptr<const prism::motion::Layer> layer = scene.hasMotion() ? scene.motionLayer(motion.shutter) : nullptr;
    return SetInstant(scene, layer, time, error);
}

namespace {
// Light AOVs (kFrameLightAovs, accessors.hlsl): four float4 per slot, the
// denoising normal in the w of the first three; with kFrameGuidesOnly two
// planes of one float4 per slot, the albedo and the normal's x, then the
// normal's y and z.
constexpr size_t kAovEntries = 4;
constexpr size_t kGuideEntries = 2;

LightAovPixel ReadLightAovs(float const* entries, float scale)
{
    auto read = [&](size_t k) {
        return Color3(entries[4 * k] * scale, entries[4 * k + 1] * scale, entries[4 * k + 2] * scale);
    };
    return {read(0), read(1), read(2), read(3),
            Float3(entries[3] * scale, entries[7] * scale, entries[11] * scale)};
}

// The guides-only layout (a slot's entry in each plane): the albedo and
// normal; the other AOVs are zero.
LightAovPixel ReadGuides(float const* first, float const* second, float scale)
{
    LightAovPixel pixel;
    pixel.albedo = Color3(first[0] * scale, first[1] * scale, first[2] * scale);
    pixel.diffuse = pixel.specular = pixel.emission = Color3(0.0f, 0.0f, 0.0f);
    pixel.normal = Float3(first[3] * scale, second[0] * scale, second[1] * scale);
    return pixel;
}

// What a failed submission most likely means, for the error message.
std::string FailureHint(std::string const& error)
{
    if (error.find("device lost") != std::string::npos)
        return " The GPU ran out of memory, stopped responding or its driver reset it (on Windows a TDR: look "
               "for nvlddmkm or Display events in Event Viewer > Windows Logs > System). A large scene or its "
               "textures, another GPU-heavy program, an overclock or a driver problem can cause this; lower "
               "the texture budget (--gpu-texture-budget-mib), try again with the GPU otherwise idle, or "
               "render with --device cpu.";
    if (error.find("did not finish a submission") != std::string::npos)
        return " The GPU may be hung (a kernel that never ends, or a driver that does not reset the GPU). "
               "Raise PRISM_GPU_TIMEOUT_SECONDS for very long passes, or render with --device cpu.";
    if (error.find("out of device memory") != std::string::npos)
        return " The GPU ran out of memory: close other GPU programs, lower the resolution or "
               "PRISM_GPU_TEXTURE_BUDGET_MIB, or render with --device cpu.";
    return " Rerun with PRISM_GPU_VERBOSE=1 for details, or render with --device cpu.";
}

} // namespace

// A failed render as an exception: the error codes clients can act on
// (prism::ErrorCode::DeviceLost, OutOfMemory) when the device reported one.
void ThrowRenderFailure(std::string const& message, std::string const& error)
{
    if (error.find("device lost") != std::string::npos) throw prism::Error(prism::ErrorCode::DeviceLost, message);
    if (error.find("out of device memory") != std::string::npos)
        throw prism::Error(prism::ErrorCode::OutOfMemory, message);
    throw std::runtime_error(message);
}

void GpuRenderDevice::FailPass(PassRequest const& request, std::string const& message) const
{
    if (Unusable())
        std::cerr << message << '\n';
    else if (!request.abandoned || !request.abandoned())
        ThrowRenderFailure(message + "." + FailureHint(message), message);
}

bool GpuRenderDevice::ClearRenderBuffer(int slot, size_t bytes, std::string* error)
{
    (void)error;
    std::memset(RenderBuffer(slot, bytes), 0, bytes);
    return true;
}

void GpuRenderDevice::RequireImageBuffers(unsigned width, unsigned height, std::vector<BufferNeed> const& needs) const
{
    const std::string error = BufferLimitError(width, height, needs, EffectiveBufferLimit(MaxBufferBytes()));
    if (!error.empty()) throw std::runtime_error(std::string(LogPrefix()) + error);
}

std::vector<float> GpuRenderDevice::RenderImage(SceneManager& scene, ImageRequest const& request)
{
    std::lock_guard lock(m_renderMutex);
    const StopRequest stopRequest(*this, [&] {
        return request.cancel && request.cancel->load(std::memory_order_relaxed);
    });
    std::vector<float> pixels(size_t(request.width) * request.height * 3, 0.0f);
    if (request.meanSamples) *request.meanSamples = request.samples;
    std::string error;
    // Denoising needs the albedo and normal guides of the light AOVs.
    const bool lightAovs = request.lightAovs != nullptr || request.denoised != nullptr;
    if (lightAovs) ExpectLightAovs();
    // A failed render throws: returning the zeroed image would save a black
    // picture and report success.
    if (!PrepareScene(scene, &error))
        ThrowRenderFailure(std::string(LogPrefix()) + "cannot prepare the scene for the GPU: " + error, error);
    if (lightAovs && !PrepareLightAovs(&error))
        ThrowRenderFailure(std::string(LogPrefix()) + "cannot build the light AOV kernel: " + error, error);
    // Denoising alone needs only the guides (GuidesOnlyAovs).
    const bool guidesOnly = lightAovs && request.lightAovs == nullptr && GuidesOnlyAovs();
    const size_t aovEntries = guidesOnly ? kGuideEntries : kAovEntries;
    m_accumulationGuidesOnly = guidesOnly;
    // Test hook: fail the dispatch of this sample index.
    const char* failAt = std::getenv("PRISM_GPU_FAIL_DISPATCH_AT");
    const int failSample = failAt && *failAt ? std::atoi(failAt) : -1;
    const AdaptiveSettings& adaptive = request.adaptive;
    const uint32_t count = request.width * request.height;
    const bool through = Data().transparentBackground;
    // Colour sums (two float4 per pixel), then the light AOV sums and what
    // gets through to a transparent background.
    const size_t throughFirst = size_t(count) * (32 + (lightAovs ? 16 * aovEntries : 0));
    const size_t accumulationBytes = throughFirst + (through ? 16 * size_t(count) : 0);
    RequireImageBuffers(request.width, request.height,
                        {{"accumulation", accumulationBytes}, {"random state", uint64_t(count) * 4},
                         {"pixel list", uint64_t(count) * 4}});
    // The host reaches the RNG states and the accumulation only through
    // explicit copies (RenderBuffer): a failed one fails the render.
    auto sync = [&](bool done, const char* what) {
        if (!done)
            ThrowRenderFailure(std::string(LogPrefix()) + std::format(
                "cannot {} the accumulation ({}x{}): {}.{}", what, request.width, request.height, error,
                FailureHint(error)), error);
    };
    // The caustic pass's film follows the random states (TraceCausticRound).
    const bool caustic = CausticFrame(request.camera, request.pixelCenters, request.lightAovs != nullptr);
    RenderBuffer(kSlotRng, size_t(count) * (caustic ? 28 : 4));
    bool causticListChanged = true;
    sync(ClearRenderBuffer(kSlotAccumulation, accumulationBytes, &error), "clear");
    std::vector<uint32_t> list(count);
    for (uint32_t p = 0; p < count; ++p) list[p] = p;
    std::vector<int> samples(count, 0);
    ActivePixels active;
    active.Reset(request.width, request.height);
    GpuFrame frame = BaseFrame(request.camera, request.width, request.height);
    frame.shading = {request.sampleClamp, 1.0f, request.nee.probabilityMin, float(request.nee.fromDepth)};
    frame.clamps = {request.directClamp, request.indirectClamp, 0.0f, 0.0f};
    if (request.nee.spatialLights) frame.settings.z |= kFrameSpatialLights;
    if (request.nee.allLights) frame.settings.z |= kFrameAllLights;
    if (GpuMediumGuiding(request.nee.mediumGuiding)) frame.settings.z |= kFrameMediumGuiding;
    if (request.nee.separateDome) frame.settings.z |= kFrameSeparateDome;
    if (request.nee.domeFolding) frame.settings.z |= kFrameDomeFolding;
    if (request.nee.rouletteMode == 1) frame.settings.z |= kFrameRouletteUnclamped;
    if (request.nee.sobolGroups > 4) frame.lights.w = uint32_t(request.nee.sobolGroups);
    if (request.pixelCenters) frame.settings.z |= kFramePixelCenters;
    if (request.pixelFilter == prism::PixelFilter::BlackmanHarris) frame.settings.z |= kFrameBlackmanHarris;
    if (request.transparentEscapes) frame.settings.z |= kFrameTransparentEscapes;
    frame.settings.w = request.seed;
    frame.counts.w = request.contributions & 7u;
    // Motion blur: each sample index is one pass at its instant
    // (ApplyMotion), so pixels never take several samples per dispatch.
    const bool blurs = request.camera.motion.active;
    if (!ApplyMotion(scene, request.camera, 0, request.seed, frame, &error))
        ThrowRenderFailure(std::string(LogPrefix()) + "cannot place the scene at its shutter time: " + error, error);
    // Streamed textures settle first, so every sample sees the same levels.
    if (StreamsTextures()) {
        if (!SettleWithFrame(scene, frame, kModeImage, count, &error))
            ThrowRenderFailure(std::string(LogPrefix()) + "cannot settle the streamed textures: " + error + "." +
                                   FailureHint(error), error);
        sync(ClearRenderBuffer(kSlotAccumulation, accumulationBytes, &error), "clear");
    }
    if (lightAovs) frame.settings.z |= kFrameLightAovs;
    if (guidesOnly) frame.settings.z |= kFrameGuidesOnly;
    BeginCostProfile(count); // after settling: the samples' cost only
    BeginWork(kModeImage, 0);
    double gpuSeconds = 0.0;
    // The time limit counts from here: scene preparation and texture
    // settling are excluded, as on the CPU device.
    const auto start = std::chrono::steady_clock::now();
    if (request.timeLimitReached) *request.timeLimitReached = false;
    ImageProgress* const progress = request.progress;
    if (progress) {
        progress->target.store(std::max(1, request.samples), std::memory_order_relaxed);
        progress->started.store(true, std::memory_order_relaxed);
        progress->samples.store(0.0, std::memory_order_relaxed);
        progress->activeFraction.store(1.0, std::memory_order_relaxed);
    }
    // Pixels left active by adaptive sampling get several samples in
    // parallel, so the dispatch still fills the GPU.
    constexpr int maxReplicas = 16;
    // Sample batches: one dispatch traces up to `batchMax` consecutive samples
    // of every pixel (kernel.hlsl; the same sums as one dispatch per sample),
    // sized from the last dispatch so that one stays near kBatchTargetSeconds.
    // PRISM_GPU_SAMPLE_BATCH=1 traces one sample per dispatch; =<n> caps it.
    const int batchMax = [&] {
        const char* value = std::getenv("PRISM_GPU_SAMPLE_BATCH");
        if (!SampleBatches()) return 1;
        return value && *value ? std::clamp(std::atoi(value), 1, 64) : 16;
    }();
    const double kBatchTargetSeconds = BatchTargetSeconds();
    double secondsPerSample = 0.0; // of the last dispatch (0: none yet)
    PartSizes parts = NewParts(scene, frame, kModeImage), causticParts = NewParts(scene, frame, kModeCaustic, 1);
    bool listChanged = true;
    for (int sample = 0; sample < request.samples && !list.empty();) {
        // Cancelled (ImageRequest::cancel): stop at this sample boundary.
        if (request.cancel && request.cancel->load(std::memory_order_relaxed)) return {};
        if (request.timeLimitSeconds > 0.0 && sample > 0 &&
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >=
                request.timeLimitSeconds) {
            if (request.timeLimitReached) *request.timeLimitReached = true;
            break;
        }
        int replicas = 1;
        // The caustic pass traces one round of light paths per sample index:
        // one sample per dispatch.
        if (adaptive.Enabled() && list.size() < count && !blurs && !caustic) {
            int stop = sample + 1;
            while (stop < request.samples && !adaptive.CheckAfter(stop)) ++stop;
            replicas = std::clamp(int(count / list.size()), 1, std::min(maxReplicas, stop - sample));
        }
        // A batch ends at the next adaptive check, the last sample and the
        // time the target allows (the first dispatch traces one sample).
        int batch = 1;
        if (replicas == 1 && !blurs && !caustic && batchMax > 1 && secondsPerSample > 0.0) {
            const int byTime = int(std::clamp(kBatchTargetSeconds / secondsPerSample, 1.0, double(batchMax)));
            while (batch < byTime && sample + batch < request.samples && sample + batch != failSample &&
                   !(adaptive.Enabled() && adaptive.CheckAfter(sample + batch)))
                ++batch;
        }
        const uint32_t threads = uint32_t(list.size()) * uint32_t(replicas);
        const size_t outputBytes = size_t(threads) * (32 + (lightAovs ? 16 * aovEntries : 0) + (through ? 16 : 0));
        // The list changes only at adaptive checks; the buffer keeps it
        // between dispatches (it only shrinks, so it is never reallocated).
        if (listChanged) {
            std::memcpy(RenderBuffer(kSlotPixels, list.size() * 4), list.data(), list.size() * 4);
            listChanged = false;
        }
        if (replicas > 1) RenderBuffer(kSlotOutput, outputBytes);
        GpuFrame f = frame;
        f.work = {threads, replicas > 1 ? uint32_t(list.size()) : 0u, kModeImage, uint32_t(batch > 1 ? batch : 0)};
        if (replicas == 1 && PersistentThreads()) f.work.w |= 0x80000000u;
        f.counts.z = uint32_t(sample);
        if (sample == 0) f.settings.z |= kFrameSeedRng;
        if (caustic) CausticSettings(f, uint32_t(list.size()));
        if (blurs && sample > 0 && !ApplyMotion(scene, request.camera, sample, request.seed, f, &error))
            ThrowRenderFailure(std::string(LogPrefix()) + "cannot place the scene at its shutter time: " + error,
                               error);
        // Replicas are added on the host: the sums of the listed pixels (the
        // list is ascending), the colour's, then the light AOVs' (each plane).
        std::vector<ByteRange> listed;
        if (replicas > 1) {
            const size_t lo = list.front(), span = size_t(list.back()) - lo + 1;
            listed.push_back({32 * lo, 32 * span});
            if (lightAovs && guidesOnly)
                for (size_t plane = 0; plane < kGuideEntries; ++plane)
                    listed.push_back({32 * size_t(count) + 16 * size_t(count) * plane + 16 * lo, 16 * span});
            else if (lightAovs)
                listed.push_back({32 * size_t(count) + 16 * kAovEntries * lo, 16 * kAovEntries * span});
            if (through) listed.push_back({throughFirst + 16 * lo, 16 * span});
            sync(DownloadRenderBuffer(kSlotAccumulation, listed, &error), "read back");
        }
        // Adds the replicas of the `size` pixels of one part of the dispatch.
        auto addReplicas = [&](uint32_t const* part, size_t size) {
            const size_t partThreads = size * size_t(replicas);
            auto const* out = static_cast<const float*>(RenderBuffer(kSlotOutput, outputBytes));
            auto* sums = static_cast<float*>(RenderBuffer(kSlotAccumulation, accumulationBytes));
            // Thread t = r * size + i is replica r of list entry i. Each
            // pixel is in the list once, so the entries reduce in parallel;
            // a pixel's replicas still add in order r = 0, 1, ... as in a
            // serial loop over t, keeping the sums bit-identical.
            tbb::parallel_for(tbb::blocked_range<size_t>(0, size, 1024), [&](tbb::blocked_range<size_t> const& range) {
                for (size_t i = range.begin(); i != range.end(); ++i) {
                    const size_t p = part[i];
                    for (size_t t = i; t < partThreads; t += size) {
                        for (int c = 0; c < 3; ++c) {
                            sums[8 * p + c] += out[8 * t + c];
                            sums[8 * p + 4 + c] += out[8 * t + 4 + c];
                        }
                        sums[8 * p + 3] += out[8 * t + 3];  // coverage
                        sums[8 * p + 7] += out[8 * t + 7];  // of the even samples (shadow catchers)
                        // The light AOVs follow the 2 * partThreads colour entries.
                        if (lightAovs)
                            for (size_t k = 0; k < 4 * aovEntries; ++k) {
                                // Guides: entry k / 4 of the slot in plane k / 4.
                                const size_t to = guidesOnly ? (k / 4) * 4 * size_t(count) + 4 * p + k % 4
                                                             : 4 * kAovEntries * p + k;
                                const size_t from = guidesOnly ? (k / 4) * 4 * partThreads + 4 * t + k % 4
                                                               : 4 * kAovEntries * t + k;
                                sums[8 * size_t(count) + to] += out[8 * partThreads + from];
                            }
                        if (through) {
                            const size_t entries = 2 + (lightAovs ? aovEntries : 0);
                            for (size_t c = 0; c < 3; ++c)
                                sums[throughFirst / 4 + 4 * p + c] += out[4 * entries * partThreads + 4 * t + c];
                        }
                    }
                }
            });
        };
        if (blurs) parts.Known(0.0); // another instant shows another view
        const double gpuBefore = gpuSeconds;
        const bool dispatched = sample == failSample
            ? (error = "simulated dispatch failure (PRISM_GPU_FAIL_DISPATCH_AT)", false)
            : DispatchParts(f, list.data(), list.size(), replicas, parts, &gpuSeconds, &error, addReplicas);
        if (!dispatched && m_dispatchStopped) return {};
        if (dispatched && list.size() == count && !blurs) KeepCost(kModeImage, parts);
        if (dispatched && replicas == 1) secondsPerSample = (gpuSeconds - gpuBefore) / double(batch);
        if (!dispatched)
            ThrowRenderFailure(std::string(LogPrefix()) + std::format(
                "GPU render failed at sample {} of {} ({}x{}, {} threads, {:.1f} s of GPU time so far): {}.{}",
                sample + 1, request.samples, request.width, request.height, threads, gpuSeconds, error,
                FailureHint(error)), error);
        if (replicas > 1) sync(UploadRenderBuffer(kSlotAccumulation, listed, &error), "write");
        if (dispatched && caustic) {
            // The round's light paths, added to the listed pixels' sums on
            // the device; the other pixels' film is cleared when the list changes.
            if ((causticListChanged && !ClearCausticFilm(count, &error)) ||
                !TraceCausticRound(f, uint32_t(sample), uint32_t(list.size()), request.seed, count, causticParts,
                                   nullptr, &gpuSeconds, &error)) {
                if (m_dispatchStopped) return {};
                ThrowRenderFailure(std::string(LogPrefix()) + std::format(
                    "the caustic pass failed at sample {} of {}: {}.{}", sample + 1, request.samples, error,
                    FailureHint(error)), error);
            }
            causticListChanged = false;
            if (list.size() == count) KeepCost(kModeCaustic, causticParts);
        }
        sample += replicas * batch;
        for (uint32_t p : list) samples[p] = sample;
        if (progress) progress->samples.store(double(sample), std::memory_order_relaxed);
        if (sample < request.samples && adaptive.CheckAfter(sample)) {
            // The colour sums only (the light AOVs play no part).
            sync(DownloadRenderBuffer(kSlotAccumulation, {{0, size_t(count) * 32}}, &error), "read back");
            auto const* sums = static_cast<const float*>(RenderBuffer(kSlotAccumulation, size_t(count) * 32));
            const float scale = ImageScale(count, [&](size_t p) {
                return (sums[8 * p] + sums[8 * p + 1] + sums[8 * p + 2]) / float(samples[p]);
            });
            active.Update(adaptive.threshold, [&](size_t p) {
                return scene.noisyCoverage() ? AdaptiveErrorOver(sums + 8 * p, sums + 8 * p + 4, sample, scale)
                                             : AdaptiveError(sums + 8 * p, sums + 8 * p + 4, sample, scale);
            });
            list.clear();
            for (uint32_t p = 0; p < count; ++p)
                if (active.Active(p)) list.push_back(p);
            listChanged = true;
            causticListChanged = true;
            if (progress)
                progress->activeFraction.store(double(list.size()) / double(count), std::memory_order_relaxed);
        }
    }
    sync(DownloadRenderBuffer(kSlotAccumulation, {{0, accumulationBytes}}, &error), "read back");
    EndCostProfile(request.width, request.height);
    auto const* sums = static_cast<const float*>(RenderBuffer(kSlotAccumulation, accumulationBytes));
    std::vector<LightAovPixel> aovs(lightAovs ? count : 0);
    std::vector<float> coverage(request.coverage ? count : 0);
    if (through && request.through) request.through->resize(count);
    if (through && request.backgroundLight) *request.backgroundLight = Data().backgroundLight;
    double total = 0.0;
    size_t atMax = 0;
    for (size_t p = 0; p < count; ++p) {
        const float scale = samples[p] > 0 ? 1.0f / float(samples[p]) : 0.0f;
        for (int c = 0; c < 3; ++c) pixels[3 * p + c] = sums[8 * p + c] * scale;
        if (request.coverage) coverage[p] = std::clamp(sums[8 * p + 3] * scale, 0.0f, 1.0f);
        if (through && request.through) {
            float const* const t = sums + throughFirst / 4 + 4 * p;
            (*request.through)[p] = Color3(t[0] * scale, t[1] * scale, t[2] * scale);
        }
        if (lightAovs) {
            float const* aovSums = sums + 8 * size_t(count);
            aovs[p] = guidesOnly ? ReadGuides(aovSums + 4 * p, aovSums + 4 * size_t(count) + 4 * p, scale)
                                 : ReadLightAovs(aovSums + 4 * kAovEntries * p, scale);
        }
        total += samples[p];
        atMax += samples[p] >= request.samples;
    }
    if (request.meanSamples) *request.meanSamples = total / double(count);
    if (request.fractionAtMaxSamples)
        *request.fractionAtMaxSamples = count ? double(atMax) / double(count) : 0.0;
    // On the device when it has a denoiser of its own (Vulkan: vk_oidn on
    // the accumulation), otherwise on the host images.
    if (request.denoised) {
        const auto denoiseStart = std::chrono::steady_clock::now();
        if (DenoiseAccumulation(request, samples)) {
            if (request.denoiseMilliseconds)
                *request.denoiseMilliseconds = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - denoiseStart).count();
        } else {
            DenoiseRenderedImage(*this, request, pixels, aovs);
        }
    }
    if (request.lightAovs) *request.lightAovs = std::move(aovs);
    if (request.coverage) *request.coverage = std::move(coverage);
    if (GpuVerbose())
        std::cerr << LogPrefix() << std::format("{} samples, GPU {:.3f} s, {} dispatches, longest {:.2f} ms\n",
                                                request.samples, gpuSeconds,
                                                parts.Dispatches() + causticParts.Dispatches(),
                                                std::max(parts.Longest(), causticParts.Longest()) * 1e3);
    return pixels;
}

PartSizes GpuRenderDevice::NewParts(SceneManager const& scene, GpuFrame const& frame, uint32_t mode, size_t block)
{
    GpuSceneData const& data = Data();
    // The frame without what differs between the samples of one view.
    GpuFrame view = frame;
    view.settings.z &= ~uint32_t(kFrameSeedRng | kFrameLightAovs | kFrameGuidesOnly);
    view.settings.w = 0;
    view.counts.z = 0;
    view.work = view.streaming = view.dispatch = {};
    view.motion = {frame.motion.x, 0.0f, 0.0f, 0.0f};
    view.clamps.z = view.clamps.w = 0.0f;
    ViewCost& known = m_viewCosts[mode];
    if (known.state != scene.state || known.build != data.build || std::memcmp(&known.view, &view, sizeof(view)) != 0)
        known = {scene.state, data.build, view, 0.0};
    const double worst = data.mediumScattering ? PartSizes::kWorstMediumCost : PartSizes::kWorstCost;
    // A part can take twice its target. 10 s a batch: undivided, for tests.
    const double target = BatchTargetSeconds();
    PartSizes sizes(target < 10.0 ? std::min(8.0 * target, 0.8) : 8.0 * target,
                    std::max({worst, m_worstCost, kLightCost * double(data.analyticLights)}), block);
    sizes.Known(known.seconds);
    return sizes;
}

void GpuRenderDevice::PartTraced(PartSizes& sizes, size_t paths, double seconds)
{
    sizes.Traced(paths, seconds);
    m_worstCost = std::max(m_worstCost, sizes.ShownCost());
}

bool GpuRenderDevice::DispatchPart(GpuFrame const& frame, size_t paths, PartSizes& sizes, double* gpuSeconds,
                                   std::string* error)
{
    const auto start = std::chrono::steady_clock::now();
    double seconds = 0.0;
    if (!Dispatch(frame, frame.work.x, &seconds, error)) return false;
    if (gpuSeconds) *gpuSeconds += seconds;
    PartTraced(sizes, paths, DispatchSeconds(seconds, SecondsSince(start)));
    return true;
}

bool GpuRenderDevice::DispatchParts(GpuFrame frame, uint32_t const* list, size_t pixels, int replicas, PartSizes& sizes,
                                    double* gpuSeconds, std::string* error,
                                    std::function<void(uint32_t const*, size_t)> const& addReplicas)
{
    constexpr size_t kBlock = PartSizes::kBlock;
    // Each pixel's replicas, or the consecutive samples of its thread.
    const size_t paths = size_t(replicas) * std::max(frame.work.w & 0x7fffffffu, 1u);
    const size_t blocks = (pixels + kBlock - 1) / kBlock;
    std::vector<uint32_t> replicated;
    bool divided = false;
    sizes.Begin(pixels, paths);
    for (size_t first = 0, taken = 0; first < blocks; first += taken) {
        if (StopsDispatch()) return false;
        taken = sizes.Next(blocks - first);
        const bool whole = taken == blocks;
        size_t size = pixels;
        if (!whole) {
            divided = true;
            // Only the image's last block can be short; it is the last here too.
            const std::vector<uint32_t> part = SpreadBlocks(blocks, first, taken);
            size = std::min(taken * kBlock, pixels - part.back() * kBlock + (taken - 1) * kBlock);
            auto* const pixelList = static_cast<uint32_t*>(RenderBuffer(kSlotPixels, pixels * 4));
            if (replicas > 1) replicated.resize(size);
            uint32_t* const out = replicas > 1 ? replicated.data() : pixelList;
            tbb::parallel_for(tbb::blocked_range<size_t>(0, taken, 256), [&](tbb::blocked_range<size_t> const& range) {
                for (size_t b = range.begin(); b != range.end(); ++b)
                    for (size_t i = b * kBlock, p = part[b] * kBlock; i < std::min(size, (b + 1) * kBlock); ++i, ++p)
                        out[i] = list ? list[p] : uint32_t(p);
            });
            if (replicas > 1) std::memcpy(pixelList, out, size * 4);
        }
        frame.work.x = uint32_t(size * size_t(replicas));
        if (replicas > 1 || (!list && !whole)) frame.work.y = uint32_t(size);
        if (first + taken < blocks) KeepFeedback();
        if (!DispatchPart(frame, size * paths, sizes, gpuSeconds, error)) return false;
        if (replicas > 1) addReplicas(whole ? list : replicated.data(), size);
    }
    // The caustic pass and the next dispatch read the whole list.
    if (list && divided) std::memcpy(RenderBuffer(kSlotPixels, pixels * 4), list, pixels * 4);
    sizes.End();
    return true;
}

void GpuRenderDevice::RenderPass(SceneManager& scene, PassRequest const& request)
{
    using Clock = std::chrono::steady_clock;
    std::lock_guard lock(m_renderMutex);
    std::string error;
    const unsigned width = request.width, height = request.height;
    const bool tracePrimary = request.tracePrimary && request.resolvePrimary;
    auto abandoned = [&] { return request.abandoned && request.abandoned(); };
    auto paused = [&] { return request.paused && request.paused(); };
    const StopRequest stopRequest(*this, abandoned);
    if (request.traceColor && request.lightAovs) ExpectLightAovs();
    const bool prepared = request.traceColor && PrepareScene(scene, &error);
    if (request.traceColor && !prepared) {
        // The scene renders on the CPU from now on: this pass is no sample.
        std::cerr << LogPrefix() << error << '\n';
        m_restartAccumulation.store(true);
        return;
    }
    const bool traceColor = request.traceColor && prepared;
    bool lightAovs = traceColor && request.lightAovs;
    if (lightAovs && !PrepareLightAovs(&error)) {
        // The colour still renders on the GPU; the light AOVs (and the
        // denoiser's guides) of this render are not written.
        gpu::ReportShaderFailure(std::string(LogPrefix()) + "cannot build the light AOV kernel; the light AOVs and "
                                 "denoising guides are not rendered: " + error,
                                 gpu::ShaderFailureEffect::Degraded);
        lightAovs = false;
    }
    const bool guidesOnly = lightAovs && request.lightAovGuidesOnly && GuidesOnlyAovs();
    const size_t aovEntries = guidesOnly ? kGuideEntries : kAovEntries;

    const size_t pixels = size_t(width) * height;
    const bool through = traceColor && Data().transparentBackground;
    if (through && request.backgroundLight)
        *request.backgroundLight = Data().backgroundLight * request.shading.exposureScale;
    // Colour and coverage per pixel, then the light AOVs and what gets
    // through to a transparent background.
    const size_t throughFirst = pixels * (16 + (lightAovs ? 16 * aovEntries : 0));
    const size_t outputBytes = throughFirst + (through ? 16 * pixels : 0);
    if (prepared)
        RequireImageBuffers(width, height,
                            {{"output", traceColor ? outputBytes : 0}, {"random state", traceColor ? pixels * 4 : 0}});
    uint32_t* rng = nullptr;
    float* output = nullptr;
    GpuFrame frame{};
    // The pixels the pass traces.
    uint32_t passSize = 0;
    if (traceColor)
        for (PixelTile const& tile : request.tiles) {
            if (!request.activePixels) {
                passSize += tile.width * tile.height;
                continue;
            }
            for (unsigned y = tile.y; y < tile.y + tile.height; ++y) {
                uint8_t const* const row = request.activePixels + size_t(y) * width + tile.x;
                passSize += uint32_t(std::count_if(row, row + tile.width, [](uint8_t active) { return active != 0; }));
            }
        }
    // The caustic pass: one light path per pixel the pass traces, all traced
    // before the chunks and added to their pixels; its film follows the
    // random states (TraceCausticRound).
    const bool caustic = traceColor && !request.tiles.empty() &&
                         CausticFrame(request.camera, request.shading.pixelCenters,
                                      lightAovs && !request.lightAovGuidesOnly);
    std::vector<float> causticColor;
    if (prepared) {
        if (traceColor) {
            rng = static_cast<uint32_t*>(RenderBuffer(kSlotRng, pixels * (caustic ? 28 : 4)));
            output = static_cast<float*>(RenderBuffer(kSlotOutput, outputBytes));
            std::memcpy(rng, request.rngStates, pixels * 4);
            if (!UploadRenderBuffer(kSlotRng, {{0, pixels * 4}}, &error)) {
                FailPass(request, std::string(LogPrefix()) + "cannot write the random states: " + error);
                return;
            }
        }
        frame = BaseFrame(request.camera, width, height);
        frame.shading = {request.shading.sampleClamp, request.shading.exposureScale,
                         request.shading.nee.probabilityMin, float(request.shading.nee.fromDepth)};
        frame.clamps = {request.shading.directClamp, request.shading.indirectClamp, 0.0f, 0.0f};
        if (request.shading.nee.spatialLights) frame.settings.z |= kFrameSpatialLights;
        if (request.shading.nee.allLights) frame.settings.z |= kFrameAllLights;
        if (GpuMediumGuiding(request.shading.nee.mediumGuiding)) frame.settings.z |= kFrameMediumGuiding;
        if (request.shading.nee.separateDome) frame.settings.z |= kFrameSeparateDome;
        if (request.shading.nee.domeFolding) frame.settings.z |= kFrameDomeFolding;
        if (request.shading.nee.rouletteMode == 1) frame.settings.z |= kFrameRouletteUnclamped;
        if (request.shading.nee.sobolGroups > 4) frame.lights.w = uint32_t(request.shading.nee.sobolGroups);
        if (request.shading.transparentEscapes) frame.settings.z |= kFrameTransparentEscapes;
        if (request.shading.pixelCenters) frame.settings.z |= kFramePixelCenters;
        if (request.shading.pixelFilter == prism::PixelFilter::BlackmanHarris) frame.settings.z |= kFrameBlackmanHarris;
        if (request.sample == 0) frame.settings.z |= kFrameSeedRng;
        if (lightAovs) frame.settings.z |= kFrameLightAovs;
        if (guidesOnly) frame.settings.z |= kFrameGuidesOnly;
        frame.settings.w = request.seed;
        frame.counts.z = uint32_t(std::max(0, request.sample));
        // Motion blur: the pass at its instant. Without it the scene renders
        // on the CPU from now on (SetInstant), and this pass is no sample.
        if (!ApplyMotion(scene, request.camera, request.sample, request.seed, frame, &error)) {
            std::cerr << LogPrefix() << error << '\n';
            m_restartAccumulation.store(true);
            return;
        }
        if (traceColor) BeginWork(kModePass, request.sample);
        if (caustic) {
            if (passSize > 0) {
                // A sample index may be split between passes over different
                // tiles: the first tile's position joins the seed.
                PixelTile const& tile = request.tiles.front();
                double seconds = 0.0;
                PartSizes parts = NewParts(scene, frame, kModeCaustic, 1);
                if (!TraceCausticRound(frame, uint32_t(std::max(0, request.sample)), passSize,
                                       CausticPassSeed(request.seed, tile.y * width + tile.x), uint32_t(pixels),
                                       parts, &causticColor, &seconds, &error)) {
                    if (m_dispatchStopped) return;
                    FailPass(request, std::string(LogPrefix()) + "the caustic pass failed: " + error);
                    return;
                }
                if (passSize == pixels) KeepCost(kModeCaustic, parts);
                CausticSettings(frame, passSize);
            }
        }
    }

    // Tiles are dispatched in chunks so callers see progress and can stop.
    // Up to ChunksInFlight() chunks are submitted ahead: the device traces
    // the next chunk while the host reads this one back. The tiles come from
    // all over the image, so chunks are sized as an image's parts are.
    constexpr size_t kChunkPixels = 1u << 18;
    std::optional<PartSizes> sizes;
    if (traceColor && !request.tiles.empty()) {
        PixelTile const& tile = request.tiles.front();
        sizes = NewParts(scene, frame, kModePass, std::max(size_t(tile.width) * tile.height, PartSizes::kBlock));
        sizes->Begin(passSize, 1);
    }
    const bool gpuWork = traceColor;
    const size_t depth = size_t(std::max(1, gpuWork ? ChunksInFlight() : 1));
    if (gpuWork && !BeginChunks(pixels, &error)) {
        FailPass(request, LogPrefix() + error);
        return;
    }
    // The pass's pixel list, chunk after chunk (at most every pixel).
    std::vector<uint32_t> list;
    list.reserve(pixels);
    // The random states of the chunks read back (entries [0, rngEntries) of
    // the list) return to request.rngStates once the pass's chunks are done,
    // in one copy (the caller uses them for its next pass): a pass without
    // them fails. Also when the pass ends early; not on an exception.
    size_t rngEntries = 0;
    struct RngReadback {
        GpuRenderDevice& device;
        PassRequest const& request;
        std::vector<uint32_t> const& list;
        size_t const& entries;
        size_t pixels;
        bool done = false;
        bool Copy(std::string* error) {
            if (!entries || std::exchange(done, true)) return true;
            const auto [lo, hi] = std::minmax_element(list.begin(), list.begin() + ptrdiff_t(entries));
            if (!device.DownloadRenderBuffer(kSlotRng, {{size_t(*lo) * 4, (size_t(*hi) - *lo + 1) * 4}}, error))
                return false;
            auto const* rng = static_cast<const uint32_t*>(device.RenderBuffer(kSlotRng, pixels * 4));
            tbb::parallel_for(tbb::blocked_range<size_t>(0, entries, 4096), [&](tbb::blocked_range<size_t> const& range) {
                for (size_t i = range.begin(); i != range.end(); ++i) request.rngStates[list[i]] = rng[list[i]];
            });
            return true;
        }
        ~RngReadback() {
            std::string error;
            if (!std::uncaught_exceptions() && !Copy(&error))
                std::cerr << device.LogPrefix() << "cannot read the random states back: " << error << '\n';
        }
    } rngReadback{*this, request, list, rngEntries, pixels};
    struct Chunk {
        size_t first = 0, last = 0;  // tiles
        size_t offset = 0, size = 0; // entries of `list`
        bool submitted = false;
        Clock::time_point start{};
        Clock::duration submitTime{};
    };
    std::deque<Chunk> queued;
    // Every submitted chunk is waited for before the pass returns (also on
    // early returns and exceptions): the next work reuses the buffers.
    struct Drain {
        GpuRenderDevice& device;
        std::deque<Chunk>& queued;
        ~Drain() {
            std::string ignored;
            for (Chunk const& chunk : queued)
                if (chunk.submitted) (void)device.WaitChunk(nullptr, &ignored);
            queued.clear();
        }
    } drain{*this, queued};
    size_t first = 0;
    auto const passStart = Clock::now();
    double passGpuSeconds = 0.0, dispatchSeconds = 0.0, readbackSeconds = 0.0;
    size_t passPixels = 0;
    struct PassLog {
        double& gpu; double& dispatch; double& readback; size_t& pixels; Clock::time_point start;
        std::optional<PartSizes> const& sizes;
        ~PassLog() {
            if (GpuVerbose())
                std::cerr << std::format("PrismRT GPU pass: wall {:.2f} ms, dispatch {:.2f} ms (GPU {:.2f} ms), "
                                         "readback {:.2f} ms, {} pixels, {} dispatches, longest {:.2f} ms\n",
                                         std::chrono::duration<double, std::milli>(Clock::now() - start).count(),
                                         dispatch * 1e3, gpu * 1e3, readback * 1e3, pixels,
                                         sizes ? sizes->Dispatches() : 0, sizes ? sizes->Longest() * 1e3 : 0.0);
        }
    } passLog{passGpuSeconds, dispatchSeconds, readbackSeconds, passPixels, passStart, sizes};
    while (first < request.tiles.size() || !queued.empty()) {
        if (first < request.tiles.size() && queued.size() < depth) {
            while (paused()) {
                if (abandoned()) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            if (abandoned()) return;
            Chunk chunk;
            chunk.first = chunk.last = first;
            chunk.offset = list.size();
            const size_t chunkPixels = sizes ? std::min(kChunkPixels, size_t(sizes->Paths())) : kChunkPixels;
            while (chunk.last < request.tiles.size() &&
                   (list.size() - chunk.offset < chunkPixels || chunk.last == first)) {
                PixelTile const& tile = request.tiles[chunk.last];
                for (unsigned y = tile.y; y < tile.y + tile.height; ++y) {
                    const uint32_t row = y * width + tile.x;
                    if (!request.activePixels) {
                        const size_t at = list.size();
                        list.resize(at + tile.width);
                        std::iota(list.begin() + ptrdiff_t(at), list.end(), row);
                        continue;
                    }
                    for (uint32_t pixel = row; pixel < row + tile.width; ++pixel)
                        if (request.activePixels[pixel]) list.push_back(pixel);
                }
                ++chunk.last;
            }
            chunk.size = list.size() - chunk.offset;
            chunk.start = Clock::now();
            if (gpuWork && chunk.size) {
                GpuFrame f = frame;
                f.work = {uint32_t(chunk.size), 0, traceColor ? kModePass : kModePrimary, 0};
                if (!SubmitChunk(f, list.data() + chunk.offset, uint32_t(chunk.size), chunk.offset, &error)) {
                    FailPass(request, LogPrefix() + error);
                    return;
                }
                chunk.submitted = true;
            }
            chunk.submitTime = Clock::now() - chunk.start;
            dispatchSeconds += std::chrono::duration<double>(chunk.submitTime).count();
            queued.push_back(chunk);
            first = chunk.last;
            continue;
        }
        const Chunk chunk = queued.front();
        queued.pop_front();
        auto const rayStart = Clock::now();
        if (chunk.submitted) {
            double seconds = 0.0;
            if (!WaitChunk(&seconds, &error)) {
                FailPass(request, LogPrefix() + error);
                return;
            }
            passGpuSeconds += seconds;
            passPixels += chunk.size;
            PartTraced(*sizes, chunk.size, DispatchSeconds(seconds, SecondsSince(chunk.start)));
        }
        auto const dispatched = Clock::now();
        dispatchSeconds += std::chrono::duration<double>(dispatched - rayStart).count();
        if (traceColor && chunk.submitted) {
            const frame_timeline::Scope readbackSpan(frame_timeline::Event::Readback,
                                                     uint64_t(outputBytes / pixels) * chunk.size);
            // Buffers may move when resized; fetch them again after the dispatch.
            output = static_cast<float*>(RenderBuffer(kSlotOutput, outputBytes));
            rngEntries = chunk.offset + chunk.size;
            uint32_t const* const chunkList = list.data() + chunk.offset;
            tbb::parallel_for(tbb::blocked_range<size_t>(0, chunk.size, 4096),
                [&](tbb::blocked_range<size_t> const& range) {
                    for (size_t i = range.begin(); i != range.end(); ++i) {
                        const uint32_t pixel = chunkList[i];
                        request.colors[pixel] = Color3(output[4 * pixel], output[4 * pixel + 1],
                                                       output[4 * pixel + 2]);
                        if (!causticColor.empty()) {
                            const float3 film = causticClampSample(
                                float3(causticColor[3 * pixel], causticColor[3 * pixel + 1], causticColor[3 * pixel + 2]),
                                request.shading.sampleClamp, request.shading.exposureScale);
                            request.colors[pixel] += Color3(film.x, film.y, film.z);
                        }
                        request.coverage[pixel] = output[4 * pixel + 3];
                        if (lightAovs) {
                            float const* aovs = output + 4 * pixels;
                            request.lightAovs[pixel] = guidesOnly
                                ? ReadGuides(aovs + 4 * pixel, aovs + 4 * pixels + 4 * pixel, 1.0f)
                                : ReadLightAovs(aovs + 4 * kAovEntries * pixel, 1.0f);
                        }
                        if (through && request.through) {
                            float const* const t = output + throughFirst / 4 + 4 * size_t(pixel);
                            request.through[pixel] = Color3(t[0], t[1], t[2]);
                        }
                    }
                });
            if (request.colorPixels) request.colorPixels->fetch_add(chunk.size, std::memory_order_relaxed);
        }
        readbackSeconds += std::chrono::duration<double>(Clock::now() - dispatched).count();
        auto const primaryStart = Clock::now();
        if (request.rayNanoseconds)
            request.rayNanoseconds->fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                primaryStart - rayStart + chunk.submitTime).count()), std::memory_order_relaxed);
        if (tracePrimary) {
            const bool culling = scene.cullsBackFaces();
            // The pixel-centre hits on the host's scene (PixelCenterHit), as
            // the one-shot render and the CPU device resolve them.
            for (size_t t = chunk.first; t < chunk.last; ++t) {
                PixelTile const& tile = request.tiles[t];
                tbb::parallel_for(tile.y, tile.y + tile.height, [&](unsigned y) {
                    for (unsigned x = tile.x; x < tile.x + tile.width; ++x)
                        request.resolvePrimary(x, y, PixelCenterHit(scene, request.camera, x, y, width, height, culling));
                });
                if (!request.traceColor && request.geometricOnlyPixels)
                    request.geometricOnlyPixels->fetch_add(size_t(tile.width) * tile.height,
                                                           std::memory_order_relaxed);
            }
        }
        if (request.primaryNanoseconds)
            request.primaryNanoseconds->fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                Clock::now() - primaryStart).count()), std::memory_order_relaxed);
        if (request.tileFinished)
            for (size_t t = chunk.first; t < chunk.last; ++t) request.tileFinished(t);
    }
    if (sizes && passSize == pixels) {
        sizes->End();
        KeepCost(kModePass, *sizes);
    }
    if (!rngReadback.Copy(&error))
        FailPass(request, std::string(LogPrefix()) + "cannot read the random states back: " + error);
}

bool GpuRenderDevice::SubmitChunk(GpuFrame const& frame, uint32_t const* list, uint32_t count, size_t offset,
                                  std::string* error)
{
    (void)offset;
    std::memcpy(RenderBuffer(kSlotPixels, size_t(count) * 4), list, size_t(count) * 4);
    m_chunkSeconds = 0.0;
    return Dispatch(frame, count, &m_chunkSeconds, error);
}

bool GpuRenderDevice::WaitChunk(double* gpuSeconds, std::string* error)
{
    (void)error;
    if (gpuSeconds) *gpuSeconds += m_chunkSeconds;
    m_chunkSeconds = 0.0;
    return true;
}

bool GpuRenderDevice::RenderPreview(SceneManager& scene, PreviewRequest const& request)
{
    std::lock_guard lock(m_renderMutex);
    std::string error;
    const StopRequest stopRequest(*this, request.stopRequested);
    if (StopsDispatch()) return false;
    if (!request.traceColor) {
        // Geometric outputs only: the pixel-centre hits on the host's scene
        // (PixelCenterHit), as the geometric-only pass resolves them, at the
        // pixels the CPU device's preview takes; nothing runs on the GPU.
        auto const start = std::chrono::steady_clock::now();
        const unsigned width = request.width, height = request.height;
        const unsigned previewWidth = request.previewWidth, previewHeight = request.previewHeight;
        const bool culling = scene.cullsBackFaces();
        tbb::parallel_for(0u, previewHeight, [&](unsigned py) {
            const unsigned y = std::min(height - 1, unsigned((uint64_t(2 * py + 1) * height) / (2 * previewHeight)));
            for (unsigned px = 0; px < previewWidth; ++px) {
                const unsigned x = std::min(width - 1, unsigned((uint64_t(2 * px + 1) * width) / (2 * previewWidth)));
                if (request.tracePrimary) {
                    const RayHit primary = PixelCenterHit(scene, request.camera, x, y, width, height, culling);
                    request.writePixel(px, py, Color3(0.0f), 0.0f, &primary);
                } else {
                    request.writePixel(px, py, Color3(0.0f), 0.0f, nullptr);
                }
            }
        });
        if (request.traceMilliseconds)
            *request.traceMilliseconds =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        return true;
    }
    if (request.writeLightAovs) ExpectLightAovs();
    if (!PrepareScene(scene, &error)) {
        std::cerr << LogPrefix() << error << '\n';
        return false;
    }
    bool lightAovs = bool(request.writeLightAovs);
    if (lightAovs && !PrepareLightAovs(&error)) {
        // The colour still renders on the GPU; the light AOVs (and the
        // denoiser's guides) of this render are not written.
        gpu::ReportShaderFailure(std::string(LogPrefix()) + "cannot build the light AOV kernel; the light AOVs and "
                                 "denoising guides are not rendered: " + error,
                                 gpu::ShaderFailureEffect::Degraded);
        lightAovs = false;
    }
    auto const traceStart = std::chrono::steady_clock::now();
    const uint32_t count = request.previewWidth * request.previewHeight;
    const bool through = Data().transparentBackground;
    if (through && request.backgroundLight)
        *request.backgroundLight = Data().backgroundLight * request.shading.exposureScale;
    const size_t throughFirst = size_t(count) * (16 + (lightAovs ? 16 * kAovEntries : 0));
    const size_t outputBytes = throughFirst + (through ? 16 * size_t(count) : 0);
    RequireImageBuffers(request.previewWidth, request.previewHeight,
                        {{"output", outputBytes}, {"primary hits", request.tracePrimary ? uint64_t(count) * 48 : 0}});
    RenderBuffer(kSlotOutput, outputBytes);
    if (request.tracePrimary) RenderBuffer(kSlotAccumulation, size_t(count) * 48);
    // Bound while the preview traces, whichever way this call ends.
    struct CardOutput {
        GpuRenderDevice* device = nullptr;
        ~CardOutput() { if (device) device->EndCardPreview(); }
    } cardOutput;
    if (request.card) {
        // The colour of what glass lets through is added in host memory; the device's buffer has
        // no room for it either.
        if (through) request.card->reason = "glass stands before a transparent background";
        if (through || !BeginCardPreview(request, &request.card->reason)) {
            request.card->refused = true;
            return false;
        }
        cardOutput.device = this;
    }
    GpuFrame frame = BaseFrame(request.camera, request.width, request.height);
    frame.size.z = request.previewWidth;
    frame.size.w = request.previewHeight;
    frame.shading = {request.shading.sampleClamp, request.shading.exposureScale,
                         request.shading.nee.probabilityMin, float(request.shading.nee.fromDepth)};
    frame.clamps = {request.shading.directClamp, request.shading.indirectClamp, 0.0f, 0.0f};
    if (request.shading.nee.spatialLights) frame.settings.z |= kFrameSpatialLights;
    if (request.shading.nee.allLights) frame.settings.z |= kFrameAllLights;
    if (GpuMediumGuiding(request.shading.nee.mediumGuiding)) frame.settings.z |= kFrameMediumGuiding;
    if (request.shading.nee.separateDome) frame.settings.z |= kFrameSeparateDome;
    if (request.shading.nee.domeFolding) frame.settings.z |= kFrameDomeFolding;
    if (request.shading.nee.rouletteMode == 1) frame.settings.z |= kFrameRouletteUnclamped;
    if (request.shading.nee.sobolGroups > 4) frame.lights.w = uint32_t(request.shading.nee.sobolGroups);
    if (request.shading.transparentEscapes) frame.settings.z |= kFrameTransparentEscapes;
    if (request.shading.pixelCenters) frame.settings.z |= kFramePixelCenters;
    if (request.shading.pixelFilter == prism::PixelFilter::BlackmanHarris) frame.settings.z |= kFrameBlackmanHarris;
    if (request.tracePrimary) frame.settings.z |= kFramePrimaryHits;
    if (lightAovs) frame.settings.z |= kFrameLightAovs;
    // The filtered preview (PreviewRequest::filtered), a short path trace that
    // the session filters: the kernel reads the depth limit and the MNEE
    // switch from the frame, so the same kernel traces it.
    if (request.filtered) {
        frame.settings.x = std::min(frame.settings.x, uint32_t(kFilteredPreviewDepth));
        frame.settings.z &= ~uint32_t(kFrameMnee);
    }
    frame.settings.w = request.seed;
    frame.work = {count, 0, kModePreview, 0};
    // Motion blur: the preview shows the first pass's instant.
    if (!ApplyMotion(scene, request.camera, 0, request.seed, frame, &error)) {
        std::cerr << LogPrefix() << error << '\n';
        return false;
    }
    BeginWork(kModePreview, 0);
    // Hosts move the camera about as often as a preview takes: one that has
    // begun is shown, unless it is slow.
    m_stopRequested = StopAfter(0.1, std::move(m_stopRequested));
    double gpuSeconds = 0.0;
    PartSizes parts = NewParts(scene, frame, kModePreview);
    if (!DispatchParts(frame, nullptr, count, 1, parts, &gpuSeconds, &error)) {
        if (!m_dispatchStopped) std::cerr << LogPrefix() << error << '\n';
        return false;
    }
    KeepCost(kModePreview, parts);
    if (GpuVerbose())
        std::cerr << std::format("PrismRT GPU preview: {}x{}, GPU {:.2f} ms, {} dispatches, longest {:.2f} ms\n",
                                 request.previewWidth, request.previewHeight, gpuSeconds * 1e3, parts.Dispatches(),
                                 parts.Longest() * 1e3);
    if (request.colorPixels) request.colorPixels->fetch_add(count, std::memory_order_relaxed);
    if (request.card) {
        const bool finished = FinishCardPreview(request, &request.card->reason);
        request.card->refused = !finished;
        if (!finished) std::cerr << LogPrefix() << request.card->reason << '\n';
        if (request.traceMilliseconds)
            *request.traceMilliseconds = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - traceStart).count();
        return finished;
    }
    const frame_timeline::Scope readbackSpan(frame_timeline::Event::Readback,
                                             outputBytes + (request.tracePrimary ? uint64_t(count) * 48 : 0));
    if (request.tracePrimary && !DownloadRenderBuffer(kSlotAccumulation, {{0, size_t(count) * 48}}, &error)) {
        std::cerr << LogPrefix() << "cannot read the primary hits back: " << error << '\n';
        return false;
    }
    auto const* values = static_cast<const float*>(RenderBuffer(kSlotOutput, outputBytes));
    auto const* hits = request.tracePrimary
        ? static_cast<const float*>(RenderBuffer(kSlotAccumulation, size_t(count) * 48)) : nullptr;
    const unsigned previewWidth = request.previewWidth, previewHeight = request.previewHeight;
    tbb::parallel_for(0u, previewHeight, [&](unsigned py) {
        for (unsigned px = 0; px < previewWidth; ++px) {
            const size_t i = size_t(py) * previewWidth + px;
            const Color3 color(values[4 * i], values[4 * i + 1], values[4 * i + 2]);
            if (!hits) {
                request.writePixel(px, py, color, values[4 * i + 3], nullptr);
            } else {
                const RayHit primary = PrimaryHit(hits, i, count);
                request.writePixel(px, py, color, values[4 * i + 3], &primary);
            }
            if (lightAovs)
                request.writeLightAovs(px, py, ReadLightAovs(values + 4 * size_t(count) + 4 * kAovEntries * i, 1.0f));
            if (through && request.writeThrough) {
                float const* const t = values + throughFirst / 4 + 4 * i;
                request.writeThrough(px, py, Color3(t[0], t[1], t[2]));
            }
        }
    });
    if (request.traceMilliseconds)
        *request.traceMilliseconds = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - traceStart).count();
    // Every pixel is written: a stop that came while the preview traced does
    // not discard it (the caller decides whether to show it).
    return true;
}

bool GpuRenderDevice::SettleWithFrame(SceneManager const& scene, GpuFrame const& frame, uint32_t mode, uint32_t pixels,
                                      std::string* error, int holdSample, std::function<bool()> const& abandoned)
{
    // The rounds trace the first samples of the accumulation that follows,
    // in its mode (its seeds and random numbers), so the feedback covers the
    // paths it will trace; their results are discarded.
    std::vector<uint32_t> list(pixels);
    for (uint32_t p = 0; p < pixels; ++p) list[p] = p;
    std::memcpy(RenderBuffer(kSlotPixels, size_t(pixels) * 4), list.data(), size_t(pixels) * 4);
    RenderBuffer(kSlotRng, size_t(pixels) * 4);
    const size_t throughBytes = Data().transparentBackground ? 16 : 0;
    RenderBuffer(kSlotAccumulation, size_t(pixels) * (32 + throughBytes));
    if (mode == kModePass) RenderBuffer(kSlotOutput, size_t(pixels) * (16 + throughBytes));
    FullFeedback(true);
    BeginWork(mode, 0);
    PartSizes parts = NewParts(scene, frame, mode);
    const auto start = std::chrono::steady_clock::now();
    int rounds = 0;
    // Each round's levels can change what later lookups ask for (paths
    // through sharper textures); a few rounds settle it.
    // Rounds stop once one changes nothing: requests leave out levels only
    // negligible paths ask for (PRISM_GPU_STREAMING_THRESHOLD), so they
    // settle; the cap bounds the time.
    static const int maxRounds = [] {
        const char* value = std::getenv("PRISM_GPU_STREAMING_SETTLE_ROUNDS");
        return value && *value ? std::max(1, std::atoi(value)) : 8;
    }();
    bool stopped = false;
    for (; rounds < maxRounds; ++rounds) {
        // A host stop (a camera move during an interactive settle) ends it.
        if (abandoned && abandoned()) {
            stopped = true;
            break;
        }
        GpuFrame f = frame;
        f.work = {pixels, 0, mode, 0};
        f.counts.z = uint32_t(rounds);
        if (rounds == 0) f.settings.z |= kFrameSeedRng;
        if (!DispatchParts(f, list.data(), pixels, 1, parts, nullptr, error)) {
            stopped = m_dispatchStopped;
            if (stopped) break;
            FullFeedback(false);
            return false;
        }
        KeepCost(mode, parts);
        // PRISM_GPU_STREAMING_SETTLE_MIN_ROUNDS (diagnostics): rounds even without changes.
        static const int minRounds = [] {
            const char* value = std::getenv("PRISM_GPU_STREAMING_SETTLE_MIN_ROUNDS");
            return value && *value ? std::atoi(value) : 0;
        }();
        if (!SettleResidency() && rounds + 1 >= minRounds) break;
    }
    FullFeedback(false);
    if (stopped) return true;
    HoldResidency(holdSample);
    if (GpuVerbose())
        std::cerr << LogPrefix() << std::format("textures settled in {} feedback round{}, {:.2f} s\n",
                                                std::min(rounds + 1, maxRounds), rounds ? "s" : "",
                                                std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                                                              start).count());
    return true;
}

bool GpuRenderDevice::SettleTextures(SceneManager& scene, PassRequest const& request)
{
    std::lock_guard lock(m_renderMutex);
    const StopRequest stopRequest(*this, request.abandoned);
    std::string error;
    if (!PrepareScene(scene, &error) || !StreamsTextures()) return false;
    GpuFrame frame = BaseFrame(request.camera, request.width, request.height);
    frame.shading = {request.shading.sampleClamp, request.shading.exposureScale,
                     request.shading.nee.probabilityMin, float(request.shading.nee.fromDepth)};
    frame.clamps = {request.shading.directClamp, request.shading.indirectClamp, 0.0f, 0.0f};
    if (request.shading.nee.spatialLights) frame.settings.z |= kFrameSpatialLights;
    if (request.shading.nee.allLights) frame.settings.z |= kFrameAllLights;
    if (GpuMediumGuiding(request.shading.nee.mediumGuiding)) frame.settings.z |= kFrameMediumGuiding;
    if (request.shading.nee.separateDome) frame.settings.z |= kFrameSeparateDome;
    if (request.shading.nee.domeFolding) frame.settings.z |= kFrameDomeFolding;
    if (request.shading.nee.rouletteMode == 1) frame.settings.z |= kFrameRouletteUnclamped;
    if (request.shading.nee.sobolGroups > 4) frame.lights.w = uint32_t(request.shading.nee.sobolGroups);
    if (request.shading.transparentEscapes) frame.settings.z |= kFrameTransparentEscapes;
    if (request.shading.pixelCenters) frame.settings.z |= kFramePixelCenters;
    if (request.shading.pixelFilter == prism::PixelFilter::BlackmanHarris) frame.settings.z |= kFrameBlackmanHarris;
    frame.settings.w = request.seed;
    if (!ApplyMotion(scene, request.camera, request.sample, request.seed, frame, &error)) return false;
    if (!SettleWithFrame(scene, frame, kModePass, request.width * request.height, &error, request.sample,
                         request.abandoned))
        FailPass(request, std::string(LogPrefix()) + "cannot settle the streamed textures: " + error);
    return true;
}

void GpuRenderDevice::Prepare(SceneManager& scene)
{
    std::lock_guard lock(m_renderMutex);
    std::string error;
    // Failures are reported again, once, by the render call that needs the scene.
    (void)PrepareScene(scene, &error);
}

void GpuRenderDevice::SetView(SceneManager const& scene, prism::CameraRayParameters const& camera, unsigned width,
                              unsigned height)
{
    std::lock_guard lock(m_renderMutex);
    PlanCamera view = MakePlanCamera(camera, width, height);
    if (m_textureView.camera && *m_textureView.camera == view && m_textureView.state == scene.state &&
        m_textureView.scene == &scene) return;
    m_textureView.camera = std::move(view);
    m_textureView.scene = &scene;
    m_textureView.pending = true;
}

void GpuRenderDevice::PrepareView(SceneManager& scene, prism::CameraRayParameters const& camera, unsigned width,
                                  unsigned height)
{
    SetView(scene, camera, width, height);
    Prepare(scene);
}

bool GpuRenderDevice::ViewPrepared(SceneManager& scene, prism::CameraRayParameters const& camera, unsigned width,
                                   unsigned height)
{
    // A device that renders for another session is not waited for: the caller's
    // PrepareView does that where a stop can end the wait.
    std::unique_lock lock(m_renderMutex, std::try_to_lock);
    if (!lock) return false;
    // Whole textures serve every view; without a view, as a scene prepared without
    // one, its large images may be halved.
    if (!m_textureView.planned && (m_textureView.camera || !scene.textureStreaming)) return true;
    return m_textureView.camera && !m_textureView.pending && m_textureView.state == scene.state &&
        m_textureView.scene == &scene && *m_textureView.camera == MakePlanCamera(camera, width, height);
}

RTCRayHit GpuRenderDevice::Intersect(SceneManager& scene, prism::PathRay const& ray)
{
    return scene.intersectRaw(ray);
}

} // namespace prism::device::gpu
