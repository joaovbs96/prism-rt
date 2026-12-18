// The progressive loop's previews: the low-resolution preview render, and
// the device preparation with the CPU preview that covers a GPU device's.

#include "preview.h"

#include "denoise_worker.h"
#include "progressive_engine.h"

#include "camera/camera_ray_diagnostics.h"
#include "core/load_profile.h"
#include "core/progress.h"
#include "core/render_profile.h"
#include "renderer/renderer_context.h"
#include "scene/scene_manager.h"

#include <tbb/blocked_range2d.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string_view>
#include <thread>
#include <tuple>

namespace prism::session {

namespace {

constexpr const char *kGpuPreviewDevice = "cpu (preview while the GPU prepares)";

// Waits for a device job, returning false (and leaving the job running) as
// soon as the target asks the render thread to stop.
template <class T>
bool WaitForDeviceJob(std::future<T> &job, ProgressiveTarget const &target)
{
    while (job.wait_for(std::chrono::milliseconds(2)) != std::future_status::ready)
        if (target.StopRequested()) return false;
    return true;
}

} // namespace

static int PreviewFloorDimension(int viewDimension, int maxDimension, bool gpu)
{
    // A GPU preview keeps at least a quarter of the view (up to 480 pixels):
    // below that the image is blocks, and a smaller preview saves little on
    // a device whose cost is mostly fixed.
    const int floor = gpu ? std::min(480, std::max(viewDimension, 16) / 4) : 48;
    return std::clamp(floor, 16, std::max(maxDimension, 16));
}

// The next long edge from the last preview's cost, between floor and
// maxDimension (AdaptivePreviewDimension).
static int ScaledPreviewDimension(PreviewMeasurement const &last, int targetMilliseconds, int maxDimension,
                                  int floor)
{
    const double target = static_cast<double>(std::clamp(targetMilliseconds, 1, 1000));
    // Publication is not scaled with the preview, but it must not squeeze
    // the tracing's budget to a sliver either: when it alone fills the
    // target (a large viewport), no preview size meets the target and a
    // tiny budget only shrinks the preview to blocks.
    const double budget = std::max(target - last.publicationMilliseconds, target * 0.5);
    const int edge = static_cast<int>(std::max(last.width, last.height));
    const double trace = std::max(last.traceMilliseconds, 0.01);
    // A preview's cost is mostly fixed (dispatch, readback, the host's pass
    // over its pixels) until it is large, so the square-root model
    // overestimates what a larger one costs: growth is gradual and only a
    // preview well within the budget grows. It shrinks only when clearly
    // over the budget, so timing noise does not ratchet it down. Between
    // the two the size holds, so it does not pump between neighbouring
    // sizes from one move to the next.
    double scale = 1.0;
    if (trace > budget * 1.15) scale = std::max(std::sqrt(budget / trace), 0.5);
    else if (trace < budget * 0.7) scale = std::min(std::sqrt(budget / trace), 1.25);
    if (scale == 1.0) return std::clamp(edge, floor, maxDimension);
    // Sizes step in multiples of 16 pixels, except the maximum.
    int next = static_cast<int>(std::lround(edge * scale));
    next = scale > 1.0 ? (next + 15) / 16 * 16 : next / 16 * 16;
    if (next <= edge && scale > 1.0) next = edge + 16;
    return std::clamp(next, floor, maxDimension);
}

int AdaptivePreviewDimension(PreviewMeasurement const &last, int targetMilliseconds, int maxDimension,
                             int viewDimension, bool gpu)
{
    maxDimension = std::max(maxDimension, 16);
    const int floor = PreviewFloorDimension(viewDimension, maxDimension, gpu);
    if (!last.valid || last.gpu != gpu || last.width == 0 || last.height == 0)
        return std::clamp(gpu ? 256 : 96, floor, maxDimension);
    return ScaledPreviewDimension(last, targetMilliseconds, maxDimension, floor);
}

int AdaptiveDirectPreviewDimension(PreviewMeasurement const &last, int targetMilliseconds, int maxDimension,
                                   int floorDimension, bool gpu)
{
    maxDimension = std::max(maxDimension, 16);
    const int floor = std::clamp(floorDimension, 16, maxDimension);
    // A GPU starts at the full size (a direct preview is cheap there) up to
    // kFirstGpuDirectPreview, the CPU at the floor; both then follow the
    // target.
    if (!last.valid || last.gpu != gpu || last.width == 0 || last.height == 0)
        return gpu ? std::min(maxDimension, kFirstGpuDirectPreview) : floor;
    return ScaledPreviewDimension(last, targetMilliseconds, maxDimension, floor);
}

// Test hook: PRISM_TEST_PREVIEW_DELAY_MS="trace,publication[,trace per
// megapixel]" adds those delays to every preview, as a slower device or a
// larger viewport would, to exercise the adaptive sizing.
struct PreviewDelay {
    double trace = 0.0, publication = 0.0, tracePerMegapixel = 0.0;
};

static PreviewDelay const &TestPreviewDelay()
{
    static PreviewDelay const delay = [] {
        PreviewDelay d;
        if (const char *value = std::getenv("PRISM_TEST_PREVIEW_DELAY_MS"); value && *value)
            std::sscanf(value, "%lf,%lf,%lf", &d.trace, &d.publication, &d.tracePerMegapixel);
        for (double *v : {&d.trace, &d.publication, &d.tracePerMegapixel})
            *v = std::isfinite(*v) ? std::clamp(*v, 0.0, 10000.0) : 0.0;
        return d;
    }();
    return delay;
}

static void SleepMilliseconds(double milliseconds)
{
    if (milliseconds > 0.0)
        std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(milliseconds));
}

PreviewResult RenderPreview(SceneManager &scene, ProgressiveView const &view, ProgressiveSettings const &settings,
                            int previewMaxDimension, std::vector<ProgressiveOutput> const &outputs,
                            ProgressiveTarget &target, Frame const &frame, std::atomic<uint64_t> &colorTracedPixels,
                            device::RenderDevice &renderDevice, PreviewOptions const &options,
                            PreviewScratch *scratch)
{
    PreviewResult result;
    const unsigned width = view.width, height = view.height;
    if (width == 0 || height == 0) return result;
    // The host's share of the cost (the per-preview buffers, which grow
    // with the preview) counts with the device's tracing.
    auto const setupStart = std::chrono::steady_clock::now();

    const unsigned int maxPreviewEdge = static_cast<unsigned int>(std::max(previewMaxDimension, 16));
    if (width >= height) {
        result.width = std::min(width, maxPreviewEdge);
        result.height = std::max(1u, static_cast<unsigned int>(
            (static_cast<uint64_t>(height) * result.width + width / 2) / width));
    } else {
        result.height = std::min(height, maxPreviewEdge);
        result.width = std::max(1u, static_cast<unsigned int>(
            (static_cast<uint64_t>(width) * result.height + height / 2) / height));
    }

    struct Target {
        size_t output = 0;
        AovKind kind = AovKind::Unknown;
        size_t components = 0;
        std::vector<float> floats;
        std::vector<int> ints;
    };
    std::vector<Target> targets;
    bool needPrimary = false, needLight = false;
    const size_t pixels = static_cast<size_t>(result.width) * result.height;
    // Storage from the previous preview (its capacity; the values are reset).
    if (scratch && scratch->floats.size() < outputs.size()) scratch->floats.resize(outputs.size());
    if (scratch && scratch->ints.size() < outputs.size()) scratch->ints.resize(outputs.size());
    auto floatsOf = [&](size_t index, size_t count) {
        std::vector<float> v;
        if (scratch) v.swap(scratch->floats[index]);
        v.assign(count, 0.0f);
        return v;
    };
    auto intsOf = [&](size_t index, size_t count) {
        std::vector<int> v;
        if (scratch) v.swap(scratch->ints[index]);
        v.assign(count, -1);
        return v;
    };
    for (size_t index = 0; index < outputs.size(); ++index) {
        if (!outputs[index].bound) continue;
        Target t;
        t.output = index;
        t.kind = outputs[index].kind;
        // The denoised AOV shows the raw preview until the first denoise.
        if (output::ColorAov(t.kind)) {
            t.components = 4; t.floats = floatsOf(index, pixels * 4);
        } else if (output::LightAov(t.kind)) {
            t.components = 3; t.floats = floatsOf(index, pixels * 3);
            needLight = true;
        } else if (t.kind == AovKind::Normal || t.kind == AovKind::Neye || t.kind == AovKind::Peye ||
                   t.kind == AovKind::Pworld || t.kind == AovKind::St) {
            t.components = t.kind == AovKind::St ? 2 : 3;
            t.floats = floatsOf(index, pixels * t.components);
            needPrimary = true;
        } else if (t.kind == AovKind::Depth || t.kind == AovKind::CameraDepth) {
            t.components = 1; t.floats = floatsOf(index, pixels);
            needPrimary = true;
        } else if (t.kind == AovKind::PrimId || t.kind == AovKind::ElementId || t.kind == AovKind::InstanceId) {
            t.components = 1; t.ints = intsOf(index, pixels);
            needPrimary = true;
        } else {
            target.WarnUnsupported(index);
            continue;
        }
        targets.push_back(std::move(t));
    }
    // Hands the storage back for the next preview.
    struct ReturnStorage {
        std::vector<Target> &targets;
        PreviewScratch *scratch;
        ~ReturnStorage()
        {
            if (!scratch) return;
            for (Target &t : targets) {
                if (!t.floats.empty()) t.floats.swap(scratch->floats[t.output]);
                if (!t.ints.empty()) t.ints.swap(scratch->ints[t.output]);
            }
        }
    } returnStorage{targets, scratch};
    if (targets.empty()) return result;
    const bool hasColor = std::any_of(targets.begin(), targets.end(),
                                      [](Target const &t) { return output::ColorAov(t.kind); });
    // Denoising reads the albedo and normal guides of the light AOVs.
    std::vector<float> localDenoise;
    std::vector<float> &denoiseInput = scratch ? scratch->denoise : localDenoise;
    const bool denoise = options.denoise && hasColor;
    if (denoise) denoiseInput.assign(pixels * kDenoiseFloats, 0.0f);
    result.tracedPixels = pixels;
    result.boundAovCount = targets.size();
    for (Target const &t : targets) result.publishedBytes += target.PublishedBytes(t.output);

    const double setupMilliseconds = 1000.0 * std::chrono::duration<double>(
        std::chrono::steady_clock::now() - setupStart).count();
    device::PreviewRequest request;
    request.camera = view.rays;
    request.width = width;
    request.height = height;
    request.previewWidth = result.width;
    request.previewHeight = result.height;
    request.seed = static_cast<unsigned int>(settings.seed);
    request.shading.sampleClamp = settings.sampleClamp;
    request.shading.directClamp = settings.directClamp;
    request.shading.indirectClamp = settings.indirectClamp;
    request.shading.pixelCenters = settings.pixelCenters;
    request.shading.nee = settings.nee;
    request.shading.exposureScale = view.exposureScale;
    request.shading.transparentEscapes = settings.transparentEscapes;
    request.directOnly = options.direct && !options.approximate;
    request.approximate = options.approximate;
    request.tracePrimary = needPrimary;
    request.colorPixels = &colorTracedPixels;
    // A direct-light or approximate preview is finished rather than
    // abandoned when the camera moves: it is no smaller than its floor, and a
    // camera that keeps moving would otherwise never show one. A path-traced
    // preview stops at once (the next, at most 96 pixels on the CPU, follows).
    if (!options.direct) request.stopRequested = [&target] { return target.StopRequested(); };
    request.traceMilliseconds = &result.traceMilliseconds;
    request.writePixel = [&](unsigned int px, unsigned int py, Color3 const &color, float coverage,
                             RayHit const *primary) {
        const size_t pixel = (static_cast<size_t>(result.height - 1 - py) * result.width + px);
        if (denoise) {
            float *dst = denoiseInput.data() + pixel * kDenoiseFloats;
            dst[0] = color.x(); dst[1] = color.y();
            dst[2] = color.z(); dst[3] = coverage;
        }
        for (Target &t : targets) {
            if (output::ColorAov(t.kind)) {
                float *dst = t.floats.data() + pixel * 4;
                dst[0] = color.x(); dst[1] = color.y();
                dst[2] = color.z(); dst[3] = coverage;
                continue;
            }
            if (!primary || output::LightAov(t.kind)) continue;
            target.ResolvePrimary(t.kind, *primary,
                t.floats.empty() ? nullptr : t.floats.data() + pixel * t.components,
                t.ints.empty() ? nullptr : t.ints.data() + pixel);
        }
    };
    if (needLight || denoise)
        request.writeLightAovs = [&](unsigned int px, unsigned int py, device::LightAovPixel const &aovs) {
            const size_t pixel = (static_cast<size_t>(result.height - 1 - py) * result.width + px);
            if (denoise) {
                float *dst = denoiseInput.data() + pixel * kDenoiseFloats;
                for (int c = 0; c < 3; ++c) {
                    dst[4 + c] = aovs.albedo[c];
                    dst[7 + c] = aovs.normal[c];
                }
            }
            for (Target &t : targets) {
                if (!output::LightAov(t.kind)) continue;
                Color3 const &value = LightAovValue(aovs, t.kind);
                float *dst = t.floats.data() + pixel * 3;
                dst[0] = value.x(); dst[1] = value.y(); dst[2] = value.z();
            }
        };
    if (!renderDevice.RenderPreview(scene, request)) return result;
    PreviewDelay const &delay = TestPreviewDelay();
    if (delay.trace > 0.0 || delay.tracePerMegapixel > 0.0) {
        const double extra = delay.trace + delay.tracePerMegapixel * static_cast<double>(pixels) * 1e-6;
        SleepMilliseconds(extra);
        result.traceMilliseconds += extra;
    }
    result.traceMilliseconds += setupMilliseconds;
    if (denoise) {
        // The device's denoiser (a GPU device's own, else OIDN on the CPU), at
        // fast quality without the guides' prefilter: a preview has a frame's
        // time. Each colour output shows the denoised RGB and the raw coverage.
        auto const denoiseStart = std::chrono::steady_clock::now();
        std::string error;
        if (auto denoiser = renderDevice.CreateDenoiser(&error)) {
            std::vector<float> localDenoised;
            std::vector<float> &denoised = scratch ? scratch->denoised : localDenoised;
            denoised.resize(pixels * 4);
            device::DenoiseRequest denoiseRequest;
            denoiseRequest.width = result.width;
            denoiseRequest.height = result.height;
            denoiseRequest.color = {denoiseInput.data(), unsigned(kDenoiseFloats)};
            denoiseRequest.albedo = {denoiseInput.data() + 4, unsigned(kDenoiseFloats)};
            denoiseRequest.normal = {denoiseInput.data() + 7, unsigned(kDenoiseFloats)};
            denoiseRequest.output = denoised.data();
            denoiseRequest.outputStride = 4;
            denoiseRequest.settings.quality = device::DenoiseQuality::Fast;
            denoiseRequest.settings.prefilter = false;
            try {
                denoiser->Denoise(denoiseRequest);
                for (Target &t : targets) {
                    if (!output::ColorAov(t.kind)) continue;
                    tbb::parallel_for(size_t(0), pixels, [&](size_t pixel) {
                        std::copy_n(denoised.data() + pixel * 4, 3, t.floats.data() + pixel * 4);
                    });
                }
                result.denoised = true;
            } catch (std::exception const &) {
                // The raw preview is shown.
            }
        }
        result.denoiseMilliseconds = 1000.0 * std::chrono::duration<double>(
            std::chrono::steady_clock::now() - denoiseStart).count();
        result.traceMilliseconds += result.denoiseMilliseconds;
    }
    auto const publicationStart = std::chrono::steady_clock::now();
    SleepMilliseconds(delay.publication);
    for (Target const &t : targets) {
        if (!t.ints.empty())
            target.PublishPreviewInt(t.output, result.width, result.height, t.ints, t.components, frame);
        else
            target.PublishPreviewFloat(t.output, result.width, result.height, t.floats, t.components, frame,
                                       output::ColorAov(t.kind));
    }
    result.publicationMilliseconds = 1000.0 * std::chrono::duration<double>(
        std::chrono::steady_clock::now() - publicationStart).count();
    result.published = true;
    return result;
}

// Advances the device's per-scene preparation for the displayed scene
// without blocking: finishes a completed job and, once no job is running,
// starts the one for the current epoch. Render thread only. True when the
// device is prepared for the scene.
bool ProgressiveEngine::AdvanceDevicePreparation(std::shared_ptr<device::RenderDevice> const &device,
                                                 std::shared_ptr<SceneManager> const &prepared)
{
    uint64_t epoch;
    {
        std::lock_guard lock(m_mutex);
        epoch = m_deviceSceneEpoch;
        if (m_devicePreparedEpoch == epoch) return true;
    }
    if (m_devicePreparation.valid()) {
        // A superseded job still owns the device; it cannot be cancelled.
        if (m_devicePreparation.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return false;
        try {
            m_devicePreparation.get();
        } catch (std::exception const &e) {
            m_renderer->logger().warning("device", std::string("render device preparation failed: ") + e.what());
        } catch (...) {}
        ++devicePreparations;
        std::lock_guard lock(m_mutex);
        epoch = m_deviceSceneEpoch;
        if (m_deviceSceneEpoch == m_devicePreparationEpoch) {
            m_devicePreparedEpoch = m_devicePreparationEpoch;
            return true;
        }
    }
    m_devicePreparationEpoch = epoch;
    m_devicePreparationStart = std::chrono::steady_clock::now();
    {
        std::lock_guard lock(m_mutex);
        m_preparingDevice = device;
    }
    // The job owns the scene (its holder's snapshot), so a published
    // replacement cannot free or edit the scene it is reading.
    m_devicePreparation = std::async(std::launch::async, [this, device, prepared] {
        logging::Bind logBinding(&m_renderer->logger());
        progress::Bind progressBinding(&m_renderer->progress());
        const auto start = std::chrono::steady_clock::now();
        load_profile::Scope profile("device.prepare");
        // Test hook: stretches the preparation to exercise the CPU preview
        // that covers it.
        if (const char *delay = std::getenv("PRISM_TEST_GPU_PREPARATION_DELAY_MS"); delay && *delay)
            std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(delay)));
        device->Prepare(*prepared);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::lock_guard lock(m_mutex);
        m_stats.devicePreparationSeconds = seconds;
    });
    return false;
}

// Runs the device's per-scene preparation as a job and waits for it. Render
// thread only; false if a stop was requested first.
bool ProgressiveEngine::PrepareRenderDevice(std::shared_ptr<device::RenderDevice> const &device,
                                            std::shared_ptr<SceneManager> const &prepared,
                                            ProgressiveTarget const &target)
{
    while (!AdvanceDevicePreparation(device, prepared)) {
        if (m_devicePreparation.valid() && !WaitForDeviceJob(m_devicePreparation, target)) {
            ++devicePreparationsInterrupted;
            return false;
        }
    }
    return true;
}

// Like PrepareRenderDevice, but a GPU device that is still preparing after
// the preview delay yields Preview: the caller renders on m_previewDevice
// and polls AdvanceDevicePreparation to hand over.
ProgressiveEngine::PreparationOutcome ProgressiveEngine::PrepareOrPreview(
    std::shared_ptr<device::RenderDevice> const &device, std::shared_ptr<SceneManager> const &prepared,
    ProgressiveSettings const &settings, ProgressiveTarget const &target)
{
    if (AdvanceDevicePreparation(device, prepared)) return PreparationOutcome::Ready;
    const auto kind = device->Info().kind;
    const int64_t limit = int64_t(settings.gpuPreparationPreviewMaxMiB) << 20;
    const int64_t live = embreeLiveBytes ? embreeLiveBytes->load(std::memory_order_relaxed) : 0;
    // Offline renders (the texture streaming prepass: prism_hydra_render, a
    // batch host's RenderSettings) wait for the GPU instead: a preview hands
    // over at a sample that depends on timing, so its images would differ
    // from run to run.
    const bool eligible = settings.gpuPreparationPreview && !settings.textureStreamingPrepass &&
        (kind == device::DeviceKind::Vulkan || kind == device::DeviceKind::Metal) &&
        (limit <= 0 || live <= limit);
    if (!eligible)
        return PrepareRenderDevice(device, prepared, target) ? PreparationOutcome::Ready
                                                             : PreparationOutcome::Stopped;
    // Fast (cached) preparations never start the CPU preview: the first
    // frame waits a little for the GPU rather than build the CPU device's
    // scene for an image the GPU replaces at once. Once the host interacts
    // (a stop ended that wait, such as a camera move), the user is waiting
    // for an image: the frames after it preview at once.
    const bool interacted = m_previewWaitStoppedEpoch == m_devicePreparationEpoch;
    const auto deadline = m_devicePreparationStart + std::chrono::milliseconds(m_gpuPreviewDelayMs);
    while (!interacted && std::chrono::steady_clock::now() < deadline) {
        if (target.StopRequested()) {
            ++devicePreparationsInterrupted;
            m_previewWaitStoppedEpoch = m_devicePreparationEpoch;
            return PreparationOutcome::Stopped;
        }
        if (AdvanceDevicePreparation(device, prepared)) return PreparationOutcome::Ready;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (AdvanceDevicePreparation(device, prepared)) return PreparationOutcome::Ready;
    if (!m_previewDevice)
        m_previewDevice = device::CreateDevice(device::DevicePreference::Cpu, m_renderer->deviceOptions());
    return PreparationOutcome::Preview;
}

// Marks the CPU preview as the displayed device.
void ProgressiveEngine::BeginGpuPreview()
{
    if (gpuPreviewActive.exchange(true)) return;
    m_renderer->progress().SetDevice(kGpuPreviewDevice);
}

// Restores the GPU's device line after a handover (unless the device
// reported something more specific, such as a CPU fallback).
void ProgressiveEngine::EndGpuPreview(device::RenderDevice const &gpu, device::DevicePreference preference)
{
    if (!gpuPreviewActive.exchange(false)) return;
    if (m_renderer->progress().Read().device == kGpuPreviewDevice)
        m_renderer->progress().SetDevice(DescribeDevice(gpu, preference, {}));
}

} // namespace prism::session
